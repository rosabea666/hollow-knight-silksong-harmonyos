#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace unity_host {

void set_sandbox_paths(const std::string& resource_dir, const std::string& files_dir);
void set_asset_pack_dirs(const std::vector<std::string>& pack_dirs);
void on_touch_event(int32_t action, int32_t pointer_id, float x, float y, int64_t timestamp_ns);
void on_mouse_event(int32_t action, int32_t button, float x, float y, int64_t timestamp_ns);
void on_mouse_scroll(float x, float y, float hscroll, float vscroll, int64_t timestamp_ns);
void on_key_event(int32_t action, int32_t key_code, int32_t repeat_count = 0, int32_t meta_state = 0);
void on_gamepad_key(int32_t dev_id, int32_t action, int32_t android_keycode);
void on_gamepad_axis(int32_t dev_id, float x, float y, float z, float rz,
                     float hat_x, float hat_y, float gas, float brake);
void on_gamepad_device_changed(int32_t dev_id, bool added);
void on_window_focus(bool focused);
void set_overlay_open(bool open);
void set_display_refresh_rate(float hz);
void set_fps_cap(int32_t fps);
void set_cursor_visible_cb(void (*cb)(bool visible));
void set_quit_cb(void (*cb)());
void on_surface_created(void* oh_native_window, int32_t width, int32_t height);
void on_surface_changed(void* oh_native_window, int32_t width, int32_t height);
void on_surface_destroyed();
void on_pause();
void on_resume();
std::string get_status_summary();
std::string get_status_json();

}  // namespace unity_host
