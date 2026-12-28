#include "ohos_gamepad.h"

#include <GameControllerKit/game_controller_type.h>
#include <GameControllerKit/game_device.h>
#include <GameControllerKit/game_device_event.h>
#include <GameControllerKit/game_pad.h>
#include <GameControllerKit/game_pad_event.h>
#include <hilog/log.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_set>

#define GP_LOG_DOMAIN 0x3D00
#define GP_LOG_TAG "SilksongGamepad"
#define GPLOGI(...) OH_LOG_Print(LOG_APP, LOG_INFO, GP_LOG_DOMAIN, GP_LOG_TAG, __VA_ARGS__)
#define GPLOGW(...) OH_LOG_Print(LOG_APP, LOG_WARN, GP_LOG_DOMAIN, GP_LOG_TAG, __VA_ARGS__)
#define GPLOGE(...) OH_LOG_Print(LOG_APP, LOG_ERROR, GP_LOG_DOMAIN, GP_LOG_TAG, __VA_ARGS__)

namespace ohos_gamepad {
namespace {

// Android KeyEvent constants matching AndroidKeyCode.cs & <android/keycodes.h>
constexpr int32_t AKEY_ACTION_DOWN = 0;
constexpr int32_t AKEY_ACTION_UP = 1;

constexpr int32_t AKEYCODE_DPAD_UP = 19;
constexpr int32_t AKEYCODE_DPAD_DOWN = 20;
constexpr int32_t AKEYCODE_DPAD_LEFT = 21;
constexpr int32_t AKEYCODE_DPAD_RIGHT = 22;
constexpr int32_t AKEYCODE_BUTTON_A = 96;
constexpr int32_t AKEYCODE_BUTTON_B = 97;
constexpr int32_t AKEYCODE_BUTTON_C = 98;
constexpr int32_t AKEYCODE_BUTTON_X = 99;
constexpr int32_t AKEYCODE_BUTTON_Y = 100;
constexpr int32_t AKEYCODE_BUTTON_L1 = 102;
constexpr int32_t AKEYCODE_BUTTON_R1 = 103;
constexpr int32_t AKEYCODE_BUTTON_L2 = 104;
constexpr int32_t AKEYCODE_BUTTON_R2 = 105;
constexpr int32_t AKEYCODE_BUTTON_THUMBL = 106;
constexpr int32_t AKEYCODE_BUTTON_THUMBR = 107;
constexpr int32_t AKEYCODE_BUTTON_START = 108;
constexpr int32_t AKEYCODE_BUTTON_SELECT = 109;
constexpr int32_t AKEYCODE_BUTTON_MODE = 110;

// GameControllerKit button codes
constexpr int32_t OH_BTN_DPAD_UP = 2012;
constexpr int32_t OH_BTN_DPAD_DOWN = 2013;
constexpr int32_t OH_BTN_DPAD_LEFT = 2014;
constexpr int32_t OH_BTN_DPAD_RIGHT = 2015;
constexpr int32_t OH_BTN_A = 2301;
constexpr int32_t OH_BTN_B = 2302;
constexpr int32_t OH_BTN_C = 2303;
constexpr int32_t OH_BTN_X = 2304;
constexpr int32_t OH_BTN_Y = 2305;
constexpr int32_t OH_BTN_L1 = 2307;
constexpr int32_t OH_BTN_R1 = 2308;
constexpr int32_t OH_BTN_L2 = 2309;
constexpr int32_t OH_BTN_R2 = 2310;
constexpr int32_t OH_BTN_HOME = 2311;   // Select / View / Back
constexpr int32_t OH_BTN_MENU = 2312;   // Start / Menu / Options
constexpr int32_t OH_BTN_MODE = 2313;   // Mode
constexpr int32_t OH_BTN_THUMBL = 2314;
constexpr int32_t OH_BTN_THUMBR = 2315;

constexpr const char* kVirtualGamepadOhosId = "__virtual_touch_gamepad__";

struct DeviceState {
    GamepadDeviceDesc desc;
    GamepadAxisSnapshot axes;
    std::unordered_set<int32_t> pressed_keys;
    bool is_virtual = false;
    bool dpad_up = false;
    bool dpad_down = false;
    bool dpad_left = false;
    bool dpad_right = false;
    bool analog_lt_active = false;
    bool analog_rt_active = false;
    bool dpad_axis_active = false;
};

std::mutex g_mu;
HostCallbacks g_cbs;
bool g_initialized = false;
bool g_monitors_registered = false;
std::vector<DeviceState> g_devices;
std::chrono::steady_clock::time_point g_last_combo_time{};
uint32_t g_axis_sample_logged_mask = 0;

int32_t count_physical_locked() {
    int32_t n = 0;
    for (const auto& d : g_devices) {
        if (d.desc.connected && !d.is_virtual) ++n;
    }
    return n;
}

int32_t map_oh_button_to_android(int32_t oh_code) {
    switch (oh_code) {
        case OH_BTN_A:          return AKEYCODE_BUTTON_A;
        case OH_BTN_B:          return AKEYCODE_BUTTON_B;
        case OH_BTN_C:          return AKEYCODE_BUTTON_C;
        case OH_BTN_X:          return AKEYCODE_BUTTON_X;
        case OH_BTN_Y:          return AKEYCODE_BUTTON_Y;
        case OH_BTN_L1:         return AKEYCODE_BUTTON_L1;
        case OH_BTN_R1:         return AKEYCODE_BUTTON_R1;
        case OH_BTN_L2:         return AKEYCODE_BUTTON_L2;
        case OH_BTN_R2:         return AKEYCODE_BUTTON_R2;
        case OH_BTN_THUMBL:     return AKEYCODE_BUTTON_THUMBL;
        case OH_BTN_THUMBR:     return AKEYCODE_BUTTON_THUMBR;
        case OH_BTN_HOME:       return AKEYCODE_BUTTON_SELECT;
        case OH_BTN_MENU:       return AKEYCODE_BUTTON_START;
        case OH_BTN_MODE:       return AKEYCODE_BUTTON_MODE;
        case OH_BTN_DPAD_UP:    return AKEYCODE_DPAD_UP;
        case OH_BTN_DPAD_DOWN:  return AKEYCODE_DPAD_DOWN;
        case OH_BTN_DPAD_LEFT:  return AKEYCODE_DPAD_LEFT;
        case OH_BTN_DPAD_RIGHT: return AKEYCODE_DPAD_RIGHT;
        default:                return 0;
    }
}

std::string take_oh_string(char* p) {
    if (!p) return "";
    std::string out(p);
    std::free(p);
    return out;
}

DeviceState* find_or_create_device_locked(const std::string& ohos_id, const char* fallback_name,
                                          int32_t product_id, int32_t* out_newly_added_id) {
    if (out_newly_added_id) *out_newly_added_id = 0;
    for (auto& d : g_devices) {
        if (d.desc.ohos_id == ohos_id) {
            if (!d.desc.connected) {
                d.desc.connected = true;
                if (out_newly_added_id) *out_newly_added_id = d.desc.android_id;
            }
            return &d;
        }
    }
    DeviceState ds;
    ds.desc.android_id = 4 + static_cast<int32_t>(g_devices.size());
    ds.desc.ohos_id = ohos_id;
    ds.desc.name = (fallback_name && fallback_name[0]) ? fallback_name : "HarmonyOS Gamepad";
    ds.desc.descriptor = "ohos-gamepad-" + ohos_id;
    // Keep vendor_id = 0 so Unity InputSystem uniformly selects AndroidGamepadWithDpadAxes
    // matching GameControllerKit's normalized Brake/Gas + Z/Rz + HatX/HatY + A/B/X/Y layout.
    ds.desc.vendor_id = 0;
    ds.desc.product_id = product_id;
    ds.desc.connected = true;
    g_devices.push_back(ds);
    if (out_newly_added_id) *out_newly_added_id = ds.desc.android_id;
    return &g_devices.back();
}

void emit_release_device_locked(DeviceState& d, HostCallbacks cbs,
                                std::vector<std::pair<int32_t, int32_t>>& keys_to_release,
                                std::vector<std::pair<int32_t, GamepadAxisSnapshot>>& axes_to_zero) {
    for (int32_t kc : d.pressed_keys) {
        keys_to_release.emplace_back(d.desc.android_id, kc);
    }
    d.pressed_keys.clear();
    d.dpad_up = d.dpad_down = d.dpad_left = d.dpad_right = false;
    bool had_nonzero = (d.axes.x != 0.0f || d.axes.y != 0.0f || d.axes.z != 0.0f ||
                        d.axes.rz != 0.0f || d.axes.hat_x != 0.0f || d.axes.hat_y != 0.0f ||
                        d.axes.gas != 0.0f || d.axes.brake != 0.0f);
    d.axes = GamepadAxisSnapshot{};
    if (had_nonzero) {
        axes_to_zero.emplace_back(d.desc.android_id, d.axes);
    }
    (void)cbs;
}

void register_device_info(const GameDevice_DeviceInfo* info, bool online) {
    if (!info) return;
    char* raw_id = nullptr;
    char* raw_name = nullptr;
    char* raw_addr = nullptr;
    int32_t product = 0;
    int32_t version = 0;
    GameDevice_DeviceType dev_type = GameDevice_DeviceType::UNKNOWN;

    OH_GameDevice_DeviceInfo_GetDeviceId(info, &raw_id);
    OH_GameDevice_DeviceInfo_GetName(info, &raw_name);
    OH_GameDevice_DeviceInfo_GetPhysicalAddress(info, &raw_addr);
    OH_GameDevice_DeviceInfo_GetProduct(info, &product);
    OH_GameDevice_DeviceInfo_GetVersion(info, &version);
    OH_GameDevice_DeviceInfo_GetDeviceType(info, &dev_type);

    std::string id_str = take_oh_string(raw_id);
    std::string name_str = take_oh_string(raw_name);
    std::string addr_str = take_oh_string(raw_addr);
    if (id_str.empty()) return;

    if (dev_type != GameDevice_DeviceType::GAME_PAD) {
        GPLOGI("Ignoring non-gamepad HID device: online=%{public}d type=%{public}d id=%{public}s name=%{public}s",
               online ? 1 : 0, static_cast<int>(dev_type), id_str.c_str(), name_str.c_str());
        return;
    }

    GPLOGI("Gamepad device event: online=%{public}d type=%{public}d id=%{public}s name=%{public}s product=%{public}d ver=%{public}d addr=%{public}s",
           online ? 1 : 0, static_cast<int>(dev_type), id_str.c_str(), name_str.c_str(),
           product, version, addr_str.c_str());

    HostCallbacks cbs;
    int32_t notify_id = 0;
    int32_t phys_count = 0;
    bool phys_changed = false;
    std::vector<std::pair<int32_t, int32_t>> release_keys;
    std::vector<std::pair<int32_t, GamepadAxisSnapshot>> zero_axes;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        cbs = g_cbs;
        int32_t prev_phys = count_physical_locked();
        if (online) {
            DeviceState* ds = find_or_create_device_locked(id_str, name_str.c_str(), product, &notify_id);
            if (ds) {
                ds->is_virtual = false;
                if (!name_str.empty()) ds->desc.name = name_str;
                if (product != 0) ds->desc.product_id = product;
                ds->desc.descriptor = addr_str.empty() ? ("ohos-gamepad-" + id_str) : addr_str;
            }
        } else {
            for (auto& d : g_devices) {
                if (!d.is_virtual && d.desc.ohos_id == id_str && d.desc.connected) {
                    emit_release_device_locked(d, cbs, release_keys, zero_axes);
                    d.desc.connected = false;
                    notify_id = d.desc.android_id;
                    break;
                }
            }
        }
        phys_count = count_physical_locked();
        phys_changed = (phys_count != prev_phys);
    }

