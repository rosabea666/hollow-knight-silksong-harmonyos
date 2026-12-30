/*
 * Route B Android NDK (libandroid.so + libmediandk.so + Vulkan WSI) -> HarmonyOS Shim (libohand.so).
 *
 * Bridges:
 *   1. Vulkan WSI: VK_KHR_android_surface / vkCreateAndroidSurfaceKHR -> VK_OHOS_surface / vkCreateSurfaceOHOS
 *      (zero overhead on all rendering/draw calls — forwarded directly to HarmonyOS Maleoon libvulkan.so)
 *   2. ANativeWindow -> OHNativeWindow (with JNI Surface wrapper unwrapping hook)
 *   3. ALooper -> epoll + eventfd
 *   4. AChoreographer -> OH_NativeVSync (safe fallback)
 *   5. ASensor / AHardwareBuffer / libmediandk.so stubs
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <dlfcn.h>
#include <mutex>
#include <string>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/types.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#include <hilog/log.h>
#include <native_window/external_window.h>

#define VK_USE_PLATFORM_OHOS 1
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_ohos.h>

#define SHIM_EXPORT extern "C" __attribute__((visibility("default")))
#define SHIM_LOG_DOMAIN 0xD001100
#define WLOGI(fmt, ...) OH_LOG_Print(LOG_APP, LOG_INFO, SHIM_LOG_DOMAIN, "VulkanWSI", fmt, ##__VA_ARGS__)
#define WLOGE(fmt, ...) OH_LOG_Print(LOG_APP, LOG_ERROR, SHIM_LOG_DOMAIN, "VulkanWSI", fmt, ##__VA_ARGS__)

struct ShimLogEntry {
    int32_t level;
    std::string line;
};

static std::mutex g_log_ring_mu;
static std::deque<ShimLogEntry> g_log_ring;
static constexpr size_t kMaxLogRingEntries = 400;

SHIM_EXPORT void ohand_log_append(int32_t level, const char* tag, const char* msg) {
    if (!msg || !msg[0]) return;
    struct timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm_buf{};
    localtime_r(&ts.tv_sec, &tm_buf);
    int ms = static_cast<int>(ts.tv_nsec / 1000000L);
    const char* lv = (level >= 3) ? "E" : ((level == 2) ? "W" : "I");
    const char* safe_tag = (tag && tag[0]) ? tag : "Native";
    char header[96];
    snprintf(header, sizeof(header), "%02d:%02d:%02d.%03d [%s/%s] ",
             tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec, ms, lv, safe_tag);
    std::string full(header);
    full.append(msg);
    while (!full.empty() && (full.back() == '\n' || full.back() == '\r')) {
        full.pop_back();
    }
    std::lock_guard<std::mutex> lk(g_log_ring_mu);
    g_log_ring.push_back({level, std::move(full)});
    if (g_log_ring.size() > kMaxLogRingEntries) {
        g_log_ring.pop_front();
    }
}

SHIM_EXPORT int32_t ohand_log_copy(int32_t min_level, char* out_buf, int32_t out_cap) {
    if (!out_buf || out_cap <= 0) return 0;
    std::string joined;
    {
        std::lock_guard<std::mutex> lk(g_log_ring_mu);
        joined.reserve(g_log_ring.size() * 96);
        for (const auto& entry : g_log_ring) {
            if (entry.level < min_level) continue;
            if (!joined.empty()) joined.push_back('\n');
            joined.append(entry.line);
        }
    }
    size_t n = std::min(joined.size(), static_cast<size_t>(out_cap - 1));
    if (n > 0) memcpy(out_buf, joined.data(), n);
    out_buf[n] = '\0';
    return static_cast<int32_t>(n);
}

SHIM_EXPORT void ohand_log_clear(void) {
    std::lock_guard<std::mutex> lk(g_log_ring_mu);
    g_log_ring.clear();
}

/* --------------------------------------------------------------------------
 * 0. Surface jobject -> OHNativeWindow* unwrapping hook (set by android_jni_host)
 * -------------------------------------------------------------------------- */
typedef void* (*surface_unwrap_fn)(void* env, void* jobject_surface);
static surface_unwrap_fn g_surface_unwrap_cb = nullptr;
static std::atomic<int32_t> g_ohand_win_w{0};
static std::atomic<int32_t> g_ohand_win_h{0};
static std::atomic<int32_t> g_ohand_buf_w{0};
static std::atomic<int32_t> g_ohand_buf_h{0};
static std::atomic<int64_t> g_last_resize_ns{0};

SHIM_EXPORT void ohand_register_surface_unwrapper(surface_unwrap_fn fn) {
    g_surface_unwrap_cb = fn;
}

SHIM_EXPORT void ohand_set_window_size(int32_t w, int32_t h, int is_resize) {
    int32_t prev_w = g_ohand_win_w.load();
    int32_t prev_h = g_ohand_win_h.load();
    if (w > 0) g_ohand_win_w.store(w);
    if (h > 0) g_ohand_win_h.store(h);
    if (is_resize) {
        if ((w > 0 && w != prev_w) || (h > 0 && h != prev_h)) {
            g_ohand_buf_w.store(0);
            g_ohand_buf_h.store(0);
        }
        struct timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        g_last_resize_ns.store(static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec);
    }
}

