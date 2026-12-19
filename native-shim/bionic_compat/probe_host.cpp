/*
 * Phase 0B On-Device Probe Host (NAPI + XComponent + Maleoon Vulkan + Route B dlopen).
 *
 * Runs two Gate 0B empirical probes on MatePad Edge (HarmonyOS 7 / API 26):
 *   1. Task 0B.4: Maleoon GPU Vulkan Capability Probe (features, BC1/BC3/BC7/ASTC/ETC2
 *      format properties, maxImageDimension2D, VK_OHOS_surface extents & present modes).
 *   2. Task 0B.3: HarmonyOS 7 Code-Signing & ld-musl Relocation Smoke Test:
 *      dlopen(RTLD_NOW) of libb.so, libohand.so, relinked libandroid_smoke.so (executing
 *      android_smoke_run()), relinked Unity 6 libmain.so, and relinked 25.7 MB libunity.so!
 */

#include <ace/xcomponent/native_interface_xcomponent.h>
#include <dlfcn.h>
#include <hilog/log.h>
#include <napi/native_api.h>
#include <native_window/external_window.h>

#define VK_USE_PLATFORM_OHOS 1
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_ohos.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#define LOG_DOMAIN_PROBE 0xD001100
#define LOG_TAG_PROBE "SilksongProbe"
#define PLOGI(fmt, ...) OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN_PROBE, LOG_TAG_PROBE, fmt, ##__VA_ARGS__)
#define PLOGE(fmt, ...) OH_LOG_Print(LOG_APP, LOG_ERROR, LOG_DOMAIN_PROBE, LOG_TAG_PROBE, fmt, ##__VA_ARGS__)

static std::mutex g_mutex;
static OHNativeWindow* g_window = nullptr;
static std::string g_last_report = "Waiting for XComponent surface...";
static std::string g_files_dir;
static std::string g_res_dir;

static std::string present_mode_name(VkPresentModeKHR m) {
    switch (m) {
        case VK_PRESENT_MODE_IMMEDIATE_KHR: return "IMMEDIATE";
        case VK_PRESENT_MODE_MAILBOX_KHR: return "MAILBOX";
        case VK_PRESENT_MODE_FIFO_KHR: return "FIFO";
        case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO_RELAXED";
        default: return "OTHER(" + std::to_string((int)m) + ")";
    }
}