    for (const auto& kv : release_keys) {
        if (cbs.on_key) cbs.on_key(kv.first, AKEY_ACTION_UP, kv.second);
    }
    for (const auto& ax : zero_axes) {
        if (cbs.on_axis) cbs.on_axis(ax.first, ax.second);
    }
    if (notify_id != 0 && cbs.on_device) {
        cbs.on_device(notify_id, online);
    }
    if (phys_changed && cbs.on_physical_count) {
        cbs.on_physical_count(phys_count);
    }
}

void on_device_changed(const struct GameDevice_DeviceEvent* event) {
    if (!event) return;
    GameDevice_StatusChangedType changed_type = GameDevice_StatusChangedType::OFFLINE;
    OH_GameDevice_DeviceEvent_GetChangedType(event, &changed_type);
    GameDevice_DeviceInfo* info = nullptr;
    if (OH_GameDevice_DeviceEvent_GetDeviceInfo(event, &info) == GAME_CONTROLLER_SUCCESS && info) {
        register_device_info(info, changed_type == GameDevice_StatusChangedType::ONLINE);
        OH_GameDevice_DestroyDeviceInfo(&info);
    }
}

void handle_button_event(const struct GamePad_ButtonEvent* event, int32_t expected_oh_code) {
    if (!event) return;
    char* raw_id = nullptr;
    if (OH_GamePad_ButtonEvent_GetDeviceId(event, &raw_id) != GAME_CONTROLLER_SUCCESS) return;
    std::string dev_id_str = take_oh_string(raw_id);
    if (dev_id_str.empty()) return;

    GamePad_Button_ActionType action = GamePad_Button_ActionType::UP;
    OH_GamePad_ButtonEvent_GetButtonAction(event, &action);
    int32_t oh_code = expected_oh_code;
    OH_GamePad_ButtonEvent_GetButtonCode(event, &oh_code);
    if (oh_code == 0) oh_code = expected_oh_code;

    int32_t android_key = map_oh_button_to_android(oh_code);
    if (android_key == 0) return;

    bool is_down = (action == GamePad_Button_ActionType::DOWN);
    bool should_emit_key = false;
    bool should_emit_axis = false;
    bool trigger_overlay = false;
    int32_t android_dev_id = 0;
    int32_t newly_added_dev_id = 0;
    GamepadAxisSnapshot snap;
    HostCallbacks cbs;

    {
        std::lock_guard<std::mutex> lk(g_mu);
        cbs = g_cbs;
        DeviceState* d = find_or_create_device_locked(dev_id_str, nullptr, 0, &newly_added_dev_id);
        if (!d) return;
        android_dev_id = d->desc.android_id;

        if (is_down) {
            // Drop hardware key-repeat DOWN events so InputSystem does not drop the eventual UP.
            if (d->pressed_keys.count(android_key) != 0) {
                return;
            }
            d->pressed_keys.insert(android_key);
        } else {
            if (d->pressed_keys.count(android_key) == 0) {
                return;
            }
            d->pressed_keys.erase(android_key);
        }

        // Overlay shortcut: LB + RB + Start toggles ArkUI config overlay.
        if (is_down && android_key == AKEYCODE_BUTTON_START &&
            d->pressed_keys.count(AKEYCODE_BUTTON_L1) != 0 &&
            d->pressed_keys.count(AKEYCODE_BUTTON_R1) != 0) {
            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - g_last_combo_time).count() > 350) {
                g_last_combo_time = now;
                trigger_overlay = true;
            }
        }