SHIM_EXPORT void ohand_reset_buffer_geometry(void* window, int32_t w, int32_t h) {
    g_ohand_buf_w.store(0);
    g_ohand_buf_h.store(0);
    if (window && w > 0 && h > 0) {
        int32_t rc = OH_NativeWindow_NativeWindowHandleOpt(
            reinterpret_cast<OHNativeWindow*>(window), SET_BUFFER_GEOMETRY, w, h);
        WLOGI("ohand_reset_buffer_geometry(win=%{public}p, %{public}dx%{public}d) -> %{public}d",
              window, w, h, rc);
    }
}

SHIM_EXPORT void ohand_get_buffer_size(int32_t* w, int32_t* h) {
    int32_t bw = g_ohand_buf_w.load();
    int32_t bh = g_ohand_buf_h.load();
    if (bw <= 0 || bh <= 0) {
        bw = g_ohand_win_w.load();
        bh = g_ohand_win_h.load();
    }
    if (w) *w = bw;
    if (h) *h = bh;
}

typedef void (*cursor_vis_fn)(int visible);
static cursor_vis_fn g_cursor_cb = nullptr;

typedef void (*video_settings_fn)(int32_t fps, int32_t vsync, int32_t res_scale);
static video_settings_fn g_video_settings_cb = nullptr;
static std::atomic<int32_t> g_desired_vsync{0};
static std::atomic<int32_t> g_ohand_display_hz{120};

SHIM_EXPORT void ohand_register_cursor_cb(cursor_vis_fn fn) {
    g_cursor_cb = fn;
}

SHIM_EXPORT void ohand_set_cursor_visible(int visible) {
    if (g_cursor_cb) g_cursor_cb(visible);
}

SHIM_EXPORT void ohand_register_video_settings_cb(video_settings_fn fn) {
    g_video_settings_cb = fn;
}

SHIM_EXPORT void ohand_set_desired_vsync(int32_t vsync) {
    g_desired_vsync.store(vsync ? 1 : 0);
}

SHIM_EXPORT void ohand_set_display_refresh_rate(int32_t hz) {
    if (hz >= 30 && hz <= 240) {
        g_ohand_display_hz.store(hz);
    }
}

SHIM_EXPORT int32_t ohand_get_display_refresh_rate(void) {
    return g_ohand_display_hz.load();
}

SHIM_EXPORT void ohand_set_video_settings(int32_t fps, int32_t vsync, int32_t res_scale) {
    g_desired_vsync.store(vsync ? 1 : 0);
    if (g_video_settings_cb) {
        g_video_settings_cb(fps, vsync ? 1 : 0, res_scale);
    }
}

static bool is_actively_resizing(int64_t window_ns = 120000000LL) {
    int64_t last = g_last_resize_ns.load();
    if (last == 0) return false;
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t now = static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
    return (now - last) < window_ns;
}

static void wait_for_resize_settle() {
    // Wait until no OnSurfaceChanged has arrived for 120ms so HarmonyOS's continuous
    // edge-drag events settle before we allocate a single clean Vulkan swapchain.
    // Prevents Unity's 2-retry VK_ERROR_OUT_OF_DATE_KHR limit from ever tripping.
    int waited_ms = 0;
    while (is_actively_resizing(120000000LL) && waited_ms < 5000) {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        waited_ms += 15;
    }
    if (waited_ms > 0) {
        WLOGI("wait_for_resize_settle: waited %{public}d ms -> settled at %{public}dx%{public}d",
              waited_ms, g_ohand_win_w.load(), g_ohand_win_h.load());
    }
}

/* --------------------------------------------------------------------------
 * 1. Vulkan WSI Bridge: VK_KHR_android_surface -> VK_OHOS_surface
 * -------------------------------------------------------------------------- */
typedef struct VkAndroidSurfaceCreateInfoKHR {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    void* window; /* ANativeWindow* == OHNativeWindow* */
} VkAndroidSurfaceCreateInfoKHR;

static void* get_real_vk_handle() {
    static void* h = nullptr;
    if (!h) {
        h = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            WLOGE("dlopen(real libvulkan.so) failed: %{public}s", dlerror());
        }
    }
    return h;
}

static PFN_vkGetInstanceProcAddr get_real_vk_gipa() {
    static PFN_vkGetInstanceProcAddr fn = nullptr;
    if (!fn) {
        void* h = get_real_vk_handle();
        if (h) fn = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(h, "vkGetInstanceProcAddr"));
    }
    return fn;
}

static VkResult VKAPI_CALL shim_vkEnumerateInstanceExtensionProperties(
    const char* pLayerName, uint32_t* pPropertyCount, VkExtensionProperties* pProperties) {
    auto real_gipa = get_real_vk_gipa();
    auto real_fn = real_gipa
        ? reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
              real_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"))
        : nullptr;
    if (!real_fn) return VK_ERROR_INITIALIZATION_FAILED;

    uint32_t realCount = 0;
    VkResult r = real_fn(pLayerName, &realCount, nullptr);
    if (r != VK_SUCCESS) return r;

    std::vector<VkExtensionProperties> props(realCount);
    if (realCount > 0) {
        r = real_fn(pLayerName, &realCount, props.data());
        if (r != VK_SUCCESS) return r;
    }

    bool has_ohos = false;
    bool has_android = false;
    for (const auto& p : props) {
        if (strcmp(p.extensionName, VK_OHOS_SURFACE_EXTENSION_NAME) == 0) has_ohos = true;
        if (strcmp(p.extensionName, "VK_KHR_android_surface") == 0) has_android = true;
    }
    if (has_ohos && !has_android) {
        VkExtensionProperties androidExt{};
        strncpy(androidExt.extensionName, "VK_KHR_android_surface", VK_MAX_EXTENSION_NAME_SIZE - 1);
        androidExt.specVersion = 6;
        props.push_back(androidExt);
    }

    if (!pProperties) {
        *pPropertyCount = static_cast<uint32_t>(props.size());
        return VK_SUCCESS;
    }

    uint32_t toCopy = std::min(*pPropertyCount, static_cast<uint32_t>(props.size()));
    if (toCopy > 0) {
        memcpy(pProperties, props.data(), toCopy * sizeof(VkExtensionProperties));
    }
    *pPropertyCount = toCopy;
    return (toCopy < props.size()) ? VK_INCOMPLETE : VK_SUCCESS;
}

