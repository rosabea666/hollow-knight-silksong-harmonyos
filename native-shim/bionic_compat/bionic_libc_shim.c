/*
 * Route B Bionic -> HarmonyOS (musl) Compatibility Shim (libb.so).
 *
 * Covers:
 *   1. Android liblog -> HarmonyOS hilog (OH_LOG_Print)
 *   2. All 13 Bionic-only libc symbols (__errno, __sF, __system_property_*, etc.)
 *   3. ABI-divergent Bionic structs proved in Phase 1 ABI check:
 *        - sem_t: 16B (Bionic) vs 32B (musl) -> futex-backed 16B semaphore
 *        - sigset_t (8B vs 128B) & struct sigaction (32B vs 152B) -> translating wrappers
 *        - FILE* (__sF[0..2]) -> translated to musl stdin/stdout/stderr
 *        - pthread_mutex static initializers (0x4000 recursive / 0x8000 errorcheck)
 *   4. dlopen / dlsym / dlclose / dlerror interception for:
 *        - libvulkan.so -> Vulkan WSI shim (VK_KHR_android_surface -> VK_OHOS_surface)
 *        - libil2cpp.so / libunity.so / libmain.so -> HarmonyOS signed app libs
 *        - libaaudio.so / libOpenSLES.so -> Phase 3 OHAudio bridge (clean stub in Phase 1)
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <linux/futex.h>
#include <locale.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <deviceinfo.h>
#include <hilog/log.h>

#define SHIM_EXPORT __attribute__((visibility("default")))
#define SHIM_LOG_DOMAIN 0xD001100

/* --------------------------------------------------------------------------
 * 1. Android liblog -> HarmonyOS hilog
 * -------------------------------------------------------------------------- */
static LogLevel map_android_prio(int prio) {
    switch (prio) {
        case 2:
        case 3:
            return LOG_DEBUG;
        case 4:
            return LOG_INFO;
        case 5:
            return LOG_WARN;
        case 6:
            return LOG_ERROR;
        case 7:
            return LOG_FATAL;
        default:
            return LOG_INFO;
    }
}

typedef void (*ohand_log_append_fn)(int32_t level, const char* tag, const char* msg);
static ohand_log_append_fn g_ohand_log_fn = NULL;
static int g_ohand_log_looked_up = 0;

static void forward_to_ohand_ring(int prio, const char* tag, const char* text) {
    if (!g_ohand_log_looked_up) {
        g_ohand_log_looked_up = 1;
        void* h = dlopen("libohand.so", RTLD_NOW | RTLD_NOLOAD);
        if (h) {
            g_ohand_log_fn = (ohand_log_append_fn)dlsym(h, "ohand_log_append");
        }
        if (!g_ohand_log_fn) {
            g_ohand_log_fn = (ohand_log_append_fn)dlsym(RTLD_DEFAULT, "ohand_log_append");
        }
    }
    if (g_ohand_log_fn) {
        int32_t lv = (prio >= 6) ? 3 : ((prio == 5) ? 2 : 1);
        g_ohand_log_fn(lv, tag, text);
    }
}

SHIM_EXPORT int __android_log_write(int prio, const char* tag, const char* text) {
    const char* safe_tag = (tag && tag[0]) ? tag : "Unity";
    const char* safe_txt = text ? text : "";
    OH_LOG_Print(LOG_APP, map_android_prio(prio), SHIM_LOG_DOMAIN, safe_tag, "%{public}s", safe_txt);
    forward_to_ohand_ring(prio, safe_tag, safe_txt);
    return (int)strlen(safe_txt);
}

SHIM_EXPORT int __android_log_vprint(int prio, const char* tag, const char* fmt, va_list ap) {
    char buf[2048];
    int n = vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
    __android_log_write(prio, tag, buf);
    return n;
}

SHIM_EXPORT int __android_log_print(int prio, const char* tag, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = __android_log_vprint(prio, tag, fmt, ap);
    va_end(ap);
    return n;
}

SHIM_EXPORT int __android_log_buf_write(int bufID, int prio, const char* tag, const char* text) {
    (void)bufID;
    return __android_log_write(prio, tag, text);
}