static void run_vulkan_probe(OHNativeWindow* window, std::ostringstream& json, std::ostringstream& txt) {
    txt << "=== [Task 0B.4] Maleoon GPU Vulkan Capability Probe ===\n";
    json << "\"vulkan\": {";

    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "SilksongPhase0BProbe";
    appInfo.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    appInfo.pEngineName = "Phase0BProbe";
    appInfo.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    appInfo.apiVersion = VK_API_VERSION_1_3;

    const char* exts[] = {
        VK_KHR_SURFACE_EXTENSION_NAME,
        VK_OHOS_SURFACE_EXTENSION_NAME,
    };
    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &appInfo;
    ci.enabledExtensionCount = 2;
    ci.ppEnabledExtensionNames = exts;

    VkInstance instance = VK_NULL_HANDLE;
    VkResult vr = vkCreateInstance(&ci, nullptr, &instance);
    if (vr != VK_SUCCESS) {
        // Fallback to Vulkan 1.1 if 1.3 instance creation fails
        appInfo.apiVersion = VK_API_VERSION_1_1;
        vr = vkCreateInstance(&ci, nullptr, &instance);
    }
    if (vr != VK_SUCCESS) {
        txt << "FAIL: vkCreateInstance returned " << vr << "\n";
        json << "\"ok\": false, \"error\": \"vkCreateInstance=" << vr << "\"}";
        PLOGE("vkCreateInstance failed: %{public}d", vr);
        return;
    }

    uint32_t gpuCount = 0;
    vkEnumeratePhysicalDevices(instance, &gpuCount, nullptr);
    if (gpuCount == 0) {
        txt << "FAIL: 0 Vulkan physical devices\n";
        json << "\"ok\": false, \"error\": \"no_physical_devices\"}";
        vkDestroyInstance(instance, nullptr);
        return;
    }

    std::vector<VkPhysicalDevice> gpus(gpuCount);
    vkEnumeratePhysicalDevices(instance, &gpuCount, gpus.data());
    VkPhysicalDevice gpu = gpus[0];

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(gpu, &props);

    VkPhysicalDeviceFeatures feats{};
    vkGetPhysicalDeviceFeatures(gpu, &feats);

    uint32_t apiMaj = VK_API_VERSION_MAJOR(props.apiVersion);
    uint32_t apiMin = VK_API_VERSION_MINOR(props.apiVersion);
    uint32_t apiPat = VK_API_VERSION_PATCH(props.apiVersion);

    txt << "GPU Name          : " << props.deviceName << "\n";
    txt << "Vendor/Device ID  : 0x" << std::hex << props.vendorID << " / 0x" << props.deviceID << std::dec << "\n";
    txt << "Vulkan API Version: " << apiMaj << "." << apiMin << "." << apiPat
        << " (driver=0x" << std::hex << props.driverVersion << std::dec << ")\n";
    txt << "maxImageDim2D     : " << props.limits.maxImageDimension2D << "\n";
    txt << "textureCompBC     : " << (feats.textureCompressionBC ? "TRUE" : "FALSE") << "\n";
    txt << "textureCompASTC   : " << (feats.textureCompressionASTC_LDR ? "TRUE" : "FALSE") << "\n";
    txt << "textureCompETC2   : " << (feats.textureCompressionETC2 ? "TRUE" : "FALSE") << "\n";

    PLOGI("Vulkan GPU: %{public}s API=%{public}u.%{public}u.%{public}u maxDim2D=%{public}u BC=%{public}d ASTC=%{public}d ETC2=%{public}d",
          props.deviceName, apiMaj, apiMin, apiPat, props.limits.maxImageDimension2D,
          feats.textureCompressionBC, feats.textureCompressionASTC_LDR, feats.textureCompressionETC2);

    json << "\"ok\": true, "
         << "\"device_name\": \"" << props.deviceName << "\", "
         << "\"vendor_id\": " << props.vendorID << ", "
         << "\"device_id\": " << props.deviceID << ", "
         << "\"driver_version\": " << props.driverVersion << ", "
         << "\"api_version\": \"" << apiMaj << "." << apiMin << "." << apiPat << "\", "
         << "\"max_image_dimension_2d\": " << props.limits.maxImageDimension2D << ", "
         << "\"features\": {"
         << "\"textureCompressionBC\": " << (feats.textureCompressionBC ? "true" : "false") << ", "
         << "\"textureCompressionASTC_LDR\": " << (feats.textureCompressionASTC_LDR ? "true" : "false") << ", "
         << "\"textureCompressionETC2\": " << (feats.textureCompressionETC2 ? "true" : "false") << ", "
         << "\"samplerAnisotropy\": " << (feats.samplerAnisotropy ? "true" : "false") << ", "
         << "\"independentBlend\": " << (feats.independentBlend ? "true" : "false")
         << "}, \"formats\": {";

    struct FmtCheck { const char* name; VkFormat fmt; };
    const FmtCheck checks[] = {
        {"BC1_RGB_UNORM", VK_FORMAT_BC1_RGB_UNORM_BLOCK},
        {"BC1_RGBA_UNORM", VK_FORMAT_BC1_RGBA_UNORM_BLOCK},
        {"BC3_UNORM", VK_FORMAT_BC3_UNORM_BLOCK},
        {"BC7_UNORM", VK_FORMAT_BC7_UNORM_BLOCK},
        {"BC7_SRGB", VK_FORMAT_BC7_SRGB_BLOCK},
        {"ASTC_4x4_UNORM", VK_FORMAT_ASTC_4x4_UNORM_BLOCK},
        {"ASTC_6x6_UNORM", VK_FORMAT_ASTC_6x6_UNORM_BLOCK},
        {"ASTC_8x8_UNORM", VK_FORMAT_ASTC_8x8_UNORM_BLOCK},
        {"ETC2_R8G8B8A8_UNORM", VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK},
    };
    txt << "Format Sampled Support:\n";
    for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); ++i) {
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(gpu, checks[i].fmt, &fp);
        bool sampled = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
        bool linear = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
        txt << "  - " << checks[i].name << ": sampled=" << (sampled ? "YES" : "NO")
            << " linear=" << (linear ? "YES" : "NO") << "\n";
        if (i > 0) json << ", ";
        json << "\"" << checks[i].name << "\": {\"sampled\": " << (sampled ? "true" : "false")
             << ", \"linear_filter\": " << (linear ? "true" : "false")
             << ", \"optimal_flags\": " << fp.optimalTilingFeatures << "}";
        PLOGI("Vulkan Format %{public}s: sampled=%{public}d linear=%{public}d flags=0x%{public}x",
              checks[i].name, sampled, linear, fp.optimalTilingFeatures);
    }
    json << "}";

    if (window) {
        VkSurfaceCreateInfoOHOS sci{};
        sci.sType = VK_STRUCTURE_TYPE_SURFACE_CREATE_INFO_OHOS;
        sci.pNext = nullptr;
        sci.flags = 0;
        sci.window = window;

        VkSurfaceKHR surface = VK_NULL_HANDLE;
        auto pfnCreateSurface = reinterpret_cast<PFN_vkCreateSurfaceOHOS>(
            vkGetInstanceProcAddr(instance, "vkCreateSurfaceOHOS"));
        VkResult sr = pfnCreateSurface ? pfnCreateSurface(instance, &sci, nullptr, &surface) : VK_ERROR_EXTENSION_NOT_PRESENT;
        if (sr == VK_SUCCESS && surface != VK_NULL_HANDLE) {
            VkSurfaceCapabilitiesKHR caps{};
            vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps);

            uint32_t pmCount = 0;
            vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, surface, &pmCount, nullptr);
            std::vector<VkPresentModeKHR> modes(pmCount);
            if (pmCount > 0) vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, surface, &pmCount, modes.data());

            txt << "VK_OHOS_surface   : OK (" << caps.currentExtent.width << "x" << caps.currentExtent.height
                << ", max " << caps.maxImageExtent.width << "x" << caps.maxImageExtent.height
                << ", minImages=" << caps.minImageCount << ")\n";
            txt << "Present Modes     : ";
            json << ", \"surface\": {\"ok\": true, "
                 << "\"current_width\": " << caps.currentExtent.width << ", "
                 << "\"current_height\": " << caps.currentExtent.height << ", "
                 << "\"max_width\": " << caps.maxImageExtent.width << ", "
                 << "\"max_height\": " << caps.maxImageExtent.height << ", "
                 << "\"min_image_count\": " << caps.minImageCount << ", "
                 << "\"present_modes\": [";
            for (size_t i = 0; i < modes.size(); ++i) {
                std::string mn = present_mode_name(modes[i]);
                if (i > 0) { txt << ", "; json << ", "; }
                txt << mn;
                json << "\"" << mn << "\"";
            }
            txt << "\n";
            json << "]}";
            PLOGI("VK_OHOS_surface OK: %{public}ux%{public}u presentModes=%{public}u",
                  caps.currentExtent.width, caps.currentExtent.height, pmCount);
            vkDestroySurfaceKHR(instance, surface, nullptr);
        } else {
            txt << "VK_OHOS_surface   : FAIL (VkResult=" << sr << ")\n";
            json << ", \"surface\": {\"ok\": false, \"vk_result\": " << sr << "}";
            PLOGE("vkCreateSurfaceOHOS failed: %{public}d", sr);
        }
    }

    json << "}";
    vkDestroyInstance(instance, nullptr);
}

