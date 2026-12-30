/*
 * HarmonyOS 7 NAPI / XComponent / Lifecycle Bridge (`libohos_bridge.so`).
 *
 * Connects GameAbility & XComponent (SURFACE) directly to Route B's
 * android_jni_host (Unity 6000.0.61f1 ARM64 Vulkan runtime).
 */

#include "../bionic_compat/android_jni_host.h"
#include "ohos_gamepad.h"

#include <ace/xcomponent/native_interface_xcomponent.h>
#include <arkui/ui_input_event.h>
#include <hilog/log.h>
#include <multimodalinput/oh_input_manager.h>
#include <napi/native_api.h>
#include <native_window/external_window.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

extern "C" void ohos_init_log_redirect(void);
extern "C" void ohand_set_window_size(int32_t w, int32_t h, int is_resize);
extern "C" void ohand_reset_buffer_geometry(void* window, int32_t w, int32_t h);
extern "C" void ohand_register_cursor_cb(void (*fn)(int));
extern "C" void ohand_register_video_settings_cb(void (*fn)(int32_t, int32_t, int32_t));
extern "C" void ohand_set_desired_vsync(int32_t vsync);
extern "C" void ohand_set_display_refresh_rate(int32_t hz);
extern "C" void ohand_log_append(int32_t level, const char* tag, const char* msg);
extern "C" int32_t ohand_log_copy(int32_t min_level, char* out_buf, int32_t out_cap);
extern "C" void ohand_log_clear(void);

static std::atomic<int32_t> g_last_xc_w{0};
static std::atomic<int32_t> g_last_xc_h{0};

static void OnXComponentFrameCB(OH_NativeXComponent* component, uint64_t timestamp, uint64_t targetTimestamp) {
    (void)component;
    (void)timestamp;
    (void)targetTimestamp;
}

#define BRIDGE_DOMAIN 0xD001100
#define BLOGI(fmt, ...) OH_LOG_Print(LOG_APP, LOG_INFO, BRIDGE_DOMAIN, "OHOSBridge", fmt, ##__VA_ARGS__)

static OH_NativeXComponent* g_native_xc = nullptr;
static std::mutex g_tsfn_mu;
static napi_threadsafe_function g_overlay_tsfn = nullptr;
static napi_threadsafe_function g_quit_tsfn = nullptr;
static napi_threadsafe_function g_phys_pad_tsfn = nullptr;
static napi_threadsafe_function g_video_tsfn = nullptr;
static std::atomic<bool> g_overlay_open{false};
static std::atomic<float> g_last_mouse_x{0.0f};
static std::atomic<float> g_last_mouse_y{0.0f};
static std::atomic<int32_t> g_display_max_hz{120};
static std::atomic<int32_t> g_fps_cap{120};
static std::atomic<int32_t> g_vsync_enabled{0};
static std::atomic<bool> g_pointer_visible{true};
static std::atomic<bool> g_requested_pointer_visible{true};
static std::atomic<bool> g_window_focused{true};

static void refresh_pointer_visible(void) {
    bool eff = (g_overlay_open.load() || !g_window_focused.load())
        ? true
        : g_requested_pointer_visible.load();
    bool prev = g_pointer_visible.exchange(eff);
    if (prev != eff) {
        Input_Result rc = OH_Input_SetPointerVisible(eff);
        BLOGI("OH_Input_SetPointerVisible(%{public}d) -> %{public}d", eff ? 1 : 0, (int)rc);
    }
}

static void apply_pointer_visible(bool visible) {
    g_requested_pointer_visible.store(visible);
    refresh_pointer_visible();
}

static void on_ohand_cursor_visible(int visible) {
    apply_pointer_visible(visible != 0);
}

static void CallJsOverlayToggle(napi_env env, napi_value js_cb, void* context, void* data) {
    (void)context;
    (void)data;
    if (env != nullptr && js_cb != nullptr) {
        napi_value undef = nullptr;
        napi_get_undefined(env, &undef);
        napi_value res = nullptr;
        napi_call_function(env, undef, js_cb, 0, nullptr, &res);
    }
}