        if (!trigger_overlay) {
            should_emit_key = true;

            // Keep D-pad HatX/HatY axes synchronized when a controller reports D-pad via digital buttons.
            if (android_key == AKEYCODE_DPAD_UP || android_key == AKEYCODE_DPAD_DOWN ||
                android_key == AKEYCODE_DPAD_LEFT || android_key == AKEYCODE_DPAD_RIGHT) {
                if (android_key == AKEYCODE_DPAD_UP)    d->dpad_up = is_down;
                if (android_key == AKEYCODE_DPAD_DOWN)  d->dpad_down = is_down;
                if (android_key == AKEYCODE_DPAD_LEFT)  d->dpad_left = is_down;
                if (android_key == AKEYCODE_DPAD_RIGHT) d->dpad_right = is_down;
                if (!d->dpad_axis_active) {
                    d->axes.hat_x = (d->dpad_right ? 1.0f : 0.0f) - (d->dpad_left ? 1.0f : 0.0f);
                    d->axes.hat_y = (d->dpad_down ? 1.0f : 0.0f) - (d->dpad_up ? 1.0f : 0.0f);
                    should_emit_axis = true;
                }
            } else if (android_key == AKEYCODE_BUTTON_L2 && !d->analog_lt_active) {
                d->axes.brake = is_down ? 1.0f : 0.0f;
                should_emit_axis = true;
            } else if (android_key == AKEYCODE_BUTTON_R2 && !d->analog_rt_active) {
                d->axes.gas = is_down ? 1.0f : 0.0f;
                should_emit_axis = true;
            }
            snap = d->axes;
        }
    }

    if (newly_added_dev_id != 0 && cbs.on_device) {
        cbs.on_device(newly_added_dev_id, true);
    }
    if (trigger_overlay) {
        GPLOGI("LB+RB+Start combo detected on dev=%{public}d -> toggling overlay", android_dev_id);
        release_all_inputs();
        if (cbs.on_overlay_toggle) cbs.on_overlay_toggle();
        return;
    }
    if (should_emit_axis && cbs.on_axis) {
        cbs.on_axis(android_dev_id, snap);
    }
    if (should_emit_key && cbs.on_key) {
        cbs.on_key(android_dev_id, is_down ? AKEY_ACTION_DOWN : AKEY_ACTION_UP, android_key);
    }
}

