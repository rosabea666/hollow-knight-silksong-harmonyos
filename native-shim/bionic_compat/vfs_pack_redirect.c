#define _GNU_SOURCE
#include "vfs_pack_redirect.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <hilog/log.h>
#include <limits.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <unistd.h>

#define VLOG_DOMAIN 0xD001100
#define VLOG_TAG "BionicShim"
#define VLOGI(fmt, ...) OH_LOG_Print(LOG_APP, LOG_INFO, VLOG_DOMAIN, VLOG_TAG, fmt, ##__VA_ARGS__)
#define VLOGW(fmt, ...) OH_LOG_Print(LOG_APP, LOG_WARN, VLOG_DOMAIN, VLOG_TAG, fmt, ##__VA_ARGS__)
#define VLOGE(fmt, ...) OH_LOG_Print(LOG_APP, LOG_ERROR, VLOG_DOMAIN, VLOG_TAG, fmt, ##__VA_ARGS__)

typedef struct VfsEntry {
    char* rel;   /* e.g. "StandaloneLinux64/xxx.bundle" (empty for aa root) */
    char* real;  /* e.g. "/data/storage/el1/bundle/assets_pack_1/resources/resfile/aa/..." */
    bool is_dir;
} VfsEntry;

typedef struct VfsIndex {
    char* aa_prefix;       /* normalized "<files_dir>/aa" */
    size_t aa_prefix_len;
    VfsEntry* buckets;
    size_t bucket_cap;     /* power of 2 */
    size_t file_count;
    size_t dir_count;
    size_t override_count;
    char* first_bundle_virtual;
    char* first_bundle_real;
} VfsIndex;

static _Atomic(VfsIndex*) g_vfs_index = NULL;
static _Atomic int g_redirect_logs = 0;

static uint64_t fnv1a(const char* s) {
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
        h ^= *p;
        h *= 1099511628211ULL;
    }
    return h;
}

static size_t normalize_path(const char* in, char* out, size_t out_sz) {
    if (!in || out_sz == 0) return 0;
    size_t wi = 0;
    bool prev_slash = false;
    for (size_t ri = 0; in[ri] != '\0'; ++ri) {
        char c = in[ri];
        if (c == '/') {
            if (prev_slash) continue;
            prev_slash = true;
        } else {
            /* Collapse "/./" segments inside normalized paths */
            if (prev_slash && c == '.' && (in[ri + 1] == '/' || in[ri + 1] == '\0')) {
                continue;
            }
            prev_slash = false;
        }
        if (wi + 1 >= out_sz) {
            out[0] = '\0';
            return 0;
        }
        out[wi++] = c;
    }
    while (wi > 1 && out[wi - 1] == '/') {
        --wi;
    }
    out[wi] = '\0';
    return wi;
}

typedef struct EntryVec {
    VfsEntry* items;
    size_t count;
    size_t cap;
} EntryVec;

static void vec_push(EntryVec* v, const char* rel, const char* real, bool is_dir) {
    if (v->count == v->cap) {
        size_t new_cap = v->cap ? v->cap * 2 : 512;
        VfsEntry* next = (VfsEntry*)realloc(v->items, new_cap * sizeof(VfsEntry));
        if (!next) return;
        v->items = next;
        v->cap = new_cap;
    }
    v->items[v->count].rel = strdup(rel);
    v->items[v->count].real = strdup(real);
    v->items[v->count].is_dir = is_dir;
    v->count++;
}