/* --------------------------------------------------------------------------
 * 2. Bionic-only libc symbols
 * -------------------------------------------------------------------------- */
SHIM_EXPORT int* __errno(void) {
    return __errno_location();
}

typedef struct {
    unsigned char opaque[152];
} bionic_file_t;

SHIM_EXPORT bionic_file_t __sF[3];

static inline FILE* translate_file(FILE* f) {
    if ((void*)f == (void*)&__sF[0]) return stdin;
    if ((void*)f == (void*)&__sF[1]) return stdout;
    if ((void*)f == (void*)&__sF[2]) return stderr;
    return f;
}

SHIM_EXPORT int b_ffls(FILE* f) {
    return fflush(f ? translate_file(f) : NULL);
}

SHIM_EXPORT int vb_fprt(FILE* f, const char* fmt, va_list ap) {
    return vfprintf(translate_file(f), fmt, ap);
}

SHIM_EXPORT int b_fprt(FILE* f, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(translate_file(f), fmt, ap);
    va_end(ap);
    return r;
}

SHIM_EXPORT size_t b_fwrt(const void* ptr, size_t size, size_t nmemb, FILE* f) {
    return fwrite(ptr, size, nmemb, translate_file(f));
}

SHIM_EXPORT int b_fps(const char* s, FILE* f) {
    return fputs(s, translate_file(f));
}

SHIM_EXPORT int b_fpc(int c, FILE* f) {
    return fputc(c, translate_file(f));
}

SHIM_EXPORT int b_ferr(FILE* f) {
    return ferror(translate_file(f));
}

SHIM_EXPORT void b_clrer(FILE* f) {
    clearerr(translate_file(f));
}

SHIM_EXPORT int b_fcls(FILE* f) {
    return fclose(translate_file(f));
}

SHIM_EXPORT char* __gnu_strerror_r(int errnum, char* buf, size_t buflen) {
    if (!buf || buflen == 0) return buf;
    if (strerror_r(errnum, buf, buflen) != 0) {
        snprintf(buf, buflen, "Unknown error %d", errnum);
    }
    return buf;
}

SHIM_EXPORT void __assert2(const char* file, int line, const char* func, const char* expr) {
    OH_LOG_Print(LOG_APP, LOG_FATAL, SHIM_LOG_DOMAIN, "BionicShim",
                 "Bionic __assert2 failed at %{public}s:%d (%{public}s): %{public}s",
                 file ? file : "?", line, func ? func : "?", expr ? expr : "?");
    abort();
}

SHIM_EXPORT void android_set_abort_message(const char* msg) {
    OH_LOG_Print(LOG_APP, LOG_FATAL, SHIM_LOG_DOMAIN, "BionicShim",
                 "android_set_abort_message: %{public}s", msg ? msg : "(null)");
}

SHIM_EXPORT int __FD_ISSET_chk(int fd, const fd_set* set, size_t set_size) {
    (void)set_size;
    if (fd < 0 || fd >= FD_SETSIZE || !set) return 0;
    return FD_ISSET(fd, set);
}

SHIM_EXPORT void __FD_SET_chk(int fd, fd_set* set, size_t set_size) {
    (void)set_size;
    if (fd < 0 || fd >= FD_SETSIZE || !set) return;
    FD_SET(fd, set);
}

SHIM_EXPORT int __register_atfork(void (*prepare)(void), void (*parent)(void), void (*child)(void), void* dso) {
    (void)dso;
    return pthread_atfork(prepare, parent, child);
}

SHIM_EXPORT long long strtoll_l(const char* nptr, char** endptr, int base, locale_t loc) {
    (void)loc;
    return strtoll(nptr, endptr, base);
}

SHIM_EXPORT unsigned long long strtoull_l(const char* nptr, char** endptr, int base, locale_t loc) {
    (void)loc;
    return strtoull(nptr, endptr, base);
}

typedef struct {
    const char* key;
    const char* val;
} fake_prop_t;

static const char* safe_device_str(const char* v, const char* fallback) {
    return (v && v[0] != '\0') ? v : fallback;
}