void handle_axis_event(const struct GamePad_AxisEvent* event) {
    if (!event) return;
    char* raw_id = nullptr;
    if (OH_GamePad_AxisEvent_GetDeviceId(event, &raw_id) != GAME_CONTROLLER_SUCCESS) return;
    std::string dev_id_str = take_oh_string(raw_id);
    if (dev_id_str.empty()) return;

    GamePad_AxisSourceType src = GamePad_AxisSourceType::LEFT_THUMBSTICK;
    if (OH_GamePad_AxisEvent_GetAxisSourceType(event, &src) != GAME_CONTROLLER_SUCCESS) return;

    HostCallbacks cbs;
    int32_t android_dev_id = 0;
    int32_t newly_added_dev_id = 0;
    GamepadAxisSnapshot snap;
    double v1 = 0.0, v2 = 0.0;

    switch (src) {
        case GamePad_AxisSourceType::LEFT_THUMBSTICK:
            OH_GamePad_AxisEvent_GetXAxisValue(event, &v1);
            OH_GamePad_AxisEvent_GetYAxisValue(event, &v2);
            break;
        case GamePad_AxisSourceType::RIGHT_THUMBSTICK:
            OH_GamePad_AxisEvent_GetZAxisValue(event, &v1);
            OH_GamePad_AxisEvent_GetRZAxisValue(event, &v2);
            break;
        case GamePad_AxisSourceType::DPAD:
            OH_GamePad_AxisEvent_GetHatXAxisValue(event, &v1);
            OH_GamePad_AxisEvent_GetHatYAxisValue(event, &v2);
            break;
        case GamePad_AxisSourceType::LEFT_TRIGGER:
            OH_GamePad_AxisEvent_GetBrakeAxisValue(event, &v1);
            break;
        case GamePad_AxisSourceType::RIGHT_TRIGGER:
            OH_GamePad_AxisEvent_GetGasAxisValue(event, &v1);
            break;
        default:
            return;
    }

    {
        std::lock_guard<std::mutex> lk(g_mu);
        cbs = g_cbs;
        DeviceState* d = find_or_create_device_locked(dev_id_str, nullptr, 0, &newly_added_dev_id);
        if (!d) return;
        android_dev_id = d->desc.android_id;

        uint32_t src_bit = 1u << static_cast<uint32_t>(src);
        if ((g_axis_sample_logged_mask & src_bit) == 0) {
            g_axis_sample_logged_mask |= src_bit;
            GPLOGI("First gamepad axis sample src=%{public}d v1=%{public}.3f v2=%{public}.3f on dev=%{public}d",
                   static_cast<int>(src), v1, v2, android_dev_id);
        }

        switch (src) {
            case GamePad_AxisSourceType::LEFT_THUMBSTICK:
                d->axes.x = static_cast<float>(std::clamp(v1, -1.0, 1.0));
                d->axes.y = static_cast<float>(std::clamp(v2, -1.0, 1.0));
                break;
            case GamePad_AxisSourceType::RIGHT_THUMBSTICK:
                d->axes.z = static_cast<float>(std::clamp(v1, -1.0, 1.0));
                d->axes.rz = static_cast<float>(std::clamp(v2, -1.0, 1.0));
                break;
            case GamePad_AxisSourceType::DPAD:
                d->dpad_axis_active = true;
                d->axes.hat_x = static_cast<float>(std::clamp(v1, -1.0, 1.0));
                d->axes.hat_y = static_cast<float>(std::clamp(v2, -1.0, 1.0));
                break;
            case GamePad_AxisSourceType::LEFT_TRIGGER:
                d->analog_lt_active = true;
                d->axes.brake = static_cast<float>(std::clamp(v1, 0.0, 1.0));
                break;
            case GamePad_AxisSourceType::RIGHT_TRIGGER:
                d->analog_rt_active = true;
                d->axes.gas = static_cast<float>(std::clamp(v1, 0.0, 1.0));
                break;
        }
        snap = d->axes;
    }

    if (newly_added_dev_id != 0 && cbs.on_device) {
        cbs.on_device(newly_added_dev_id, true);
    }
    if (cbs.on_axis) {
        cbs.on_axis(android_dev_id, snap);
    }
}