static void probe_dlopen_one(const char* libname, const char* symname, bool global,
                             std::ostringstream& json, std::ostringstream& txt, bool first,
                             bool invoke_smoke = false) {
    if (!first) json << ", ";
    int flags = RTLD_NOW | (global ? RTLD_GLOBAL : RTLD_LOCAL);
    dlerror();
    void* handle = dlopen(libname, flags);
    if (!handle) {
        const char* err = dlerror();
        std::string errStr = err ? err : "unknown dlerror";
        txt << "  [FAIL] dlopen(" << libname << "): " << errStr << "\n";
        json << "\"" << libname << "\": {\"ok\": false, \"error\": \"" << errStr << "\"}";
        PLOGE("dlopen(%{public}s) FAILED: %{public}s", libname, errStr.c_str());
        return;
    }

    void* sym = symname ? dlsym(handle, symname) : nullptr;
    txt << "  [OK]   dlopen(" << libname << ") handle=" << handle;
    if (symname) {
        txt << " | dlsym(" << symname << ")=" << (sym ? "FOUND" : "NULL");
    }

    int smoke_rc = 0;
    char smoke_buf[256] = {0};
    if (invoke_smoke && sym) {
        typedef int (*SmokeFn)(char*, int);
        SmokeFn fn = reinterpret_cast<SmokeFn>(sym);
        smoke_rc = fn(smoke_buf, sizeof(smoke_buf));
        txt << " | rc=" << smoke_rc << " out=\"" << smoke_buf << "\"";
    }
    txt << "\n";

    PLOGI("dlopen(%{public}s) OK sym(%{public}s)=%{public}s smoke_rc=%{public}d out=%{public}s",
          libname, symname ? symname : "-", sym ? "FOUND" : "NULL", smoke_rc, smoke_buf);

    json << "\"" << libname << "\": {\"ok\": true, \"sym_found\": " << (sym ? "true" : "false");
    if (invoke_smoke) {
        json << ", \"smoke_rc\": " << smoke_rc << ", \"smoke_out\": \"" << smoke_buf << "\"";
    }
    json << "}";
}