static void OnGamepadOverlayToggle() {
    std::lock_guard<std::mutex> lk(g_tsfn_mu);
    if (g_overlay_tsfn != nullptr) {
        napi_call_threadsafe_function(g_overlay_tsfn, nullptr, napi_tsfn_nonblocking);
    }
}

static void CallJsPhysicalPadCount(napi_env env, napi_value js_cb, void* context, void* data) {
    (void)context;
    int32_t count = static_cast<int32_t>(reinterpret_cast<intptr_t>(data));
    if (env != nullptr && js_cb != nullptr) {
        napi_value undef = nullptr;
        napi_get_undefined(env, &undef);
        napi_value arg = nullptr;
        napi_create_int32(env, count, &arg);
        napi_value res = nullptr;
        napi_call_function(env, undef, js_cb, 1, &arg, &res);
    }
}

static void OnPhysicalPadCountChanged(int32_t count) {
    std::lock_guard<std::mutex> lk(g_tsfn_mu);
    if (g_phys_pad_tsfn != nullptr) {
        napi_call_threadsafe_function(
            g_phys_pad_tsfn,
            reinterpret_cast<void*>(static_cast<intptr_t>(count)),
            napi_tsfn_nonblocking);
    }
}

static void OnUnityQuitRequested() {
    BLOGI("OnUnityQuitRequested -> dispatching JS terminate callback");
    std::lock_guard<std::mutex> lk(g_tsfn_mu);
    if (g_quit_tsfn != nullptr) {
        napi_call_threadsafe_function(g_quit_tsfn, nullptr, napi_tsfn_nonblocking);
    }
}

static void query_surface_size(OH_NativeXComponent* comp, void* window, int32_t* out_w, int32_t* out_h) {
    uint64_t w = 0, h = 0;
    if (comp && window &&
        OH_NativeXComponent_GetXComponentSize(comp, window, &w, &h) == OH_NATIVEXCOMPONENT_RESULT_SUCCESS &&
        w > 0 && h > 0) {
        *out_w = static_cast<int32_t>(w);
        *out_h = static_cast<int32_t>(h);
        return;
    }
    int32_t nw = 0, nh = 0;
    if (window) {
        OH_NativeWindow_NativeWindowHandleOpt(
            reinterpret_cast<OHNativeWindow*>(window), GET_BUFFER_GEOMETRY, &nh, &nw);
    }
    *out_w = nw;
    *out_h = nh;
}

struct VideoSettingsEvent {
    int32_t fps;
    int32_t vsync;
    int32_t res_scale;
};

static void CallJsVideoSettings(napi_env env, napi_value js_cb, void* context, void* data) {
    (void)context;
    auto* ev = reinterpret_cast<VideoSettingsEvent*>(data);
    if (!ev) return;
    if (env != nullptr && js_cb != nullptr) {
        napi_value undef = nullptr;
        napi_get_undefined(env, &undef);
        napi_value argv[3];
        napi_create_int32(env, ev->fps, &argv[0]);
        napi_create_int32(env, ev->vsync, &argv[1]);
        napi_create_int32(env, ev->res_scale, &argv[2]);
        napi_value res = nullptr;
        napi_call_function(env, undef, js_cb, 3, argv, &res);
    }
    delete ev;
}