void cb_btn_l1(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_L1); }
void cb_btn_r1(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_R1); }
void cb_btn_l2(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_L2); }
void cb_btn_r2(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_R2); }
void cb_btn_menu(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_MENU); }
void cb_btn_home(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_HOME); }
void cb_btn_a(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_A); }
void cb_btn_b(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_B); }
void cb_btn_x(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_X); }
void cb_btn_y(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_Y); }
void cb_btn_c(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_C); }
void cb_btn_dpad_l(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_DPAD_LEFT); }
void cb_btn_dpad_r(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_DPAD_RIGHT); }
void cb_btn_dpad_u(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_DPAD_UP); }
void cb_btn_dpad_d(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_DPAD_DOWN); }
void cb_btn_thumbl(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_THUMBL); }
void cb_btn_thumbr(const GamePad_ButtonEvent* e) { handle_button_event(e, OH_BTN_THUMBR); }

void cb_axis(const GamePad_AxisEvent* e) { handle_axis_event(e); }

} // namespace

void init(const HostCallbacks& cbs) {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_cbs = cbs;
        if (g_initialized) return;
        g_initialized = true;
    }

    GameController_ErrorCode ec = OH_GameDevice_RegisterDeviceMonitor(on_device_changed);
    GPLOGI("OH_GameDevice_RegisterDeviceMonitor -> %{public}d", static_cast<int>(ec));

    GameDevice_AllDeviceInfos* all_infos = nullptr;
    ec = OH_GameDevice_GetAllDeviceInfos(&all_infos);
    if (ec == GAME_CONTROLLER_SUCCESS && all_infos) {
        int32_t count = 0;
        OH_GameDevice_AllDeviceInfos_GetCount(all_infos, &count);
        GPLOGI("Initial GameDevice count=%{public}d", count);
        for (int32_t i = 0; i < count; ++i) {
            GameDevice_DeviceInfo* info = nullptr;
            if (OH_GameDevice_AllDeviceInfos_GetDeviceInfo(all_infos, i, &info) == GAME_CONTROLLER_SUCCESS && info) {
                register_device_info(info, true);
                OH_GameDevice_DestroyDeviceInfo(&info);
            }
        }
        OH_GameDevice_DestroyAllDeviceInfos(&all_infos);
    } else {
        GPLOGW("OH_GameDevice_GetAllDeviceInfos returned %{public}d", static_cast<int>(ec));
    }

    auto log_reg = [](const char* name, GameController_ErrorCode r) {
        if (r != GAME_CONTROLLER_SUCCESS) {
            GPLOGW("%{public}s failed: %{public}d", name, static_cast<int>(r));
        }
    };

    log_reg("LeftShoulderBtn", OH_GamePad_LeftShoulder_RegisterButtonInputMonitor(cb_btn_l1));
    log_reg("RightShoulderBtn", OH_GamePad_RightShoulder_RegisterButtonInputMonitor(cb_btn_r1));
    log_reg("LeftTriggerBtn", OH_GamePad_LeftTrigger_RegisterButtonInputMonitor(cb_btn_l2));
    log_reg("RightTriggerBtn", OH_GamePad_RightTrigger_RegisterButtonInputMonitor(cb_btn_r2));
    log_reg("MenuBtn", OH_GamePad_ButtonMenu_RegisterButtonInputMonitor(cb_btn_menu));
    log_reg("HomeBtn", OH_GamePad_ButtonHome_RegisterButtonInputMonitor(cb_btn_home));
    log_reg("ButtonA", OH_GamePad_ButtonA_RegisterButtonInputMonitor(cb_btn_a));
    log_reg("ButtonB", OH_GamePad_ButtonB_RegisterButtonInputMonitor(cb_btn_b));
    log_reg("ButtonX", OH_GamePad_ButtonX_RegisterButtonInputMonitor(cb_btn_x));
    log_reg("ButtonY", OH_GamePad_ButtonY_RegisterButtonInputMonitor(cb_btn_y));
    log_reg("ButtonC", OH_GamePad_ButtonC_RegisterButtonInputMonitor(cb_btn_c));
    log_reg("DpadLeftBtn", OH_GamePad_Dpad_LeftButton_RegisterButtonInputMonitor(cb_btn_dpad_l));
    log_reg("DpadRightBtn", OH_GamePad_Dpad_RightButton_RegisterButtonInputMonitor(cb_btn_dpad_r));
    log_reg("DpadUpBtn", OH_GamePad_Dpad_UpButton_RegisterButtonInputMonitor(cb_btn_dpad_u));
    log_reg("DpadDownBtn", OH_GamePad_Dpad_DownButton_RegisterButtonInputMonitor(cb_btn_dpad_d));
    log_reg("LeftThumbBtn", OH_GamePad_LeftThumbstick_RegisterButtonInputMonitor(cb_btn_thumbl));
    log_reg("RightThumbBtn", OH_GamePad_RightThumbstick_RegisterButtonInputMonitor(cb_btn_thumbr));

    log_reg("LeftTriggerAxis", OH_GamePad_LeftTrigger_RegisterAxisInputMonitor(cb_axis));
    log_reg("RightTriggerAxis", OH_GamePad_RightTrigger_RegisterAxisInputMonitor(cb_axis));
    log_reg("DpadAxis", OH_GamePad_Dpad_RegisterAxisInputMonitor(cb_axis));
    log_reg("LeftThumbAxis", OH_GamePad_LeftThumbstick_RegisterAxisInputMonitor(cb_axis));
    log_reg("RightThumbAxis", OH_GamePad_RightThumbstick_RegisterAxisInputMonitor(cb_axis));

    std::lock_guard<std::mutex> lk(g_mu);
    g_monitors_registered = true;
}