static VkResult VKAPI_CALL shim_vkCreateInstance(
    const VkInstanceCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkInstance* pInstance) {
    auto real_gipa = get_real_vk_gipa();
    auto real_fn = real_gipa
        ? reinterpret_cast<PFN_vkCreateInstance>(real_gipa(VK_NULL_HANDLE, "vkCreateInstance"))
        : nullptr;
    if (!real_fn || !pCreateInfo) return VK_ERROR_INITIALIZATION_FAILED;

    VkInstanceCreateInfo patched = *pCreateInfo;
    std::vector<const char*> exts;
    exts.reserve(pCreateInfo->enabledExtensionCount);
    bool rewritten = false;
    for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; ++i) {
        const char* e = pCreateInfo->ppEnabledExtensionNames[i];
        if (e && strcmp(e, "VK_KHR_android_surface") == 0) {
            exts.push_back(VK_OHOS_SURFACE_EXTENSION_NAME);
            rewritten = true;
        } else {
            exts.push_back(e);
        }
    }
    patched.enabledExtensionCount = static_cast<uint32_t>(exts.size());
    patched.ppEnabledExtensionNames = exts.empty() ? nullptr : exts.data();

    VkResult r = real_fn(&patched, pAllocator, pInstance);
    WLOGI("vkCreateInstance(rewrote_android_surface=%{public}d, exts=%{public}u) -> %{public}d (inst=%{public}p)",
          rewritten ? 1 : 0, patched.enabledExtensionCount, (int)r, pInstance ? (void*)(*pInstance) : nullptr);
    return r;
}

static VkResult VKAPI_CALL shim_vkCreateAndroidSurfaceKHR(
    VkInstance instance,
    const VkAndroidSurfaceCreateInfoKHR* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSurfaceKHR* pSurface) {
    if (!pCreateInfo || !pCreateInfo->window || !pSurface) {
        WLOGE("vkCreateAndroidSurfaceKHR: invalid args (window=%{public}p)", pCreateInfo ? pCreateInfo->window : nullptr);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    auto real_gipa = get_real_vk_gipa();
    auto pfnOhos = real_gipa
        ? reinterpret_cast<PFN_vkCreateSurfaceOHOS>(real_gipa(instance, "vkCreateSurfaceOHOS"))
        : nullptr;
    if (!pfnOhos) {
        WLOGE("vkCreateAndroidSurfaceKHR: vkCreateSurfaceOHOS not found on instance");
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }

    VkSurfaceCreateInfoOHOS sci{};
    sci.sType = VK_STRUCTURE_TYPE_SURFACE_CREATE_INFO_OHOS;
    sci.pNext = nullptr;
    sci.flags = 0;
    sci.window = reinterpret_cast<OHNativeWindow*>(pCreateInfo->window);

    VkResult r = pfnOhos(instance, &sci, pAllocator, pSurface);
    WLOGI("vkCreateAndroidSurfaceKHR -> vkCreateSurfaceOHOS(win=%{public}p) = %{public}d (surface=%{public}p)",
          pCreateInfo->window, (int)r, (void*)(*pSurface));
    return r;
}

static PFN_vkGetDeviceProcAddr get_real_vk_gdpa() {
    static PFN_vkGetDeviceProcAddr fn = nullptr;
    if (!fn) {
        void* h = get_real_vk_handle();
        if (h) fn = reinterpret_cast<PFN_vkGetDeviceProcAddr>(dlsym(h, "vkGetDeviceProcAddr"));
    }
    return fn;
}

static std::mutex g_vk_dev_mu;
static VkInstance g_vk_last_instance = VK_NULL_HANDLE;
static VkPhysicalDevice g_vk_last_phys_dev = VK_NULL_HANDLE;
static PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR g_real_get_surf_caps = nullptr;
static PFN_vkGetPhysicalDeviceSurfacePresentModesKHR g_real_get_surf_present_modes = nullptr;
static PFN_vkCreateSwapchainKHR g_real_create_swapchain = nullptr;
static PFN_vkAcquireNextImageKHR g_real_acquire_next = nullptr;
static PFN_vkQueuePresentKHR g_real_queue_present = nullptr;

static VkResult VKAPI_CALL shim_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
    VkPhysicalDevice physicalDevice,
    VkSurfaceKHR surface,
    VkSurfaceCapabilitiesKHR* pSurfaceCapabilities) {
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR real_fn = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_vk_dev_mu);
        g_vk_last_phys_dev = physicalDevice;
        if (!g_real_get_surf_caps && g_vk_last_instance != VK_NULL_HANDLE) {
            auto gipa = get_real_vk_gipa();
            if (gipa) {
                g_real_get_surf_caps = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
                    gipa(g_vk_last_instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
            }
        }
        real_fn = g_real_get_surf_caps;
    }
    if (!real_fn || !pSurfaceCapabilities) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult r = real_fn(physicalDevice, surface, pSurfaceCapabilities);
    if (r == VK_SUCCESS) {
        uint32_t lw = static_cast<uint32_t>(std::max(1, g_ohand_win_w.load()));
        uint32_t lh = static_cast<uint32_t>(std::max(1, g_ohand_win_h.load()));
        int32_t bw = g_ohand_buf_w.load();
        int32_t bh = g_ohand_buf_h.load();
        uint32_t orig_w = pSurfaceCapabilities->currentExtent.width;
        uint32_t orig_h = pSurfaceCapabilities->currentExtent.height;
        uint32_t desired_w = (bw > 0 && bh > 0) ? static_cast<uint32_t>(bw) : lw;
        uint32_t desired_h = (bw > 0 && bh > 0) ? static_cast<uint32_t>(bh) : lh;
        if (orig_w == 0xFFFFFFFFu || orig_w == 0 || orig_h == 0) {
            pSurfaceCapabilities->currentExtent.width = std::clamp(
                desired_w, pSurfaceCapabilities->minImageExtent.width, pSurfaceCapabilities->maxImageExtent.width);
            pSurfaceCapabilities->currentExtent.height = std::clamp(
                desired_h, pSurfaceCapabilities->minImageExtent.height, pSurfaceCapabilities->maxImageExtent.height);
        }
        static uint32_t s_last_w = 0, s_last_h = 0;
        if (pSurfaceCapabilities->currentExtent.width != s_last_w ||
            pSurfaceCapabilities->currentExtent.height != s_last_h) {
            s_last_w = pSurfaceCapabilities->currentExtent.width;
            s_last_h = pSurfaceCapabilities->currentExtent.height;
            WLOGI("vkGetPhysicalDeviceSurfaceCapabilitiesKHR: real=%{public}ux%{public}u live=%{public}ux%{public}u -> reported=%{public}ux%{public}u",
                  orig_w, orig_h, lw, lh, s_last_w, s_last_h);
        }
    }
    return r;
}