static void scan_aa_dir(const char* real_dir, const char* rel_prefix, EntryVec* vec, VfsIndex* idx) {
    DIR* dp = opendir(real_dir);
    if (!dp) {
        VLOGW("vfs opendir failed for %{public}s (errno=%{public}d)", real_dir, errno);
        return;
    }
    struct dirent* ent = NULL;
    char child_real[PATH_MAX];
    char child_rel[PATH_MAX];
    while ((ent = readdir(dp)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        int n1 = snprintf(child_real, sizeof(child_real), "%s/%s", real_dir, ent->d_name);
        int n2 = rel_prefix[0]
            ? snprintf(child_rel, sizeof(child_rel), "%s/%s", rel_prefix, ent->d_name)
            : snprintf(child_rel, sizeof(child_rel), "%s", ent->d_name);
        if (n1 <= 0 || n1 >= (int)sizeof(child_real) || n2 <= 0 || n2 >= (int)sizeof(child_rel)) continue;

        struct stat st;
        if (stat(child_real, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            vec_push(vec, child_rel, child_real, true);
            scan_aa_dir(child_real, child_rel, vec, idx);
        } else {
            vec_push(vec, child_rel, child_real, false);
            if (!idx->first_bundle_real) {
                size_t dlen = strlen(ent->d_name);
                if (dlen > 7 && strcmp(ent->d_name + dlen - 7, ".bundle") == 0) {
                    char vbuf[PATH_MAX];
                    snprintf(vbuf, sizeof(vbuf), "%s/%s", idx->aa_prefix, child_rel);
                    idx->first_bundle_virtual = strdup(vbuf);
                    idx->first_bundle_real = strdup(child_real);
                }
            }
        }
    }
    closedir(dp);
}

static void insert_bucket(VfsIndex* idx, VfsEntry item) {
    size_t mask = idx->bucket_cap - 1;
    size_t pos = (size_t)fnv1a(item.rel) & mask;
    while (idx->buckets[pos].rel != NULL) {
        if (strcmp(idx->buckets[pos].rel, item.rel) == 0) {
            /* Keep first registered file (higher-priority mod/patch overlay wins). */
            if (!item.is_dir && !idx->buckets[pos].is_dir) {
                idx->override_count++;
                if (idx->override_count <= 16) {
                    VLOGI("VFS override[%{public}zu]: %{public}s -> %{public}s (shadowed %{public}s)",
                          idx->override_count, item.rel, idx->buckets[pos].real, item.real);
                }
            }
            free(item.rel);
            free(item.real);
            return;
        }
        pos = (pos + 1) & mask;
    }
    idx->buckets[pos] = item;
    if (item.is_dir) idx->dir_count++;
    else idx->file_count++;
}

static const VfsEntry* lookup_entry(const VfsIndex* idx, const char* rel) {
    size_t mask = idx->bucket_cap - 1;
    size_t pos = (size_t)fnv1a(rel) & mask;
    while (idx->buckets[pos].rel != NULL) {
        if (strcmp(idx->buckets[pos].rel, rel) == 0) {
            return &idx->buckets[pos];
        }
        pos = (pos + 1) & mask;
    }
    return NULL;
}

void b_vfs_register_packs(const char* files_dir, const char* const* pack_dirs, size_t num_packs) {
    if (!files_dir || !files_dir[0] || !pack_dirs || num_packs == 0) {
        VLOGW("b_vfs_register_packs skipped (files_dir=%{public}s, packs=%{public}zu)",
              files_dir ? files_dir : "(null)", num_packs);
        return;
    }

    char raw_aa[PATH_MAX];
    char norm_aa[PATH_MAX];
    snprintf(raw_aa, sizeof(raw_aa), "%s/aa", files_dir);
    size_t norm_len = normalize_path(raw_aa, norm_aa, sizeof(norm_aa));
    if (norm_len == 0) return;

    VfsIndex* idx = (VfsIndex*)calloc(1, sizeof(VfsIndex));
    if (!idx) return;
    idx->aa_prefix = strdup(norm_aa);
    idx->aa_prefix_len = norm_len;

    EntryVec vec = {0};
    bool root_added = false;
    for (size_t i = 0; i < num_packs; ++i) {
        if (!pack_dirs[i] || !pack_dirs[i][0]) continue;
        char pack_aa[PATH_MAX];
        snprintf(pack_aa, sizeof(pack_aa), "%s/aa", pack_dirs[i]);
        struct stat st;
        if (stat(pack_aa, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        if (!root_added) {
            vec_push(&vec, "", pack_aa, true);
            root_added = true;
        }
        scan_aa_dir(pack_aa, "", &vec, idx);
    }

    size_t cap = 4096;
    while (cap < vec.count * 2) cap <<= 1;
    idx->buckets = (VfsEntry*)calloc(cap, sizeof(VfsEntry));
    idx->bucket_cap = cap;
    for (size_t i = 0; i < vec.count; ++i) {
        insert_bucket(idx, vec.items[i]);
    }
    free(vec.items);

    atomic_store_explicit(&g_vfs_index, idx, memory_order_release);

    /* Probe direct fopen() through virtual path immediately for diagnostics */
    char magic[16] = {0};
    int fopen_ok = 0;
    int fopen_err = 0;
    if (idx->first_bundle_virtual) {
        char tmp[PATH_MAX];
        const char* target = b_vfs_resolve_path(idx->first_bundle_virtual, tmp, sizeof(tmp), 0);
        FILE* f = fopen(target, "rb");
        if (f) {
            size_t nr = fread(magic, 1, 7, f);
            magic[nr] = '\0';
            fclose(f);
            fopen_ok = 1;
        } else {
            fopen_err = errno;
        }
    }
    VLOGI("VFS index ready: prefix=%{public}s packs=%{public}zu files=%{public}zu dirs=%{public}zu overrides=%{public}zu probe_ok=%{public}d magic=%{public}s errno=%{public}d",
          idx->aa_prefix, num_packs, idx->file_count, idx->dir_count, idx->override_count, fopen_ok, magic, fopen_err);
}

size_t b_vfs_get_file_count(void) {
    const VfsIndex* idx = atomic_load_explicit(&g_vfs_index, memory_order_acquire);
    return idx ? idx->file_count : 0;
}

size_t b_vfs_get_override_count(void) {
    const VfsIndex* idx = atomic_load_explicit(&g_vfs_index, memory_order_acquire);
    return idx ? idx->override_count : 0;
}

const char* b_vfs_resolve_path(const char* in_path, char* out_buf, size_t out_sz, int allow_dir) {
    const VfsIndex* idx = atomic_load_explicit(&g_vfs_index, memory_order_acquire);
    if (!idx || !in_path || in_path[0] != '/') return in_path;

    /* Fast prefix reject before copying/normalizing unrelated paths */
    if (strstr(in_path, "/aa") == NULL) return in_path;

    char norm[PATH_MAX];
    size_t nlen = normalize_path(in_path, norm, sizeof(norm));
    if (nlen < idx->aa_prefix_len) return in_path;
    if (strncmp(norm, idx->aa_prefix, idx->aa_prefix_len) != 0) return in_path;

    const char* rel = NULL;
    if (nlen == idx->aa_prefix_len) {
        rel = "";
    } else if (norm[idx->aa_prefix_len] == '/') {
        rel = norm + idx->aa_prefix_len + 1;
    } else {
        return in_path;
    }

    const VfsEntry* hit = lookup_entry(idx, rel);
    if (!hit) return in_path;
    if (hit->is_dir && !allow_dir) return in_path;

    size_t rlen = strlen(hit->real);
    if (rlen + 1 > out_sz) return in_path;
    memcpy(out_buf, hit->real, rlen + 1);

    int seq = atomic_fetch_add_explicit(&g_redirect_logs, 1, memory_order_relaxed);
    if (seq < 8) {
        VLOGI("VFS redirect[%{public}d]: %{public}s -> %{public}s", seq, in_path, out_buf);
    }
    return out_buf;
}

int b_op(const char* pathname, int flags, ...) {
    mode_t mode = 0;
    bool has_mode = (flags & O_CREAT) != 0;
#ifdef O_TMPFILE
    if ((flags & O_TMPFILE) == O_TMPFILE) has_mode = true;
#endif
    if (has_mode) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }

    char buf[PATH_MAX];
    int allow_dir = (flags & (O_WRONLY | O_RDWR | O_CREAT | O_TRUNC)) == 0;
    const char* target = b_vfs_resolve_path(pathname, buf, sizeof(buf), allow_dir);
    return has_mode ? open(target, flags, mode) : open(target, flags);
}

FILE* b_fop(const char* pathname, const char* mode) {
    char buf[PATH_MAX];
    int read_only = (mode && mode[0] == 'r' && strchr(mode, '+') == NULL);
    const char* target = read_only ? b_vfs_resolve_path(pathname, buf, sizeof(buf), 0) : pathname;
    return fopen(target, mode);
}

int b_st(const char* pathname, struct stat* statbuf) {
    char buf[PATH_MAX];
    const char* target = b_vfs_resolve_path(pathname, buf, sizeof(buf), 1);
    return stat(target, statbuf);
}

int b_lst(const char* pathname, struct stat* statbuf) {
    char buf[PATH_MAX];
    const char* target = b_vfs_resolve_path(pathname, buf, sizeof(buf), 1);
    return lstat(target, statbuf);
}

int b_acc(const char* pathname, int mode) {
    char buf[PATH_MAX];
    int allow = (mode & W_OK) == 0;
    const char* target = allow ? b_vfs_resolve_path(pathname, buf, sizeof(buf), 1) : pathname;
    return access(target, mode);
}

DIR* b_opd(const char* name) {
    char buf[PATH_MAX];
    const char* target = b_vfs_resolve_path(name, buf, sizeof(buf), 1);
    return opendir(target);
}

int b_stfs(const char* path, struct statfs* buf_out) {
    char buf[PATH_MAX];
    const char* target = b_vfs_resolve_path(path, buf, sizeof(buf), 1);
    return statfs(target, buf_out);
}

char* b_realp(const char* path, char* resolved_path) {
    char buf[PATH_MAX];
    const char* target = b_vfs_resolve_path(path, buf, sizeof(buf), 1);
    return realpath(target, resolved_path);
}