static int32_t apply_xcomponent_fps_range(OH_NativeXComponent* xc, int32_t fps) {
    if (xc == nullptr) return 0;
    int32_t max_hz = g_display_max_hz.load();
    if (max_hz < 30 || max_hz > 240) max_hz = 120;
    OH_NativeXComponent_ExpectedRateRange range{};
    if (fps <= 0) {
        // Uncapped / VSync-driven: let the panel run up to its native maximum refresh rate.
        int32_t min_hz = (max_hz >= 60) ? 60 : max_hz;
        range = OH_NativeXComponent_ExpectedRateRange{min_hz, max_hz, max_hz};
    } else {
        int32_t target = (fps > max_hz) ? max_hz : fps;
        if (target < 30) target = 30;
        // Lock min=max=expected=target so LTPO panels (e.g. Pura X Max) never drop
        // down to half refresh rate (e.g. 60Hz -> 30Hz) under Huawei HGM.
        range = OH_NativeXComponent_ExpectedRateRange{target, target, target};
    }
    int32_t rc = OH_NativeXComponent_SetExpectedFrameRateRange(xc, &range);
    BLOGI("SetExpectedFrameRateRange(min=%{public}d, max=%{public}d, expected=%{public}d, maxHz=%{public}d) -> %{public}d",
          range.min, range.max, range.expected, max_hz, rc);
    {
        char lbuf[160];
        snprintf(lbuf, sizeof(lbuf), "HGM ExpectedRateRange min=%d max=%d expected=%d (maxHz=%d) rc=%d",
                 range.min, range.max, range.expected, max_hz, rc);
        ohand_log_append(1, "OHOSBridge", lbuf);
    }
    return rc;
}

static void on_ohand_video_settings(int32_t fps, int32_t vsync, int32_t res_scale) {
    int32_t eff_fps = (vsync != 0) ? -1 : fps;
    g_fps_cap.store(eff_fps);
    g_vsync_enabled.store(vsync ? 1 : 0);
    unity_host::set_fps_cap(eff_fps);
    apply_xcomponent_fps_range(g_native_xc, eff_fps);
    std::lock_guard<std::mutex> lk(g_tsfn_mu);
    if (g_video_tsfn != nullptr) {
        auto* ev = new VideoSettingsEvent{eff_fps, vsync ? 1 : 0, res_scale};
        if (napi_call_threadsafe_function(g_video_tsfn, ev, napi_tsfn_nonblocking) != napi_ok) {
            delete ev;
        }
    }
}

static void OnSurfaceCreatedCB(OH_NativeXComponent* component, void* window) {
    int32_t w = 0, h = 0;
    query_surface_size(component, window, &w, &h);
    g_last_xc_w.store(w);
    g_last_xc_h.store(h);
    ohand_set_window_size(w, h, 0);
    apply_xcomponent_fps_range(component, g_fps_cap.load());
    BLOGI("OnSurfaceCreated win=%{public}p size=%{public}dx%{public}d", window, w, h);
    unity_host::on_surface_created(window, w, h);
}

static void OnSurfaceChangedCB(OH_NativeXComponent* component, void* window) {
    int32_t w = 0, h = 0;
    query_surface_size(component, window, &w, &h);
    int32_t prev_w = g_last_xc_w.exchange(w);
    int32_t prev_h = g_last_xc_h.exchange(h);
    if (w > 0 && h > 0 && (w != prev_w || h != prev_h)) {
        // Reset buffer geometry only on real XComponent window size transitions
        // (avoids overwriting explicit scaled resolution set by Screen.SetResolution).
        ohand_reset_buffer_geometry(window, w, h);
    }
    ohand_set_window_size(w, h, 1);
    BLOGI("OnSurfaceChanged win=%{public}p size=%{public}dx%{public}d (prev=%{public}dx%{public}d)",
          window, w, h, prev_w, prev_h);
    unity_host::on_surface_changed(window, w, h);
}

static void OnSurfaceDestroyedCB(OH_NativeXComponent* component, void* window) {
    (void)component;
    BLOGI("OnSurfaceDestroyed win=%{public}p", window);
    unity_host::on_surface_destroyed();
}