static VkResult VKAPI_CALL shim_vkCreateSwapchainKHR(
    VkDevice device,
    const VkSwapchainCreateInfoKHR* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSwapchainKHR* pSwapchain) {
    PFN_vkCreateSwapchainKHR real_fn = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR real_caps_fn = nullptr;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    {
        std::lock_guard<std::mutex> lk(g_vk_dev_mu);
        if (!g_real_create_swapchain) {
            auto gdpa = get_real_vk_gdpa();
            if (gdpa) g_real_create_swapchain = reinterpret_cast<PFN_vkCreateSwapchainKHR>(gdpa(device, "vkCreateSwapchainKHR"));
        }
        if (!g_real_get_surf_present_modes && g_vk_last_instance != VK_NULL_HANDLE) {
            auto gipa = get_real_vk_gipa();
            if (gipa) {
                g_real_get_surf_present_modes = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>(
                    gipa(g_vk_last_instance, "vkGetPhysicalDeviceSurfacePresentModesKHR"));
            }
        }
        real_fn = g_real_create_swapchain;
        real_caps_fn = g_real_get_surf_caps;
        phys = g_vk_last_phys_dev;
    }
    if (!real_fn || !pCreateInfo) return VK_ERROR_INITIALIZATION_FAILED;

    // Wait for continuous 2in1 edge-drag stream to settle before creating swapchain
    wait_for_resize_settle();

    VkSwapchainCreateInfoKHR ci = *pCreateInfo;
    uint32_t req_w = ci.imageExtent.width;
    uint32_t req_h = ci.imageExtent.height;

    // Apply VSync preference to Vulkan presentMode when supported by HarmonyOS surface.
    if (g_real_get_surf_present_modes && phys != VK_NULL_HANDLE && ci.surface != VK_NULL_HANDLE) {
        uint32_t pm_count = 0;
        if (g_real_get_surf_present_modes(phys, ci.surface, &pm_count, nullptr) == VK_SUCCESS && pm_count > 0) {
            std::vector<VkPresentModeKHR> modes(pm_count);
            if (g_real_get_surf_present_modes(phys, ci.surface, &pm_count, modes.data()) == VK_SUCCESS) {
                auto has_mode = [&](VkPresentModeKHR m) {
                    for (VkPresentModeKHR avail : modes) {
                        if (avail == m) return true;
                    }
                    return false;
                };
                int32_t vsync = g_desired_vsync.load();
                if (vsync != 0) {
                    if (has_mode(VK_PRESENT_MODE_FIFO_KHR)) {
                        ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
                    }
                } else {
                    if (has_mode(VK_PRESENT_MODE_MAILBOX_KHR)) {
                        ci.presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
                    } else if (has_mode(VK_PRESENT_MODE_IMMEDIATE_KHR)) {
                        ci.presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
                    } else if (has_mode(VK_PRESENT_MODE_FIFO_KHR)) {
                        ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
                    }
                }
            }
        }
    }

    // Synchronize imageExtent with the live OHOS surface capabilities so vkAcquireNextImageKHR
    // does not immediately fail with VK_ERROR_OUT_OF_DATE_KHR during/after 2in1 window resize!
    if (real_caps_fn && phys != VK_NULL_HANDLE && ci.surface != VK_NULL_HANDLE) {
        VkSurfaceCapabilitiesKHR caps{};
        if (real_caps_fn(phys, ci.surface, &caps) == VK_SUCCESS) {
            uint32_t target_w = caps.currentExtent.width;
            uint32_t target_h = caps.currentExtent.height;
            if (target_w == 0xFFFFFFFFu || target_w == 0 || target_h == 0) {
                target_w = static_cast<uint32_t>(std::max(1, g_ohand_win_w.load()));
                target_h = static_cast<uint32_t>(std::max(1, g_ohand_win_h.load()));
            }
            ci.imageExtent.width = std::clamp(target_w, caps.minImageExtent.width, caps.maxImageExtent.width);
            ci.imageExtent.height = std::clamp(target_h, caps.minImageExtent.height, caps.maxImageExtent.height);
        }
    }

    VkResult r = real_fn(device, &ci, pAllocator, pSwapchain);
    WLOGI("vkCreateSwapchainKHR(req=%{public}ux%{public}u -> actual=%{public}ux%{public}u, old=%{public}p, minImg=%{public}u) -> %{public}d (sc=%{public}p)",
          req_w, req_h, ci.imageExtent.width, ci.imageExtent.height, (void*)ci.oldSwapchain,
          ci.minImageCount, (int)r, pSwapchain ? (void*)(*pSwapchain) : nullptr);
    {
        char lbuf[256];
        const char* pm_str = (ci.presentMode == VK_PRESENT_MODE_FIFO_KHR) ? "FIFO"
            : (ci.presentMode == VK_PRESENT_MODE_MAILBOX_KHR) ? "MAILBOX"
            : (ci.presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR) ? "IMMEDIATE" : "OTHER";
        snprintf(lbuf, sizeof(lbuf), "vkCreateSwapchainKHR %ux%u presentMode=%s vsync=%d rc=%d",
                 ci.imageExtent.width, ci.imageExtent.height, pm_str, g_desired_vsync.load(), (int)r);
        ohand_log_append((r == VK_SUCCESS) ? 1 : 3, "VulkanWSI", lbuf);
    }
    return r;
}

