cmake_minimum_required(VERSION 3.16.0)
project(silksong_native_shim C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

# 1. libb.so: Bionic libc + liblog + ABI-safe sem/sig/FILE + dlopen + VFS pack redirector
add_library(b SHARED
    bionic_compat/bionic_libc_shim.c
    bionic_compat/vfs_pack_redirect.c
)
set_target_properties(b PROPERTIES OUTPUT_NAME "b")
target_link_libraries(b PRIVATE hilog_ndk.z deviceinfo_ndk.z)

# 2. libohand.so: Android NDK (ANativeWindow/ALooper/MediaNDK) + Vulkan WSI bridge
add_library(ohand SHARED
    bionic_compat/native_window_shim.cpp
    bionic_compat/ohos_media_bridge.cpp
)
set_target_properties(ohand PROPERTIES OUTPUT_NAME "ohand")
target_link_libraries(ohand PRIVATE
    native_window
    native_media_avsource
    native_media_avdemuxer
    native_media_codecbase
    native_media_core
    native_media_vdec
    native_media_adec
    native_media_acodec
    hilog_ndk.z
)

# 3. libohos_bridge.so: HarmonyOS NAPI / XComponent / Unity 6 Route B JNI Host
add_library(ohos_bridge SHARED
    common/ohos_bridge.cpp
    common/ohos_gamepad.cpp
    common/ohos_log_redirect.c
    bionic_compat/android_jni_host.cpp
)
target_link_libraries(ohos_bridge PRIVATE
    ohand
    ace_napi.z
    ace_ndk.z
    native_window
    ohgame_controller.z
    ohinput
    deviceinfo_ndk.z
    hilog_ndk.z
)

# 4. libsteam_api.so: Offline Steamworks.NET P/Invoke stub
add_library(steam_api SHARED
    common/steam_api_shim.c
)
set_target_properties(steam_api PROPERTIES OUTPUT_NAME "steam_api")
target_link_libraries(steam_api PRIVATE hilog_ndk.z)

# 5. libohaudio_shim.so: HarmonyOS OHAudio -> Android AAudio bridge (dlopen("libaaudio.so"))
add_library(ohaudio_shim SHARED
    bionic_compat/ohaudio_shim.c
)
set_target_properties(ohaudio_shim PROPERTIES OUTPUT_NAME "ohaudio_shim")
target_link_libraries(ohaudio_shim PRIVATE
    ohaudio
    hilog_ndk.z
)