static fake_prop_t gFakeProps[] = {
    {"ro.build.version.sdk", "33"},
    {"ro.build.version.release", "13"},
    {"ro.product.model", "HarmonyOS Device"},
    {"ro.product.manufacturer", "HUAWEI"},
    {"ro.product.brand", "HUAWEI"},
    {"ro.hardware", "kirin"},
    {"ro.product.cpu.abi", "arm64-v8a"},
    {"ro.product.cpu.abilist", "arm64-v8a"},
    {"ro.build.characteristics", "default"},
    {NULL, NULL},
};

static pthread_once_t gPropsInitOnce = PTHREAD_ONCE_INIT;

static void init_device_props(void) {
    gFakeProps[2].val = safe_device_str(OH_GetMarketName(),
                        safe_device_str(OH_GetProductModel(), "HarmonyOS Device"));
    gFakeProps[3].val = safe_device_str(OH_GetManufacture(), "HUAWEI");
    gFakeProps[4].val = safe_device_str(OH_GetBrand(), "HUAWEI");
    gFakeProps[8].val = safe_device_str(OH_GetDeviceType(), "default");
}

SHIM_EXPORT const void* __system_property_find(const char* name) {
    if (!name) return NULL;
    pthread_once(&gPropsInitOnce, init_device_props);
    for (int i = 0; gFakeProps[i].key != NULL; ++i) {
        if (strcmp(name, gFakeProps[i].key) == 0) {
            return &gFakeProps[i];
        }
    }
    return NULL;
}

SHIM_EXPORT int __system_property_read(const void* pi, char* name, char* value) {
    const fake_prop_t* p = (const fake_prop_t*)pi;
    if (!p) return 0;
    if (name) strcpy(name, p->key);
    if (value) strcpy(value, p->val);
    return (int)strlen(p->val);
}

SHIM_EXPORT int __system_property_get(const char* name, char* value) {
    if (!value) return 0;
    value[0] = '\0';
    const fake_prop_t* p = (const fake_prop_t*)__system_property_find(name);
    if (!p) return 0;
    strcpy(value, p->val);
    return (int)strlen(p->val);
}

SHIM_EXPORT long b_syscf(int bionic_name) {
    switch (bionic_name) {
        case 6:   return sysconf(_SC_CLK_TCK);
        case 11:  return sysconf(_SC_OPEN_MAX);
        case 39:
        case 40:  return sysconf(_SC_PAGESIZE);
        case 71:  return sysconf(_SC_GETGR_R_SIZE_MAX);
        case 72:  return sysconf(_SC_GETPW_R_SIZE_MAX);
        case 73:  return sysconf(_SC_LOGIN_NAME_MAX);
        case 76:  return sysconf(_SC_THREAD_STACK_MIN);
        case 96:  return sysconf(_SC_NPROCESSORS_CONF);
        case 97:  return sysconf(_SC_NPROCESSORS_ONLN);
        case 98:  return sysconf(_SC_PHYS_PAGES);
        case 99:  return sysconf(_SC_AVPHYS_PAGES);
        case 100: return sysconf(_SC_MONOTONIC_CLOCK);
        case 148: return 64; /* _SC_LEVEL1_DCACHE_LINESIZE */
        default:  return sysconf(bionic_name);
    }
}

SHIM_EXPORT void _ZTH15gDeferredAction(void) {
}

/* --------------------------------------------------------------------------
 * 3. Bionic 16-byte sem_t (futex-backed, prevents musl 32-byte overflow!)
 * -------------------------------------------------------------------------- */
typedef struct {
    _Atomic uint32_t count;
    uint32_t pad[3];
} bionic_sem_t;

static inline long sys_futex(void* addr, int op, uint32_t val, const struct timespec* ts) {
    return syscall(SYS_futex, addr, op, val, ts, NULL, 0);
}

SHIM_EXPORT int b_semini(void* sem_ptr, int pshared, unsigned int value) {
    (void)pshared;
    if (!sem_ptr || value > (unsigned int)INT_MAX) {
        errno = EINVAL;
        return -1;
    }
    bionic_sem_t* s = (bionic_sem_t*)sem_ptr;
    atomic_store_explicit(&s->count, (uint32_t)value, memory_order_release);
    s->pad[0] = s->pad[1] = s->pad[2] = 0;
    return 0;
}

SHIM_EXPORT int b_semdest(void* sem_ptr) {
    (void)sem_ptr;
    return 0;
}