void shutdown() {
    bool was_reg = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        was_reg = g_monitors_registered;
        g_monitors_registered = false;
        g_initialized = false;
    }
    if (!was_reg) return;

    OH_GamePad_LeftShoulder_UnregisterButtonInputMonitor();
    OH_GamePad_RightShoulder_UnregisterButtonInputMonitor();
    OH_GamePad_LeftTrigger_UnregisterButtonInputMonitor();
    OH_GamePad_RightTrigger_UnregisterButtonInputMonitor();
    OH_GamePad_ButtonMenu_UnregisterButtonInputMonitor();
    OH_GamePad_ButtonHome_UnregisterButtonInputMonitor();
    OH_GamePad_ButtonA_UnregisterButtonInputMonitor();
    OH_GamePad_ButtonB_UnregisterButtonInputMonitor();
    OH_GamePad_ButtonX_UnregisterButtonInputMonitor();
    OH_GamePad_ButtonY_UnregisterButtonInputMonitor();
    OH_GamePad_ButtonC_UnregisterButtonInputMonitor();
    OH_GamePad_Dpad_LeftButton_UnregisterButtonInputMonitor();
    OH_GamePad_Dpad_RightButton_UnregisterButtonInputMonitor();
    OH_GamePad_Dpad_UpButton_UnregisterButtonInputMonitor();
    OH_GamePad_Dpad_DownButton_UnregisterButtonInputMonitor();
    OH_GamePad_LeftThumbstick_UnregisterButtonInputMonitor();
    OH_GamePad_RightThumbstick_UnregisterButtonInputMonitor();

    OH_GamePad_LeftTrigger_UnregisterAxisInputMonitor();
    OH_GamePad_RightTrigger_UnregisterAxisInputMonitor();
    OH_GamePad_Dpad_UnregisterAxisInputMonitor();
    OH_GamePad_LeftThumbstick_UnregisterAxisInputMonitor();
    OH_GamePad_RightThumbstick_UnregisterAxisInputMonitor();

    OH_GameDevice_UnregisterDeviceMonitor();
}

void release_all_inputs() {
    HostCallbacks cbs;
    std::vector<std::pair<int32_t, int32_t>> keys_to_release;
    std::vector<std::pair<int32_t, GamepadAxisSnapshot>> axes_to_zero;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        cbs = g_cbs;
        for (auto& d : g_devices) {
            emit_release_device_locked(d, cbs, keys_to_release, axes_to_zero);
        }
    }
    for (const auto& kv : keys_to_release) {
        if (cbs.on_key) cbs.on_key(kv.first, AKEY_ACTION_UP, kv.second);
    }
    for (const auto& ax : axes_to_zero) {
        if (cbs.on_axis) cbs.on_axis(ax.first, ax.second);
    }
}