static std::string execute_all_probes() {
    std::ostringstream txt;
    std::ostringstream json;
    json << "{";

    txt << "=== Sandbox Paths ===\n";
    txt << "resourceDir (" << g_res_dir.size() << "B): " << g_res_dir << "\n";
    txt << "filesDir    (" << g_files_dir.size() << "B): " << g_files_dir << "\n";
    PLOGI("resourceDir (%{public}zuB): %{public}s", g_res_dir.size(), g_res_dir.c_str());
    PLOGI("filesDir    (%{public}zuB): %{public}s", g_files_dir.size(), g_files_dir.c_str());

    json << "\"paths\": {\"resource_dir\": \"" << g_res_dir << "\", \"resource_dir_len\": " << g_res_dir.size()
         << ", \"files_dir\": \"" << g_files_dir << "\", \"files_dir_len\": " << g_files_dir.size() << "}, ";

    run_vulkan_probe(g_window, json, txt);

    txt << "\n=== [Task 0B.3] Route B Signed patchelf dlopen Smoke Test ===\n";
    json << ", \"route_b_dlopen\": {";
    probe_dlopen_one("libb.so", "__errno", true, json, txt, true);
    probe_dlopen_one("libohand.so", "ANativeWindow_getWidth", true, json, txt, false);
    probe_dlopen_one("libandroid_smoke.so", "android_smoke_run", false, json, txt, false, true);
    probe_dlopen_one("libmain.so", "JNI_OnLoad", false, json, txt, false);
    probe_dlopen_one("libunity.so", "JNI_OnLoad", false, json, txt, false);
    json << "}}";

    std::string report_txt = txt.str();
    std::string report_json = json.str();
    PLOGI("PHASE0B_JSON: %{public}s", report_json.c_str());

    if (!g_files_dir.empty()) {
        std::ofstream ofs(g_files_dir + "/phase0b_probe.json", std::ios::binary | std::ios::trunc);
        if (ofs) {
            ofs << report_json << "\n";
        }
    }

    {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_last_report = report_txt;
    }
    return report_txt;
}