static VkResult VKAPI_CALL shim_vkAcquireNextImageKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    uint64_t timeout,
    VkSemaphore semaphore,
    VkFence fence,
    uint32_t* pImageIndex) {
    PFN_vkAcquireNextImageKHR real_fn = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_vk_dev_mu);
        if (!g_real_acquire_next) {
            auto gdpa = get_real_vk_gdpa();
            if (gdpa) g_real_acquire_next = reinterpret_cast<PFN_vkAcquireNextImageKHR>(gdpa(device, "vkAcquireNextImageKHR"));
        }
        real_fn = g_real_acquire_next;
    }
    if (!real_fn) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult r = real_fn(device, swapchain, timeout, semaphore, fence, pImageIndex);
    if (r == VK_SUBOPTIMAL_KHR && is_actively_resizing()) {
        return VK_SUCCESS;
    }
    if (r != VK_SUCCESS) {
        WLOGI("vkAcquireNextImageKHR -> %{public}d", (int)r);
    }
    return r;
}

static VkResult VKAPI_CALL shim_vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* pPresentInfo) {
    PFN_vkQueuePresentKHR real_fn = g_real_queue_present;
    if (!real_fn && g_vk_last_instance != VK_NULL_HANDLE) {
        auto gipa = get_real_vk_gipa();
        if (gipa) real_fn = reinterpret_cast<PFN_vkQueuePresentKHR>(gipa(g_vk_last_instance, "vkQueuePresentKHR"));
        g_real_queue_present = real_fn;
    }
    if (!real_fn) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult r = real_fn(queue, pPresentInfo);
    if (r == VK_SUBOPTIMAL_KHR && is_actively_resizing()) {
        return VK_SUCCESS;
    }
    if (r != VK_SUCCESS) {
        WLOGI("vkQueuePresentKHR -> %{public}d", (int)r);
    }
    return r;
}

static PFN_vkVoidFunction VKAPI_CALL shim_vkGetDeviceProcAddr(VkDevice device, const char* pName) {
    auto real_gdpa = get_real_vk_gdpa();
    if (!real_gdpa) return nullptr;
    if (pName) {
        if (strcmp(pName, "vkGetDeviceProcAddr") == 0) {
            return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetDeviceProcAddr);
        }
        if (strcmp(pName, "vkCreateSwapchainKHR") == 0) {
            std::lock_guard<std::mutex> lk(g_vk_dev_mu);
            g_real_create_swapchain = reinterpret_cast<PFN_vkCreateSwapchainKHR>(real_gdpa(device, pName));
            return reinterpret_cast<PFN_vkVoidFunction>(shim_vkCreateSwapchainKHR);
        }
        if (strcmp(pName, "vkAcquireNextImageKHR") == 0) {
            std::lock_guard<std::mutex> lk(g_vk_dev_mu);
            g_real_acquire_next = reinterpret_cast<PFN_vkAcquireNextImageKHR>(real_gdpa(device, pName));
            return reinterpret_cast<PFN_vkVoidFunction>(shim_vkAcquireNextImageKHR);
        }
        if (strcmp(pName, "vkQueuePresentKHR") == 0) {
            std::lock_guard<std::mutex> lk(g_vk_dev_mu);
            g_real_queue_present = reinterpret_cast<PFN_vkQueuePresentKHR>(real_gdpa(device, pName));
            return reinterpret_cast<PFN_vkVoidFunction>(shim_vkQueuePresentKHR);
        }
    }
    return real_gdpa(device, pName);
}