std::vector<int32_t> get_connected_device_ids() {
    std::lock_guard<std::mutex> lk(g_mu);
    std::vector<int32_t> ids;
    for (const auto& d : g_devices) {
        if (d.desc.connected) ids.push_back(d.desc.android_id);
    }
    return ids;
}

bool get_device_desc(int32_t android_id, GamepadDeviceDesc* out) {
    if (!out) return false;
    std::lock_guard<std::mutex> lk(g_mu);
    for (const auto& d : g_devices) {
        if (d.desc.android_id == android_id) {
            *out = d.desc;
            return true;
        }
    }
    return false;
}

int32_t connected_count() {
    std::lock_guard<std::mutex> lk(g_mu);
    int32_t n = 0;
    for (const auto& d : g_devices) {
        if (d.desc.connected) ++n;
    }
    return n;
}

int32_t physical_connected_count() {
    std::lock_guard<std::mutex> lk(g_mu);
    return count_physical_locked();
}

void set_virtual_gamepad_enabled(bool enabled) {
    HostCallbacks cbs;
    int32_t notify_id = 0;
    std::vector<std::pair<int32_t, int32_t>> release_keys;
    std::vector<std::pair<int32_t, GamepadAxisSnapshot>> zero_axes;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        cbs = g_cbs;
        DeviceState* vdev = nullptr;
        for (auto& d : g_devices) {
            if (d.is_virtual) {
                vdev = &d;
                break;
            }
        }
        if (enabled) {
            if (!vdev) {
                int32_t newly_added = 0;
                vdev = find_or_create_device_locked(
                    kVirtualGamepadOhosId, "HarmonyOS Virtual Gamepad", 0, &newly_added);
                if (vdev) {
                    vdev->is_virtual = true;
                    vdev->desc.descriptor = "ohos-virtual-gamepad";
                    notify_id = newly_added;
                }
            } else if (!vdev->desc.connected) {
                vdev->desc.connected = true;
                notify_id = vdev->desc.android_id;
            }
        } else if (vdev && vdev->desc.connected) {
            emit_release_device_locked(*vdev, cbs, release_keys, zero_axes);
            vdev->desc.connected = false;
            notify_id = vdev->desc.android_id;
        }
    }

    for (const auto& kv : release_keys) {
        if (cbs.on_key) cbs.on_key(kv.first, AKEY_ACTION_UP, kv.second);
    }
    for (const auto& ax : zero_axes) {
        if (cbs.on_axis) cbs.on_axis(ax.first, ax.second);
    }
    if (notify_id != 0 && cbs.on_device) {
        GPLOGI("Virtual touch gamepad %{public}s (android_id=%{public}d)",
               enabled ? "enabled" : "disabled", notify_id);
        cbs.on_device(notify_id, enabled);
    }
}

bool is_virtual_gamepad_enabled() {
    std::lock_guard<std::mutex> lk(g_mu);
    for (const auto& d : g_devices) {
        if (d.is_virtual) return d.desc.connected;
    }
    return false;
}

void virtual_gamepad_button(int32_t android_keycode, bool down) {
    if (android_keycode <= 0) return;
    HostCallbacks cbs;
    int32_t dev_id = 0;
    bool emit_key = false;
    bool emit_axis = false;
    GamepadAxisSnapshot snap;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        cbs = g_cbs;
        DeviceState* vdev = nullptr;
        for (auto& d : g_devices) {
            if (d.is_virtual && d.desc.connected) {
                vdev = &d;
                break;
            }
        }
        if (!vdev) return;
        dev_id = vdev->desc.android_id;

        if (down) {
            if (vdev->pressed_keys.count(android_keycode) != 0) return;
            vdev->pressed_keys.insert(android_keycode);
        } else {
            if (vdev->pressed_keys.count(android_keycode) == 0) return;
            vdev->pressed_keys.erase(android_keycode);
        }
        emit_key = true;

        if (android_keycode == AKEYCODE_DPAD_UP || android_keycode == AKEYCODE_DPAD_DOWN ||
            android_keycode == AKEYCODE_DPAD_LEFT || android_keycode == AKEYCODE_DPAD_RIGHT) {
            if (android_keycode == AKEYCODE_DPAD_UP)    vdev->dpad_up = down;
            if (android_keycode == AKEYCODE_DPAD_DOWN)  vdev->dpad_down = down;
            if (android_keycode == AKEYCODE_DPAD_LEFT)  vdev->dpad_left = down;
            if (android_keycode == AKEYCODE_DPAD_RIGHT) vdev->dpad_right = down;
            vdev->axes.hat_x = (vdev->dpad_right ? 1.0f : 0.0f) - (vdev->dpad_left ? 1.0f : 0.0f);
            vdev->axes.hat_y = (vdev->dpad_down ? 1.0f : 0.0f) - (vdev->dpad_up ? 1.0f : 0.0f);
            emit_axis = true;
        } else if (android_keycode == AKEYCODE_BUTTON_L2) {
            vdev->axes.brake = down ? 1.0f : 0.0f;
            emit_axis = true;
        } else if (android_keycode == AKEYCODE_BUTTON_R2) {
            vdev->axes.gas = down ? 1.0f : 0.0f;
            emit_axis = true;
        }
        snap = vdev->axes;
    }

    if (emit_axis && cbs.on_axis) {
        cbs.on_axis(dev_id, snap);
    }
    if (emit_key && cbs.on_key) {
        cbs.on_key(dev_id, down ? AKEY_ACTION_DOWN : AKEY_ACTION_UP, android_keycode);
    }
}

