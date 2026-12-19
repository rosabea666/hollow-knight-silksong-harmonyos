#ifndef OHOS_GAMEPAD_H
#define OHOS_GAMEPAD_H

#include <cstdint>
#include <string>
#include <vector>

namespace ohos_gamepad {

struct GamepadAxisSnapshot {
    float x = 0.0f;      // AndroidAxis::X (0)
    float y = 0.0f;      // AndroidAxis::Y (1)
    float z = 0.0f;      // AndroidAxis::Z (11)
    float rz = 0.0f;     // AndroidAxis::Rz (14)
    float hat_x = 0.0f;  // AndroidAxis::HatX (15)
    float hat_y = 0.0f;  // AndroidAxis::HatY (16)
    float gas = 0.0f;    // AndroidAxis::Gas (22) - Right Trigger
    float brake = 0.0f;  // AndroidAxis::Brake (23) - Left Trigger
};

struct GamepadDeviceDesc {
    int32_t android_id = 0; // >= 4
    std::string ohos_id;
    std::string name;
    std::string descriptor;
    int32_t vendor_id = 0;
    int32_t product_id = 0;
    bool connected = false;
};

using OverlayToggleCallback = void (*)();
using KeyEventCallback = void (*)(int32_t dev_id, int32_t action, int32_t android_keycode);
using AxisEventCallback = void (*)(int32_t dev_id, const GamepadAxisSnapshot& snapshot);
using DeviceChangeCallback = void (*)(int32_t dev_id, bool added);

struct HostCallbacks {
    KeyEventCallback on_key = nullptr;
    AxisEventCallback on_axis = nullptr;
    DeviceChangeCallback on_device = nullptr;
    OverlayToggleCallback on_overlay_toggle = nullptr;
};

// Initializes GameControllerKit monitors and scans currently connected controllers.
// Safe to call multiple times; subsequent calls update callbacks only.
void init(const HostCallbacks& cbs);
void shutdown();

// Synthesizes key-up and zeroed axes for any pressed buttons/sticks (e.g. on blur/pause/overlay).
void release_all_inputs();

// Queries currently registered (connected) gamepad devices.
std::vector<int32_t> get_connected_device_ids();
bool get_device_desc(int32_t android_id, GamepadDeviceDesc* out);
int32_t connected_count();

} // namespace ohos_gamepad

#endif // OHOS_GAMEPAD_H