static void DispatchTouchEventCB(OH_NativeXComponent* component, void* window) {
    OH_NativeXComponent_TouchEvent tev{};
    if (OH_NativeXComponent_GetTouchEvent(component, window, &tev) == OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
        OH_NativeXComponent_EventSourceType src = OH_NATIVEXCOMPONENT_SOURCE_TYPE_UNKNOWN;
        if (OH_NativeXComponent_GetTouchEventSourceType(component, tev.id, &src) == OH_NATIVEXCOMPONENT_RESULT_SUCCESS &&
            src == OH_NATIVEXCOMPONENT_SOURCE_TYPE_MOUSE) {
            return; /* DispatchMouseEventCB handles mouse clicks/moves cleanly */
        }
        int32_t action = -1;
        switch (tev.type) {
            case OH_NATIVEXCOMPONENT_DOWN: action = 0; break;   /* AMOTION_EVENT_ACTION_DOWN */
            case OH_NATIVEXCOMPONENT_UP: action = 1; break;     /* AMOTION_EVENT_ACTION_UP */
            case OH_NATIVEXCOMPONENT_MOVE: action = 2; break;   /* AMOTION_EVENT_ACTION_MOVE */
            case OH_NATIVEXCOMPONENT_CANCEL: action = 3; break; /* AMOTION_EVENT_ACTION_CANCEL */
            default: break;
        }
        if (action >= 0) {
            unity_host::on_touch_event(action, tev.id, tev.x, tev.y, tev.timeStamp);
        }
    }
}

static void DispatchMouseEventCB(OH_NativeXComponent* component, void* window) {
    OH_NativeXComponent_MouseEvent mev{};
    if (OH_NativeXComponent_GetMouseEvent(component, window, &mev) == OH_NATIVEXCOMPONENT_RESULT_SUCCESS) {
        g_last_mouse_x.store(mev.x);
        g_last_mouse_y.store(mev.y);
        int32_t action = -1;
        switch (mev.action) {
            case OH_NATIVEXCOMPONENT_MOUSE_PRESS: action = 0; break;
            case OH_NATIVEXCOMPONENT_MOUSE_RELEASE: action = 1; break;
            case OH_NATIVEXCOMPONENT_MOUSE_MOVE: action = 2; break;
            case OH_NATIVEXCOMPONENT_MOUSE_CANCEL: action = 3; break;
            default: break;
        }
        if (action >= 0) {
            unity_host::on_mouse_event(action, static_cast<int32_t>(mev.button),
                                       mev.x, mev.y, mev.timestamp);
        }
    }
}

static void DispatchHoverEventCB(OH_NativeXComponent* component, bool isHover) {
    (void)component;
    if (!isHover) {
        apply_pointer_visible(true);
    }
}

static void OnFocusEventCB(OH_NativeXComponent* component, void* window) {
    (void)component;
    (void)window;
    BLOGI("XComponent FocusEvent -> focused=true");
    unity_host::on_window_focus(true);
}

static void OnBlurEventCB(OH_NativeXComponent* component, void* window) {
    (void)component;
    (void)window;
    BLOGI("XComponent BlurEvent -> focused=false");
    apply_pointer_visible(true);
    unity_host::on_window_focus(false);
}

static void OnUIInputEventCB(OH_NativeXComponent* component, ArkUI_UIInputEvent* event,
                             ArkUI_UIInputEvent_Type type) {
    (void)component;
    if (!event || type != ARKUI_UIINPUTEVENT_TYPE_AXIS) return;
    double dv_deg = OH_ArkUI_AxisEvent_GetVerticalAxisValue(event);
    double dh_deg = OH_ArkUI_AxisEvent_GetHorizontalAxisValue(event);
    if (std::fabs(dv_deg) < 1e-4 && std::fabs(dh_deg) < 1e-4) return;
    float mx = OH_ArkUI_PointerEvent_GetX(event);
    float my = OH_ArkUI_PointerEvent_GetY(event);
    if (mx <= 0.0f && my <= 0.0f) {
        mx = g_last_mouse_x.load();
        my = g_last_mouse_y.load();
    }
    // OHOS mouse wheel vertical axis: positive=backward/down, negative=forward/up, 15 deg per detent.
    // Unity Android scroll: positive=up/forward, negative=down/backward, ~1.0 per detent.
    float vscroll = static_cast<float>(-dv_deg / 15.0);
    float hscroll = static_cast<float>(dh_deg / 15.0);
    int64_t ts = OH_ArkUI_UIInputEvent_GetEventTime(event);
    unity_host::on_mouse_scroll(mx, my, hscroll, vscroll, ts);
}

static OH_NativeXComponent_Callback g_xc_callbacks = {
    OnSurfaceCreatedCB,
    OnSurfaceChangedCB,
    OnSurfaceDestroyedCB,
    DispatchTouchEventCB,
};