static void OnSurfaceCreatedCB(OH_NativeXComponent* component, void* window) {
    (void)component;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_window = reinterpret_cast<OHNativeWindow*>(window);
    }
    PLOGI("XComponent OnSurfaceCreated window=%{public}p", window);
    execute_all_probes();
}

static void OnSurfaceChangedCB(OH_NativeXComponent* component, void* window) {
    (void)component;
    std::lock_guard<std::mutex> lk(g_mutex);
    g_window = reinterpret_cast<OHNativeWindow*>(window);
}

static void OnSurfaceDestroyedCB(OH_NativeXComponent* component, void* window) {
    (void)component; (void)window;
    std::lock_guard<std::mutex> lk(g_mutex);
    g_window = nullptr;
}

static void DispatchTouchEventCB(OH_NativeXComponent* component, void* window) {
    (void)component; (void)window;
}

static OH_NativeXComponent_Callback g_xc_callbacks = {
    OnSurfaceCreatedCB,
    OnSurfaceChangedCB,
    OnSurfaceDestroyedCB,
    DispatchTouchEventCB,
};

static napi_value SetSandboxPaths(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    auto read_str = [&](napi_value v) -> std::string {
        size_t len = 0;
        napi_get_value_string_utf8(env, v, nullptr, 0, &len);
        std::string s(len, '\0');
        napi_get_value_string_utf8(env, v, s.data(), len + 1, &len);
        return s;
    };
    if (argc >= 2) {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_res_dir = read_str(args[0]);
        g_files_dir = read_str(args[1]);
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value GetLastReport(napi_env env, napi_callback_info info) {
    (void)info;
    std::string copy;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        copy = g_last_report;
    }
    napi_value out;
    napi_create_string_utf8(env, copy.c_str(), copy.size(), &out);
    return out;
}

static napi_value RunProbesNow(napi_env env, napi_callback_info info) {
    (void)info;
    std::string rep = execute_all_probes();
    napi_value out;
    napi_create_string_utf8(env, rep.c_str(), rep.size(), &out);
    return out;
}

EXTERN_C_START
static napi_value Init(napi_env env, napi_value exports) {
    napi_property_descriptor desc[] = {
        {"setSandboxPaths", nullptr, SetSandboxPaths, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"getLastReport", nullptr, GetLastReport, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"runProbesNow", nullptr, RunProbesNow, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(desc) / sizeof(desc[0]), desc);

    napi_value exportInstance = nullptr;
    if (napi_get_named_property(env, exports, OH_NATIVE_XCOMPONENT_OBJ, &exportInstance) == napi_ok &&
        exportInstance != nullptr) {
        OH_NativeXComponent* nativeXComponent = nullptr;
        if (napi_unwrap(env, exportInstance, reinterpret_cast<void**>(&nativeXComponent)) == napi_ok &&
            nativeXComponent != nullptr) {
            OH_NativeXComponent_RegisterCallback(nativeXComponent, &g_xc_callbacks);
            PLOGI("Registered XComponent callbacks");
        }
    }
    return exports;
}
EXTERN_C_END

static napi_module g_probeModule = {
    .nm_version = 1,
    .nm_flags = 0,
    .nm_filename = nullptr,
    .nm_register_func = Init,
    .nm_modname = "probe_host",
    .nm_priv = nullptr,
    .reserved = {0},
};

extern "C" __attribute__((constructor)) void RegisterProbeHostModule(void) {
    napi_module_register(&g_probeModule);
}