SHIM_EXPORT int b_semgetval(void* sem_ptr, int* sval) {
    if (!sem_ptr || !sval) {
        errno = EINVAL;
        return -1;
    }
    bionic_sem_t* s = (bionic_sem_t*)sem_ptr;
    *sval = (int)atomic_load_explicit(&s->count, memory_order_acquire);
    return 0;
}

SHIM_EXPORT int b_semtrywt(void* sem_ptr) {
    if (!sem_ptr) {
        errno = EINVAL;
        return -1;
    }
    bionic_sem_t* s = (bionic_sem_t*)sem_ptr;
    uint32_t cur = atomic_load_explicit(&s->count, memory_order_acquire);
    while (cur > 0) {
        if (atomic_compare_exchange_weak_explicit(
                &s->count, &cur, cur - 1, memory_order_acq_rel, memory_order_acquire)) {
            return 0;
        }
    }
    errno = EAGAIN;
    return -1;
}

SHIM_EXPORT int b_semwt(void* sem_ptr) {
    if (!sem_ptr) {
        errno = EINVAL;
        return -1;
    }
    bionic_sem_t* s = (bionic_sem_t*)sem_ptr;
    for (;;) {
        if (b_semtrywt(sem_ptr) == 0) return 0;
        long r = sys_futex(&s->count, FUTEX_WAIT_PRIVATE, 0, NULL);
        if (r < 0 && errno == EINTR) return -1;
    }
}