static PFN_vkVoidFunction VKAPI_CALL shim_vkGetInstanceProcAddr(VkInstance instance, const char* pName) {
    if (instance != VK_NULL_HANDLE) g_vk_last_instance = instance;
    if (pName) {
        if (strcmp(pName, "vkGetInstanceProcAddr") == 0) {
            return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetInstanceProcAddr);
        }
        if (strcmp(pName, "vkGetDeviceProcAddr") == 0) {
            return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetDeviceProcAddr);
        }
        if (strcmp(pName, "vkEnumerateInstanceExtensionProperties") == 0) {
            return reinterpret_cast<PFN_vkVoidFunction>(shim_vkEnumerateInstanceExtensionProperties);
        }
        if (strcmp(pName, "vkCreateInstance") == 0) {
            return reinterpret_cast<PFN_vkVoidFunction>(shim_vkCreateInstance);
        }
        if (strcmp(pName, "vkCreateAndroidSurfaceKHR") == 0) {
            return reinterpret_cast<PFN_vkVoidFunction>(shim_vkCreateAndroidSurfaceKHR);
        }
        if (strcmp(pName, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR") == 0) {
            return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
        }
        if (strcmp(pName, "vkCreateSwapchainKHR") == 0) {
            return reinterpret_cast<PFN_vkVoidFunction>(shim_vkCreateSwapchainKHR);
        }
        if (strcmp(pName, "vkAcquireNextImageKHR") == 0) {
            return reinterpret_cast<PFN_vkVoidFunction>(shim_vkAcquireNextImageKHR);
        }
        if (strcmp(pName, "vkQueuePresentKHR") == 0) {
            return reinterpret_cast<PFN_vkVoidFunction>(shim_vkQueuePresentKHR);
        }
    }
    auto real_gipa = get_real_vk_gipa();
    return real_gipa ? real_gipa(instance, pName) : nullptr;
}

SHIM_EXPORT VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(
    const char* pLayerName, uint32_t* pPropertyCount, VkExtensionProperties* pProperties) {
    return shim_vkEnumerateInstanceExtensionProperties(pLayerName, pPropertyCount, pProperties);
}

SHIM_EXPORT VkResult VKAPI_CALL vkCreateInstance(
    const VkInstanceCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkInstance* pInstance) {
    return shim_vkCreateInstance(pCreateInfo, pAllocator, pInstance);
}

SHIM_EXPORT VkResult VKAPI_CALL vkCreateAndroidSurfaceKHR(
    VkInstance instance,
    const VkAndroidSurfaceCreateInfoKHR* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSurfaceKHR* pSurface) {
    return shim_vkCreateAndroidSurfaceKHR(instance, pCreateInfo, pAllocator, pSurface);
}

SHIM_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* pName) {
    return shim_vkGetInstanceProcAddr(instance, pName);
}

SHIM_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* pName) {
    return shim_vkGetDeviceProcAddr(device, pName);
}

/* --------------------------------------------------------------------------
 * 2. ANativeWindow -> OHNativeWindow bridge
 * -------------------------------------------------------------------------- */
SHIM_EXPORT void ANativeWindow_acquire(void* window) {
    if (window) OH_NativeWindow_NativeObjectReference(window);
}

SHIM_EXPORT void ANativeWindow_release(void* window) {
    if (window) OH_NativeWindow_NativeObjectUnreference(window);
}

SHIM_EXPORT int32_t ANativeWindow_getWidth(void* window) {
    int32_t cached = g_ohand_win_w.load();
    if (cached > 0) return cached;
    if (!window) return 0;
    int32_t w = 0, h = 0;
    OH_NativeWindow_NativeWindowHandleOpt(
        reinterpret_cast<OHNativeWindow*>(window), GET_BUFFER_GEOMETRY, &h, &w);
    return w;
}

SHIM_EXPORT int32_t ANativeWindow_getHeight(void* window) {
    int32_t cached = g_ohand_win_h.load();
    if (cached > 0) return cached;
    if (!window) return 0;
    int32_t w = 0, h = 0;
    OH_NativeWindow_NativeWindowHandleOpt(
        reinterpret_cast<OHNativeWindow*>(window), GET_BUFFER_GEOMETRY, &h, &w);
    return h;
}

SHIM_EXPORT int32_t ANativeWindow_setBuffersGeometry(void* window, int32_t width, int32_t height, int32_t format) {
    (void)format;
    if (!window) return -1;
    if (width > 0 && height > 0) {
        g_ohand_buf_w.store(width);
        g_ohand_buf_h.store(height);
        return OH_NativeWindow_NativeWindowHandleOpt(
            reinterpret_cast<OHNativeWindow*>(window), SET_BUFFER_GEOMETRY, width, height);
    }
    return 0;
}

SHIM_EXPORT void* ANativeWindow_fromSurface(void* env, void* surface) {
    if (!surface) return nullptr;
    void* win = g_surface_unwrap_cb ? g_surface_unwrap_cb(env, surface) : surface;
    if (win) ANativeWindow_acquire(win);
    WLOGI("ANativeWindow_fromSurface(surface=%{public}p) -> win=%{public}p (%{public}dx%{public}d)",
          surface, win, ANativeWindow_getWidth(win), ANativeWindow_getHeight(win));
    return win;
}

SHIM_EXPORT void* ANativeWindow_toSurface(void* env, void* window) {
    (void)env;
    return window;
}

/* --------------------------------------------------------------------------
 * 3. epoll + eventfd-backed ALooper implementation
 * -------------------------------------------------------------------------- */
typedef int (*ALooper_callbackFunc)(int fd, int events, void* data);

struct ALooperImpl {
    std::atomic<int> refcount{1};
    int epfd{-1};
    int wakefd{-1};
    std::mutex mu;
    struct FdEntry {
        int ident;
        ALooper_callbackFunc cb;
        void* data;
    };
    std::unordered_map<int, FdEntry> fds;

