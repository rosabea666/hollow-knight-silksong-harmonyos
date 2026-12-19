/*
 * Minimal Android NDK ARM64 test shared library (compiled with ANDROID_NDK_HOME
 * aarch64-linux-android33-clang++ + static libc++, then relinked via
 * builder/patchelf_relink.py to libb.so).
 *
 * Verifies real cross-ABI execution on HarmonyOS 7:
 *   - Bionic __errno() -> musl __errno_location()
 *   - __android_log_print() -> HarmonyOS hilog
 *   - __system_property_get() -> fake Android prop shim
 *   - Android NDK static libc++ (std::string + math)
 */

#include <android/log.h>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <string>
#include <sys/system_properties.h>

extern "C" __attribute__((visibility("default")))
int android_smoke_run(char* out_buf, int out_cap) {
    errno = ENOENT;
    int err_val = errno;

    char sdk_buf[PROP_VALUE_MAX] = {0};
    int prop_len = __system_property_get("ro.build.version.sdk", sdk_buf);

    std::string msg = "AndroidNDK_ARM64_OK";
    double val = std::sqrt(144.0);

    __android_log_print(ANDROID_LOG_INFO, "SilksongProbe",
                        "android_smoke_run: %s errno=%d prop_sdk=%s(len=%d) sqrt=%.1f",
                        msg.c_str(), err_val, sdk_buf, prop_len, val);

    if (out_buf && out_cap > 0) {
        snprintf(out_buf, (size_t)out_cap,
                 "%s|errno=%d|sdk=%s|sqrt=%.1f",
                 msg.c_str(), err_val, sdk_buf, val);
    }
    return (err_val == ENOENT && prop_len > 0 && val == 12.0) ? 42 : -1;
}