SHIM_EXPORT int b_semtimwt(void* sem_ptr, const struct timespec* abs_timeout) {
    if (!sem_ptr || !abs_timeout) {
        errno = EINVAL;
        return -1;
    }
    bionic_sem_t* s = (bionic_sem_t*)sem_ptr;
    for (;;) {
        if (b_semtrywt(sem_ptr) == 0) return 0;
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        struct timespec rel;
        rel.tv_sec = abs_timeout->tv_sec - now.tv_sec;
        rel.tv_nsec = abs_timeout->tv_nsec - now.tv_nsec;
        if (rel.tv_nsec < 0) {
            rel.tv_sec -= 1;
            rel.tv_nsec += 1000000000L;
        }
        if (rel.tv_sec < 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        long r = sys_futex(&s->count, FUTEX_WAIT_PRIVATE, 0, &rel);
        if (r < 0 && (errno == ETIMEDOUT || errno == EINTR)) return -1;
    }
}

SHIM_EXPORT int b_sempst(void* sem_ptr) {
    if (!sem_ptr) {
        errno = EINVAL;
        return -1;
    }
    bionic_sem_t* s = (bionic_sem_t*)sem_ptr;
    atomic_fetch_add_explicit(&s->count, 1, memory_order_release);
    sys_futex(&s->count, FUTEX_WAKE_PRIVATE, 1, NULL);
    return 0;
}

/* --------------------------------------------------------------------------
 * 4. Bionic 8-byte sigset_t & 32-byte sigaction -> musl 128B/152B wrappers
 * -------------------------------------------------------------------------- */
typedef uint64_t bionic_sigset_t;

/* Bionic LP64 (AArch64) struct sigaction from NDK bits/signal_types.h (32 bytes):
 *   offset  0: int sa_flags (+ 4 bytes padding)
 *   offset  8: union { sighandler_t sa_handler; void (*sa_sigaction)(...); }
 *   offset 16: sigset_t sa_mask (8 bytes)
 *   offset 24: void (*sa_restorer)(void)
 */
typedef struct {
    int sa_flags;
    union {
        void (*sa_handler_fn)(int);
        void (*sa_sigaction_fn)(int, siginfo_t*, void*);
    };
    bionic_sigset_t sa_mask;
    void (*sa_restorer)(void);
} bionic_sigaction_t;
_Static_assert(sizeof(bionic_sigaction_t) == 32, "Bionic LP64 sigaction must be 32 bytes");

static void bionic_to_musl_sigset(const bionic_sigset_t* src, sigset_t* dst) {
    sigemptyset(dst);
    if (!src) return;
    uint64_t mask = *src;
    for (int sig = 1; sig <= 64; ++sig) {
        if (mask & (1ULL << (sig - 1))) sigaddset(dst, sig);
    }
}

static void musl_to_bionic_sigset(const sigset_t* src, bionic_sigset_t* dst) {
    if (!dst) return;
    uint64_t mask = 0;
    if (src) {
        for (int sig = 1; sig <= 64; ++sig) {
            if (sigismember(src, sig) == 1) mask |= (1ULL << (sig - 1));
        }
    }
    *dst = mask;
}

SHIM_EXPORT int b_sigempty(bionic_sigset_t* set) {
    if (!set) { errno = EINVAL; return -1; }
    *set = 0;
    return 0;
}

SHIM_EXPORT int b_sigfill(bionic_sigset_t* set) {
    if (!set) { errno = EINVAL; return -1; }
    *set = ~0ULL;
    return 0;
}

SHIM_EXPORT int b_sigadd(bionic_sigset_t* set, int sig) {
    if (!set || sig < 1 || sig > 64) { errno = EINVAL; return -1; }
    *set |= (1ULL << (sig - 1));
    return 0;
}

SHIM_EXPORT int b_sigdel(bionic_sigset_t* set, int sig) {
    if (!set || sig < 1 || sig > 64) { errno = EINVAL; return -1; }
    *set &= ~(1ULL << (sig - 1));
    return 0;
}

SHIM_EXPORT int b_sigismem(const bionic_sigset_t* set, int sig) {
    if (!set || sig < 1 || sig > 64) { errno = EINVAL; return -1; }
    return ((*set) & (1ULL << (sig - 1))) ? 1 : 0;
}

SHIM_EXPORT int b_sigprocm(int how, const bionic_sigset_t* set, bionic_sigset_t* oldset) {
    sigset_t m_in, m_out;
    if (set) bionic_to_musl_sigset(set, &m_in);
    int r = sigprocmask(how, set ? &m_in : NULL, oldset ? &m_out : NULL);
    if (r == 0 && oldset) musl_to_bionic_sigset(&m_out, oldset);
    return r;
}

SHIM_EXPORT int b_pth_sigmask(int how, const bionic_sigset_t* set, bionic_sigset_t* oldset) {
    sigset_t m_in, m_out;
    if (set) bionic_to_musl_sigset(set, &m_in);
    int r = pthread_sigmask(how, set ? &m_in : NULL, oldset ? &m_out : NULL);
    if (r == 0 && oldset) musl_to_bionic_sigset(&m_out, oldset);
    return r;
}

SHIM_EXPORT int b_sigsusp(const bionic_sigset_t* set) {
    sigset_t m_in;
    bionic_to_musl_sigset(set, &m_in);
    return sigsuspend(&m_in);
}

SHIM_EXPORT int b_sigact(int sig, const bionic_sigaction_t* act, bionic_sigaction_t* oldact) {
    struct sigaction m_act, m_old;
    memset(&m_act, 0, sizeof(m_act));
    memset(&m_old, 0, sizeof(m_old));
    if (act) {
        m_act.sa_flags = act->sa_flags;
        if (act->sa_flags & SA_SIGINFO) {
            m_act.sa_sigaction = act->sa_sigaction_fn;
        } else {
            m_act.sa_handler = act->sa_handler_fn;
        }
        bionic_to_musl_sigset(&act->sa_mask, &m_act.sa_mask);
    }
    int r = sigaction(sig, act ? &m_act : NULL, oldact ? &m_old : NULL);
    if (r == 0 && oldact) {
        memset(oldact, 0, sizeof(*oldact));
        oldact->sa_flags = m_old.sa_flags;
        if (m_old.sa_flags & SA_SIGINFO) {
            oldact->sa_sigaction_fn = m_old.sa_sigaction;
        } else {
            oldact->sa_handler_fn = m_old.sa_handler;
        }
        musl_to_bionic_sigset(&m_old.sa_mask, &oldact->sa_mask);
    }
    return r;
}

/* --------------------------------------------------------------------------
 * 5. Bionic static recursive/errorcheck mutex initializer normalization
 * -------------------------------------------------------------------------- */
static inline void fix_bionic_static_mutex(pthread_mutex_t* m) {
    if (!m) return;
    uint32_t* raw = (uint32_t*)m;
    if (raw[0] == 0x4000u && raw[1] == 0 && raw[2] == 0) {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(m, &attr);
        pthread_mutexattr_destroy(&attr);
    } else if (raw[0] == 0x8000u && raw[1] == 0 && raw[2] == 0) {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
        pthread_mutex_init(m, &attr);
        pthread_mutexattr_destroy(&attr);
    }
}

SHIM_EXPORT int b_pmtx_lock(pthread_mutex_t* m) {
    fix_bionic_static_mutex(m);
    return pthread_mutex_lock(m);
}

SHIM_EXPORT int b_pmtx_trylock(pthread_mutex_t* m) {
    fix_bionic_static_mutex(m);
    return pthread_mutex_trylock(m);
}

SHIM_EXPORT int b_pmtx_unlock(pthread_mutex_t* m) {
    fix_bionic_static_mutex(m);
    return pthread_mutex_unlock(m);
}

/* --------------------------------------------------------------------------
 * 6. dlopen Interceptor (Vulkan WSI, Audio, IL2CPP)
 * -------------------------------------------------------------------------- */
static int ends_with(const char* s, const char* suffix) {
    if (!s || !suffix) return 0;
    size_t sl = strlen(s), su = strlen(suffix);
    return sl >= su && strcmp(s + (sl - su), suffix) == 0;
}

SHIM_EXPORT void* b_dlop(const char* filename, int flags) {
    if (filename) {
        if (strcmp(filename, "libvulkan.so") == 0 || strcmp(filename, "libvulkan.so.1") == 0 ||
            ends_with(filename, "/libvulkan.so")) {
            OH_LOG_Print(LOG_APP, LOG_INFO, SHIM_LOG_DOMAIN, "BionicShim",
                         "b_dlop(%{public}s) -> redirecting to libohand.so (Vulkan WSI shim)", filename);
            return dlopen("libohand.so", flags);
        }
        if (strcmp(filename, "libaaudio.so") == 0) {
            OH_LOG_Print(LOG_APP, LOG_INFO, SHIM_LOG_DOMAIN, "BionicShim",
                         "b_dlop(%{public}s) -> redirecting to libohaudio_shim.so (OHAudio bridge)", filename);
            return dlopen("libohaudio_shim.so", flags);
        }
        if (strcmp(filename, "libOpenSLES.so") == 0) {
            OH_LOG_Print(LOG_APP, LOG_INFO, SHIM_LOG_DOMAIN, "BionicShim",
                         "b_dlop(%{public}s) -> deferred to OHAudio AAudio bridge (returning NULL)", filename);
            return NULL;
        }
        if (ends_with(filename, "/libil2cpp.so") || strcmp(filename, "libil2cpp.so") == 0) {
            OH_LOG_Print(LOG_APP, LOG_INFO, SHIM_LOG_DOMAIN, "BionicShim",
                         "b_dlop(%{public}s) -> redirecting to signed libil2cpp.so", filename);
            return dlopen("libil2cpp.so", flags);
        }
        if (ends_with(filename, "/libunity.so") || strcmp(filename, "libunity.so") == 0) {
            return dlopen("libunity.so", flags);
        }
        if (ends_with(filename, "/libmain.so") || strcmp(filename, "libmain.so") == 0) {
            return dlopen("libmain.so", flags);
        }
        if (ends_with(filename, "/libil2cpp.usym.so")) {
            return NULL;
        }
        if (strcmp(filename, "libandroid.so") == 0 || strcmp(filename, "libmediandk.so") == 0) {
            return dlopen("libohand.so", flags);
        }
        if (strcmp(filename, "liblog.so") == 0) {
            return dlopen("libb.so", flags);
        }
        if (strcmp(filename, "libsteam_api.so") == 0 || strcmp(filename, "steam_api") == 0 ||
            ends_with(filename, "/libsteam_api.so")) {
            return dlopen("libsteam_api.so", flags);
        }
    }

    void* h = dlopen(filename, flags);
    if (!h && filename) {
        OH_LOG_Print(LOG_APP, LOG_WARN, SHIM_LOG_DOMAIN, "BionicShim",
                     "b_dlop(%{public}s, 0x%{public}x) failed", filename, flags);
    }
    return h;
}