static OH_NativeXComponent_MouseEvent_Callback g_mouse_callbacks = {
    DispatchMouseEventCB,
    DispatchHoverEventCB,
};

static std::string read_napi_string(napi_env env, napi_value v) {
    size_t len = 0;
    napi_get_value_string_utf8(env, v, nullptr, 0, &len);
    std::string s(len, '\0');
    napi_get_value_string_utf8(env, v, s.data(), len + 1, &len);
    return s;
}

static napi_value SetSandboxPaths(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc >= 2) {
        unity_host::set_sandbox_paths(read_napi_string(env, args[0]), read_napi_string(env, args[1]));
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value SetAssetPackDirs(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::vector<std::string> dirs;
    if (argc >= 1) {
        bool is_arr = false;
        if (napi_is_array(env, args[0], &is_arr) == napi_ok && is_arr) {
            uint32_t len = 0;
            napi_get_array_length(env, args[0], &len);
            dirs.reserve(len);
            for (uint32_t i = 0; i < len; ++i) {
                napi_value elem = nullptr;
                if (napi_get_element(env, args[0], i, &elem) == napi_ok && elem != nullptr) {
                    std::string s = read_napi_string(env, elem);
                    if (!s.empty()) dirs.push_back(std::move(s));
                }
            }
        }
    }
    unity_host::set_asset_pack_dirs(dirs);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value OnPause(napi_env env, napi_callback_info info) {
    (void)info;
    BLOGI("Ability onBackground -> unity_host::on_pause");
    unity_host::on_pause();
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value OnResume(napi_env env, napi_callback_info info) {
    (void)info;
    BLOGI("Ability onForeground -> unity_host::on_resume");
    unity_host::on_resume();
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value OnKeyEvent(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value args[3];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc >= 2) {
        int32_t action = 0;
        int32_t key_code = 0;
        int32_t repeat_count = 0;
        napi_get_value_int32(env, args[0], &action);
        napi_get_value_int32(env, args[1], &key_code);
        if (argc >= 3) {
            napi_get_value_int32(env, args[2], &repeat_count);
        }
        unity_host::on_key_event(action, key_code, repeat_count, 0);
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value SetOverlayOpen(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    bool open = false;
    if (argc >= 1) napi_get_value_bool(env, args[0], &open);
    g_overlay_open.store(open);
    unity_host::set_overlay_open(open);
    refresh_pointer_visible();
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value SetWindowFocused(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    bool focused = true;
    if (argc >= 1) napi_get_value_bool(env, args[0], &focused);
    g_window_focused.store(focused);
    refresh_pointer_visible();
    unity_host::on_window_focus(focused);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value SetPointerVisible(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    bool visible = true;
    if (argc >= 1) napi_get_value_bool(env, args[0], &visible);
    apply_pointer_visible(visible);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value SetDisplayRefreshRate(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    int32_t hz = 120;
    if (argc >= 1) napi_get_value_int32(env, args[0], &hz);
    if (hz < 30 || hz > 240) hz = 120;
    g_display_max_hz.store(hz);
    ohand_set_display_refresh_rate(hz);
    unity_host::set_display_refresh_rate(static_cast<float>(hz));
    apply_xcomponent_fps_range(g_native_xc, g_fps_cap.load());
    BLOGI("SetDisplayRefreshRate -> %{public}d Hz", hz);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value SetFpsCap(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    int32_t fps = 120;
    if (argc >= 1) napi_get_value_int32(env, args[0], &fps);
    if (fps <= 0) {
        fps = -1;
    } else if (fps < 30) {
        fps = 30;
    } else if (fps > 240) {
        fps = 240;
    }
    g_fps_cap.store(fps);
    unity_host::set_fps_cap(fps);
    apply_xcomponent_fps_range(g_native_xc, fps);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value SetVsyncEnabled(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    bool enabled = false;
    if (argc >= 1) napi_get_value_bool(env, args[0], &enabled);
    g_vsync_enabled.store(enabled ? 1 : 0);
    ohand_set_desired_vsync(enabled ? 1 : 0);
    BLOGI("SetVsyncEnabled -> %{public}d", enabled ? 1 : 0);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value RegisterVideoSettingsCallback(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc >= 1) {
        napi_value res_name = nullptr;
        napi_create_string_utf8(env, "VideoSettingsSync", NAPI_AUTO_LENGTH, &res_name);
        std::lock_guard<std::mutex> lk(g_tsfn_mu);
        if (g_video_tsfn != nullptr) {
            napi_release_threadsafe_function(g_video_tsfn, napi_tsfn_abort);
            g_video_tsfn = nullptr;
        }
        napi_create_threadsafe_function(env, args[0], nullptr, res_name, 0, 1,
                                        nullptr, nullptr, nullptr, CallJsVideoSettings,
                                        &g_video_tsfn);
        BLOGI("Registered bidirectional video settings sync callback");
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value RegisterOverlayToggleCallback(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc >= 1) {
        napi_value res_name = nullptr;
        napi_create_string_utf8(env, "GamepadOverlayToggle", NAPI_AUTO_LENGTH, &res_name);
        std::lock_guard<std::mutex> lk(g_tsfn_mu);
        if (g_overlay_tsfn != nullptr) {
            napi_release_threadsafe_function(g_overlay_tsfn, napi_tsfn_abort);
            g_overlay_tsfn = nullptr;
        }
        napi_create_threadsafe_function(env, args[0], nullptr, res_name, 0, 1,
                                        nullptr, nullptr, nullptr, CallJsOverlayToggle,
                                        &g_overlay_tsfn);
        BLOGI("Registered gamepad LB+RB+Start overlay toggle callback");
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value RegisterQuitCallback(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc >= 1) {
        napi_value res_name = nullptr;
        napi_create_string_utf8(env, "UnityQuitCallback", NAPI_AUTO_LENGTH, &res_name);
        std::lock_guard<std::mutex> lk(g_tsfn_mu);
        if (g_quit_tsfn != nullptr) {
            napi_release_threadsafe_function(g_quit_tsfn, napi_tsfn_abort);
            g_quit_tsfn = nullptr;
        }
        napi_create_threadsafe_function(env, args[0], nullptr, res_name, 0, 1,
                                        nullptr, nullptr, nullptr, CallJsOverlayToggle,
                                        &g_quit_tsfn);
        BLOGI("Registered Unity quit callback");
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value OnTouchEvent(napi_env env, napi_callback_info info) {
    size_t argc = 5;
    napi_value args[5];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc >= 4) {
        int32_t action = 0;
        int32_t pointer_id = 0;
        double x = 0.0;
        double y = 0.0;
        int64_t ts = 0;
        napi_get_value_int32(env, args[0], &action);
        napi_get_value_int32(env, args[1], &pointer_id);
        napi_get_value_double(env, args[2], &x);
        napi_get_value_double(env, args[3], &y);
        if (argc >= 5) {
            napi_get_value_int64(env, args[4], &ts);
        }
        unity_host::on_touch_event(action, pointer_id, static_cast<float>(x), static_cast<float>(y), ts);
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value SetVirtualGamepadEnabled(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    bool enabled = false;
    if (argc >= 1) napi_get_value_bool(env, args[0], &enabled);
    ohos_gamepad::set_virtual_gamepad_enabled(enabled);
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value SetVirtualGamepadButton(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc >= 2) {
        int32_t keycode = 0;
        bool down = false;
        napi_get_value_int32(env, args[0], &keycode);
        napi_get_value_bool(env, args[1], &down);
        ohos_gamepad::virtual_gamepad_button(keycode, down);
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value SetVirtualGamepadStick(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value args[3];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc >= 3) {
        int32_t stick_id = 0;
        double x = 0.0;
        double y = 0.0;
        napi_get_value_int32(env, args[0], &stick_id);
        napi_get_value_double(env, args[1], &x);
        napi_get_value_double(env, args[2], &y);
        ohos_gamepad::virtual_gamepad_stick(stick_id, static_cast<float>(x), static_cast<float>(y));
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value SetVirtualGamepadDpad(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc >= 2) {
        double hx = 0.0;
        double hy = 0.0;
        napi_get_value_double(env, args[0], &hx);
        napi_get_value_double(env, args[1], &hy);
        ohos_gamepad::virtual_gamepad_dpad(static_cast<float>(hx), static_cast<float>(hy));
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value ReleaseVirtualGamepadInputs(napi_env env, napi_callback_info info) {
    (void)info;
    ohos_gamepad::release_virtual_gamepad_inputs();
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value GetPhysicalGamepadCount(napi_env env, napi_callback_info info) {
    (void)info;
    napi_value out;
    napi_create_int32(env, ohos_gamepad::physical_connected_count(), &out);
    return out;
}

static napi_value RegisterPhysicalPadCallback(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc >= 1) {
        napi_value res_name = nullptr;
        napi_create_string_utf8(env, "PhysicalPadCount", NAPI_AUTO_LENGTH, &res_name);
        std::lock_guard<std::mutex> lk(g_tsfn_mu);
        if (g_phys_pad_tsfn != nullptr) {
            napi_release_threadsafe_function(g_phys_pad_tsfn, napi_tsfn_abort);
            g_phys_pad_tsfn = nullptr;
        }
        napi_create_threadsafe_function(env, args[0], nullptr, res_name, 0, 1,
                                        nullptr, nullptr, nullptr, CallJsPhysicalPadCount,
                                        &g_phys_pad_tsfn);
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value GetStatusSummary(napi_env env, napi_callback_info info) {
    (void)info;
    std::string s = unity_host::get_status_summary();
    napi_value out;
    napi_create_string_utf8(env, s.c_str(), s.size(), &out);
    return out;
}

static napi_value GetStatusJson(napi_env env, napi_callback_info info) {
    (void)info;
    std::string s = unity_host::get_status_json();
    napi_value out;
    napi_create_string_utf8(env, s.c_str(), s.size(), &out);
    return out;
}

static napi_value GetRecentLogs(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    int32_t min_level = 0;
    if (argc >= 1) napi_get_value_int32(env, args[0], &min_level);
    std::string buf(65536, '\0');
    int32_t n = ohand_log_copy(min_level, buf.data(), static_cast<int32_t>(buf.size()));
    if (n < 0) n = 0;
    napi_value out;
    napi_create_string_utf8(env, buf.data(), static_cast<size_t>(n), &out);
    return out;
}

static napi_value ClearLogs(napi_env env, napi_callback_info info) {
    (void)info;
    ohand_log_clear();
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value AppendUiLog(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    int32_t level = 1;
    std::string msg;
    if (argc >= 1) napi_get_value_int32(env, args[0], &level);
    if (argc >= 2) msg = read_napi_string(env, args[1]);
    if (!msg.empty()) {
        ohand_log_append(level, "SilksongUI", msg.c_str());
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

EXTERN_C_START
static napi_value Init(napi_env env, napi_value exports) {
    ohos_init_log_redirect();
    unity_host::set_cursor_visible_cb(apply_pointer_visible);
    unity_host::set_quit_cb(OnUnityQuitRequested);
    ohand_register_cursor_cb(on_ohand_cursor_visible);
    ohand_register_video_settings_cb(on_ohand_video_settings);

    ohos_gamepad::HostCallbacks gp_cbs;
    gp_cbs.on_key = unity_host::on_gamepad_key;
    gp_cbs.on_axis = [](int32_t dev_id, const ohos_gamepad::GamepadAxisSnapshot& s) {
        unity_host::on_gamepad_axis(dev_id, s.x, s.y, s.z, s.rz, s.hat_x, s.hat_y, s.gas, s.brake);
    };
    gp_cbs.on_device = unity_host::on_gamepad_device_changed;
    gp_cbs.on_overlay_toggle = OnGamepadOverlayToggle;
    gp_cbs.on_physical_count = OnPhysicalPadCountChanged;
    ohos_gamepad::init(gp_cbs);

    napi_property_descriptor desc[] = {
        {"setSandboxPaths", nullptr, SetSandboxPaths, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setAssetPackDirs", nullptr, SetAssetPackDirs, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"onPause", nullptr, OnPause, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"onResume", nullptr, OnResume, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"onKeyEvent", nullptr, OnKeyEvent, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"onTouchEvent", nullptr, OnTouchEvent, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setOverlayOpen", nullptr, SetOverlayOpen, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setWindowFocused", nullptr, SetWindowFocused, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setPointerVisible", nullptr, SetPointerVisible, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setDisplayRefreshRate", nullptr, SetDisplayRefreshRate, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setFpsCap", nullptr, SetFpsCap, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setVsyncEnabled", nullptr, SetVsyncEnabled, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"registerVideoSettingsCallback", nullptr, RegisterVideoSettingsCallback, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setVirtualGamepadEnabled", nullptr, SetVirtualGamepadEnabled, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setVirtualGamepadButton", nullptr, SetVirtualGamepadButton, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setVirtualGamepadStick", nullptr, SetVirtualGamepadStick, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setVirtualGamepadDpad", nullptr, SetVirtualGamepadDpad, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"releaseVirtualGamepadInputs", nullptr, ReleaseVirtualGamepadInputs, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"getPhysicalGamepadCount", nullptr, GetPhysicalGamepadCount, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"registerPhysicalPadCallback", nullptr, RegisterPhysicalPadCallback, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"registerOverlayToggleCallback", nullptr, RegisterOverlayToggleCallback, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"registerQuitCallback", nullptr, RegisterQuitCallback, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"getStatusSummary", nullptr, GetStatusSummary, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"getStatusJson", nullptr, GetStatusJson, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"getRecentLogs", nullptr, GetRecentLogs, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"clearLogs", nullptr, ClearLogs, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"appendUiLog", nullptr, AppendUiLog, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(desc) / sizeof(desc[0]), desc);

    napi_value exportInstance = nullptr;
    if (napi_get_named_property(env, exports, OH_NATIVE_XCOMPONENT_OBJ, &exportInstance) == napi_ok &&
        exportInstance != nullptr) {
        OH_NativeXComponent* nativeXComponent = nullptr;
        if (napi_unwrap(env, exportInstance, reinterpret_cast<void**>(&nativeXComponent)) == napi_ok &&
            nativeXComponent != nullptr) {
            g_native_xc = nativeXComponent;
            OH_NativeXComponent_RegisterCallback(nativeXComponent, &g_xc_callbacks);
            OH_NativeXComponent_RegisterMouseEventCallback(nativeXComponent, &g_mouse_callbacks);
            OH_NativeXComponent_RegisterFocusEventCallback(nativeXComponent, OnFocusEventCB);
            OH_NativeXComponent_RegisterBlurEventCallback(nativeXComponent, OnBlurEventCB);
            OH_NativeXComponent_RegisterUIInputEventCallback(nativeXComponent, OnUIInputEventCB,
                                                             ARKUI_UIINPUTEVENT_TYPE_AXIS);
            OH_NativeXComponent_SetNeedSoftKeyboard(nativeXComponent, false);
            int32_t init_fps = g_fps_cap.load();
            int32_t rc_range = apply_xcomponent_fps_range(nativeXComponent, init_fps);
            int32_t rc_frame = OH_NativeXComponent_RegisterOnFrameCallback(nativeXComponent, OnXComponentFrameCB);
            BLOGI("Registered XComponent touch/mouse/focus/axis + IME suppression + HGM(range=%{public}d, frameCb=%{public}d)",
                  rc_range, rc_frame);
        }
    }
    return exports;
}
EXTERN_C_END

static napi_module g_bridgeModule = {
    .nm_version = 1,
    .nm_flags = 0,
    .nm_filename = nullptr,
    .nm_register_func = Init,
    .nm_modname = "ohos_bridge",
    .nm_priv = nullptr,
    .reserved = {0},
};

extern "C" __attribute__((constructor)) void RegisterOhosBridgeModule(void) {
    napi_module_register(&g_bridgeModule);
}