    ALooperImpl() {
        epfd = epoll_create1(EPOLL_CLOEXEC);
        wakefd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (epfd >= 0 && wakefd >= 0) {
            epoll_event ev{};
            ev.events = EPOLLIN;
            ev.data.fd = wakefd;
            epoll_ctl(epfd, EPOLL_CTL_ADD, wakefd, &ev);
        }
    }
    ~ALooperImpl() {
        if (wakefd >= 0) close(wakefd);
        if (epfd >= 0) close(epfd);
    }
};

static thread_local ALooperImpl* tls_looper = nullptr;

SHIM_EXPORT void* ALooper_forThread(void) {
    return tls_looper;
}

SHIM_EXPORT void* ALooper_prepare(int opts) {
    (void)opts;
    if (!tls_looper) {
        tls_looper = new ALooperImpl();
    }
    return tls_looper;
}

SHIM_EXPORT void ALooper_acquire(void* looper) {
    if (looper) reinterpret_cast<ALooperImpl*>(looper)->refcount.fetch_add(1);
}

SHIM_EXPORT void ALooper_release(void* looper) {
    if (!looper) return;
    auto* l = reinterpret_cast<ALooperImpl*>(looper);
    if (l->refcount.fetch_sub(1) == 1) {
        if (tls_looper == l) tls_looper = nullptr;
        delete l;
    }
}

SHIM_EXPORT void ALooper_wake(void* looper) {
    if (!looper) return;
    auto* l = reinterpret_cast<ALooperImpl*>(looper);
    uint64_t one = 1;
    (void)write(l->wakefd, &one, sizeof(one));
}

SHIM_EXPORT int ALooper_addFd(void* looper, int fd, int ident, int events, void* cb, void* data) {
    if (!looper || fd < 0) return -1;
    auto* l = reinterpret_cast<ALooperImpl*>(looper);
    epoll_event ev{};
    ev.events = ((events & 1) ? EPOLLIN : 0) | ((events & 2) ? EPOLLOUT : 0);
    ev.data.fd = fd;
    std::lock_guard<std::mutex> lk(l->mu);
    if (epoll_ctl(l->epfd, EPOLL_CTL_ADD, fd, &ev) != 0) {
        if (epoll_ctl(l->epfd, EPOLL_CTL_MOD, fd, &ev) != 0) return -1;
    }
    l->fds[fd] = {ident, reinterpret_cast<ALooper_callbackFunc>(cb), data};
    return 1;
}

SHIM_EXPORT int ALooper_removeFd(void* looper, int fd) {
    if (!looper || fd < 0) return 0;
    auto* l = reinterpret_cast<ALooperImpl*>(looper);
    std::lock_guard<std::mutex> lk(l->mu);
    epoll_ctl(l->epfd, EPOLL_CTL_DEL, fd, nullptr);
    return l->fds.erase(fd) > 0 ? 1 : 0;
}

SHIM_EXPORT int ALooper_pollOnce(int timeoutMillis, int* outFd, int* outEvents, void** outData) {
    if (!tls_looper) return -4; /* ALOOPER_POLL_ERROR */
    epoll_event events[8];
    int n = epoll_wait(tls_looper->epfd, events, 8, timeoutMillis);
    if (n == 0) return -3; /* ALOOPER_POLL_TIMEOUT */
    if (n < 0) return -4;

    int result = -2; /* ALOOPER_POLL_CALLBACK */
    for (int i = 0; i < n; ++i) {
        int fd = events[i].data.fd;
        if (fd == tls_looper->wakefd) {
            uint64_t v = 0;
            (void)read(fd, &v, sizeof(v));
            result = -1; /* ALOOPER_POLL_WAKE */
            continue;
        }
        ALooperImpl::FdEntry entry{};
        bool found = false;
        {
            std::lock_guard<std::mutex> lk(tls_looper->mu);
            auto it = tls_looper->fds.find(fd);
            if (it != tls_looper->fds.end()) {
                entry = it->second;
                found = true;
            }
        }
        if (found) {
            int aev = ((events[i].events & EPOLLIN) ? 1 : 0) | ((events[i].events & EPOLLOUT) ? 2 : 0);
            if (entry.cb) {
                if (entry.cb(fd, aev, entry.data) == 0) {
                    ALooper_removeFd(tls_looper, fd);
                }
            } else {
                if (outFd) *outFd = fd;
                if (outEvents) *outEvents = aev;
                if (outData) *outData = entry.data;
                return entry.ident;
            }
        }
    }
    return result;
}

/* --------------------------------------------------------------------------
 * 4. 120 Hz AChoreographer + ASensorManager / AHardwareBuffer / MediaNDK stubs
 * -------------------------------------------------------------------------- */
typedef void (*AChoreographer_frameCallback)(long frameTimeNanos, void* data);
typedef void (*AChoreographer_frameCallback64)(int64_t frameTimeNanos, void* data);

struct ChoreographerPending {
    AChoreographer_frameCallback cb32{nullptr};
    AChoreographer_frameCallback64 cb64{nullptr};
    void* data{nullptr};
};

struct AChoreographerImpl {
    std::mutex mu;
    std::condition_variable cv;
    std::vector<ChoreographerPending> pending;
    std::atomic<bool> started{false};