void virtual_gamepad_stick(int32_t stick_id, float x, float y) {
    float cx = std::clamp(x, -1.0f, 1.0f);
    float cy = std::clamp(y, -1.0f, 1.0f);
    HostCallbacks cbs;
    int32_t dev_id = 0;
    GamepadAxisSnapshot snap;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        cbs = g_cbs;
        DeviceState* vdev = nullptr;
        for (auto& d : g_devices) {
            if (d.is_virtual && d.desc.connected) {
                vdev = &d;
                break;
            }
        }
        if (!vdev) return;
        dev_id = vdev->desc.android_id;
        if (stick_id == 0) {
            if (vdev->axes.x != cx || vdev->axes.y != cy) {
                vdev->axes.x = cx;
                vdev->axes.y = cy;
                changed = true;
            }
        } else if (stick_id == 1) {
            if (vdev->axes.z != cx || vdev->axes.rz != cy) {
                vdev->axes.z = cx;
                vdev->axes.rz = cy;
                changed = true;
            }
        }
        snap = vdev->axes;
    }
    if (changed && cbs.on_axis) {
        cbs.on_axis(dev_id, snap);
    }
}

void virtual_gamepad_dpad(float hat_x, float hat_y) {
    float hx = std::clamp(hat_x, -1.0f, 1.0f);
    float hy = std::clamp(hat_y, -1.0f, 1.0f);
    bool new_left = (hx < -0.5f);
    bool new_right = (hx > 0.5f);
    bool new_up = (hy < -0.5f);
    bool new_down = (hy > 0.5f);

    HostCallbacks cbs;
    int32_t dev_id = 0;
    GamepadAxisSnapshot snap;
    bool axis_changed = false;
    std::vector<std::pair<int32_t, bool>> key_transitions;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        cbs = g_cbs;
        DeviceState* vdev = nullptr;
        for (auto& d : g_devices) {
            if (d.is_virtual && d.desc.connected) {
                vdev = &d;
                break;
            }
        }
        if (!vdev) return;
        dev_id = vdev->desc.android_id;

        auto sync_dir = [&](int32_t kc, bool& cur, bool next) {
            if (cur == next) return;
            cur = next;
            if (next) {
                if (vdev->pressed_keys.insert(kc).second) {
                    key_transitions.emplace_back(kc, true);
                }
            } else {
                if (vdev->pressed_keys.erase(kc) > 0) {
                    key_transitions.emplace_back(kc, false);
                }
            }
        };
        sync_dir(AKEYCODE_DPAD_LEFT, vdev->dpad_left, new_left);
        sync_dir(AKEYCODE_DPAD_RIGHT, vdev->dpad_right, new_right);
        sync_dir(AKEYCODE_DPAD_UP, vdev->dpad_up, new_up);
        sync_dir(AKEYCODE_DPAD_DOWN, vdev->dpad_down, new_down);

        if (vdev->axes.hat_x != hx || vdev->axes.hat_y != hy) {
            vdev->axes.hat_x = hx;
            vdev->axes.hat_y = hy;
            axis_changed = true;
        }
        snap = vdev->axes;
    }

    if (axis_changed && cbs.on_axis) {
        cbs.on_axis(dev_id, snap);
    }
    if (cbs.on_key) {
        for (const auto& kt : key_transitions) {
            cbs.on_key(dev_id, kt.second ? AKEY_ACTION_DOWN : AKEY_ACTION_UP, kt.first);
        }
    }
}

void release_virtual_gamepad_inputs() {
    HostCallbacks cbs;
    std::vector<std::pair<int32_t, int32_t>> keys_to_release;
    std::vector<std::pair<int32_t, GamepadAxisSnapshot>> axes_to_zero;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        cbs = g_cbs;
        for (auto& d : g_devices) {
            if (d.is_virtual) {
                emit_release_device_locked(d, cbs, keys_to_release, axes_to_zero);
                break;
            }
        }
    }
    for (const auto& kv : keys_to_release) {
        if (cbs.on_key) cbs.on_key(kv.first, AKEY_ACTION_UP, kv.second);
    }
    for (const auto& ax : axes_to_zero) {
        if (cbs.on_axis) cbs.on_axis(ax.first, ax.second);
    }
}

} // namespace ohos_gamepad