    void ensure_started() {
        if (!started.exchange(true)) {
            std::thread([this]() {
                for (;;) {
                    std::vector<ChoreographerPending> batch;
                    {
                        std::unique_lock<std::mutex> lk(mu);
                        cv.wait(lk, [this]() { return !pending.empty(); });
                    }
                    // Pace at ~120 Hz (8.33 ms) matching MatePad Edge 120Hz display
                    std::this_thread::sleep_for(std::chrono::microseconds(8333));
                    {
                        std::lock_guard<std::mutex> lk(mu);
                        batch.swap(pending);
                    }
                    struct timespec ts{};
                    clock_gettime(CLOCK_MONOTONIC, &ts);
                    int64_t now_ns = static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
                    for (const auto& item : batch) {
                        if (item.cb64) item.cb64(now_ns, item.data);
                        else if (item.cb32) item.cb32(static_cast<long>(now_ns), item.data);
                    }
                }
            }).detach();
        }
    }
};

static AChoreographerImpl g_choreographer;

SHIM_EXPORT void* AChoreographer_getInstance(void) {
    g_choreographer.ensure_started();
    WLOGI("AChoreographer_getInstance() -> %{public}p", (void*)&g_choreographer);
    return &g_choreographer;
}

SHIM_EXPORT void AChoreographer_postFrameCallback(void* ch, void* cb, void* data) {
    (void)ch;
    if (!cb) return;
    g_choreographer.ensure_started();
    {
        std::lock_guard<std::mutex> lk(g_choreographer.mu);
        g_choreographer.pending.push_back({reinterpret_cast<AChoreographer_frameCallback>(cb), nullptr, data});
    }
    g_choreographer.cv.notify_one();
}

SHIM_EXPORT void AChoreographer_postFrameCallback64(void* ch, void* cb, void* data) {
    (void)ch;
    if (!cb) return;
    g_choreographer.ensure_started();
    {
        std::lock_guard<std::mutex> lk(g_choreographer.mu);
        g_choreographer.pending.push_back({nullptr, reinterpret_cast<AChoreographer_frameCallback64>(cb), data});
    }
    g_choreographer.cv.notify_one();
}

SHIM_EXPORT void* ASensorManager_getInstance(void) { return nullptr; }
SHIM_EXPORT int ASensorManager_getSensorList(void* mgr, void** list) { (void)mgr; if (list) *list = nullptr; return 0; }
SHIM_EXPORT void* ASensorManager_getDefaultSensor(void* mgr, int type) { (void)mgr; (void)type; return nullptr; }
SHIM_EXPORT void* ASensorManager_createEventQueue(void* mgr, void* looper, int ident, void* cb, void* data) {
    (void)mgr; (void)looper; (void)ident; (void)cb; (void)data; return nullptr;
}
SHIM_EXPORT int ASensorManager_destroyEventQueue(void* mgr, void* q) { (void)mgr; (void)q; return 0; }
SHIM_EXPORT int ASensorEventQueue_enableSensor(void* q, void* s) { (void)q; (void)s; return -1; }
SHIM_EXPORT int ASensorEventQueue_disableSensor(void* q, void* s) { (void)q; (void)s; return 0; }
SHIM_EXPORT int ASensorEventQueue_setEventRate(void* q, void* s, int32_t usec) { (void)q; (void)s; (void)usec; return 0; }
SHIM_EXPORT int ASensorEventQueue_hasEvents(void* q) { (void)q; return 0; }
SHIM_EXPORT ssize_t ASensorEventQueue_getEvents(void* q, void* events, size_t count) { (void)q; (void)events; (void)count; return 0; }
SHIM_EXPORT const char* ASensor_getName(void* s) { (void)s; return ""; }
SHIM_EXPORT const char* ASensor_getVendor(void* s) { (void)s; return ""; }
SHIM_EXPORT int ASensor_getType(void* s) { (void)s; return 0; }
SHIM_EXPORT float ASensor_getResolution(void* s) { (void)s; return 0.0f; }
SHIM_EXPORT int ASensor_getMinDelay(void* s) { (void)s; return 0; }

SHIM_EXPORT void AHardwareBuffer_describe(const void* buf, void* outDesc) {
    (void)buf;
    if (outDesc) memset(outDesc, 0, 48);
}
SHIM_EXPORT void AHardwareBuffer_release(void* buf) { (void)buf; }

SHIM_EXPORT int AImageReader_newWithUsage(int32_t w, int32_t h, int32_t fmt, uint64_t usage, int32_t maxImg, void** out) {
    (void)w; (void)h; (void)fmt; (void)usage; (void)maxImg; if (out) *out = nullptr; return -1;
}
SHIM_EXPORT void AImageReader_delete(void* r) { (void)r; }
SHIM_EXPORT int AImageReader_getWindow(void* r, void** outWin) { (void)r; if (outWin) *outWin = nullptr; return -1; }
SHIM_EXPORT int AImageReader_setImageListener(void* r, void* l) { (void)r; (void)l; return -1; }
SHIM_EXPORT int AImageReader_setBufferRemovedListener(void* r, void* l) { (void)r; (void)l; return -1; }
SHIM_EXPORT int AImageReader_acquireLatestImage(void* r, void** img) { (void)r; if (img) *img = nullptr; return -1; }
SHIM_EXPORT void AImage_delete(void* img) { (void)img; }
SHIM_EXPORT void AImage_deleteAsync(void* img, int fd) { (void)img; (void)fd; }
SHIM_EXPORT int AImage_getHardwareBuffer(const void* img, void** outBuf) { (void)img; if (outBuf) *outBuf = nullptr; return -1; }
SHIM_EXPORT int AImage_getTimestamp(const void* img, int64_t* outNs) { (void)img; if (outNs) *outNs = 0; return -1; }
SHIM_EXPORT int AImage_getWidth(const void* img, int32_t* outW) { (void)img; if (outW) *outW = 0; return -1; }

// AMedia* symbols are provided by bionic_compat/ohos_media_bridge.cpp (OHOS AVCodecKit).
