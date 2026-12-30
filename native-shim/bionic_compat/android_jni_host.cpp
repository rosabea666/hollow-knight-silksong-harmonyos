/*
 * Route B Minimal JavaVM / JNIEnv Host & Unity 6 Lifecycle Driver.
 *
 * Hosts original Unity 6000.0.61f1 Android ARM64 `libunity.so` + `libil2cpp.so`
 * on HarmonyOS 7 without ART/JVM, bridging UnityPlayer JNI callbacks directly
 * to HarmonyOS XComponent (OHNativeWindow) and sandbox directories.
 */

#include "android_jni_host.h"
#include "mini_jni.h"
#include "ohos_input_map.hpp"
#include "shared_prefs_store.hpp"
#include "../common/ohos_gamepad.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <dlfcn.h>
#include <memory>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <deviceinfo.h>
#include <hilog/log.h>

#define JNI_LOG_DOMAIN 0xD001100
#define JLOGI(fmt, ...) OH_LOG_Print(LOG_APP, LOG_INFO, JNI_LOG_DOMAIN, "AndroidJNI", fmt, ##__VA_ARGS__)
#define JLOGW(fmt, ...) OH_LOG_Print(LOG_APP, LOG_WARN, JNI_LOG_DOMAIN, "AndroidJNI", fmt, ##__VA_ARGS__)
#define JLOGE(fmt, ...) OH_LOG_Print(LOG_APP, LOG_ERROR, JNI_LOG_DOMAIN, "AndroidJNI", fmt, ##__VA_ARGS__)

extern "C" {
typedef void* (*surface_unwrap_fn)(void* env, void* jobject_surface);
void ohand_register_surface_unwrapper(surface_unwrap_fn fn);
void ohand_get_buffer_size(int32_t* w, int32_t* h);
void* ALooper_prepare(int opts);
}

namespace {

/* --------------------------------------------------------------------------
 * Object & Metadata Model
 * -------------------------------------------------------------------------- */
enum class ObjKind {
    ClassObj,
    InstanceObj,
    StringObj,
    ArrayObj,
    DirectBufferObj,
};

struct FakeObject {
    uint32_t magic{0x4A4F424A}; /* "JOBJ" */
    bool immortal{false};
    std::atomic<int32_t> ref_count{1};
    ObjKind kind{ObjKind::InstanceObj};
    std::string class_name;
    std::string str_value;
    std::vector<uint16_t> utf16_value;
    void* native_ptr{nullptr};
    jlong capacity{0};
    std::vector<uint8_t> raw_array;
    std::vector<FakeObject*> obj_array;
    jsize array_len{0};
    std::unordered_map<std::string, int64_t> int_fields;
    std::unordered_map<std::string, double> float_fields;
    std::unordered_map<std::string, FakeObject*> obj_fields;
};

struct MethodKey {
    std::string cls;
    std::string name;
    std::string sig;
    bool is_static{false};
};

struct FieldKey {
    std::string cls;
    std::string name;
    std::string sig;
    bool is_static{false};
};

static std::mutex g_jni_mu;
static std::unordered_map<std::string, FakeObject*> g_classes;
static std::unordered_map<std::string, MethodKey*> g_methods;
static std::unordered_map<std::string, FieldKey*> g_fields;
static std::unordered_map<std::string, void*> g_native_funcs;
static std::vector<FakeObject*> g_owned_objs;

static std::string g_resource_dir;
static std::string g_files_dir;
static std::string g_data_apk_path;
static std::atomic<int32_t> g_win_w{2090};
static std::atomic<int32_t> g_win_h{1324};

static FakeObject* g_context_obj = nullptr;
static FakeObject* g_unity_player_obj = nullptr;
static FakeObject* g_classloader_obj = nullptr;
static FakeObject* g_assets_obj = nullptr;
static FakeObject* g_resources_obj = nullptr;
static FakeObject* g_window_mgr_obj = nullptr;
static FakeObject* g_display_obj = nullptr;
static FakeObject* g_window_obj = nullptr;
static FakeObject* g_decor_view_obj = nullptr;
static FakeObject* g_pkg_mgr_obj = nullptr;
static FakeObject* g_app_info_obj = nullptr;
static FakeObject* g_audio_mgr_obj = nullptr;
static FakeObject* g_act_mgr_obj = nullptr;
static FakeObject* g_locale_obj = nullptr;
static FakeObject* g_surface_obj = nullptr;
static FakeObject* g_choreographer_obj = nullptr;
static std::atomic<float> g_display_refresh_hz{120.0f};
static std::atomic<int32_t> g_fps_cap_target{-1};
static FakeObject* g_input_mgr_obj = nullptr;

static std::mutex g_prefs_map_mu;
static std::unordered_map<std::string, std::unique_ptr<unity_host::SharedPrefsStore>> g_prefs_stores;

static JavaVM g_java_vm;
static JNIEnv g_jni_env;

struct HandlerQueue {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<std::pair<FakeObject*, FakeObject*>> items; /* (callback_proxy, message_or_null) */
    bool started{false};
};

static void* find_registered_native(const std::string& method_name);
static FakeObject* get_or_create_class(const std::string& raw_name);
static FakeObject* make_obj(ObjKind kind, const std::string& cls_name);
static FakeObject* make_immortal_obj(ObjKind kind, const std::string& cls_name);
static FakeObject* retain_obj(FakeObject* o);
static FakeObject* new_local_ref_internal(FakeObject* o);
static void release_obj(FakeObject* o);
static MethodKey* intern_method(jclass clazz, const char* name, const char* sig, bool is_static);

static jobject invoke_jni_bridge_proxy(FakeObject* proxy, const std::string& iface_override,
                                       const std::string& method_name,
                                       const std::string& method_sig,
                                       const std::vector<FakeObject*>& args) {
    if (!proxy) return nullptr;
    auto it = proxy->int_fields.find("nativePtr");
    if (it == proxy->int_fields.end() || it->second == 0) return nullptr;
    typedef jobject (*jnibridge_invoke_fn)(JNIEnv*, jclass, jlong, jclass, jobject, jobjectArray);
    auto fn = reinterpret_cast<jnibridge_invoke_fn>(find_registered_native("invoke"));
    if (!fn) return nullptr;

    jclass bridge_cls = get_or_create_class("bitter/jnibridge/JNIBridge");
    std::string iface_name = !iface_override.empty() ? iface_override
                             : (proxy->str_value.empty() ? proxy->class_name : proxy->str_value);
    jclass iface_cls = get_or_create_class(iface_name);
    MethodKey* mk = intern_method(iface_cls, method_name.c_str(), method_sig.c_str(), false);

    FakeObject* method_obj = nullptr;
    FakeObject* arr_obj = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        method_obj = make_obj(ObjKind::InstanceObj, "java/lang/reflect/Method");
        method_obj->str_value = method_name;
        method_obj->native_ptr = mk;
        arr_obj = make_obj(ObjKind::ArrayObj, "[Ljava/lang/Object;");
        arr_obj->array_len = static_cast<jsize>(args.size());
        arr_obj->obj_array = args;
        for (FakeObject* a : arr_obj->obj_array) retain_obj(a);
    }
    static std::atomic<int> s_inv_log{0};
    if (s_inv_log.fetch_add(1) < 6) {
        JLOGI("JNIBridge.invoke -> %{public}s.%{public}s%{public}s (ptr=0x%{public}llx mid=%{public}p)",
              iface_name.c_str(), method_name.c_str(), method_sig.c_str(),
              (unsigned long long)it->second, (void*)mk);
    }
    jobject ret = fn(&g_jni_env, bridge_cls, static_cast<jlong>(it->second), iface_cls, method_obj, arr_obj);
    release_obj(arr_obj);
    release_obj(method_obj);
    return ret;
}

static void start_handler_queue_thread(HandlerQueue* q, const std::string& name) {
    std::lock_guard<std::mutex> lk(q->mu);
    if (q->started) return;
    q->started = true;
    std::thread([q, name]() {
        ALooper_prepare(0);
        JLOGI("HandlerThread '%{public}s' worker started", name.c_str());
        for (;;) {
            std::pair<FakeObject*, FakeObject*> job{nullptr, nullptr};
            {
                std::unique_lock<std::mutex> ulk(q->mu);
                q->cv.wait(ulk, [q]() { return !q->items.empty(); });
                job = q->items.front();
                q->items.pop_front();
            }
            if (job.first) {
                if (job.second) {
                    invoke_jni_bridge_proxy(job.first, "android/os/Handler$Callback",
                                            "handleMessage", "(Landroid/os/Message;)Z", {job.second});
                } else {
                    invoke_jni_bridge_proxy(job.first, "java/lang/Runnable", "run", "()V", {});
                }
            }
        }
    }).detach();
}

static thread_local std::vector<std::vector<FakeObject*>> tls_local_frames;
static std::atomic<int64_t> g_live_ephemeral_objs{0};

static FakeObject* retain_obj(FakeObject* o) {
    if (o && o->magic == 0x4A4F424A && !o->immortal) {
        o->ref_count.fetch_add(1, std::memory_order_relaxed);
    }
    return o;
}

static FakeObject* new_local_ref_internal(FakeObject* o) {
    if (!o || o->magic != 0x4A4F424A || o->immortal) return o;
    o->ref_count.fetch_add(1, std::memory_order_relaxed);
    if (!tls_local_frames.empty()) {
        tls_local_frames.back().push_back(o);
    }
    return o;
}

static void release_obj(FakeObject* o) {
    if (!o || o->magic != 0x4A4F424A || o->immortal) return;
    if (o->ref_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        o->magic = 0xDEADBEEF;
        for (FakeObject* child : o->obj_array) {
            release_obj(child);
        }
        for (auto& kv : o->obj_fields) {
            release_obj(kv.second);
        }
        g_live_ephemeral_objs.fetch_sub(1, std::memory_order_relaxed);
        delete o;
    }
}

static FakeObject* make_immortal_obj(ObjKind kind, const std::string& cls_name) {
    auto* o = new FakeObject();
    o->immortal = true;
    o->kind = kind;
    o->class_name = cls_name;
    g_owned_objs.push_back(o);
    return o;
}

static FakeObject* make_obj(ObjKind kind, const std::string& cls_name) {
    auto* o = new FakeObject();
    o->immortal = false;
    o->kind = kind;
    o->class_name = cls_name;
    g_live_ephemeral_objs.fetch_add(1, std::memory_order_relaxed);
    if (!tls_local_frames.empty()) {
        tls_local_frames.back().push_back(o);
    }
    return o;
}

static FakeObject* get_or_create_class(const std::string& raw_name) {
    std::string name = raw_name;
    for (char& c : name) {
        if (c == '.') c = '/';
    }
    std::lock_guard<std::mutex> lk(g_jni_mu);
    auto it = g_classes.find(name);
    if (it != g_classes.end()) return it->second;
    auto* cls = make_immortal_obj(ObjKind::ClassObj, name);
    g_classes[name] = cls;
    return cls;
}

static void utf16_to_utf8(const uint16_t* data, size_t len, std::string& out) {
    out.clear();
    if (!data || len == 0) return;
    out.reserve(len);
    for (size_t i = 0; i < len; ++i) {
        uint32_t cp = data[i];
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
}

static FakeObject* make_jstring(const std::string& s) {
    std::lock_guard<std::mutex> lk(g_jni_mu);
    auto* o = make_obj(ObjKind::StringObj, "java/lang/String");
    o->str_value = s;
    o->utf16_value.reserve(s.size());
    for (unsigned char c : s) {
        o->utf16_value.push_back(static_cast<uint16_t>(c));
    }
    return o;
}

static FakeObject* make_file_obj(const std::string& path) {
    std::lock_guard<std::mutex> lk(g_jni_mu);
    auto* o = make_obj(ObjKind::InstanceObj, "java/io/File");
    o->str_value = path;
    return o;
}

static MethodKey* intern_method(jclass clazz, const char* name, const char* sig, bool is_static) {
    std::string cls = clazz ? reinterpret_cast<FakeObject*>(clazz)->class_name : "<null>";
    std::string n = name ? name : "";
    std::string s = sig ? sig : "";
    std::string k = (is_static ? "S:" : "I:") + cls + "." + n + s;
    std::lock_guard<std::mutex> lk(g_jni_mu);
    auto it = g_methods.find(k);
    if (it != g_methods.end()) return it->second;
    auto* mk = new MethodKey{cls, n, s, is_static};
    g_methods[k] = mk;
    return mk;
}

static FieldKey* intern_field(jclass clazz, const char* name, const char* sig, bool is_static) {
    std::string cls = clazz ? reinterpret_cast<FakeObject*>(clazz)->class_name : "<null>";
    std::string n = name ? name : "";
    std::string s = sig ? sig : "";
    std::string k = (is_static ? "SF:" : "IF:") + cls + "." + n + ":" + s;
    std::lock_guard<std::mutex> lk(g_jni_mu);
    auto it = g_fields.find(k);
    if (it != g_fields.end()) return it->second;
    auto* fk = new FieldKey{cls, n, s, is_static};
    g_fields[k] = fk;
    return fk;
}

static void* surface_unwrapper(void* env, void* surf) {
    (void)env;
    if (!surf) return nullptr;
    auto* o = reinterpret_cast<FakeObject*>(surf);
    if (o->magic == 0x4A4F424A && o->native_ptr != nullptr) {
        return o->native_ptr;
    }
    return surf;
}

static std::string extract_first_str_arg(const std::string& sig, va_list ap) {
    if (sig.rfind("(Ljava/lang/String;", 0) == 0 || sig.rfind("(Ljava/lang/CharSequence;", 0) == 0) {
        va_list cp;
        va_copy(cp, ap);
        jobject arg0 = va_arg(cp, jobject);
        va_end(cp);
        if (arg0) {
            auto* s = reinterpret_cast<FakeObject*>(arg0);
            if (s->magic == 0x4A4F424A) return s->str_value;
        }
    }
    return "";
}

static jobject extract_first_obj_arg(const std::string& sig, va_list ap) {
    if (sig.size() >= 2 && sig[0] == '(' && (sig[1] == 'L' || sig[1] == '[')) {
        va_list cp;
        va_copy(cp, ap);
        jobject arg0 = va_arg(cp, jobject);
        va_end(cp);
        return arg0;
    }
    return nullptr;
}

struct JniCallArgs {
    std::string s0;
    std::string s1;
    std::string s2;
    jobject o0{nullptr};
    jobject o1{nullptr};
    jobject o2{nullptr};
    jint i0{0};
    jint i1{0};
    jlong j0{0};
    jlong j1{0};
    double f1{0.0};
    bool z1{false};
    bool z3{false};
};

static std::string read_fake_str(jobject obj) {
    if (!obj) return "";
    auto* fo = reinterpret_cast<FakeObject*>(obj);
    return (fo->magic == 0x4A4F424A) ? fo->str_value : "";
}

static JniCallArgs extract_call_args_v(const std::string& sig, va_list ap) {
    JniCallArgs out;
    if (sig.empty() || sig[0] != '(') return out;
    va_list cp;
    va_copy(cp, ap);
    size_t pos = 1;
    int idx = 0;
    while (pos < sig.size() && sig[pos] != ')' && idx < 4) {
        char t = sig[pos];
        if (t == '[') {
            while (pos < sig.size() && sig[pos] == '[') ++pos;
            if (pos < sig.size() && sig[pos] == 'L') {
                size_t semi = sig.find(';', pos);
                pos = (semi == std::string::npos) ? sig.size() : semi + 1;
            } else if (pos < sig.size()) {
                ++pos;
            }
            jobject o = va_arg(cp, jobject);
            if (idx == 0) { out.o0 = o; out.s0 = read_fake_str(o); }
            else if (idx == 1) { out.o1 = o; out.s1 = read_fake_str(o); }
            else if (idx == 2) { out.o2 = o; out.s2 = read_fake_str(o); }
        } else if (t == 'L') {
            size_t semi = sig.find(';', pos);
            pos = (semi == std::string::npos) ? sig.size() : semi + 1;
            jobject o = va_arg(cp, jobject);
            if (idx == 0) { out.o0 = o; out.s0 = read_fake_str(o); }
            else if (idx == 1) { out.o1 = o; out.s1 = read_fake_str(o); }
            else if (idx == 2) { out.o2 = o; out.s2 = read_fake_str(o); }
        } else if (t == 'J') {
            ++pos;
            jlong v = va_arg(cp, jlong);
            if (idx == 0) out.j0 = v;
            else if (idx == 1) out.j1 = v;
        } else if (t == 'F' || t == 'D') {
            ++pos;
            double v = va_arg(cp, double);
            if (idx == 1) out.f1 = v;
        } else if (t == 'Z') {
            ++pos;
            int v = va_arg(cp, int);
            if (idx == 0) out.i0 = v ? 1 : 0;
            else if (idx == 1) { out.z1 = (v != 0); out.i1 = v ? 1 : 0; }
            else if (idx == 3) { out.z3 = (v != 0); }
        } else {
            ++pos;
            jint v = va_arg(cp, jint);
            if (idx == 0) { out.i0 = v; out.j0 = v; }
            else if (idx == 1) out.i1 = v;
        }
        ++idx;
    }
    va_end(cp);
    return out;
}

static JniCallArgs extract_call_args_a(const std::string& sig, const jvalue* args) {
    JniCallArgs out;
    if (!args || sig.empty() || sig[0] != '(') return out;
    size_t pos = 1;
    int idx = 0;
    while (pos < sig.size() && sig[pos] != ')' && idx < 4) {
        char t = sig[pos];
        if (t == '[' || t == 'L') {
            if (t == '[') while (pos < sig.size() && sig[pos] == '[') ++pos;
            if (pos < sig.size() && sig[pos] == 'L') {
                size_t semi = sig.find(';', pos);
                pos = (semi == std::string::npos) ? sig.size() : semi + 1;
            } else if (pos < sig.size()) {
                ++pos;
            }
            jobject o = args[idx].l;
            if (idx == 0) { out.o0 = o; out.s0 = read_fake_str(o); }
            else if (idx == 1) { out.o1 = o; out.s1 = read_fake_str(o); }
            else if (idx == 2) { out.o2 = o; out.s2 = read_fake_str(o); }
        } else if (t == 'J') {
            ++pos;
            if (idx == 0) out.j0 = args[idx].j;
            else if (idx == 1) out.j1 = args[idx].j;
        } else if (t == 'F') {
            ++pos;
            if (idx == 1) out.f1 = static_cast<double>(args[idx].f);
        } else if (t == 'D') {
            ++pos;
            if (idx == 1) out.f1 = args[idx].d;
        } else if (t == 'Z') {
            ++pos;
            bool z = (args[idx].z != JNI_FALSE);
            if (idx == 0) out.i0 = z ? 1 : 0;
            else if (idx == 1) { out.z1 = z; out.i1 = z ? 1 : 0; }
            else if (idx == 3) { out.z3 = z; }
        } else {
            jint v = (t == 'B') ? args[idx].b : (t == 'C') ? args[idx].c : (t == 'S') ? args[idx].s : args[idx].i;
            ++pos;
            if (idx == 0) { out.i0 = v; out.j0 = v; }
            else if (idx == 1) out.i1 = v;
        }
        ++idx;
    }
    return out;
}

static unity_host::SharedPrefsStore* get_prefs_store(const std::string& raw_name) {
    std::string name = unity_host::SharedPrefsStore::sanitize(raw_name);
    std::lock_guard<std::mutex> lk(g_prefs_map_mu);
    auto& ptr = g_prefs_stores[name];
    if (!ptr) {
        ptr = std::make_unique<unity_host::SharedPrefsStore>();
        ptr->name = name;
    }
    {
        std::lock_guard<std::mutex> slk(ptr->mu);
        ptr->ensure_loaded(g_files_dir);
    }
    return ptr.get();
}

static FakeObject* box_pref_value(const unity_host::PrefValue& pv) {
    using K = unity_host::PrefValue::Kind;
    switch (pv.kind) {
        case K::Int: {
            std::lock_guard<std::mutex> lk(g_jni_mu);
            auto* o = make_obj(ObjKind::InstanceObj, "java/lang/Integer");
            o->int_fields["value"] = pv.i;
            return o;
        }
        case K::Long: {
            std::lock_guard<std::mutex> lk(g_jni_mu);
            auto* o = make_obj(ObjKind::InstanceObj, "java/lang/Long");
            o->int_fields["value"] = pv.i;
            return o;
        }
        case K::Float: {
            std::lock_guard<std::mutex> lk(g_jni_mu);
            auto* o = make_obj(ObjKind::InstanceObj, "java/lang/Float");
            o->float_fields["value"] = pv.f;
            return o;
        }
        case K::Bool: {
            std::lock_guard<std::mutex> lk(g_jni_mu);
            auto* o = make_obj(ObjKind::InstanceObj, "java/lang/Boolean");
            o->int_fields["value"] = pv.i;
            return o;
        }
        case K::String:
        default:
            return make_jstring(pv.s);
    }
}

static FakeObject* make_motion_range_locked(int32_t axis, int32_t source, float min_v, float max_v, float flat) {
    auto* mr = make_obj(ObjKind::InstanceObj, "android/view/InputDevice$MotionRange");
    mr->int_fields["axis"] = axis;
    mr->int_fields["source"] = source;
    mr->float_fields["min"] = min_v;
    mr->float_fields["max"] = max_v;
    mr->float_fields["range"] = max_v - min_v;
    mr->float_fields["flat"] = flat;
    mr->float_fields["fuzz"] = 0.0;
    mr->float_fields["resolution"] = 0.0;
    return mr;
}

static void populate_device_motion_ranges_locked(int32_t dev_id, std::vector<FakeObject*>& out_ranges) {
    out_ranges.clear();
    if (dev_id >= 4) {
        constexpr int32_t SRC_JOYSTICK = 0x01000010;
        out_ranges.push_back(make_motion_range_locked(0, SRC_JOYSTICK, -1.0f, 1.0f, 0.04f));   // AXIS_X
        out_ranges.push_back(make_motion_range_locked(1, SRC_JOYSTICK, -1.0f, 1.0f, 0.04f));   // AXIS_Y
        out_ranges.push_back(make_motion_range_locked(11, SRC_JOYSTICK, -1.0f, 1.0f, 0.04f));  // AXIS_Z
        out_ranges.push_back(make_motion_range_locked(14, SRC_JOYSTICK, -1.0f, 1.0f, 0.04f));  // AXIS_RZ
        out_ranges.push_back(make_motion_range_locked(15, SRC_JOYSTICK, -1.0f, 1.0f, 0.0f));   // AXIS_HAT_X
        out_ranges.push_back(make_motion_range_locked(16, SRC_JOYSTICK, -1.0f, 1.0f, 0.0f));   // AXIS_HAT_Y
        out_ranges.push_back(make_motion_range_locked(17, SRC_JOYSTICK, 0.0f, 1.0f, 0.0f));    // AXIS_LTRIGGER
        out_ranges.push_back(make_motion_range_locked(18, SRC_JOYSTICK, 0.0f, 1.0f, 0.0f));    // AXIS_RTRIGGER
        out_ranges.push_back(make_motion_range_locked(22, SRC_JOYSTICK, 0.0f, 1.0f, 0.0f));    // AXIS_GAS
        out_ranges.push_back(make_motion_range_locked(23, SRC_JOYSTICK, 0.0f, 1.0f, 0.0f));    // AXIS_BRAKE
    } else if (dev_id == 3) {
        constexpr int32_t SRC_MOUSE = 0x2002;
        out_ranges.push_back(make_motion_range_locked(0, SRC_MOUSE, 0.0f, static_cast<float>(g_win_w.load()), 0.0f));
        out_ranges.push_back(make_motion_range_locked(1, SRC_MOUSE, 0.0f, static_cast<float>(g_win_h.load()), 0.0f));
        out_ranges.push_back(make_motion_range_locked(9, SRC_MOUSE, -1.0f, 1.0f, 0.0f));  // AXIS_VSCROLL
        out_ranges.push_back(make_motion_range_locked(10, SRC_MOUSE, -1.0f, 1.0f, 0.0f)); // AXIS_HSCROLL
    } else if (dev_id == 1) {
        constexpr int32_t SRC_TOUCH = 0x1002;
        out_ranges.push_back(make_motion_range_locked(0, SRC_TOUCH, 0.0f, static_cast<float>(g_win_w.load()), 0.0f));
        out_ranges.push_back(make_motion_range_locked(1, SRC_TOUCH, 0.0f, static_cast<float>(g_win_h.load()), 0.0f));
    }
}

static bool log_unhandled_once(const std::string& key) {
    static std::mutex s_mu;
    static std::unordered_set<std::string> s_seen;
    std::lock_guard<std::mutex> lk(s_mu);
    return s_seen.insert(key).second;
}

static FakeObject* get_input_device_obj(int32_t dev_id) {
    ohos_gamepad::GamepadDeviceDesc gp_desc;
    bool is_gp = (dev_id >= 4) && ohos_gamepad::get_device_desc(dev_id, &gp_desc);

    std::lock_guard<std::mutex> lk(g_jni_mu);
    static FakeObject* s_touch_dev = nullptr;
    static FakeObject* s_kbd_dev = nullptr;
    static FakeObject* s_mouse_dev = nullptr;
    static std::unordered_map<int32_t, FakeObject*> s_gamepad_devs;
    if (dev_id >= 4) {
        FakeObject*& dev = s_gamepad_devs[dev_id];
        if (!dev) {
            dev = make_immortal_obj(ObjKind::InstanceObj, "android/view/InputDevice");
        }
        dev->int_fields["id"] = dev_id;
        // AndroidInputSource: Gamepad (0x401) | Joystick (0x01000010)
        dev->int_fields["sources"] = 0x01000411;
        dev->int_fields["keyboardType"] = 0;
        dev->int_fields["vendorId"] = is_gp ? gp_desc.vendor_id : 0;
        dev->int_fields["productId"] = is_gp ? gp_desc.product_id : 0;
        dev->int_fields["controllerNumber"] = dev_id - 3;
        dev->str_value = (is_gp && !gp_desc.name.empty()) ? gp_desc.name : "HarmonyOS Gamepad";
        if (is_gp && !gp_desc.descriptor.empty()) {
            if (!dev->obj_fields["descriptor"]) {
                dev->obj_fields["descriptor"] = make_immortal_obj(ObjKind::StringObj, "java/lang/String");
            }
            dev->obj_fields["descriptor"]->str_value = gp_desc.descriptor;
        }
        return dev;
    }
    if (dev_id == 2) {
        if (!s_kbd_dev) {
            s_kbd_dev = make_immortal_obj(ObjKind::InstanceObj, "android/view/InputDevice");
            s_kbd_dev->int_fields["id"] = 2;
            s_kbd_dev->int_fields["sources"] = 0x101; /* SOURCE_KEYBOARD */
            s_kbd_dev->int_fields["keyboardType"] = 2; /* KEYBOARD_TYPE_ALPHABETIC */
            s_kbd_dev->str_value = "HarmonyOS Keyboard";
        }
        return s_kbd_dev;
    }
    if (dev_id == 3) {
        if (!s_mouse_dev) {
            s_mouse_dev = make_immortal_obj(ObjKind::InstanceObj, "android/view/InputDevice");
            s_mouse_dev->int_fields["id"] = 3;
            s_mouse_dev->int_fields["sources"] = 0x2002; /* SOURCE_MOUSE */
            s_mouse_dev->int_fields["keyboardType"] = 0;
            s_mouse_dev->str_value = "HarmonyOS Mouse";
        }
        return s_mouse_dev;
    }
    if (!s_touch_dev) {
        s_touch_dev = make_immortal_obj(ObjKind::InstanceObj, "android/view/InputDevice");
        s_touch_dev->int_fields["id"] = 1;
        s_touch_dev->int_fields["sources"] = 0x1002; /* SOURCE_TOUCHSCREEN */
        s_touch_dev->int_fields["keyboardType"] = 0;
        s_touch_dev->str_value = "HarmonyOS Touchscreen";
    }
    return s_touch_dev;
}

static void fill_display_metrics(FakeObject* dm) {
    if (!dm) return;
    int32_t w = g_win_w.load();
    int32_t h = g_win_h.load();
    dm->int_fields["widthPixels"] = w;
    dm->int_fields["heightPixels"] = h;
    dm->int_fields["densityDpi"] = 400;
    dm->float_fields["density"] = 2.5;
    dm->float_fields["scaledDensity"] = 2.5;
    dm->float_fields["xdpi"] = 264.0;
    dm->float_fields["ydpi"] = 264.0;
}

static std::string read_stored_zip_entry(const std::string& zip_path, const std::string& entry_name) {
    FILE* fp = fopen(zip_path.c_str(), "rb");
    if (!fp) return "";
    fseek(fp, 0, SEEK_END);
    long fsize = ftell(fp);
    if (fsize < 22) { fclose(fp); return ""; }
    long search_len = fsize < 65557 ? fsize : 65557;
    fseek(fp, fsize - search_len, SEEK_SET);
    std::vector<uint8_t> tail(static_cast<size_t>(search_len));
    if (fread(tail.data(), 1, tail.size(), fp) != tail.size()) { fclose(fp); return ""; }

    auto rd16 = [](const uint8_t* p) -> uint16_t { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); };
    auto rd32 = [](const uint8_t* p) -> uint32_t {
        return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
    };

    long eocd = -1;
    for (long i = search_len - 22; i >= 0; --i) {
        if (tail[i] == 0x50 && tail[i + 1] == 0x4b && tail[i + 2] == 0x05 && tail[i + 3] == 0x06) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0) { fclose(fp); return ""; }
    uint32_t cd_size = rd32(tail.data() + eocd + 12);
    uint32_t cd_off = rd32(tail.data() + eocd + 16);
    if (cd_off + cd_size > static_cast<uint32_t>(fsize)) { fclose(fp); return ""; }

    std::vector<uint8_t> cd(cd_size);
    fseek(fp, static_cast<long>(cd_off), SEEK_SET);
    if (fread(cd.data(), 1, cd.size(), fp) != cd.size()) { fclose(fp); return ""; }

    size_t pos = 0;
    while (pos + 46 <= cd.size()) {
        if (rd32(cd.data() + pos) != 0x02014b50u) break;
        uint16_t method = rd16(cd.data() + pos + 10);
        uint32_t comp_sz = rd32(cd.data() + pos + 20);
        uint16_t nlen = rd16(cd.data() + pos + 28);
        uint16_t xlen = rd16(cd.data() + pos + 30);
        uint16_t clen = rd16(cd.data() + pos + 32);
        uint32_t lhoff = rd32(cd.data() + pos + 42);
        if (pos + 46 + nlen > cd.size()) break;
        std::string name(reinterpret_cast<const char*>(cd.data() + pos + 46), nlen);
        if (name == entry_name && method == 0) {
            uint8_t lh[30];
            fseek(fp, static_cast<long>(lhoff), SEEK_SET);
            if (fread(lh, 1, 30, fp) == 30 && rd32(lh) == 0x04034b50u) {
                uint16_t lh_nlen = rd16(lh + 26);
                uint16_t lh_xlen = rd16(lh + 28);
                fseek(fp, static_cast<long>(lhoff + 30 + lh_nlen + lh_xlen), SEEK_SET);
                std::string out(comp_sz, '\0');
                if (comp_sz == 0 || fread(&out[0], 1, comp_sz, fp) == comp_sz) {
                    fclose(fp);
                    return out;
                }
            }
            break;
        }
        pos += 46 + nlen + xlen + clen;
    }
    fclose(fp);
    return "";
}

/* --------------------------------------------------------------------------
 * JNI Dispatchers (Object / Int / Long / Float / Boolean / Void)
 * -------------------------------------------------------------------------- */
static jobject dispatch_object_method(FakeObject* self, MethodKey* mk, const JniCallArgs& args) {
    const std::string& cls = mk->cls;
    const std::string& m = mk->name;
    const std::string& arg0_str = args.s0;
    jobject arg0_obj = args.o0;
    jlong arg0_long = args.j0;
    jobject arg1_obj = args.o1;

    if (cls == "com/unity3d/player/ReflectionHelper") {
        if (m == "getConstructorID") {
            jclass target_cls = arg0_obj ? reinterpret_cast<jclass>(arg0_obj)
                                         : get_or_create_class("java/lang/Object");
            std::string csig = args.s1.empty() ? "()V" : args.s1;
            MethodKey* cmk = intern_method(target_cls, "<init>", csig.c_str(), false);
            std::lock_guard<std::mutex> lk(g_jni_mu);
            auto* co = make_obj(ObjKind::InstanceObj, "java/lang/reflect/Constructor");
            co->str_value = "<init>";
            co->native_ptr = cmk;
            co->obj_fields["declaringClass"] = reinterpret_cast<FakeObject*>(target_cls);
            return co;
        }
        if (m == "getMethodID") {
            jclass target_cls = arg0_obj ? reinterpret_cast<jclass>(arg0_obj)
                                         : get_or_create_class("java/lang/Object");
            std::string msig = args.s2.empty() ? "()Ljava/lang/Object;" : args.s2;
            MethodKey* rmk = intern_method(target_cls, args.s1.c_str(), msig.c_str(), args.z3);
            std::lock_guard<std::mutex> lk(g_jni_mu);
            auto* mo = make_obj(ObjKind::InstanceObj, "java/lang/reflect/Method");
            mo->str_value = rmk->name;
            mo->native_ptr = rmk;
            mo->obj_fields["declaringClass"] = reinterpret_cast<FakeObject*>(target_cls);
            return mo;
        }
        if (m == "getFieldID") {
            jclass target_cls = arg0_obj ? reinterpret_cast<jclass>(arg0_obj)
                                         : get_or_create_class("java/lang/Object");
            std::string fsig = args.s2;
            if (fsig.empty()) {
                if (args.s1 == "currentActivity") fsig = "Landroid/app/Activity;";
                else if (args.s1 == "currentContext") fsig = "Landroid/content/Context;";
                else if (args.s1 == "SDK_INT" || args.s1 == "x" || args.s1 == "y" ||
                         args.s1 == "left" || args.s1 == "top" || args.s1 == "right" || args.s1 == "bottom") {
                    fsig = "I";
                } else {
                    fsig = "Ljava/lang/Object;";
                }
            }
            FieldKey* rfk = intern_field(target_cls, args.s1.c_str(), fsig.c_str(), args.z3);
            std::lock_guard<std::mutex> lk(g_jni_mu);
            auto* fo = make_obj(ObjKind::InstanceObj, "java/lang/reflect/Field");
            fo->str_value = fsig;
            fo->native_ptr = rfk;
            fo->obj_fields["declaringClass"] = reinterpret_cast<FakeObject*>(target_cls);
            return fo;
        }
        if (m == "getFieldSignature") {
            if (arg0_obj) {
                auto* fo = reinterpret_cast<FakeObject*>(arg0_obj);
                if (fo->magic == 0x4A4F424A && !fo->str_value.empty()) {
                    return make_jstring(fo->str_value);
                }
            }
            return make_jstring("Ljava/lang/Object;");
        }
    }
    if (m == "getDeclaringClass" && self) {
        auto it = self->obj_fields.find("declaringClass");
        if (it != self->obj_fields.end() && it->second) return it->second;
        return get_or_create_class("java/lang/Object");
    }

    if (m == "newInterfaceProxy" && cls == "bitter/jnibridge/JNIBridge") {
        std::string iface = "java/lang/Object";
        if (arg1_obj) {
            auto* arr = reinterpret_cast<FakeObject*>(arg1_obj);
            if (arr->magic == 0x4A4F424A && !arr->obj_array.empty() && arr->obj_array[0]) {
                iface = arr->obj_array[0]->class_name;
            }
        }
        JLOGI("JNIBridge.newInterfaceProxy(ptr=0x%{public}llx, iface=%{public}s)",
              (unsigned long long)arg0_long, iface.c_str());
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* proxy = make_immortal_obj(ObjKind::InstanceObj, iface);
        proxy->str_value = iface;
        proxy->int_fields["nativePtr"] = arg0_long;
        return proxy;
    }

    if (m == "getLooper" && self) {
        auto it = self->obj_fields.find("looper");
        if (it != self->obj_fields.end() && it->second) return new_local_ref_internal(it->second);
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* looper = make_immortal_obj(ObjKind::InstanceObj, "android/os/Looper");
        if (!self->native_ptr) self->native_ptr = new HandlerQueue();
        looper->native_ptr = self->native_ptr;
        self->obj_fields["looper"] = looper;
        return looper;
    }

    if (m == "obtainMessage" && self) {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* msg = make_immortal_obj(ObjKind::InstanceObj, "android/os/Message");
        msg->int_fields["what"] = arg0_long;
        msg->obj_fields["target"] = self;
        return msg;
    }

    if (m == "getInstance" && cls == "android/view/Choreographer") {
        return g_choreographer_obj;
    }

    if (m == "getClass") {
        if (!self) return get_or_create_class("java/lang/Object");
        if (self->kind == ObjKind::ClassObj) return get_or_create_class("java/lang/Class");
        return get_or_create_class(self->class_name);
    }
    if (m == "setTitle" && cls.find("AlertDialog") != std::string::npos) {
        JLOGE("Unity AlertDialog.setTitle: %{public}s", arg0_str.c_str());
        return self;
    }
    if (m == "setMessage" && cls.find("AlertDialog") != std::string::npos) {
        JLOGE("Unity AlertDialog.setMessage: %{public}s", arg0_str.c_str());
        return self;
    }
    if (m == "getSharedPreferences") {
        auto* store = get_prefs_store(arg0_str);
        JLOGI("getSharedPreferences('%{public}s', %{public}d) -> %{public}s (entries=%{public}zu)",
              arg0_str.c_str(), args.i1, store->file_path.c_str(), store->entries.size());
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* o = make_immortal_obj(ObjKind::InstanceObj, "android/content/SharedPreferences");
        o->native_ptr = store;
        o->str_value = store->name;
        return o;
    }
    if (self && self->class_name == "android/content/SharedPreferences") {
        auto* store = reinterpret_cast<unity_host::SharedPrefsStore*>(self->native_ptr);
        if (m == "edit") {
            std::lock_guard<std::mutex> lk(g_jni_mu);
            auto* ed = make_immortal_obj(ObjKind::InstanceObj, "android/content/SharedPreferences$Editor");
            ed->native_ptr = new unity_host::SharedPrefsEditor{store};
            return ed;
        }
        if (m == "getString" && store) {
            std::string found;
            bool ok = false;
            {
                std::lock_guard<std::mutex> lk(store->mu);
                store->ensure_loaded(g_files_dir);
                auto it = store->entries.find(arg0_str);
                if (it != store->entries.end() && it->second.kind == unity_host::PrefValue::Kind::String) {
                    found = it->second.s;
                    ok = true;
                }
            }
            return ok ? make_jstring(found) : new_local_ref_internal(reinterpret_cast<FakeObject*>(arg1_obj));
        }
        if (m == "getAll" && store) {
            std::unordered_map<std::string, unity_host::PrefValue> snapshot;
            {
                std::lock_guard<std::mutex> lk(store->mu);
                store->ensure_loaded(g_files_dir);
                snapshot = store->entries;
            }
            JLOGI("SharedPreferences.getAll('%{public}s') -> %{public}zu entries",
                  store->name.c_str(), snapshot.size());
            FakeObject* hm = nullptr;
            {
                std::lock_guard<std::mutex> lk(g_jni_mu);
                hm = make_immortal_obj(ObjKind::InstanceObj, "java/util/HashMap");
            }
            for (const auto& kv : snapshot) {
                FakeObject* bv = box_pref_value(kv.second);
                if (bv) bv->immortal = true;
                hm->obj_fields[kv.first] = bv;
            }
            return hm;
        }
    }
    if (self && self->class_name == "android/content/SharedPreferences$Editor") {
        auto* ed = reinterpret_cast<unity_host::SharedPrefsEditor*>(self->native_ptr);
        if (ed) {
            if (m == "putInt") {
                JLOGI("SharedPreferences.Editor.putInt('%{public}s', %{public}d) sig=%{public}s",
                      arg0_str.c_str(), (int)args.i1, mk->sig.c_str());
                ed->puts[arg0_str] = {unity_host::PrefValue::Kind::Int, args.i1, 0.0, ""};
                return self;
            }
            if (m == "putLong") {
                JLOGI("SharedPreferences.Editor.putLong('%{public}s', %{public}lld)",
                      arg0_str.c_str(), (long long)args.j1);
                ed->puts[arg0_str] = {unity_host::PrefValue::Kind::Long, args.j1, 0.0, ""};
                return self;
            }
            if (m == "putFloat") {
                JLOGI("SharedPreferences.Editor.putFloat('%{public}s', %{public}.3f)",
                      arg0_str.c_str(), args.f1);
                ed->puts[arg0_str] = {unity_host::PrefValue::Kind::Float, 0, args.f1, ""};
                return self;
            }
            if (m == "putBoolean") {
                JLOGI("SharedPreferences.Editor.putBoolean('%{public}s', %{public}d)",
                      arg0_str.c_str(), (int)args.z1);
                ed->puts[arg0_str] = {unity_host::PrefValue::Kind::Bool, args.z1 ? 1 : 0, 0.0, ""};
                return self;
            }
            if (m == "putString") {
                JLOGI("SharedPreferences.Editor.putString(o0=%{public}p '%{public}s', o1=%{public}p '%{public}s') sig=%{public}s",
                      arg0_obj, arg0_str.c_str(), arg1_obj, args.s1.c_str(), mk->sig.c_str());
                if (!arg1_obj) {
                    ed->removes.push_back(arg0_str);
                    ed->puts.erase(arg0_str);
                } else {
                    ed->puts[arg0_str] = {unity_host::PrefValue::Kind::String, 0, 0.0, args.s1};
                }
                return self;
            }
            if (m == "remove") {
                JLOGI("SharedPreferences.Editor.remove('%{public}s')", arg0_str.c_str());
                ed->removes.push_back(arg0_str);
                ed->puts.erase(arg0_str);
                return self;
            }
            if (m == "clear") {
                JLOGI("SharedPreferences.Editor.clear()");
                ed->clear_all = true;
                ed->removes.clear();
                ed->puts.clear();
                return self;
            }
        }
        return self;
    }
    if (self && (self->class_name == "java/util/HashMap" || self->class_name == "java/util/Map")) {
        if (m == "get") {
            auto it = self->obj_fields.find(arg0_str);
            return (it != self->obj_fields.end()) ? new_local_ref_internal(it->second) : nullptr;
        }
        if (m == "entrySet") {
            std::vector<FakeObject*> entries_vec;
            entries_vec.reserve(self->obj_fields.size());
            for (const auto& kv : self->obj_fields) {
                FakeObject* kstr = make_jstring(kv.first);
                kstr->immortal = true;
                std::lock_guard<std::mutex> lk(g_jni_mu);
                auto* entry = make_immortal_obj(ObjKind::InstanceObj, "java/util/Map$Entry");
                entry->obj_fields["key"] = kstr;
                entry->obj_fields["value"] = kv.second;
                entries_vec.push_back(entry);
            }
            std::lock_guard<std::mutex> lk(g_jni_mu);
            auto* set_obj = make_immortal_obj(ObjKind::InstanceObj, "java/util/HashSet");
            set_obj->obj_array = std::move(entries_vec);
            return set_obj;
        }
        if (m == "keySet") {
            std::vector<FakeObject*> keys_vec;
            keys_vec.reserve(self->obj_fields.size());
            for (const auto& kv : self->obj_fields) {
                FakeObject* ks = make_jstring(kv.first);
                ks->immortal = true;
                keys_vec.push_back(ks);
            }
            std::lock_guard<std::mutex> lk(g_jni_mu);
            auto* set_obj = make_immortal_obj(ObjKind::InstanceObj, "java/util/HashSet");
            set_obj->obj_array = std::move(keys_vec);
            return set_obj;
        }
    }
    if (self && (self->class_name == "java/util/HashSet" || self->class_name == "java/util/Set" ||
                 self->class_name == "java/util/ArrayList" || self->class_name == "java/util/List")) {
        if (m == "iterator") {
            std::lock_guard<std::mutex> lk(g_jni_mu);
            auto* it_obj = make_immortal_obj(ObjKind::InstanceObj, "java/util/Iterator");
            it_obj->obj_array = self->obj_array;
            it_obj->int_fields["cursor"] = 0;
            return it_obj;
        }
        if (m == "get" && args.i0 >= 0 && static_cast<size_t>(args.i0) < self->obj_array.size()) {
            return new_local_ref_internal(self->obj_array[static_cast<size_t>(args.i0)]);
        }
        if (m == "toArray") {
            std::lock_guard<std::mutex> lk(g_jni_mu);
            auto* arr = make_obj(ObjKind::ArrayObj, "[Ljava/lang/Object;");
            arr->obj_array = self->obj_array;
            for (FakeObject* e : arr->obj_array) retain_obj(e);
            arr->array_len = static_cast<jsize>(self->obj_array.size());
            return arr;
        }
    }
    if (self && self->class_name == "java/util/Iterator" && m == "next") {
        int64_t cur = self->int_fields["cursor"];
        if (cur >= 0 && cur < static_cast<int64_t>(self->obj_array.size())) {
            self->int_fields["cursor"] = cur + 1;
            return new_local_ref_internal(self->obj_array[static_cast<size_t>(cur)]);
        }
        return nullptr;
    }
    if (self && self->class_name == "java/util/Map$Entry") {
        if (m == "getKey") return self->obj_fields["key"];
        if (m == "getValue") return self->obj_fields["value"];
    }
    if (m == "getMainLooper") {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        return make_obj(ObjKind::InstanceObj, "android/os/Looper");
    }
    if (m == "forName" || m == "loadClass") {
        if (!arg0_str.empty()) return get_or_create_class(arg0_str);
        return get_or_create_class("java/lang/Object");
    }
    if (m == "append" && self && self->class_name == "java/lang/StringBuilder") {
        self->str_value += arg0_str;
        return self;
    }
    if (m == "getExternalStorageState") return make_jstring("mounted");
    if (m == "getExternalStorageDirectory" || m == "getDataDirectory") return make_file_obj(g_files_dir);
    if (m == "getDownloadCacheDirectory") {
        std::string cdir = g_files_dir + "/cache";
        mkdir(cdir.c_str(), 0755);
        return make_file_obj(cdir);
    }

    if (m == "getApplicationContext" || m == "getBaseContext") return g_context_obj;
    if (m == "getPackageCodePath" || m == "getPackageResourcePath") return make_jstring(g_data_apk_path);
    if (m == "getPackageName") return make_jstring("com.silksong.harmonyos");
    if (m == "getFilesDir" || m == "getExternalFilesDir") return make_file_obj(g_files_dir);
    if (m == "getCacheDir" || m == "getExternalCacheDir") {
        std::string cdir = g_files_dir + "/cache";
        mkdir(cdir.c_str(), 0755);
        return make_file_obj(cdir);
    }
    if (m == "getObbDir") {
        std::string odir = g_files_dir + "/obb";
        mkdir(odir.c_str(), 0755);
        return make_file_obj(odir);
    }
    if (m == "getObbDirs") {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* arr = make_obj(ObjKind::ArrayObj, "[Ljava/io/File;");
        arr->array_len = 0;
        return arr;
    }
    if (m == "getIntent") {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        return make_obj(ObjKind::InstanceObj, "android/content/Intent");
    }
    if (m == "getStringExtra" || m == "getDataString") {
        return nullptr;
    }
    if (m == "open" && cls == "android/content/res/AssetManager") {
        std::string content = read_stored_zip_entry(g_data_apk_path, "assets/" + arg0_str);
        JLOGI("AssetManager.open(%{public}s) -> %{public}zu bytes", arg0_str.c_str(), content.size());
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* is = make_obj(ObjKind::InstanceObj, "java/io/InputStream");
        is->str_value = std::move(content);
        return is;
    }
    if (m == "useDelimiter" && self) {
        return new_local_ref_internal(self);
    }
    if (m == "next" && self && self->class_name == "java/util/Scanner") {
        return make_jstring(self->str_value);
    }
    if (m == "getApplicationInfo") return g_app_info_obj;
    if (m == "getClassLoader") return g_classloader_obj;
    if (m == "getAssets") return g_assets_obj;
    if (m == "getResources") return g_resources_obj;
    if (m == "getWindowManager") return g_window_mgr_obj;
    if (m == "getDefaultDisplay" || m == "getDisplay") return g_display_obj;
    if (m == "getBytes" && self) {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* arr = make_obj(ObjKind::ArrayObj, "[B");
        arr->array_len = static_cast<jsize>(self->str_value.size());
        arr->raw_array.assign(self->str_value.begin(), self->str_value.end());
        return arr;
    }
    if ((m == "encode" || m == "decode") && cls == "android/net/Uri") {
        return arg0_obj ? new_local_ref_internal(reinterpret_cast<FakeObject*>(arg0_obj)) : make_jstring(arg0_str);
    }
    if ((m == "getDeviceIds" && cls == "android/view/InputDevice") ||
        (m == "getInputDeviceIds" && cls == "android/hardware/input/InputManager")) {
        std::vector<int32_t> gp_ids = ohos_gamepad::get_connected_device_ids();
        std::vector<jint> ids = {1, 2, 3};
        for (int32_t id : gp_ids) ids.push_back(id);
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* arr = make_obj(ObjKind::ArrayObj, "[I");
        arr->array_len = static_cast<jsize>(ids.size());
        arr->raw_array.resize(ids.size() * sizeof(jint));
        memcpy(arr->raw_array.data(), ids.data(), arr->raw_array.size());
        return arr;
    }
    if ((m == "getDevice" && cls == "android/view/InputDevice") ||
        (m == "getInputDevice" && cls == "android/hardware/input/InputManager")) {
        return get_input_device_obj(args.i0);
    }
    if (m == "getSystemIcon" && cls == "android/view/PointerIcon") {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* pi = make_obj(ObjKind::InstanceObj, "android/view/PointerIcon");
        pi->int_fields["type"] = args.i1;
        return pi;
    }
    if (m == "createBitmap" && cls == "android/graphics/Bitmap") {
        bool all_transparent = true;
        if (arg0_obj) {
            auto* arr = reinterpret_cast<FakeObject*>(arg0_obj);
            if (arr->magic == 0x4A4F424A && !arr->raw_array.empty()) {
                const uint32_t* px = reinterpret_cast<const uint32_t*>(arr->raw_array.data());
                size_t cnt = arr->raw_array.size() / sizeof(uint32_t);
                for (size_t i = 0; i < cnt; ++i) {
                    if ((px[i] & 0xFF000000u) != 0) {
                        all_transparent = false;
                        break;
                    }
                }
            }
        }
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* bmp = make_obj(ObjKind::InstanceObj, "android/graphics/Bitmap");
        bmp->int_fields["transparent"] = all_transparent ? 1 : 0;
        return bmp;
    }
    if (m == "create" && cls == "android/view/PointerIcon") {
        bool transparent = false;
        if (arg0_obj) {
            auto* bmp = reinterpret_cast<FakeObject*>(arg0_obj);
            auto it = bmp->int_fields.find("transparent");
            if (it != bmp->int_fields.end() && it->second != 0) transparent = true;
        }
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* pi = make_obj(ObjKind::InstanceObj, "android/view/PointerIcon");
        pi->int_fields["type"] = transparent ? 0 : 1000;
        return pi;
    }
    if (m == "getDevices" && cls == "android/media/AudioManager") {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* arr = make_obj(ObjKind::ArrayObj, "[Landroid/media/AudioDeviceInfo;");
        arr->array_len = 0;
        return arr;
    }
    if (m == "getWindow") return g_window_obj;
    if (m == "getDecorView") return g_decor_view_obj;
    if (m == "getPackageManager") return g_pkg_mgr_obj;

    if (m == "getSystemService") {
        if (arg0_str == "window") return g_window_mgr_obj;
        if (arg0_str == "audio") return g_audio_mgr_obj;
        if (arg0_str == "activity") return g_act_mgr_obj;
        if (arg0_str == "input") return g_input_mgr_obj;
        return make_obj(ObjKind::InstanceObj, "android/service/" + arg0_str);
    }

    if (m == "findLibrary") {
        std::string lib = arg0_str;
        if (lib.rfind("lib", 0) != 0) lib = "lib" + lib;
        if (lib.size() < 3 || lib.compare(lib.size() - 3, 3, ".so") != 0) lib += ".so";
        std::string full = "/data/storage/el1/bundle/libs/arm64/" + lib;
        JLOGI("ClassLoader.findLibrary(%{public}s) -> %{public}s", arg0_str.c_str(), full.c_str());
        return make_jstring(full);
    }

    if (m == "getAbsolutePath" || m == "getPath" || m == "getCanonicalPath") {
        return make_jstring(self ? self->str_value : g_files_dir);
    }

    if (m == "getMaximumWindowMetrics" || m == "getCurrentWindowMetrics") {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        return make_obj(ObjKind::InstanceObj, "android/view/WindowMetrics");
    }
    if (m == "getBounds" && cls == "android/view/WindowMetrics") {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* r = make_obj(ObjKind::InstanceObj, "android/graphics/Rect");
        r->int_fields["left"] = 0;
        r->int_fields["top"] = 0;
        r->int_fields["right"] = g_win_w.load();
        r->int_fields["bottom"] = g_win_h.load();
        return r;
    }
    if (m == "getDisplayMetrics") {
        auto* dm = make_obj(ObjKind::InstanceObj, "android/util/DisplayMetrics");
        fill_display_metrics(dm);
        return dm;
    }

    if (m == "getConfiguration") {
        auto* cfg = make_obj(ObjKind::InstanceObj, "android/content/res/Configuration");
        cfg->int_fields["orientation"] = 2; /* ORIENTATION_LANDSCAPE */
        cfg->int_fields["screenLayout"] = 3;
        return cfg;
    }

    if (m == "getPackageInfo") {
        auto* pi = make_immortal_obj(ObjKind::InstanceObj, "android/content/pm/PackageInfo");
        pi->int_fields["versionCode"] = 1000000;
        FakeObject* vn = make_jstring("0.1.0");
        vn->immortal = true;
        pi->obj_fields["versionName"] = vn;
        pi->obj_fields["applicationInfo"] = g_app_info_obj;
        return pi;
    }

    if (m == "getDefault" && cls == "java/util/Locale") return g_locale_obj;
    if (m == "getLanguage") return make_jstring("en");
    if (m == "getCountry") return make_jstring("US");
    if (m == "getProperty") {
        if (arg0_str == "android.media.property.OUTPUT_SAMPLE_RATE") return make_jstring("48000");
        if (arg0_str == "android.media.property.OUTPUT_FRAMES_PER_BUFFER") return make_jstring("256");
        if (arg0_str == "os.arch") return make_jstring("aarch64");
        if (arg0_str == "java.io.tmpdir") return make_jstring(g_files_dir);
        return make_jstring("");
    }
    if (m == "getName" && self) {
        if (self->class_name == "java/lang/reflect/Method" && !self->str_value.empty()) {
            return make_jstring(self->str_value);
        }
        std::string out = self->class_name;
        if (self->kind == ObjKind::ClassObj) {
            for (char& c : out) if (c == '/') c = '.';
        }
        return make_jstring(out);
    }
    if (m == "toString" && self) {
        if (self->kind == ObjKind::StringObj || !self->str_value.empty()) return make_jstring(self->str_value);
        return make_jstring(self->class_name);
    }
    if (m == "getSettings" && cls.find("UnityPlayer") != std::string::npos) {
        return make_jstring("");
    }
    if (m == "getSurface") return g_surface_obj;
    if (m == "getSelectedRoute" && cls == "android/media/MediaRouter") return nullptr;

    if (m == "obtain" && cls == "android/view/MotionEvent") {
        return new_local_ref_internal(reinterpret_cast<FakeObject*>(arg0_obj));
    }
    if (m == "getDevice" && (cls == "android/view/InputEvent" || cls == "android/view/MotionEvent" ||
                             cls == "android/view/KeyEvent" ||
                             (self && (self->class_name == "android/view/MotionEvent" ||
                                       self->class_name == "android/view/KeyEvent")))) {
        int32_t dev_id = self ? static_cast<int32_t>(self->int_fields["deviceId"]) : 1;
        return get_input_device_obj(dev_id);
    }
    if (self && self->class_name == "android/view/KeyEvent") {
        if (m == "getCharacters") {
            int32_t uc = static_cast<int32_t>(self->int_fields["unicodeChar"]);
            if (uc > 0 && uc < 127) {
                return make_jstring(std::string(1, static_cast<char>(uc)));
            }
            return make_jstring("");
        }
        if (m == "getKeyCharacterMap") {
            std::lock_guard<std::mutex> lk(g_jni_mu);
            return make_obj(ObjKind::InstanceObj, "android/view/KeyCharacterMap");
        }
    }
    if (m == "load" && cls == "android/view/KeyCharacterMap") {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        return make_obj(ObjKind::InstanceObj, "android/view/KeyCharacterMap");
    }
    if (self && self->class_name == "android/view/InputDevice") {
        int32_t dev_id = static_cast<int32_t>(self->int_fields["id"]);
        if (m == "getName") return make_jstring(self->str_value.empty() ? "HarmonyOS Input" : self->str_value);
        if (m == "getDescriptor") {
            auto it = self->obj_fields.find("descriptor");
            if (it != self->obj_fields.end() && it->second && !it->second->str_value.empty()) {
                return make_jstring(it->second->str_value);
            }
            return make_jstring("ohos-dev-" + std::to_string(dev_id));
        }
        if (m == "getMotionRanges") {
            std::lock_guard<std::mutex> lk(g_jni_mu);
            auto* list = make_obj(ObjKind::InstanceObj, "java/util/ArrayList");
            populate_device_motion_ranges_locked(dev_id, list->obj_array);
            return list;
        }
        if (m == "getMotionRange") {
            std::lock_guard<std::mutex> lk(g_jni_mu);
            std::vector<FakeObject*> ranges;
            populate_device_motion_ranges_locked(dev_id, ranges);
            for (FakeObject* r : ranges) {
                if (r && r->int_fields["axis"] == args.i0) return r;
            }
            return nullptr;
        }
        if (m == "hasKeys" && arg0_obj) {
            auto* in_arr = reinterpret_cast<FakeObject*>(arg0_obj);
            std::lock_guard<std::mutex> lk(g_jni_mu);
            auto* out_arr = make_obj(ObjKind::ArrayObj, "[Z");
            jsize n = in_arr->array_len;
            out_arr->array_len = n;
            out_arr->raw_array.assign(static_cast<size_t>(std::max<jsize>(0, n)), static_cast<uint8_t>(JNI_TRUE));
            return out_arr;
        }
    }

    (void)arg0_obj;
    if (log_unhandled_once("obj:" + cls + "." + m + mk->sig)) {
        JLOGW("UNHANDLED CallObjectMethod: %{public}s.%{public}s%{public}s (arg0='%{public}s')",
              cls.c_str(), m.c_str(), mk->sig.c_str(), arg0_str.c_str());
    }

    // Return empty string if signature returns java/lang/String so Unity doesn't crash on NULL string
    if (mk->sig.find(")Ljava/lang/String;") != std::string::npos) {
        return make_jstring("");
    }
    return nullptr;
}

static jint dispatch_int_method(FakeObject* self, MethodKey* mk, const JniCallArgs& args) {
    const std::string& m = mk->name;
    const std::string& arg0_str = args.s0;
    if (self && self->class_name == "android/content/SharedPreferences" && m == "getInt") {
        auto* store = reinterpret_cast<unity_host::SharedPrefsStore*>(self->native_ptr);
        if (store) {
            std::lock_guard<std::mutex> lk(store->mu);
            store->ensure_loaded(g_files_dir);
            auto it = store->entries.find(arg0_str);
            if (it != store->entries.end()) return static_cast<jint>(it->second.i);
        }
        return args.i1;
    }
    if (self && m == "intValue") {
        auto it = self->int_fields.find("value");
        return it != self->int_fields.end() ? static_cast<jint>(it->second) : 0;
    }
    if (self && (self->class_name == "java/util/HashMap" || self->class_name == "java/util/Map") && m == "size") {
        return static_cast<jint>(self->obj_fields.size());
    }
    if (self && (self->class_name == "java/util/HashSet" || self->class_name == "java/util/Set" ||
                 self->class_name == "java/util/ArrayList" || self->class_name == "java/util/List") && m == "size") {
        return static_cast<jint>(self->obj_array.size());
    }
    if (m == "parseInt" && mk->cls == "java/lang/Integer") {
        return arg0_str.empty() ? 0 : static_cast<jint>(atoi(arg0_str.c_str()));
    }
    if (m == "getWidth" || m == "width") return g_win_w.load();
    if (m == "getHeight" || m == "height") return g_win_h.load();
    if (m == "length" && self) {
        return static_cast<jint>(!self->utf16_value.empty() ? self->utf16_value.size() : self->str_value.size());
    }
    if (m == "getRotation") return 0;
    if (self && self->class_name == "android/view/MotionEvent") {
        if (m == "getAction" || m == "getActionMasked") return static_cast<jint>(self->int_fields["action"]);
        if (m == "getActionIndex") return 0;
        if (m == "getSource") return static_cast<jint>(self->int_fields["source"]);
        if (m == "getDeviceId") return static_cast<jint>(self->int_fields["deviceId"]);
        if (m == "getPointerCount") return 1;
        if (m == "getPointerId") return static_cast<jint>(self->int_fields["pointerId"]);
        if (m == "getToolType") return static_cast<jint>(self->int_fields["toolType"]);
        if (m == "getButtonState") return static_cast<jint>(self->int_fields["buttonState"]);
        if (m == "getActionButton") return static_cast<jint>(self->int_fields["actionButton"]);
        if (m == "getMetaState") return static_cast<jint>(self->int_fields["metaState"]);
        if (m == "getEdgeFlags" || m == "getFlags" || m == "getHistorySize" || m == "findPointerIndex") {
            return 0;
        }
    }
    if (self && self->class_name == "android/view/KeyEvent") {
        if (m == "getAction") return static_cast<jint>(self->int_fields["action"]);
        if (m == "getKeyCode") return static_cast<jint>(self->int_fields["keyCode"]);
        if (m == "getRepeatCount") return static_cast<jint>(self->int_fields["repeatCount"]);
        if (m == "getMetaState") return static_cast<jint>(self->int_fields["metaState"]);
        if (m == "getScanCode") return static_cast<jint>(self->int_fields["scanCode"]);
        if (m == "getUnicodeChar") return static_cast<jint>(self->int_fields["unicodeChar"]);
        if (m == "getSource") return static_cast<jint>(self->int_fields["source"]);
        if (m == "getDeviceId") return static_cast<jint>(self->int_fields["deviceId"]);
        if (m == "getFlags") return static_cast<jint>(self->int_fields["flags"]);
    }
    if (self && self->class_name == "android/view/KeyCharacterMap" && m == "get") {
        /* args.i0 = Android keyCode */
        if (args.i0 >= 7 && args.i0 <= 16) return '0' + (args.i0 - 7);
        if (args.i0 >= 29 && args.i0 <= 54) {
            char ch = static_cast<char>('a' + (args.i0 - 29));
            if (args.i1 & 0x1) ch = static_cast<char>('A' + (args.i0 - 29));
            return ch;
        }
        if (args.i0 == 62) return ' ';
        if (args.i0 == 66) return '\n';
        if (args.i0 == 61) return '\t';
        return 0;
    }
    if (self && self->class_name == "android/view/InputDevice") {
        if (m == "getId") return static_cast<jint>(self->int_fields["id"]);
        if (m == "getSources") return static_cast<jint>(self->int_fields["sources"]);
        if (m == "getKeyboardType") return static_cast<jint>(self->int_fields["keyboardType"]);
        if (m == "getVendorId") return static_cast<jint>(self->int_fields["vendorId"]);
        if (m == "getProductId") return static_cast<jint>(self->int_fields["productId"]);
        if (m == "getControllerNumber") return static_cast<jint>(self->int_fields["controllerNumber"]);
    }
    if (self && self->class_name == "android/view/InputDevice$MotionRange") {
        if (m == "getAxis") return static_cast<jint>(self->int_fields["axis"]);
        if (m == "getSource") return static_cast<jint>(self->int_fields["source"]);
    }
    if (m == "getSplashMode") return 0;
    if (m == "getStreamMaxVolume") return 15;
    if (m == "getStreamVolume") return 12;
    if (m == "getNetworkConnectivity") return 0;
    if (m == "getTargetSdkVersion") return 33;
    if (m == "getMemoryClass") return 512;
    if (m == "getLargeMemoryClass") return 2048;
    if (m == "myPid") return static_cast<jint>(getpid());
    if (m == "myTid") return static_cast<jint>(gettid());
    if (m == "myUid") return static_cast<jint>(getuid());
    if (m == "getThreadPriority") return 0;
    if (m == "hashCode") return static_cast<jint>(reinterpret_cast<uintptr_t>(self) & 0x7fffffff);
    if (log_unhandled_once("int:" + mk->cls + "." + m + mk->sig)) {
        JLOGW("UNHANDLED CallIntMethod: %{public}s.%{public}s%{public}s -> 0",
              mk->cls.c_str(), m.c_str(), mk->sig.c_str());
    }
    return 0;
}

static jfloat dispatch_float_method(FakeObject* self, MethodKey* mk, const JniCallArgs& args) {
    if (self && self->class_name == "android/content/SharedPreferences" && mk->name == "getFloat") {
        auto* store = reinterpret_cast<unity_host::SharedPrefsStore*>(self->native_ptr);
        if (store) {
            std::lock_guard<std::mutex> lk(store->mu);
            store->ensure_loaded(g_files_dir);
            auto it = store->entries.find(args.s0);
            if (it != store->entries.end() && it->second.kind == unity_host::PrefValue::Kind::Float) {
                return static_cast<jfloat>(it->second.f);
            }
        }
        return static_cast<jfloat>(args.f1);
    }
    if (self && mk->name == "floatValue") {
        auto it = self->float_fields.find("value");
        return it != self->float_fields.end() ? static_cast<jfloat>(it->second) : 0.0f;
    }
    if (mk->name == "getRefreshRate") return g_display_refresh_hz.load();
    if (self && self->class_name == "android/view/MotionEvent") {
        const std::string& m = mk->name;
        if (m == "getX" || m == "getRawX") return static_cast<jfloat>(self->float_fields["x"]);
        if (m == "getY" || m == "getRawY") return static_cast<jfloat>(self->float_fields["y"]);
        if (m == "getPressure") return (self->int_fields["action"] == 1 || self->int_fields["action"] == 7) ? 0.0f : 1.0f;
        if (m == "getSize") return 0.1f;
        if (m == "getTouchMajor" || m == "getTouchMinor") return 12.0f;
        if (m == "getXPrecision" || m == "getYPrecision") return 1.0f;
        if (m == "getAxisValue") {
            auto fget = [&](const char* k) -> jfloat {
                auto it = self->float_fields.find(k);
                return it != self->float_fields.end() ? static_cast<jfloat>(it->second) : 0.0f;
            };
            switch (args.i0) {
                case 0:  return fget("x");
                case 1:  return fget("y");
                case 9:  return fget("vscroll");
                case 10: return fget("hscroll");
                case 11: return fget("z");
                case 14: return fget("rz");
                case 15: return fget("hat_x");
                case 16: return fget("hat_y");
                case 17: return fget("ltrigger");
                case 18: return fget("rtrigger");
                case 22: return fget("gas");
                case 23: return fget("brake");
                default: return 0.0f;
            }
        }
    }
    if (self && self->class_name == "android/view/InputDevice$MotionRange") {
        const std::string& m = mk->name;
        if (m == "getMin") return static_cast<jfloat>(self->float_fields["min"]);
        if (m == "getMax") return static_cast<jfloat>(self->float_fields["max"]);
        if (m == "getRange") return static_cast<jfloat>(self->float_fields["range"]);
        if (m == "getFlat") return static_cast<jfloat>(self->float_fields["flat"]);
        if (m == "getFuzz") return static_cast<jfloat>(self->float_fields["fuzz"]);
        if (m == "getResolution") return static_cast<jfloat>(self->float_fields["resolution"]);
    }
    if (log_unhandled_once("flt:" + mk->cls + "." + mk->name + mk->sig)) {
        JLOGW("UNHANDLED CallFloatMethod: %{public}s.%{public}s%{public}s -> 0.0",
              mk->cls.c_str(), mk->name.c_str(), mk->sig.c_str());
    }
    return 0.0f;
}

static void enqueue_handler_message(FakeObject* handler, FakeObject* msg) {
    if (!handler) return;
    auto it_cb = handler->obj_fields.find("callback");
    auto it_lp = handler->obj_fields.find("looper");
    FakeObject* cb = (it_cb != handler->obj_fields.end()) ? it_cb->second : nullptr;
    FakeObject* lp = (it_lp != handler->obj_fields.end()) ? it_lp->second : nullptr;
    if (cb && lp && lp->native_ptr) {
        auto* q = reinterpret_cast<HandlerQueue*>(lp->native_ptr);
        start_handler_queue_thread(q, "Handler");
        {
            std::lock_guard<std::mutex> lk(q->mu);
            q->items.emplace_back(cb, msg);
        }
        q->cv.notify_one();
    }
}

static jboolean dispatch_boolean_method(FakeObject* self, MethodKey* mk, const JniCallArgs& args) {
    const std::string& m = mk->name;
    jobject arg0_obj = args.o0;
    if (m == "sendMessage" && self && arg0_obj) {
        enqueue_handler_message(self, reinterpret_cast<FakeObject*>(arg0_obj));
        return JNI_TRUE;
    }
    if (self && self->class_name == "android/content/SharedPreferences") {
        auto* store = reinterpret_cast<unity_host::SharedPrefsStore*>(self->native_ptr);
        if (m == "contains" && store) {
            std::lock_guard<std::mutex> lk(store->mu);
            store->ensure_loaded(g_files_dir);
            return store->entries.find(args.s0) != store->entries.end() ? JNI_TRUE : JNI_FALSE;
        }
        if (m == "getBoolean" && store) {
            std::lock_guard<std::mutex> lk(store->mu);
            store->ensure_loaded(g_files_dir);
            auto it = store->entries.find(args.s0);
            if (it != store->entries.end()) return it->second.i ? JNI_TRUE : JNI_FALSE;
            return args.z1 ? JNI_TRUE : JNI_FALSE;
        }
    }
    if (self && self->class_name == "android/content/SharedPreferences$Editor" && m == "commit") {
        auto* ed = reinterpret_cast<unity_host::SharedPrefsEditor*>(self->native_ptr);
        if (!ed) return JNI_TRUE;
        bool ok = ed->apply(g_files_dir);
        JLOGI("SharedPreferences.commit -> %{public}d path=%{public}s",
              (int)ok, ed->store ? ed->store->file_path.c_str() : "");
        return ok ? JNI_TRUE : JNI_FALSE;
    }
    if (self && m == "booleanValue") {
        auto it = self->int_fields.find("value");
        return (it != self->int_fields.end() && it->second != 0) ? JNI_TRUE : JNI_FALSE;
    }
    if (self && (self->class_name == "java/util/HashMap" || self->class_name == "java/util/Map")) {
        if (m == "isEmpty") return self->obj_fields.empty() ? JNI_TRUE : JNI_FALSE;
        if (m == "containsKey") return self->obj_fields.count(args.s0) > 0 ? JNI_TRUE : JNI_FALSE;
    }
    if (self && (self->class_name == "java/util/HashSet" || self->class_name == "java/util/Set") && m == "isEmpty") {
        return self->obj_array.empty() ? JNI_TRUE : JNI_FALSE;
    }
    if (self && self->class_name == "java/util/Iterator" && m == "hasNext") {
        return self->int_fields["cursor"] < static_cast<int64_t>(self->obj_array.size()) ? JNI_TRUE : JNI_FALSE;
    }
    if (m == "exists" && self && self->class_name == "java/io/File") {
        return access(self->str_value.c_str(), F_OK) == 0 ? JNI_TRUE : JNI_FALSE;
    }
    if (m == "loadLibraryStatic" || m == "isValid" || m == "isScreenOn" || m == "isInteractive" ||
        m == "playCoreApiMissing") {
        return JNI_TRUE;
    }
    if (m == "isEmpty" && self) {
        if (self->class_name == "java/util/ArrayList") return self->obj_array.empty() ? JNI_TRUE : JNI_FALSE;
        return self->str_value.empty() ? JNI_TRUE : JNI_FALSE;
    }
    if (self && self->class_name == "android/view/KeyCharacterMap" && m == "get") {
        /* args.i0 = Android keyCode */
        if (args.i0 >= 7 && args.i0 <= 16) return '0' + (args.i0 - 7);
        if (args.i0 >= 29 && args.i0 <= 54) {
            char ch = static_cast<char>('a' + (args.i0 - 29));
            if (args.i1 & 0x1) ch = static_cast<char>('A' + (args.i0 - 29));
            return ch;
        }
        if (args.i0 == 62) return ' ';
        if (args.i0 == 66) return '\n';
        if (args.i0 == 61) return '\t';
        return 0;
    }
    if (self && self->class_name == "android/view/InputDevice") {
        if (m == "supportsSource") {
            int64_t srcs = self->int_fields["sources"];
            return ((srcs & args.i0) == args.i0) ? JNI_TRUE : JNI_FALSE;
        }
        if (m == "isVirtual") return JNI_FALSE;
        if (m == "isExternal") return (self->int_fields["id"] >= 2) ? JNI_TRUE : JNI_FALSE;
    }
    if (self && self->class_name == "android/view/KeyEvent") {
        int64_t ms = self->int_fields["metaState"];
        if (m == "isCtrlPressed") return (ms & 0x1000) != 0 ? JNI_TRUE : JNI_FALSE;
        if (m == "isShiftPressed") return (ms & 0x1) != 0 ? JNI_TRUE : JNI_FALSE;
        if (m == "isAltPressed") return (ms & 0x2) != 0 ? JNI_TRUE : JNI_FALSE;
        if (m == "isCapsLockOn" || m == "isNumLockOn" || m == "isMetaPressed") return JNI_FALSE;
    }
    if (m == "hasNext" && self && self->class_name == "java/util/Scanner") {
        return !self->str_value.empty() ? JNI_TRUE : JNI_FALSE;
    }
    if (m == "hasSystemFeature") return JNI_FALSE;
    if (m == "equals") return JNI_FALSE;
    if (log_unhandled_once("bool:" + mk->cls + "." + m + mk->sig)) {
        JLOGW("UNHANDLED CallBooleanMethod: %{public}s.%{public}s%{public}s -> false",
              mk->cls.c_str(), m.c_str(), mk->sig.c_str());
    }
    return JNI_FALSE;
}

static std::atomic<int32_t> g_target_frame_us{8333};
static std::vector<FakeObject*> g_input_device_listeners;
static void (*g_cursor_visible_cb)(bool visible) = nullptr;
static void (*g_quit_cb)() = nullptr;
static std::atomic<bool> g_quit_dispatched{false};

static void notify_ohaudio_pause(bool paused);

static void trigger_host_quit(const char* reason) {
    if (g_quit_dispatched.exchange(true)) return;
    JLOGI("Triggering host quit (reason=%{public}s)", reason ? reason : "unknown");
    notify_ohaudio_pause(true);
    if (g_cursor_visible_cb) {
        g_cursor_visible_cb(true);
    }
    if (g_quit_cb) {
        g_quit_cb();
    }
}

static const char* safe_ohos_str(const char* s, const char* fallback) {
    return (s && s[0] != '\0') ? s : fallback;
}

static void dispatch_void_method(FakeObject* self, MethodKey* mk, jobject arg0_obj) {
    const std::string& m = mk->name;
    if (m == "registerInputDeviceListener" && arg0_obj) {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* listener = reinterpret_cast<FakeObject*>(arg0_obj);
        if (std::find(g_input_device_listeners.begin(), g_input_device_listeners.end(), listener) ==
            g_input_device_listeners.end()) {
            g_input_device_listeners.push_back(listener);
        }
        JLOGI("InputManager.registerInputDeviceListener registered (%zu listeners)",
              g_input_device_listeners.size());
        return;
    }
    if (m == "unregisterInputDeviceListener" && arg0_obj) {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* listener = reinterpret_cast<FakeObject*>(arg0_obj);
        g_input_device_listeners.erase(
            std::remove(g_input_device_listeners.begin(), g_input_device_listeners.end(), listener),
            g_input_device_listeners.end());
        return;
    }
    if (m == "setPointerIcon" && arg0_obj) {
        auto* pi = reinterpret_cast<FakeObject*>(arg0_obj);
        bool vis = (pi->int_fields["type"] != 0);
        if (g_cursor_visible_cb) g_cursor_visible_cb(vis);
        return;
    }
    if (self && self->class_name == "android/content/SharedPreferences$Editor" && m == "apply") {
        auto* ed = reinterpret_cast<unity_host::SharedPrefsEditor*>(self->native_ptr);
        if (ed) {
            bool ok = ed->apply(g_files_dir);
            size_t cnt = ed->store ? ed->store->entries.size() : 0;
            JLOGI("SharedPreferences.apply -> %{public}d entries=%{public}zu path=%{public}s",
                  (int)ok, cnt, ed->store ? ed->store->file_path.c_str() : "");
        }
        return;
    }
    if (m == "start" && self && self->class_name == "android/os/HandlerThread") {
        if (!self->native_ptr) self->native_ptr = new HandlerQueue();
        start_handler_queue_thread(reinterpret_cast<HandlerQueue*>(self->native_ptr), self->str_value);
        return;
    }
    if (m == "sendToTarget" && self && self->class_name == "android/os/Message") {
        auto it_t = self->obj_fields.find("target");
        FakeObject* handler = (it_t != self->obj_fields.end()) ? it_t->second : nullptr;
        enqueue_handler_message(handler, self);
        return;
    }
    if (m == "postFrameCallback" && arg0_obj) {
        static std::mutex s_fc_mu;
        static std::condition_variable s_fc_cv;
        static std::vector<FakeObject*> s_fc_pending;
        static std::atomic<bool> s_fc_started{false};
        if (!s_fc_started.exchange(true)) {
            std::thread([]() {
                FakeObject* boxed_long = nullptr;
                FakeObject* method_obj = nullptr;
                FakeObject* arr_obj = nullptr;
                jclass bridge_cls = get_or_create_class("bitter/jnibridge/JNIBridge");
                jclass fc_cls = get_or_create_class("android/view/Choreographer$FrameCallback");
                MethodKey* do_frame_mk = intern_method(fc_cls, "doFrame", "(J)V", false);
                {
                    std::lock_guard<std::mutex> lk(g_jni_mu);
                    boxed_long = make_immortal_obj(ObjKind::InstanceObj, "java/lang/Long");
                    method_obj = make_immortal_obj(ObjKind::InstanceObj, "java/lang/reflect/Method");
                    method_obj->str_value = "doFrame";
                    method_obj->native_ptr = do_frame_mk;
                    arr_obj = make_immortal_obj(ObjKind::ArrayObj, "[Ljava/lang/Object;");
                    arr_obj->array_len = 1;
                    arr_obj->obj_array = {boxed_long};
                }
                typedef jobject (*jnibridge_invoke_fn)(JNIEnv*, jclass, jlong, jclass, jobject, jobjectArray);
                for (;;) {
                    std::vector<FakeObject*> batch;
                    {
                        std::unique_lock<std::mutex> lk(s_fc_mu);
                        s_fc_cv.wait(lk, []() { return !s_fc_pending.empty(); });
                    }
                    std::this_thread::sleep_for(std::chrono::microseconds(g_target_frame_us.load()));
                    {
                        std::lock_guard<std::mutex> lk(s_fc_mu);
                        batch.swap(s_fc_pending);
                    }
                    struct timespec ts{};
                    clock_gettime(CLOCK_MONOTONIC, &ts);
                    boxed_long->int_fields["value"] = static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
                    auto fn = reinterpret_cast<jnibridge_invoke_fn>(find_registered_native("invoke"));
                    if (!fn) continue;
                    for (FakeObject* cb_proxy : batch) {
                        auto it = cb_proxy->int_fields.find("nativePtr");
                        if (it != cb_proxy->int_fields.end() && it->second != 0) {
                            fn(&g_jni_env, bridge_cls, static_cast<jlong>(it->second), fc_cls, method_obj, arr_obj);
                        }
                    }
                }
            }).detach();
        }
        {
            std::lock_guard<std::mutex> lk(s_fc_mu);
            s_fc_pending.push_back(reinterpret_cast<FakeObject*>(arg0_obj));
        }
        s_fc_cv.notify_one();
        return;
    }
    if ((m == "getMetrics" || m == "getRealMetrics") && arg0_obj) {
        fill_display_metrics(reinterpret_cast<FakeObject*>(arg0_obj));
        return;
    }
    if ((m == "getSize" || m == "getRealSize") && arg0_obj) {
        auto* pt = reinterpret_cast<FakeObject*>(arg0_obj);
        pt->int_fields["x"] = g_win_w.load();
        pt->int_fields["y"] = g_win_h.load();
        return;
    }
    if (m == "getMemoryInfo" && arg0_obj) {
        auto* mi = reinterpret_cast<FakeObject*>(arg0_obj);
        mi->int_fields["availMem"] = 8LL * 1024 * 1024 * 1024;
        mi->int_fields["totalMem"] = 16LL * 1024 * 1024 * 1024;
        mi->int_fields["threshold"] = 256LL * 1024 * 1024;
        mi->int_fields["lowMemory"] = 0;
        return;
    }
    if (m == "finish" || m == "finishAffinity" || m == "finishAndRemoveTask" ||
        m == "killProcess" || m == "exit" ||
        (m == "kill" && mk->cls.find("UnityPlayer") != std::string::npos)) {
        trigger_host_quit(m.c_str());
        return;
    }
    if (m == "reportFullyDrawn" || m == "hidePreservedContent" || m == "disableLogger" ||
        m == "setRequestedOrientation" || m == "addViewToPlayer" || m == "removeViewFromPlayer" ||
        m == "showSoftInput" || m == "hideSoftInput" || m == "setKeepScreenOn" ||
        m == "executeGLThreadJobs" || m == "executeMainThreadJobs" || m == "triggerPermissionResponse" ||
        m == "setThreadPriority" || m == "close") {
        return;
    }
    if (log_unhandled_once("void:" + mk->cls + "." + m + mk->sig)) {
        JLOGI("VoidMethod: %{public}s.%{public}s%{public}s", mk->cls.c_str(), m.c_str(), mk->sig.c_str());
    }
}

/* --------------------------------------------------------------------------
 * JNIInvokeInterface Implementation
 * -------------------------------------------------------------------------- */
static jint vm_DestroyJavaVM(JavaVM*) { return JNI_OK; }
static jint vm_AttachCurrentThread(JavaVM*, JNIEnv** p_env, void*) {
    if (p_env) *p_env = &g_jni_env;
    return JNI_OK;
}
static jint vm_DetachCurrentThread(JavaVM*) { return JNI_OK; }
static jint vm_GetEnv(JavaVM*, void** p_env, jint version) {
    (void)version;
    if (p_env) *p_env = &g_jni_env;
    return JNI_OK;
}
static jint vm_AttachCurrentThreadAsDaemon(JavaVM*, JNIEnv** p_env, void*) {
    if (p_env) *p_env = &g_jni_env;
    return JNI_OK;
}

static const JNIInvokeInterface g_vm_funcs = {
    nullptr, nullptr, nullptr,
    vm_DestroyJavaVM,
    vm_AttachCurrentThread,
    vm_DetachCurrentThread,
    vm_GetEnv,
    vm_AttachCurrentThreadAsDaemon,
};

/* --------------------------------------------------------------------------
 * JNINativeInterface Implementation
 * -------------------------------------------------------------------------- */
static jint jni_GetVersion(JNIEnv*) { return JNI_VERSION_1_6; }
static jclass jni_DefineClass(JNIEnv*, const char* name, jobject, const jbyte*, jsize) {
    return get_or_create_class(name ? name : "Unknown");
}
static jclass jni_FindClass(JNIEnv*, const char* name) {
    return get_or_create_class(name ? name : "java/lang/Object");
}
static jmethodID jni_FromReflectedMethod(JNIEnv*, jobject m) {
    if (!m) return nullptr;
    return reinterpret_cast<jmethodID>(reinterpret_cast<FakeObject*>(m)->native_ptr);
}
static jfieldID jni_FromReflectedField(JNIEnv*, jobject f) {
    if (!f) return nullptr;
    return reinterpret_cast<jfieldID>(reinterpret_cast<FakeObject*>(f)->native_ptr);
}
static jobject jni_ToReflectedMethod(JNIEnv*, jclass, jmethodID mid, jboolean) {
    if (!mid) return nullptr;
    auto* mk = reinterpret_cast<MethodKey*>(mid);
    std::lock_guard<std::mutex> lk(g_jni_mu);
    auto* o = make_obj(ObjKind::InstanceObj, "java/lang/reflect/Method");
    o->str_value = mk->name;
    o->native_ptr = mk;
    return o;
}
static jclass jni_GetSuperclass(JNIEnv*, jclass c) {
    if (!c) return nullptr;
    auto* o = reinterpret_cast<FakeObject*>(c);
    if (o->class_name == "java/lang/Object") return nullptr;
    if (o->class_name == "com/unity3d/player/UnityPlayerForActivityOrService") {
        return get_or_create_class("com/unity3d/player/UnityPlayer");
    }
    if (o->class_name == "android/view/MotionEvent" || o->class_name == "android/view/KeyEvent") {
        return get_or_create_class("android/view/InputEvent");
    }
    return get_or_create_class("java/lang/Object");
}
static jboolean jni_IsAssignableFrom(JNIEnv*, jclass sub, jclass sup) {
    if (!sub || !sup) return JNI_FALSE;
    if (sub == sup) return JNI_TRUE;
    auto* a = reinterpret_cast<FakeObject*>(sub);
    auto* b = reinterpret_cast<FakeObject*>(sup);
    if (b->class_name == "java/lang/Object") return JNI_TRUE;
    if (a->class_name == "com/unity3d/player/UnityPlayerForActivityOrService" &&
        b->class_name == "com/unity3d/player/UnityPlayer") return JNI_TRUE;
    if ((a->class_name == "android/view/MotionEvent" || a->class_name == "android/view/KeyEvent") &&
        b->class_name == "android/view/InputEvent") return JNI_TRUE;
    if (a->class_name == "java/util/HashMap" && b->class_name == "java/util/Map") return JNI_TRUE;
    if (a->class_name == "java/util/HashSet" &&
        (b->class_name == "java/util/Set" || b->class_name == "java/util/Collection")) return JNI_TRUE;
    if ((a->class_name == "java/lang/Integer" || a->class_name == "java/lang/Long" ||
         a->class_name == "java/lang/Float" || a->class_name == "java/lang/Double") &&
        b->class_name == "java/lang/Number") return JNI_TRUE;
    return a->class_name == b->class_name ? JNI_TRUE : JNI_FALSE;
}
static jobject jni_ToReflectedField(JNIEnv*, jclass cls, jfieldID fid, jboolean) {
    if (!fid) return nullptr;
    auto* fk = reinterpret_cast<FieldKey*>(fid);
    std::lock_guard<std::mutex> lk(g_jni_mu);
    auto* o = make_obj(ObjKind::InstanceObj, "java/lang/reflect/Field");
    o->str_value = !fk->sig.empty() ? fk->sig : "Ljava/lang/Object;";
    o->native_ptr = fk;
    o->obj_fields["declaringClass"] = reinterpret_cast<FakeObject*>(
        cls ? cls : get_or_create_class(fk->cls));
    return o;
}

static jint jni_Throw(JNIEnv*, jthrowable) { return 0; }
static jint jni_ThrowNew(JNIEnv*, jclass cls, const char* msg) {
    JLOGE("JNI ThrowNew(%{public}s): %{public}s",
          cls ? reinterpret_cast<FakeObject*>(cls)->class_name.c_str() : "?", msg ? msg : "");
    return 0;
}
static jthrowable jni_ExceptionOccurred(JNIEnv*) { return nullptr; }
static void jni_ExceptionDescribe(JNIEnv*) {}
static void jni_ExceptionClear(JNIEnv*) {}
static void jni_FatalError(JNIEnv*, const char* msg) {
    JLOGE("JNI FatalError: %{public}s", msg ? msg : "");
}

static jint jni_PushLocalFrame(JNIEnv*, jint) {
    tls_local_frames.emplace_back();
    return JNI_OK;
}
static jobject jni_PopLocalFrame(JNIEnv*, jobject res) {
    auto* r = reinterpret_cast<FakeObject*>(res);
    if (!tls_local_frames.empty()) {
        std::vector<FakeObject*> frame = std::move(tls_local_frames.back());
        tls_local_frames.pop_back();
        if (r && r->magic == 0x4A4F424A && !r->immortal) {
            retain_obj(r);
            if (!tls_local_frames.empty()) {
                tls_local_frames.back().push_back(r);
            }
        }
        for (FakeObject* o : frame) {
            release_obj(o);
        }
    }
    return res;
}
static jobject jni_NewGlobalRef(JNIEnv*, jobject obj) {
    return retain_obj(reinterpret_cast<FakeObject*>(obj));
}
static void jni_DeleteGlobalRef(JNIEnv*, jobject obj) {
    release_obj(reinterpret_cast<FakeObject*>(obj));
}
static void jni_DeleteLocalRef(JNIEnv*, jobject obj) {
    auto* o = reinterpret_cast<FakeObject*>(obj);
    if (!o || o->magic != 0x4A4F424A || o->immortal) return;
    if (!tls_local_frames.empty()) {
        auto& frame = tls_local_frames.back();
        for (auto it = frame.rbegin(); it != frame.rend(); ++it) {
            if (*it == o) {
                frame.erase(std::next(it).base());
                break;
            }
        }
    }
    release_obj(o);
}
static jboolean jni_IsSameObject(JNIEnv*, jobject a, jobject b) { return a == b ? JNI_TRUE : JNI_FALSE; }
static jobject jni_NewLocalRef(JNIEnv*, jobject obj) {
    return new_local_ref_internal(reinterpret_cast<FakeObject*>(obj));
}
static jint jni_EnsureLocalCapacity(JNIEnv*, jint) { return JNI_OK; }

static jobject jni_AllocObject(JNIEnv*, jclass cls) {
    std::string cn = cls ? reinterpret_cast<FakeObject*>(cls)->class_name : "java/lang/Object";
    std::lock_guard<std::mutex> lk(g_jni_mu);
    auto* o = make_obj(ObjKind::InstanceObj, cn);
    if (cn == "android/util/DisplayMetrics") fill_display_metrics(o);
    return o;
}
static void init_java_string_from_va(FakeObject* o, const std::string& sig, va_list ap) {
    o->kind = ObjKind::StringObj;
    if (sig.rfind("([B", 0) == 0) {
        va_list cp;
        va_copy(cp, ap);
        jobject arr_obj = va_arg(cp, jobject);
        jint off = 0;
        jint cnt = -1;
        if (sig.rfind("([BII", 0) == 0) {
            off = va_arg(cp, jint);
            cnt = va_arg(cp, jint);
        }
        va_end(cp);
        if (arr_obj) {
            auto* arr = reinterpret_cast<FakeObject*>(arr_obj);
            if (arr->magic == 0x4A4F424A && !arr->raw_array.empty()) {
                size_t total = arr->raw_array.size();
                size_t start = (off >= 0 && static_cast<size_t>(off) <= total) ? static_cast<size_t>(off) : 0;
                size_t len = (cnt >= 0 && start + static_cast<size_t>(cnt) <= total)
                    ? static_cast<size_t>(cnt)
                    : (total - start);
                o->str_value.assign(reinterpret_cast<const char*>(arr->raw_array.data() + start), len);
                o->utf16_value.clear();
                for (unsigned char c : o->str_value) o->utf16_value.push_back(static_cast<uint16_t>(c));
            }
        }
        return;
    }
    if (sig.rfind("([C", 0) == 0) {
        va_list cp;
        va_copy(cp, ap);
        jobject arr_obj = va_arg(cp, jobject);
        jint off = 0;
        jint cnt = -1;
        if (sig.rfind("([CII", 0) == 0) {
            off = va_arg(cp, jint);
            cnt = va_arg(cp, jint);
        }
        va_end(cp);
        if (arr_obj) {
            auto* arr = reinterpret_cast<FakeObject*>(arr_obj);
            if (arr->magic == 0x4A4F424A && !arr->raw_array.empty()) {
                size_t total = arr->raw_array.size() / sizeof(uint16_t);
                const uint16_t* u16 = reinterpret_cast<const uint16_t*>(arr->raw_array.data());
                size_t start = (off >= 0 && static_cast<size_t>(off) <= total) ? static_cast<size_t>(off) : 0;
                size_t len = (cnt >= 0 && start + static_cast<size_t>(cnt) <= total)
                    ? static_cast<size_t>(cnt)
                    : (total - start);
                o->utf16_value.assign(u16 + start, u16 + start + len);
                utf16_to_utf8(o->utf16_value.data(), o->utf16_value.size(), o->str_value);
            }
        }
        return;
    }
    jobject o0 = extract_first_obj_arg(sig, ap);
    if (o0 && reinterpret_cast<FakeObject*>(o0)->magic == 0x4A4F424A) {
        auto* src = reinterpret_cast<FakeObject*>(o0);
        o->str_value = src->str_value;
        o->utf16_value = src->utf16_value;
    }
}

static void init_java_string_from_a(FakeObject* o, const std::string& sig, const jvalue* args) {
    o->kind = ObjKind::StringObj;
    if (!args) return;
    if (sig.rfind("([B", 0) == 0 && args[0].l) {
        auto* arr = reinterpret_cast<FakeObject*>(args[0].l);
        if (arr->magic == 0x4A4F424A && !arr->raw_array.empty()) {
            size_t total = arr->raw_array.size();
            size_t start = 0;
            size_t len = total;
            if (sig.rfind("([BII", 0) == 0) {
                jint off = args[1].i;
                jint cnt = args[2].i;
                start = (off >= 0 && static_cast<size_t>(off) <= total) ? static_cast<size_t>(off) : 0;
                len = (cnt >= 0 && start + static_cast<size_t>(cnt) <= total) ? static_cast<size_t>(cnt) : (total - start);
            }
            o->str_value.assign(reinterpret_cast<const char*>(arr->raw_array.data() + start), len);
            o->utf16_value.clear();
            for (unsigned char c : o->str_value) o->utf16_value.push_back(static_cast<uint16_t>(c));
        }
        return;
    }
    if (sig.rfind("([C", 0) == 0 && args[0].l) {
        auto* arr = reinterpret_cast<FakeObject*>(args[0].l);
        if (arr->magic == 0x4A4F424A && !arr->raw_array.empty()) {
            size_t total = arr->raw_array.size() / sizeof(uint16_t);
            const uint16_t* u16 = reinterpret_cast<const uint16_t*>(arr->raw_array.data());
            size_t start = 0;
            size_t len = total;
            if (sig.rfind("([CII", 0) == 0) {
                jint off = args[1].i;
                jint cnt = args[2].i;
                start = (off >= 0 && static_cast<size_t>(off) <= total) ? static_cast<size_t>(off) : 0;
                len = (cnt >= 0 && start + static_cast<size_t>(cnt) <= total) ? static_cast<size_t>(cnt) : (total - start);
            }
            o->utf16_value.assign(u16 + start, u16 + start + len);
            utf16_to_utf8(o->utf16_value.data(), o->utf16_value.size(), o->str_value);
        }
        return;
    }
    if ((sig[1] == 'L' || sig[1] == '[') && args[0].l) {
        auto* src = reinterpret_cast<FakeObject*>(args[0].l);
        if (src->magic == 0x4A4F424A) {
            o->str_value = src->str_value;
            o->utf16_value = src->utf16_value;
        }
    }
}

static jobject jni_NewObjectV(JNIEnv* env, jclass cls, jmethodID mid, va_list ap) {
    auto* o = reinterpret_cast<FakeObject*>(jni_AllocObject(env, cls));
    if (o && mid) {
        auto* mk = reinterpret_cast<MethodKey*>(mid);
        if (o->class_name == "java/lang/String") {
            init_java_string_from_va(o, mk->sig, ap);
            return o;
        }
        if (o->class_name == "android/os/Handler" &&
            mk->sig == "(Landroid/os/Looper;Landroid/os/Handler$Callback;)V") {
            va_list cp;
            va_copy(cp, ap);
            jobject lp = va_arg(cp, jobject);
            jobject cb = va_arg(cp, jobject);
            va_end(cp);
            o->obj_fields["looper"] = reinterpret_cast<FakeObject*>(lp);
            o->obj_fields["callback"] = reinterpret_cast<FakeObject*>(cb);
            return o;
        }
        std::string s0 = extract_first_str_arg(mk->sig, ap);
        if (!s0.empty()) {
            o->str_value = s0;
        } else {
            jobject o0 = extract_first_obj_arg(mk->sig, ap);
            if (o0 && reinterpret_cast<FakeObject*>(o0)->magic == 0x4A4F424A) {
                o->str_value = reinterpret_cast<FakeObject*>(o0)->str_value;
                if (o->class_name == "android/os/Handler") {
                    o->obj_fields["looper"] = reinterpret_cast<FakeObject*>(o0);
                }
            }
        }
    }
    return o;
}
static jobject jni_NewObjectA(JNIEnv* env, jclass cls, jmethodID mid, const jvalue* args) {
    auto* o = reinterpret_cast<FakeObject*>(jni_AllocObject(env, cls));
    if (o && mid && args) {
        auto* mk = reinterpret_cast<MethodKey*>(mid);
        if (o->class_name == "java/lang/String") {
            init_java_string_from_a(o, mk->sig, args);
            return o;
        }
        if (o->class_name == "android/os/Handler" &&
            mk->sig == "(Landroid/os/Looper;Landroid/os/Handler$Callback;)V") {
            o->obj_fields["looper"] = reinterpret_cast<FakeObject*>(args[0].l);
            o->obj_fields["callback"] = reinterpret_cast<FakeObject*>(args[1].l);
            return o;
        }
        if (mk->sig.size() >= 2 && (mk->sig[1] == 'L' || mk->sig[1] == '[') && args[0].l) {
            auto* s = reinterpret_cast<FakeObject*>(args[0].l);
            if (s->magic == 0x4A4F424A) o->str_value = s->str_value;
        }
    }
    return o;
}
static jobject jni_NewObject(JNIEnv* env, jclass cls, jmethodID mid, ...) {
    va_list ap;
    va_start(ap, mid);
    jobject r = jni_NewObjectV(env, cls, mid, ap);
    va_end(ap);
    return r;
}

static jclass jni_GetObjectClass(JNIEnv*, jobject obj) {
    if (!obj) return get_or_create_class("java/lang/Object");
    auto* o = reinterpret_cast<FakeObject*>(obj);
    if (o->kind == ObjKind::ClassObj) return get_or_create_class("java/lang/Class");
    return get_or_create_class(o->class_name);
}
static jboolean jni_IsInstanceOf(JNIEnv* env, jobject obj, jclass cls) {
    if (!obj) return JNI_TRUE;
    return jni_IsAssignableFrom(env, jni_GetObjectClass(env, obj), cls);
}
static jmethodID jni_GetMethodID(JNIEnv*, jclass cls, const char* name, const char* sig) {
    return reinterpret_cast<jmethodID>(intern_method(cls, name, sig, false));
}
static jmethodID jni_GetStaticMethodID(JNIEnv*, jclass cls, const char* name, const char* sig) {
    return reinterpret_cast<jmethodID>(intern_method(cls, name, sig, true));
}
static jfieldID jni_GetFieldID(JNIEnv*, jclass cls, const char* name, const char* sig) {
    return reinterpret_cast<jfieldID>(intern_field(cls, name, sig, false));
}
static jfieldID jni_GetStaticFieldID(JNIEnv*, jclass cls, const char* name, const char* sig) {
    return reinterpret_cast<jfieldID>(intern_field(cls, name, sig, true));
}

/* Instance Call*Method */
static jobject jni_CallObjectMethodV(JNIEnv*, jobject obj, jmethodID mid, va_list ap) {
    auto* mk = reinterpret_cast<MethodKey*>(mid);
    if (!mk) return nullptr;
    return dispatch_object_method(reinterpret_cast<FakeObject*>(obj), mk, extract_call_args_v(mk->sig, ap));
}
static jobject jni_CallObjectMethodA(JNIEnv*, jobject obj, jmethodID mid, const jvalue* args) {
    auto* mk = reinterpret_cast<MethodKey*>(mid);
    if (!mk) return nullptr;
    return dispatch_object_method(reinterpret_cast<FakeObject*>(obj), mk, extract_call_args_a(mk->sig, args));
}
static jobject jni_CallObjectMethod(JNIEnv* env, jobject obj, jmethodID mid, ...) {
    va_list ap; va_start(ap, mid);
    jobject r = jni_CallObjectMethodV(env, obj, mid, ap);
    va_end(ap); return r;
}

static jboolean jni_CallBooleanMethodV(JNIEnv*, jobject obj, jmethodID mid, va_list ap) {
    if (!mid) return JNI_FALSE;
    auto* mk = reinterpret_cast<MethodKey*>(mid);
    return dispatch_boolean_method(reinterpret_cast<FakeObject*>(obj), mk, extract_call_args_v(mk->sig, ap));
}
static jboolean jni_CallBooleanMethodA(JNIEnv*, jobject obj, jmethodID mid, const jvalue* args) {
    if (!mid) return JNI_FALSE;
    auto* mk = reinterpret_cast<MethodKey*>(mid);
    return dispatch_boolean_method(reinterpret_cast<FakeObject*>(obj), mk, extract_call_args_a(mk->sig, args));
}
static jboolean jni_CallBooleanMethod(JNIEnv* env, jobject obj, jmethodID mid, ...) {
    va_list ap; va_start(ap, mid); jboolean r = jni_CallBooleanMethodV(env, obj, mid, ap); va_end(ap); return r;
}

static jbyte jni_CallByteMethodV(JNIEnv*, jobject, jmethodID, va_list) { return 0; }
static jbyte jni_CallByteMethodA(JNIEnv*, jobject, jmethodID, const jvalue*) { return 0; }
static jbyte jni_CallByteMethod(JNIEnv*, jobject, jmethodID, ...) { return 0; }
static jchar jni_CallCharMethodV(JNIEnv*, jobject, jmethodID, va_list) { return 0; }
static jchar jni_CallCharMethodA(JNIEnv*, jobject, jmethodID, const jvalue*) { return 0; }
static jchar jni_CallCharMethod(JNIEnv*, jobject, jmethodID, ...) { return 0; }
static jshort jni_CallShortMethodV(JNIEnv*, jobject, jmethodID, va_list) { return 0; }
static jshort jni_CallShortMethodA(JNIEnv*, jobject, jmethodID, const jvalue*) { return 0; }
static jshort jni_CallShortMethod(JNIEnv*, jobject, jmethodID, ...) { return 0; }

static jint jni_CallIntMethodV(JNIEnv*, jobject obj, jmethodID mid, va_list ap) {
    if (!mid) return 0;
    auto* mk = reinterpret_cast<MethodKey*>(mid);
    return dispatch_int_method(reinterpret_cast<FakeObject*>(obj), mk, extract_call_args_v(mk->sig, ap));
}
static jint jni_CallIntMethodA(JNIEnv*, jobject obj, jmethodID mid, const jvalue* args) {
    if (!mid) return 0;
    auto* mk = reinterpret_cast<MethodKey*>(mid);
    return dispatch_int_method(reinterpret_cast<FakeObject*>(obj), mk, extract_call_args_a(mk->sig, args));
}
static jint jni_CallIntMethod(JNIEnv* env, jobject obj, jmethodID mid, ...) {
    va_list ap; va_start(ap, mid); jint r = jni_CallIntMethodV(env, obj, mid, ap); va_end(ap); return r;
}

static jlong dispatch_long_method(FakeObject* self, MethodKey* mk, const JniCallArgs& args) {
    const std::string& m = mk->name;
    if (self && self->class_name == "android/content/SharedPreferences" && m == "getLong") {
        auto* store = reinterpret_cast<unity_host::SharedPrefsStore*>(self->native_ptr);
        if (store) {
            std::lock_guard<std::mutex> lk(store->mu);
            store->ensure_loaded(g_files_dir);
            auto it = store->entries.find(args.s0);
            if (it != store->entries.end()) return static_cast<jlong>(it->second.i);
        }
        return args.j1;
    }
    if (self) {
        if (m == "longValue") {
            auto it = self->int_fields.find("value");
            return it != self->int_fields.end() ? it->second : 0;
        }
        if (self->class_name == "android/view/MotionEvent" || self->class_name == "android/view/KeyEvent") {
            if (m == "getEventTime") return self->int_fields["eventTime"];
            if (m == "getDownTime") return self->int_fields["downTime"];
        }
    }
    if (log_unhandled_once("long:" + mk->cls + "." + m + mk->sig)) {
        JLOGW("UNHANDLED CallLongMethod: %{public}s.%{public}s", mk->cls.c_str(), m.c_str());
    }
    return 0;
}

static jlong jni_CallLongMethodV(JNIEnv*, jobject obj, jmethodID mid, va_list ap) {
    if (!mid) return 0;
    auto* mk = reinterpret_cast<MethodKey*>(mid);
    return dispatch_long_method(reinterpret_cast<FakeObject*>(obj), mk, extract_call_args_v(mk->sig, ap));
}
static jlong jni_CallLongMethodA(JNIEnv*, jobject obj, jmethodID mid, const jvalue* args) {
    if (!mid) return 0;
    auto* mk = reinterpret_cast<MethodKey*>(mid);
    return dispatch_long_method(reinterpret_cast<FakeObject*>(obj), mk, extract_call_args_a(mk->sig, args));
}
static jlong jni_CallLongMethod(JNIEnv* e, jobject o, jmethodID m, ...) { va_list a; va_start(a, m); jlong r = jni_CallLongMethodV(e, o, m, a); va_end(a); return r; }

static jfloat jni_CallFloatMethodV(JNIEnv*, jobject obj, jmethodID mid, va_list ap) {
    if (!mid) return 0.0f;
    auto* mk = reinterpret_cast<MethodKey*>(mid);
    return dispatch_float_method(reinterpret_cast<FakeObject*>(obj), mk, extract_call_args_v(mk->sig, ap));
}
static jfloat jni_CallFloatMethodA(JNIEnv*, jobject obj, jmethodID mid, const jvalue* args) {
    if (!mid) return 0.0f;
    auto* mk = reinterpret_cast<MethodKey*>(mid);
    return dispatch_float_method(reinterpret_cast<FakeObject*>(obj), mk, extract_call_args_a(mk->sig, args));
}
static jfloat jni_CallFloatMethod(JNIEnv* env, jobject obj, jmethodID mid, ...) {
    va_list ap; va_start(ap, mid); jfloat r = jni_CallFloatMethodV(env, obj, mid, ap); va_end(ap); return r;
}

static jdouble jni_CallDoubleMethodV(JNIEnv*, jobject, jmethodID, va_list) { return 0.0; }
static jdouble jni_CallDoubleMethodA(JNIEnv*, jobject, jmethodID, const jvalue*) { return 0.0; }
static jdouble jni_CallDoubleMethod(JNIEnv*, jobject, jmethodID, ...) { return 0.0; }

static void jni_CallVoidMethodV(JNIEnv*, jobject obj, jmethodID mid, va_list ap) {
    if (!mid) return;
    auto* mk = reinterpret_cast<MethodKey*>(mid);
    dispatch_void_method(reinterpret_cast<FakeObject*>(obj), mk, extract_first_obj_arg(mk->sig, ap));
}
static void jni_CallVoidMethodA(JNIEnv*, jobject obj, jmethodID mid, const jvalue* args) {
    if (!mid) return;
    auto* mk = reinterpret_cast<MethodKey*>(mid);
    jobject o0 = (args && mk->sig.size() >= 2 && (mk->sig[1] == 'L' || mk->sig[1] == '[')) ? args[0].l : nullptr;
    dispatch_void_method(reinterpret_cast<FakeObject*>(obj), mk, o0);
}
static void jni_CallVoidMethod(JNIEnv* env, jobject obj, jmethodID mid, ...) {
    va_list ap; va_start(ap, mid); jni_CallVoidMethodV(env, obj, mid, ap); va_end(ap);
}

/* Nonvirtual forwards */
static jobject jni_CallNonvirtualObjectMethodV(JNIEnv* e, jobject o, jclass, jmethodID m, va_list a) { return jni_CallObjectMethodV(e, o, m, a); }
static jobject jni_CallNonvirtualObjectMethodA(JNIEnv* e, jobject o, jclass, jmethodID m, const jvalue* a) { return jni_CallObjectMethodA(e, o, m, a); }
static jobject jni_CallNonvirtualObjectMethod(JNIEnv* e, jobject o, jclass c, jmethodID m, ...) { va_list a; va_start(a, m); jobject r = jni_CallNonvirtualObjectMethodV(e, o, c, m, a); va_end(a); return r; }
static jboolean jni_CallNonvirtualBooleanMethodV(JNIEnv* e, jobject o, jclass, jmethodID m, va_list a) { return jni_CallBooleanMethodV(e, o, m, a); }
static jboolean jni_CallNonvirtualBooleanMethodA(JNIEnv* e, jobject o, jclass, jmethodID m, const jvalue* a) { return jni_CallBooleanMethodA(e, o, m, a); }
static jboolean jni_CallNonvirtualBooleanMethod(JNIEnv* e, jobject o, jclass c, jmethodID m, ...) { va_list a; va_start(a, m); jboolean r = jni_CallNonvirtualBooleanMethodV(e, o, c, m, a); va_end(a); return r; }
static jbyte jni_CallNonvirtualByteMethodV(JNIEnv*, jobject, jclass, jmethodID, va_list) { return 0; }
static jbyte jni_CallNonvirtualByteMethodA(JNIEnv*, jobject, jclass, jmethodID, const jvalue*) { return 0; }
static jbyte jni_CallNonvirtualByteMethod(JNIEnv*, jobject, jclass, jmethodID, ...) { return 0; }
static jchar jni_CallNonvirtualCharMethodV(JNIEnv*, jobject, jclass, jmethodID, va_list) { return 0; }
static jchar jni_CallNonvirtualCharMethodA(JNIEnv*, jobject, jclass, jmethodID, const jvalue*) { return 0; }
static jchar jni_CallNonvirtualCharMethod(JNIEnv*, jobject, jclass, jmethodID, ...) { return 0; }
static jshort jni_CallNonvirtualShortMethodV(JNIEnv*, jobject, jclass, jmethodID, va_list) { return 0; }
static jshort jni_CallNonvirtualShortMethodA(JNIEnv*, jobject, jclass, jmethodID, const jvalue*) { return 0; }
static jshort jni_CallNonvirtualShortMethod(JNIEnv*, jobject, jclass, jmethodID, ...) { return 0; }
static jint jni_CallNonvirtualIntMethodV(JNIEnv* e, jobject o, jclass, jmethodID m, va_list a) { return jni_CallIntMethodV(e, o, m, a); }
static jint jni_CallNonvirtualIntMethodA(JNIEnv* e, jobject o, jclass, jmethodID m, const jvalue* a) { return jni_CallIntMethodA(e, o, m, a); }
static jint jni_CallNonvirtualIntMethod(JNIEnv* e, jobject o, jclass c, jmethodID m, ...) { va_list a; va_start(a, m); jint r = jni_CallNonvirtualIntMethodV(e, o, c, m, a); va_end(a); return r; }
static jlong jni_CallNonvirtualLongMethodV(JNIEnv*, jobject, jclass, jmethodID, va_list) { return 0; }
static jlong jni_CallNonvirtualLongMethodA(JNIEnv*, jobject, jclass, jmethodID, const jvalue*) { return 0; }
static jlong jni_CallNonvirtualLongMethod(JNIEnv*, jobject, jclass, jmethodID, ...) { return 0; }
static jfloat jni_CallNonvirtualFloatMethodV(JNIEnv* e, jobject o, jclass, jmethodID m, va_list a) { return jni_CallFloatMethodV(e, o, m, a); }
static jfloat jni_CallNonvirtualFloatMethodA(JNIEnv* e, jobject o, jclass, jmethodID m, const jvalue* a) { return jni_CallFloatMethodA(e, o, m, a); }
static jfloat jni_CallNonvirtualFloatMethod(JNIEnv* e, jobject o, jclass c, jmethodID m, ...) { va_list a; va_start(a, m); jfloat r = jni_CallNonvirtualFloatMethodV(e, o, c, m, a); va_end(a); return r; }
static jdouble jni_CallNonvirtualDoubleMethodV(JNIEnv*, jobject, jclass, jmethodID, va_list) { return 0.0; }
static jdouble jni_CallNonvirtualDoubleMethodA(JNIEnv*, jobject, jclass, jmethodID, const jvalue*) { return 0.0; }
static jdouble jni_CallNonvirtualDoubleMethod(JNIEnv*, jobject, jclass, jmethodID, ...) { return 0.0; }
static void jni_CallNonvirtualVoidMethodV(JNIEnv* e, jobject o, jclass, jmethodID m, va_list a) { jni_CallVoidMethodV(e, o, m, a); }
static void jni_CallNonvirtualVoidMethodA(JNIEnv* e, jobject o, jclass, jmethodID m, const jvalue* a) { jni_CallVoidMethodA(e, o, m, a); }
static void jni_CallNonvirtualVoidMethod(JNIEnv* e, jobject o, jclass c, jmethodID m, ...) { va_list a; va_start(a, m); jni_CallNonvirtualVoidMethodV(e, o, c, m, a); va_end(a); }

/* Instance Fields */
static jobject jni_GetObjectField(JNIEnv*, jobject obj, jfieldID fid) {
    if (!obj || !fid) return nullptr;
    auto* o = reinterpret_cast<FakeObject*>(obj);
    auto* fk = reinterpret_cast<FieldKey*>(fid);
    auto it = o->obj_fields.find(fk->name);
    if (it != o->obj_fields.end()) return new_local_ref_internal(it->second);
    if (fk->name == "mUnityPlayer") return g_unity_player_obj;
    if (fk->name == "sourceDir" || fk->name == "publicSourceDir") return make_jstring(g_data_apk_path);
    if (fk->name == "nativeLibraryDir") return make_jstring("/data/storage/el1/bundle/libs/arm64");
    if (fk->name == "dataDir") return make_jstring(g_files_dir);
    return nullptr;
}
static jboolean jni_GetBooleanField(JNIEnv*, jobject obj, jfieldID fid) {
    if (!obj || !fid) return JNI_FALSE;
    auto* o = reinterpret_cast<FakeObject*>(obj);
    auto* fk = reinterpret_cast<FieldKey*>(fid);
    return o->int_fields[fk->name] ? JNI_TRUE : JNI_FALSE;
}
static jbyte jni_GetByteField(JNIEnv*, jobject, jfieldID) { return 0; }
static jchar jni_GetCharField(JNIEnv*, jobject, jfieldID) { return 0; }
static jshort jni_GetShortField(JNIEnv*, jobject, jfieldID) { return 0; }
static jint jni_GetIntField(JNIEnv*, jobject obj, jfieldID fid) {
    if (!obj || !fid) return 0;
    auto* o = reinterpret_cast<FakeObject*>(obj);
    auto* fk = reinterpret_cast<FieldKey*>(fid);
    auto it = o->int_fields.find(fk->name);
    return it != o->int_fields.end() ? static_cast<jint>(it->second) : 0;
}
static jlong jni_GetLongField(JNIEnv*, jobject obj, jfieldID fid) {
    if (!obj || !fid) return 0;
    auto* o = reinterpret_cast<FakeObject*>(obj);
    auto* fk = reinterpret_cast<FieldKey*>(fid);
    auto it = o->int_fields.find(fk->name);
    return it != o->int_fields.end() ? static_cast<jlong>(it->second) : 0;
}
static jfloat jni_GetFloatField(JNIEnv*, jobject obj, jfieldID fid) {
    if (!obj || !fid) return 0.0f;
    auto* o = reinterpret_cast<FakeObject*>(obj);
    auto* fk = reinterpret_cast<FieldKey*>(fid);
    auto it = o->float_fields.find(fk->name);
    return it != o->float_fields.end() ? static_cast<jfloat>(it->second) : 0.0f;
}
static jdouble jni_GetDoubleField(JNIEnv*, jobject obj, jfieldID fid) {
    if (!obj || !fid) return 0.0;
    auto* o = reinterpret_cast<FakeObject*>(obj);
    auto* fk = reinterpret_cast<FieldKey*>(fid);
    auto it = o->float_fields.find(fk->name);
    return it != o->float_fields.end() ? it->second : 0.0;
}

static void jni_SetObjectField(JNIEnv*, jobject obj, jfieldID fid, jobject val) {
    if (!obj || !fid) return;
    auto* o = reinterpret_cast<FakeObject*>(obj);
    const std::string& fname = reinterpret_cast<FieldKey*>(fid)->name;
    auto* nv = reinterpret_cast<FakeObject*>(val);
    retain_obj(nv);
    auto it = o->obj_fields.find(fname);
    if (it != o->obj_fields.end()) {
        release_obj(it->second);
    }
    o->obj_fields[fname] = nv;
}
static void jni_SetBooleanField(JNIEnv*, jobject obj, jfieldID fid, jboolean val) {
    if (obj && fid) reinterpret_cast<FakeObject*>(obj)->int_fields[reinterpret_cast<FieldKey*>(fid)->name] = val;
}
static void jni_SetByteField(JNIEnv*, jobject, jfieldID, jbyte) {}
static void jni_SetCharField(JNIEnv*, jobject, jfieldID, jchar) {}
static void jni_SetShortField(JNIEnv*, jobject, jfieldID, jshort) {}
static void jni_SetIntField(JNIEnv*, jobject obj, jfieldID fid, jint val) {
    if (obj && fid) reinterpret_cast<FakeObject*>(obj)->int_fields[reinterpret_cast<FieldKey*>(fid)->name] = val;
}
static void jni_SetLongField(JNIEnv*, jobject obj, jfieldID fid, jlong val) {
    if (obj && fid) reinterpret_cast<FakeObject*>(obj)->int_fields[reinterpret_cast<FieldKey*>(fid)->name] = val;
}
static void jni_SetFloatField(JNIEnv*, jobject obj, jfieldID fid, jfloat val) {
    if (obj && fid) reinterpret_cast<FakeObject*>(obj)->float_fields[reinterpret_cast<FieldKey*>(fid)->name] = val;
}
static void jni_SetDoubleField(JNIEnv*, jobject obj, jfieldID fid, jdouble val) {
    if (obj && fid) reinterpret_cast<FakeObject*>(obj)->float_fields[reinterpret_cast<FieldKey*>(fid)->name] = val;
}

/* Static Call*Method */
static jobject jni_CallStaticObjectMethodV(JNIEnv* e, jclass c, jmethodID m, va_list a) { return jni_CallObjectMethodV(e, c, m, a); }
static jobject jni_CallStaticObjectMethodA(JNIEnv* e, jclass c, jmethodID m, const jvalue* a) { return jni_CallObjectMethodA(e, c, m, a); }
static jobject jni_CallStaticObjectMethod(JNIEnv* e, jclass c, jmethodID m, ...) { va_list a; va_start(a, m); jobject r = jni_CallStaticObjectMethodV(e, c, m, a); va_end(a); return r; }
static jboolean jni_CallStaticBooleanMethodV(JNIEnv* e, jclass c, jmethodID m, va_list a) { return jni_CallBooleanMethodV(e, c, m, a); }
static jboolean jni_CallStaticBooleanMethodA(JNIEnv* e, jclass c, jmethodID m, const jvalue* a) { return jni_CallBooleanMethodA(e, c, m, a); }
static jboolean jni_CallStaticBooleanMethod(JNIEnv* e, jclass c, jmethodID m, ...) { va_list a; va_start(a, m); jboolean r = jni_CallStaticBooleanMethodV(e, c, m, a); va_end(a); return r; }
static jbyte jni_CallStaticByteMethodV(JNIEnv*, jclass, jmethodID, va_list) { return 0; }
static jbyte jni_CallStaticByteMethodA(JNIEnv*, jclass, jmethodID, const jvalue*) { return 0; }
static jbyte jni_CallStaticByteMethod(JNIEnv*, jclass, jmethodID, ...) { return 0; }
static jchar jni_CallStaticCharMethodV(JNIEnv*, jclass, jmethodID, va_list) { return 0; }
static jchar jni_CallStaticCharMethodA(JNIEnv*, jclass, jmethodID, const jvalue*) { return 0; }
static jchar jni_CallStaticCharMethod(JNIEnv*, jclass, jmethodID, ...) { return 0; }
static jshort jni_CallStaticShortMethodV(JNIEnv*, jclass, jmethodID, va_list) { return 0; }
static jshort jni_CallStaticShortMethodA(JNIEnv*, jclass, jmethodID, const jvalue*) { return 0; }
static jshort jni_CallStaticShortMethod(JNIEnv*, jclass, jmethodID, ...) { return 0; }
static jint jni_CallStaticIntMethodV(JNIEnv* e, jclass c, jmethodID m, va_list a) { return jni_CallIntMethodV(e, c, m, a); }
static jint jni_CallStaticIntMethodA(JNIEnv* e, jclass c, jmethodID m, const jvalue* a) { return jni_CallIntMethodA(e, c, m, a); }
static jint jni_CallStaticIntMethod(JNIEnv* e, jclass c, jmethodID m, ...) { va_list a; va_start(a, m); jint r = jni_CallStaticIntMethodV(e, c, m, a); va_end(a); return r; }
static jlong jni_CallStaticLongMethodV(JNIEnv*, jclass, jmethodID, va_list) { return 0; }
static jlong jni_CallStaticLongMethodA(JNIEnv*, jclass, jmethodID, const jvalue*) { return 0; }
static jlong jni_CallStaticLongMethod(JNIEnv*, jclass, jmethodID, ...) { return 0; }
static jfloat jni_CallStaticFloatMethodV(JNIEnv* e, jclass c, jmethodID m, va_list a) { return jni_CallFloatMethodV(e, c, m, a); }
static jfloat jni_CallStaticFloatMethodA(JNIEnv* e, jclass c, jmethodID m, const jvalue* a) { return jni_CallFloatMethodA(e, c, m, a); }
static jfloat jni_CallStaticFloatMethod(JNIEnv* e, jclass c, jmethodID m, ...) { va_list a; va_start(a, m); jfloat r = jni_CallStaticFloatMethodV(e, c, m, a); va_end(a); return r; }
static jdouble jni_CallStaticDoubleMethodV(JNIEnv*, jclass, jmethodID, va_list) { return 0.0; }
static jdouble jni_CallStaticDoubleMethodA(JNIEnv*, jclass, jmethodID, const jvalue*) { return 0.0; }
static jdouble jni_CallStaticDoubleMethod(JNIEnv*, jclass, jmethodID, ...) { return 0.0; }
static void jni_CallStaticVoidMethodV(JNIEnv* e, jclass c, jmethodID m, va_list a) { jni_CallVoidMethodV(e, c, m, a); }
static void jni_CallStaticVoidMethodA(JNIEnv* e, jclass c, jmethodID m, const jvalue* a) { jni_CallVoidMethodA(e, c, m, a); }
static void jni_CallStaticVoidMethod(JNIEnv* e, jclass c, jmethodID m, ...) { va_list a; va_start(a, m); jni_CallStaticVoidMethodV(e, c, m, a); va_end(a); }

/* Static Fields */
static jobject jni_GetStaticObjectField(JNIEnv*, jclass, jfieldID fid) {
    if (!fid) return nullptr;
    auto* fk = reinterpret_cast<FieldKey*>(fid);
    if (fk->name == "currentActivity" || fk->name == "currentContext") return g_context_obj;
    if (fk->name == "MEDIA_MOUNTED") return make_jstring("mounted");
    if (fk->name == "MODEL") {
        return make_jstring(safe_ohos_str(OH_GetMarketName(),
                            safe_ohos_str(OH_GetProductModel(), "HarmonyOS Device")));
    }
    if (fk->name == "MANUFACTURER") return make_jstring(safe_ohos_str(OH_GetManufacture(), "HUAWEI"));
    if (fk->name == "BRAND") return make_jstring(safe_ohos_str(OH_GetBrand(), "HUAWEI"));
    if (fk->name == "DEVICE" || fk->name == "PRODUCT") {
        return make_jstring(safe_ohos_str(OH_GetProductModel(), "HarmonyOS"));
    }
    if (fk->name == "HARDWARE" || fk->name == "BOARD") return make_jstring("kirin");
    if (fk->name == "RELEASE") return make_jstring("13");
    if (fk->name == "CPU_ABI") return make_jstring("arm64-v8a");
    if (fk->name == "SUPPORTED_ABIS" || fk->name == "SUPPORTED_64_BIT_ABIS") {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        auto* arr = make_obj(ObjKind::ArrayObj, "[Ljava/lang/String;");
        arr->array_len = 1;
        auto* s = make_obj(ObjKind::StringObj, "java/lang/String");
        s->str_value = "arm64-v8a";
        arr->obj_array.push_back(s);
        return arr;
    }
    if (fk->sig == "Ljava/lang/String;") return make_jstring("");
    return nullptr;
}
static jboolean jni_GetStaticBooleanField(JNIEnv*, jclass, jfieldID) { return JNI_FALSE; }
static jbyte jni_GetStaticByteField(JNIEnv*, jclass, jfieldID) { return 0; }
static jchar jni_GetStaticCharField(JNIEnv*, jclass, jfieldID) { return 0; }
static jshort jni_GetStaticShortField(JNIEnv*, jclass, jfieldID) { return 0; }
static jint jni_GetStaticIntField(JNIEnv*, jclass, jfieldID fid) {
    if (!fid) return 0;
    auto* fk = reinterpret_cast<FieldKey*>(fid);
    if (fk->name == "SDK_INT") return 33;
    if (fk->name == "COLOR_FormatYUV420Planar") return 19;
    if (fk->name == "COLOR_FormatYUV420SemiPlanar") return 21;
    if (fk->name == "COLOR_QCOM_FormatYUV420SemiPlanar") return 0x7FA30C00;
    if (fk->name == "COLOR_TI_FormatYUV420PackedSemiPlanar") return 0x7F000100;
    if (fk->name == "COLOR_FormatYUV420Flexible") return 0x7F420888;
    if (fk->name == "COLOR_FormatSurface") return 0x7F000789;
    return 0;
}
static jlong jni_GetStaticLongField(JNIEnv*, jclass, jfieldID) { return 0; }
static jfloat jni_GetStaticFloatField(JNIEnv*, jclass, jfieldID) { return 0.0f; }
static jdouble jni_GetStaticDoubleField(JNIEnv*, jclass, jfieldID) { return 0.0; }
static void jni_SetStaticObjectField(JNIEnv*, jclass, jfieldID, jobject) {}
static void jni_SetStaticBooleanField(JNIEnv*, jclass, jfieldID, jboolean) {}
static void jni_SetStaticByteField(JNIEnv*, jclass, jfieldID, jbyte) {}
static void jni_SetStaticCharField(JNIEnv*, jclass, jfieldID, jchar) {}
static void jni_SetStaticShortField(JNIEnv*, jclass, jfieldID, jshort) {}
static void jni_SetStaticIntField(JNIEnv*, jclass, jfieldID, jint) {}
static void jni_SetStaticLongField(JNIEnv*, jclass, jfieldID, jlong) {}
static void jni_SetStaticFloatField(JNIEnv*, jclass, jfieldID, jfloat) {}
static void jni_SetStaticDoubleField(JNIEnv*, jclass, jfieldID, jdouble) {}

/* Strings */
static jstring jni_NewString(JNIEnv*, const jchar* chars, jsize len) {
    std::string utf8;
    if (chars && len > 0) {
        utf16_to_utf8(chars, static_cast<size_t>(len), utf8);
    }
    auto* s = make_jstring(utf8);
    if (chars && len > 0) s->utf16_value.assign(chars, chars + len);
    return s;
}
static jsize jni_GetStringLength(JNIEnv*, jstring str) {
    return str ? static_cast<jsize>(reinterpret_cast<FakeObject*>(str)->utf16_value.size()) : 0;
}
static const jchar* jni_GetStringChars(JNIEnv*, jstring str, jboolean* isCopy) {
    if (isCopy) *isCopy = JNI_FALSE;
    return str ? reinterpret_cast<FakeObject*>(str)->utf16_value.data() : nullptr;
}
static void jni_ReleaseStringChars(JNIEnv*, jstring, const jchar*) {}
static jstring jni_NewStringUTF(JNIEnv*, const char* utf) { return make_jstring(utf ? utf : ""); }
static jsize jni_GetStringUTFLength(JNIEnv*, jstring str) {
    return str ? static_cast<jsize>(reinterpret_cast<FakeObject*>(str)->str_value.size()) : 0;
}
static const char* jni_GetStringUTFChars(JNIEnv*, jstring str, jboolean* isCopy) {
    if (isCopy) *isCopy = JNI_FALSE;
    return str ? reinterpret_cast<FakeObject*>(str)->str_value.c_str() : "";
}
static void jni_ReleaseStringUTFChars(JNIEnv*, jstring, const char*) {}
static void jni_GetStringRegion(JNIEnv*, jstring str, jsize start, jsize len, jchar* buf) {
    if (!str || !buf || len <= 0) return;
    auto& v = reinterpret_cast<FakeObject*>(str)->utf16_value;
    if (start >= 0 && start + len <= (jsize)v.size()) memcpy(buf, v.data() + start, len * sizeof(jchar));
}
static void jni_GetStringUTFRegion(JNIEnv*, jstring str, jsize start, jsize len, char* buf) {
    if (!str || !buf || len <= 0) return;
    auto& s = reinterpret_cast<FakeObject*>(str)->str_value;
    if (start >= 0 && start + len <= (jsize)s.size()) {
        memcpy(buf, s.data() + start, len);
        buf[len] = '\0';
    }
}
static const jchar* jni_GetStringCritical(JNIEnv* e, jstring s, jboolean* c) { return jni_GetStringChars(e, s, c); }
static void jni_ReleaseStringCritical(JNIEnv*, jstring, const jchar*) {}

/* Arrays */
static jsize jni_GetArrayLength(JNIEnv*, jarray arr) {
    return arr ? reinterpret_cast<FakeObject*>(arr)->array_len : 0;
}
static jobjectArray jni_NewObjectArray(JNIEnv*, jsize len, jclass, jobject init) {
    std::lock_guard<std::mutex> lk(g_jni_mu);
    auto* a = make_obj(ObjKind::ArrayObj, "[Ljava/lang/Object;");
    a->array_len = len > 0 ? len : 0;
    auto* iv = reinterpret_cast<FakeObject*>(init);
    a->obj_array.assign(a->array_len, iv);
    if (iv) {
        for (jsize i = 0; i < a->array_len; ++i) retain_obj(iv);
    }
    return a;
}
static jobject jni_GetObjectArrayElement(JNIEnv*, jobjectArray arr, jsize idx) {
    if (!arr) return nullptr;
    auto* a = reinterpret_cast<FakeObject*>(arr);
    return (idx >= 0 && idx < (jsize)a->obj_array.size()) ? new_local_ref_internal(a->obj_array[idx]) : nullptr;
}
static void jni_SetObjectArrayElement(JNIEnv*, jobjectArray arr, jsize idx, jobject val) {
    if (!arr) return;
    auto* a = reinterpret_cast<FakeObject*>(arr);
    if (idx >= 0 && idx < (jsize)a->obj_array.size()) {
        auto* nv = reinterpret_cast<FakeObject*>(val);
        retain_obj(nv);
        release_obj(a->obj_array[idx]);
        a->obj_array[idx] = nv;
    }
}

#define DEFINE_PRIM_ARRAY(Name, JType) \
static JType##Array jni_New##Name##Array(JNIEnv*, jsize len) { \
    std::lock_guard<std::mutex> lk(g_jni_mu); \
    auto* a = make_obj(ObjKind::ArrayObj, "[" #Name); \
    a->array_len = len > 0 ? len : 0; \
    a->raw_array.assign(static_cast<size_t>(a->array_len) * sizeof(JType), 0); \
    return a; \
} \
static JType* jni_Get##Name##ArrayElements(JNIEnv*, JType##Array arr, jboolean* isCopy) { \
    if (isCopy) *isCopy = JNI_FALSE; \
    return arr ? reinterpret_cast<JType*>(reinterpret_cast<FakeObject*>(arr)->raw_array.data()) : nullptr; \
} \
static void jni_Release##Name##ArrayElements(JNIEnv*, JType##Array, JType*, jint) {} \
static void jni_Get##Name##ArrayRegion(JNIEnv*, JType##Array arr, jsize start, jsize len, JType* buf) { \
    if (!arr || !buf || len <= 0) return; \
    auto* a = reinterpret_cast<FakeObject*>(arr); \
    if (start >= 0 && start + len <= a->array_len) \
        memcpy(buf, a->raw_array.data() + start * sizeof(JType), len * sizeof(JType)); \
} \
static void jni_Set##Name##ArrayRegion(JNIEnv*, JType##Array arr, jsize start, jsize len, const JType* buf) { \
    if (!arr || !buf || len <= 0) return; \
    auto* a = reinterpret_cast<FakeObject*>(arr); \
    if (start >= 0 && start + len <= a->array_len) \
        memcpy(a->raw_array.data() + start * sizeof(JType), buf, len * sizeof(JType)); \
}

DEFINE_PRIM_ARRAY(Boolean, jboolean)
DEFINE_PRIM_ARRAY(Byte, jbyte)
DEFINE_PRIM_ARRAY(Char, jchar)
DEFINE_PRIM_ARRAY(Short, jshort)
DEFINE_PRIM_ARRAY(Int, jint)
DEFINE_PRIM_ARRAY(Long, jlong)
DEFINE_PRIM_ARRAY(Float, jfloat)
DEFINE_PRIM_ARRAY(Double, jdouble)

static void* jni_GetPrimitiveArrayCritical(JNIEnv*, jarray arr, jboolean* isCopy) {
    if (isCopy) *isCopy = JNI_FALSE;
    return arr ? reinterpret_cast<FakeObject*>(arr)->raw_array.data() : nullptr;
}
static void jni_ReleasePrimitiveArrayCritical(JNIEnv*, jarray, void*, jint) {}

/* RegisterNatives & Misc */
static jint jni_RegisterNatives(JNIEnv*, jclass clazz, const JNINativeMethod* methods, jint nMethods) {
    std::string cls = clazz ? reinterpret_cast<FakeObject*>(clazz)->class_name : "<null>";
    std::lock_guard<std::mutex> lk(g_jni_mu);
    for (jint i = 0; i < nMethods; ++i) {
        std::string key = cls + "." + methods[i].name + methods[i].signature;
        g_native_funcs[key] = methods[i].fnPtr;
        JLOGI("RegisterNative: %{public}s -> %{public}p", key.c_str(), methods[i].fnPtr);
    }
    return JNI_OK;
}
static jint jni_UnregisterNatives(JNIEnv*, jclass) { return JNI_OK; }
static jint jni_MonitorEnter(JNIEnv*, jobject) { return JNI_OK; }
static jint jni_MonitorExit(JNIEnv*, jobject) { return JNI_OK; }
static jint jni_GetJavaVM(JNIEnv*, JavaVM** vm) {
    if (vm) *vm = &g_java_vm;
    return JNI_OK;
}
static jweak jni_NewWeakGlobalRef(JNIEnv*, jobject obj) { return obj; }
static void jni_DeleteWeakGlobalRef(JNIEnv*, jweak) {}
static jboolean jni_ExceptionCheck(JNIEnv*) { return JNI_FALSE; }
static jobject jni_NewDirectByteBuffer(JNIEnv*, void* addr, jlong cap) {
    std::lock_guard<std::mutex> lk(g_jni_mu);
    auto* o = make_obj(ObjKind::DirectBufferObj, "java/nio/DirectByteBuffer");
    o->native_ptr = addr;
    o->capacity = cap;
    return o;
}
static void* jni_GetDirectBufferAddress(JNIEnv*, jobject buf) {
    return buf ? reinterpret_cast<FakeObject*>(buf)->native_ptr : nullptr;
}
static jlong jni_GetDirectBufferCapacity(JNIEnv*, jobject buf) {
    return buf ? reinterpret_cast<FakeObject*>(buf)->capacity : 0;
}
static jobjectRefType jni_GetObjectRefType(JNIEnv*, jobject obj) {
    return obj ? JNIGlobalRefType : JNIInvalidRefType;
}

static const JNINativeInterface g_env_funcs = {
    nullptr, nullptr, nullptr, nullptr,
    jni_GetVersion,
    jni_DefineClass,
    jni_FindClass,
    jni_FromReflectedMethod,
    jni_FromReflectedField,
    jni_ToReflectedMethod,
    jni_GetSuperclass,
    jni_IsAssignableFrom,
    jni_ToReflectedField,
    jni_Throw,
    jni_ThrowNew,
    jni_ExceptionOccurred,
    jni_ExceptionDescribe,
    jni_ExceptionClear,
    jni_FatalError,
    jni_PushLocalFrame,
    jni_PopLocalFrame,
    jni_NewGlobalRef,
    jni_DeleteGlobalRef,
    jni_DeleteLocalRef,
    jni_IsSameObject,
    jni_NewLocalRef,
    jni_EnsureLocalCapacity,
    jni_AllocObject,
    jni_NewObject,
    jni_NewObjectV,
    jni_NewObjectA,
    jni_GetObjectClass,
    jni_IsInstanceOf,
    jni_GetMethodID,
    jni_CallObjectMethod, jni_CallObjectMethodV, jni_CallObjectMethodA,
    jni_CallBooleanMethod, jni_CallBooleanMethodV, jni_CallBooleanMethodA,
    jni_CallByteMethod, jni_CallByteMethodV, jni_CallByteMethodA,
    jni_CallCharMethod, jni_CallCharMethodV, jni_CallCharMethodA,
    jni_CallShortMethod, jni_CallShortMethodV, jni_CallShortMethodA,
    jni_CallIntMethod, jni_CallIntMethodV, jni_CallIntMethodA,
    jni_CallLongMethod, jni_CallLongMethodV, jni_CallLongMethodA,
    jni_CallFloatMethod, jni_CallFloatMethodV, jni_CallFloatMethodA,
    jni_CallDoubleMethod, jni_CallDoubleMethodV, jni_CallDoubleMethodA,
    jni_CallVoidMethod, jni_CallVoidMethodV, jni_CallVoidMethodA,
    jni_CallNonvirtualObjectMethod, jni_CallNonvirtualObjectMethodV, jni_CallNonvirtualObjectMethodA,
    jni_CallNonvirtualBooleanMethod, jni_CallNonvirtualBooleanMethodV, jni_CallNonvirtualBooleanMethodA,
    jni_CallNonvirtualByteMethod, jni_CallNonvirtualByteMethodV, jni_CallNonvirtualByteMethodA,
    jni_CallNonvirtualCharMethod, jni_CallNonvirtualCharMethodV, jni_CallNonvirtualCharMethodA,
    jni_CallNonvirtualShortMethod, jni_CallNonvirtualShortMethodV, jni_CallNonvirtualShortMethodA,
    jni_CallNonvirtualIntMethod, jni_CallNonvirtualIntMethodV, jni_CallNonvirtualIntMethodA,
    jni_CallNonvirtualLongMethod, jni_CallNonvirtualLongMethodV, jni_CallNonvirtualLongMethodA,
    jni_CallNonvirtualFloatMethod, jni_CallNonvirtualFloatMethodV, jni_CallNonvirtualFloatMethodA,
    jni_CallNonvirtualDoubleMethod, jni_CallNonvirtualDoubleMethodV, jni_CallNonvirtualDoubleMethodA,
    jni_CallNonvirtualVoidMethod, jni_CallNonvirtualVoidMethodV, jni_CallNonvirtualVoidMethodA,
    jni_GetFieldID,
    jni_GetObjectField, jni_GetBooleanField, jni_GetByteField, jni_GetCharField,
    jni_GetShortField, jni_GetIntField, jni_GetLongField, jni_GetFloatField, jni_GetDoubleField,
    jni_SetObjectField, jni_SetBooleanField, jni_SetByteField, jni_SetCharField,
    jni_SetShortField, jni_SetIntField, jni_SetLongField, jni_SetFloatField, jni_SetDoubleField,
    jni_GetStaticMethodID,
    jni_CallStaticObjectMethod, jni_CallStaticObjectMethodV, jni_CallStaticObjectMethodA,
    jni_CallStaticBooleanMethod, jni_CallStaticBooleanMethodV, jni_CallStaticBooleanMethodA,
    jni_CallStaticByteMethod, jni_CallStaticByteMethodV, jni_CallStaticByteMethodA,
    jni_CallStaticCharMethod, jni_CallStaticCharMethodV, jni_CallStaticCharMethodA,
    jni_CallStaticShortMethod, jni_CallStaticShortMethodV, jni_CallStaticShortMethodA,
    jni_CallStaticIntMethod, jni_CallStaticIntMethodV, jni_CallStaticIntMethodA,
    jni_CallStaticLongMethod, jni_CallStaticLongMethodV, jni_CallStaticLongMethodA,
    jni_CallStaticFloatMethod, jni_CallStaticFloatMethodV, jni_CallStaticFloatMethodA,
    jni_CallStaticDoubleMethod, jni_CallStaticDoubleMethodV, jni_CallStaticDoubleMethodA,
    jni_CallStaticVoidMethod, jni_CallStaticVoidMethodV, jni_CallStaticVoidMethodA,
    jni_GetStaticFieldID,
    jni_GetStaticObjectField, jni_GetStaticBooleanField, jni_GetStaticByteField, jni_GetStaticCharField,
    jni_GetStaticShortField, jni_GetStaticIntField, jni_GetStaticLongField, jni_GetStaticFloatField, jni_GetStaticDoubleField,
    jni_SetStaticObjectField, jni_SetStaticBooleanField, jni_SetStaticByteField, jni_SetStaticCharField,
    jni_SetStaticShortField, jni_SetStaticIntField, jni_SetStaticLongField, jni_SetStaticFloatField, jni_SetStaticDoubleField,
    jni_NewString, jni_GetStringLength, jni_GetStringChars, jni_ReleaseStringChars,
    jni_NewStringUTF, jni_GetStringUTFLength, jni_GetStringUTFChars, jni_ReleaseStringUTFChars,
    jni_GetArrayLength, jni_NewObjectArray, jni_GetObjectArrayElement, jni_SetObjectArrayElement,
    jni_NewBooleanArray, jni_NewByteArray, jni_NewCharArray, jni_NewShortArray,
    jni_NewIntArray, jni_NewLongArray, jni_NewFloatArray, jni_NewDoubleArray,
    jni_GetBooleanArrayElements, jni_GetByteArrayElements, jni_GetCharArrayElements, jni_GetShortArrayElements,
    jni_GetIntArrayElements, jni_GetLongArrayElements, jni_GetFloatArrayElements, jni_GetDoubleArrayElements,
    jni_ReleaseBooleanArrayElements, jni_ReleaseByteArrayElements, jni_ReleaseCharArrayElements, jni_ReleaseShortArrayElements,
    jni_ReleaseIntArrayElements, jni_ReleaseLongArrayElements, jni_ReleaseFloatArrayElements, jni_ReleaseDoubleArrayElements,
    jni_GetBooleanArrayRegion, jni_GetByteArrayRegion, jni_GetCharArrayRegion, jni_GetShortArrayRegion,
    jni_GetIntArrayRegion, jni_GetLongArrayRegion, jni_GetFloatArrayRegion, jni_GetDoubleArrayRegion,
    jni_SetBooleanArrayRegion, jni_SetByteArrayRegion, jni_SetCharArrayRegion, jni_SetShortArrayRegion,
    jni_SetIntArrayRegion, jni_SetLongArrayRegion, jni_SetFloatArrayRegion, jni_SetDoubleArrayRegion,
    jni_RegisterNatives, jni_UnregisterNatives,
    jni_MonitorEnter, jni_MonitorExit,
    jni_GetJavaVM,
    jni_GetStringRegion, jni_GetStringUTFRegion,
    jni_GetPrimitiveArrayCritical, jni_ReleasePrimitiveArrayCritical,
    jni_GetStringCritical, jni_ReleaseStringCritical,
    jni_NewWeakGlobalRef, jni_DeleteWeakGlobalRef,
    jni_ExceptionCheck,
    jni_NewDirectByteBuffer, jni_GetDirectBufferAddress, jni_GetDirectBufferCapacity,
    jni_GetObjectRefType,
};

/* --------------------------------------------------------------------------
 * Unity 6 Engine Thread & Lifecycle State Machine
 * -------------------------------------------------------------------------- */
#include <deque>

struct PendingTouch {
    int32_t action;
    int32_t pointer_id;
    float x;
    float y;
    int64_t timestamp_ns;
};

struct PendingMouse {
    int32_t action; /* 0=PRESS, 1=RELEASE, 2=MOVE, 3=CANCEL, 4=SCROLL */
    int32_t button;
    float x;
    float y;
    float scroll_h;
    float scroll_v;
    int64_t timestamp_ns;
};

struct PendingKey {
    int32_t action; /* 0=DOWN, 1=UP */
    int32_t oh_keycode;
    int32_t repeat_count;
    int32_t meta_override;
    int64_t timestamp_ns;
};

struct PendingGamepadKey {
    int32_t dev_id;
    int32_t action; /* 0=DOWN, 1=UP */
    int32_t android_keycode;
    int64_t timestamp_ns;
};

struct PendingGamepadAxis {
    int32_t dev_id;
    float x, y, z, rz, hat_x, hat_y, gas, brake;
    int64_t timestamp_ns;
};

struct PendingGamepadDevice {
    int32_t dev_id;
    bool added;
};

static std::mutex g_state_mu;
static std::condition_variable g_state_cv;
static bool g_thread_started = false;
static bool g_paused = false;
static bool g_window_focused = true;
static bool g_focus_dirty = false;
static std::atomic<bool> g_overlay_open{false};
static bool g_surface_dirty = false;
static bool g_surface_destroyed_flag = false;
static void* g_pending_window = nullptr;
static std::deque<PendingTouch> g_touch_queue;
static std::deque<PendingMouse> g_mouse_queue;
static std::deque<PendingKey> g_key_queue;
static std::deque<PendingGamepadKey> g_gp_key_queue;
static std::deque<PendingGamepadAxis> g_gp_axis_queue;
static std::deque<PendingGamepadDevice> g_gp_dev_queue;
static std::unordered_set<int32_t> g_pressed_oh_keys;
static int64_t g_last_down_ms = 0;
static int64_t g_last_mouse_down_ms = 0;
static int32_t g_mouse_btn_state = 0;
static float g_last_mouse_x = -1.0f;
static float g_last_mouse_y = -1.0f;
static int64_t g_last_key_down_ms = 0;
static int64_t g_last_gp_down_ms = 0;
static int32_t g_key_meta_state = 0;
static std::atomic<float> g_measured_fps{0.0f};
static std::chrono::steady_clock::time_point g_last_surface_change_tp;
static std::string g_status_text = "Starting...";
static std::atomic<uint64_t> g_frame_count{0};
static std::vector<std::string> g_asset_pack_dirs;
static bool g_asset_packs_ready = false;
static std::atomic<size_t> g_vfs_file_count{0};
static std::atomic<size_t> g_vfs_override_count{0};

static void release_active_kbm_locked() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t now_ns = static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
    for (int32_t oh_kc : g_pressed_oh_keys) {
        if (g_key_queue.size() < 256) {
            g_key_queue.push_back({1, oh_kc, 0, 0, now_ns});
        }
    }
    g_pressed_oh_keys.clear();
    if (g_mouse_btn_state != 0 && g_mouse_queue.size() < 256) {
        g_mouse_queue.push_back({3 /* CANCEL */, g_mouse_btn_state, g_last_mouse_x >= 0 ? g_last_mouse_x : 0.0f,
                                 g_last_mouse_y >= 0 ? g_last_mouse_y : 0.0f, 0.0f, 0.0f, now_ns});
    }
}

static void dispatch_input_device_hotplug(int32_t dev_id, bool added) {
    std::vector<FakeObject*> listeners;
    {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        listeners = g_input_device_listeners;
    }
    if (listeners.empty()) return;

    typedef jobject (*jnibridge_invoke_fn)(JNIEnv*, jclass, jlong, jclass, jobject, jobjectArray);
    auto fn = reinterpret_cast<jnibridge_invoke_fn>(find_registered_native("invoke"));
    if (!fn) return;

    jclass bridge_cls = get_or_create_class("bitter/jnibridge/JNIBridge");
    jclass listener_cls = get_or_create_class("android/hardware/input/InputManager$InputDeviceListener");
    const char* mname = added ? "onInputDeviceAdded" : "onInputDeviceRemoved";
    MethodKey* mk = intern_method(listener_cls, mname, "(I)V", false);

    FakeObject* boxed_int = nullptr;
    FakeObject* method_obj = nullptr;
    FakeObject* arr_obj = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_jni_mu);
        boxed_int = make_obj(ObjKind::InstanceObj, "java/lang/Integer");
        boxed_int->int_fields["value"] = dev_id;
        method_obj = make_obj(ObjKind::InstanceObj, "java/lang/reflect/Method");
        method_obj->str_value = mname;
        method_obj->native_ptr = mk;
        arr_obj = make_obj(ObjKind::ArrayObj, "[Ljava/lang/Object;");
        arr_obj->array_len = 1;
        arr_obj->obj_array = {boxed_int};
    }

    for (FakeObject* lp : listeners) {
        if (!lp) continue;
        auto it = lp->int_fields.find("nativePtr");
        if (it != lp->int_fields.end() && it->second != 0) {
            fn(&g_jni_env, bridge_cls, static_cast<jlong>(it->second), listener_cls, method_obj, arr_obj);
            JLOGI("Dispatched %{public}s(dev=%{public}d)", mname, dev_id);
        }
    }
    retain_obj(boxed_int); // owned by arr_obj, keep release_obj balanced
    release_obj(arr_obj);
    release_obj(method_obj);
    release_obj(boxed_int);
}

static void* find_registered_native(const std::string& method_name) {
    std::lock_guard<std::mutex> lk(g_jni_mu);
    for (const auto& kv : g_native_funcs) {
        if (kv.first.find("." + method_name + "(") != std::string::npos) {
            return kv.second;
        }
    }
    return nullptr;
}

static void init_fake_jvm_objects() {
    g_java_vm.functions = &g_vm_funcs;
    g_jni_env.functions = &g_env_funcs;
    ohand_register_surface_unwrapper(surface_unwrapper);

    std::lock_guard<std::mutex> lk(g_jni_mu);
    g_context_obj = make_immortal_obj(ObjKind::InstanceObj, "android/app/Activity");
    g_unity_player_obj = make_immortal_obj(ObjKind::InstanceObj, "com/unity3d/player/UnityPlayerForActivityOrService");
    g_classloader_obj = make_immortal_obj(ObjKind::InstanceObj, "dalvik/system/PathClassLoader");
    g_assets_obj = make_immortal_obj(ObjKind::InstanceObj, "android/content/res/AssetManager");
    g_resources_obj = make_immortal_obj(ObjKind::InstanceObj, "android/content/res/Resources");
    g_window_mgr_obj = make_immortal_obj(ObjKind::InstanceObj, "android/view/WindowManager");
    g_display_obj = make_immortal_obj(ObjKind::InstanceObj, "android/view/Display");
    g_window_obj = make_immortal_obj(ObjKind::InstanceObj, "android/view/Window");
    g_decor_view_obj = make_immortal_obj(ObjKind::InstanceObj, "android/view/View");
    g_pkg_mgr_obj = make_immortal_obj(ObjKind::InstanceObj, "android/content/pm/PackageManager");
    g_app_info_obj = make_immortal_obj(ObjKind::InstanceObj, "android/content/pm/ApplicationInfo");
    g_app_info_obj->int_fields["minSdkVersion"] = 26;
    g_app_info_obj->int_fields["targetSdkVersion"] = 33;
    g_audio_mgr_obj = make_immortal_obj(ObjKind::InstanceObj, "android/media/AudioManager");
    g_act_mgr_obj = make_immortal_obj(ObjKind::InstanceObj, "android/app/ActivityManager");
    g_locale_obj = make_immortal_obj(ObjKind::InstanceObj, "java/util/Locale");
    g_surface_obj = make_immortal_obj(ObjKind::InstanceObj, "android/view/Surface");
    g_input_mgr_obj = make_immortal_obj(ObjKind::InstanceObj, "android/hardware/input/InputManager");
    g_choreographer_obj = make_immortal_obj(ObjKind::InstanceObj, "android/view/Choreographer");
}

static void register_asset_packs_vfs(void* libb_handle, const std::string& files_dir, const std::vector<std::string>& pack_dirs) {
    using register_fn = void (*)(const char*, const char* const*, size_t);
    auto fn = reinterpret_cast<register_fn>(dlsym(libb_handle, "b_vfs_register_packs"));
    if (!fn) {
        JLOGE("dlsym(libb.so, b_vfs_register_packs) failed: %{public}s", dlerror());
        return;
    }
    std::vector<const char*> ptrs;
    ptrs.reserve(pack_dirs.size());
    for (const auto& d : pack_dirs) ptrs.push_back(d.c_str());
    fn(files_dir.c_str(), ptrs.data(), ptrs.size());
    using count_fn = size_t (*)(void);
    if (auto fc = reinterpret_cast<count_fn>(dlsym(libb_handle, "b_vfs_get_file_count"))) {
        g_vfs_file_count.store(fc());
    }
    if (auto oc = reinterpret_cast<count_fn>(dlsym(libb_handle, "b_vfs_get_override_count"))) {
        g_vfs_override_count.store(oc());
    }
}

static void unity_main_loop() {
    JLOGI("Unity host thread starting; resDir=%{public}s filesDir=%{public}s dataApk=%{public}s",
          g_resource_dir.c_str(), g_files_dir.c_str(), g_data_apk_path.c_str());

    std::vector<std::string> pack_dirs;
    {
        std::unique_lock<std::mutex> lk(g_state_mu);
        bool ok = g_state_cv.wait_for(lk, std::chrono::seconds(5), [] { return g_asset_packs_ready; });
        if (!ok) {
            JLOGW("Timed out waiting for setAssetPackDirs; proceeding with %{public}zu pack(s)", g_asset_pack_dirs.size());
        }
        pack_dirs = g_asset_pack_dirs;
    }

    init_fake_jvm_objects();

    // 1. Preload compat shims globally
    void* libb_h = dlopen("libb.so", RTLD_NOW | RTLD_GLOBAL);
    if (!libb_h) {
        JLOGE("dlopen(libb.so) failed: %{public}s", dlerror());
        return;
    }
    register_asset_packs_vfs(libb_h, g_files_dir, pack_dirs);
    if (!dlopen("libohand.so", RTLD_NOW | RTLD_GLOBAL)) {
        JLOGE("dlopen(libohand.so) failed: %{public}s", dlerror());
        return;
    }
    ALooper_prepare(0);

    // 2. Load Unity 6 libunity.so and invoke JNI_OnLoad
    void* unity_h = dlopen("libunity.so", RTLD_NOW | RTLD_GLOBAL);
    if (!unity_h) {
        JLOGE("dlopen(libunity.so) failed: %{public}s", dlerror());
        std::lock_guard<std::mutex> lk(g_state_mu);
        g_status_text = "FAILED: dlopen(libunity.so)";
        return;
    }
    typedef jint (*JNI_OnLoad_fn)(JavaVM*, void*);
    auto on_load = reinterpret_cast<JNI_OnLoad_fn>(dlsym(unity_h, "JNI_OnLoad"));
    if (!on_load) {
        JLOGE("dlsym(libunity.so, JNI_OnLoad) failed!");
        return;
    }
    jint jni_ver = on_load(&g_java_vm, nullptr);
    JLOGI("libunity.so JNI_OnLoad returned 0x%{public}x", jni_ver);

    // 3. Look up registered Unity native methods
    typedef void (*initJni_fn)(JNIEnv*, jobject, jobject, jint);
    typedef void (*nativeRecreateGfxState_fn)(JNIEnv*, jobject, jint, jobject);
    typedef jboolean (*nativeRender_fn)(JNIEnv*, jobject);
    typedef void (*nativeResume_fn)(JNIEnv*, jobject);
    typedef jboolean (*nativePause_fn)(JNIEnv*, jobject);
    typedef void (*nativeFocusChanged_fn)(JNIEnv*, jobject, jboolean);
    typedef void (*nativeSendSurfaceChangedEvent_fn)(JNIEnv*, jobject);
    typedef jboolean (*nativeInjectEvent_fn)(JNIEnv*, jobject, jobject);

    auto fn_initJni = reinterpret_cast<initJni_fn>(find_registered_native("initJni"));
    auto fn_recreateGfx = reinterpret_cast<nativeRecreateGfxState_fn>(find_registered_native("nativeRecreateGfxState"));
    auto fn_render = reinterpret_cast<nativeRender_fn>(find_registered_native("nativeRender"));
    auto fn_resume = reinterpret_cast<nativeResume_fn>(find_registered_native("nativeResume"));
    auto fn_pause = reinterpret_cast<nativePause_fn>(find_registered_native("nativePause"));
    auto fn_focus = reinterpret_cast<nativeFocusChanged_fn>(find_registered_native("nativeFocusChanged"));
    auto fn_surfChanged = reinterpret_cast<nativeSendSurfaceChangedEvent_fn>(find_registered_native("nativeSendSurfaceChangedEvent"));
    auto fn_injectEvent = reinterpret_cast<nativeInjectEvent_fn>(find_registered_native("nativeInjectEvent"));

    JLOGI("Resolved Unity natives: initJni=%{public}p recreateGfx=%{public}p render=%{public}p resume=%{public}p pause=%{public}p focus=%{public}p",
          (void*)fn_initJni, (void*)fn_recreateGfx, (void*)fn_render, (void*)fn_resume, (void*)fn_pause, (void*)fn_focus);

    if (!fn_initJni || !fn_recreateGfx || !fn_render) {
        JLOGE("Missing core Unity native entrypoints!");
        return;
    }

    // 4. Call initJni(context, 0 = ActivityOrService)
    JLOGI("Calling Unity initJni(context, 0)...");
    fn_initJni(&g_jni_env, g_unity_player_obj, g_context_obj, 0);
    JLOGI("Unity initJni completed!");

    // 5. Wait for XComponent OHNativeWindow*
    void* active_win = nullptr;
    {
        std::unique_lock<std::mutex> lk(g_state_mu);
        g_state_cv.wait(lk, [] { return g_pending_window != nullptr; });
        active_win = g_pending_window;
        g_surface_dirty = false;
    }

    g_surface_obj->native_ptr = active_win;
    JLOGI("Calling nativeRecreateGfxState(0, surface[win=%{public}p])...", active_win);
    fn_recreateGfx(&g_jni_env, g_unity_player_obj, 0, g_surface_obj);

    if (fn_resume) {
        JLOGI("Calling nativeResume()...");
        fn_resume(&g_jni_env, g_unity_player_obj);
    }
    if (fn_focus) {
        JLOGI("Calling nativeFocusChanged(true)...");
        fn_focus(&g_jni_env, g_unity_player_obj, JNI_TRUE);
    }

    {
        std::lock_guard<std::mutex> lk(g_state_mu);
        g_status_text = "Unity 6 Vulkan Running";
    }

    // 6. Main render loop
    bool currently_paused = false;
    int32_t applied_w = g_win_w.load();
    int32_t applied_h = g_win_h.load();
    for (;;) {
        void* new_win = nullptr;
        bool do_recreate = false;
        bool do_resize_only = false;
        bool do_destroy_surf = false;
        bool want_pause = false;

        {
            std::lock_guard<std::mutex> lk(g_state_mu);
            want_pause = g_paused;
            if (g_surface_destroyed_flag) {
                do_destroy_surf = true;
                g_surface_destroyed_flag = false;
                active_win = nullptr;
            } else if (g_surface_dirty && g_pending_window != nullptr) {
                if (g_pending_window != active_win) {
                    new_win = g_pending_window;
                    do_recreate = true;
                    g_surface_dirty = false;
                } else {
                    // Trailing-edge debounce: wait 200ms after the LAST OnSurfaceChanged so live drag settles cleanly
                    auto now = std::chrono::steady_clock::now();
                    if (now - g_last_surface_change_tp >= std::chrono::milliseconds(200)) {
                        int32_t cw = g_win_w.load();
                        int32_t ch = g_win_h.load();
                        if (cw > 0 && ch > 0 && (cw != applied_w || ch != applied_h)) {
                            do_resize_only = true;
                            applied_w = cw;
                            applied_h = ch;
                        }
                        g_surface_dirty = false;
                    }
                }
            }
        }

        if (do_destroy_surf) {
            JLOGI("Surface destroyed -> nativeRecreateGfxState(0, nullptr)");
            g_surface_obj->native_ptr = nullptr;
            fn_recreateGfx(&g_jni_env, g_unity_player_obj, 0, nullptr);
        } else if (do_recreate) {
            if (active_win != nullptr) {
                JLOGI("Switching OHNativeWindow -> releasing old surface first");
                g_surface_obj->native_ptr = nullptr;
                fn_recreateGfx(&g_jni_env, g_unity_player_obj, 0, nullptr);
            }
            active_win = new_win;
            applied_w = g_win_w.load();
            applied_h = g_win_h.load();
            g_surface_obj->native_ptr = active_win;
            JLOGI("New surface -> nativeRecreateGfxState(0, win=%{public}p %{public}dx%{public}d)",
                  active_win, applied_w, applied_h);
            fn_recreateGfx(&g_jni_env, g_unity_player_obj, 0, g_surface_obj);
            if (fn_surfChanged) fn_surfChanged(&g_jni_env, g_unity_player_obj);
        } else if (do_resize_only) {
            JLOGI("Window resized (same OHNativeWindow) -> nativeSendSurfaceChangedEvent (%{public}dx%{public}d)",
                  applied_w, applied_h);
            if (fn_surfChanged) fn_surfChanged(&g_jni_env, g_unity_player_obj);
        }

        if (want_pause && !currently_paused) {
            if (fn_pause) fn_pause(&g_jni_env, g_unity_player_obj);
            currently_paused = true;
        } else if (!want_pause && currently_paused) {
            if (fn_resume) fn_resume(&g_jni_env, g_unity_player_obj);
            if (fn_focus) fn_focus(&g_jni_env, g_unity_player_obj, JNI_TRUE);
            currently_paused = false;
        }

        if (currently_paused || active_win == nullptr) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }

        std::deque<PendingGamepadDevice> gp_dev_batch;
        bool emit_focus_change = false;
        bool new_focus_val = true;
        {
            std::lock_guard<std::mutex> lk(g_state_mu);
            gp_dev_batch.swap(g_gp_dev_queue);
            if (g_focus_dirty) {
                g_focus_dirty = false;
                emit_focus_change = true;
                new_focus_val = g_window_focused;
            }
        }
        for (const auto& gd : gp_dev_batch) {
            dispatch_input_device_hotplug(gd.dev_id, gd.added);
        }
        if (emit_focus_change && fn_focus && !currently_paused) {
            JLOGI("Calling nativeFocusChanged(%{public}d)", new_focus_val ? 1 : 0);
            fn_focus(&g_jni_env, g_unity_player_obj, new_focus_val ? JNI_TRUE : JNI_FALSE);
        }

        if (fn_injectEvent) {
            std::deque<PendingTouch> touch_batch;
            std::deque<PendingMouse> mouse_batch;
            std::deque<PendingKey> key_batch;
            std::deque<PendingGamepadKey> gp_key_batch;
            std::deque<PendingGamepadAxis> gp_axis_batch;
            {
                std::lock_guard<std::mutex> lk(g_state_mu);
                touch_batch.swap(g_touch_queue);
                mouse_batch.swap(g_mouse_queue);
                key_batch.swap(g_key_queue);
                gp_key_batch.swap(g_gp_key_queue);
                gp_axis_batch.swap(g_gp_axis_queue);
            }
            auto steady_now_ms = []() -> int64_t {
                return std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now().time_since_epoch())
                    .count();
            };

            // libunity.so internally scales MotionEvent (x, y) from View bounds (g_win_w x g_win_h)
            // into Screen.width x Screen.height when ANativeWindow_setBuffersGeometry is used.
            for (const auto& t : touch_batch) {
                int64_t ev_ms = t.timestamp_ns > 0 ? t.timestamp_ns / 1000000LL : steady_now_ms();
                if (t.action == 0 || g_last_down_ms == 0) g_last_down_ms = ev_ms;

                FakeObject* me = nullptr;
                {
                    std::lock_guard<std::mutex> jlk(g_jni_mu);
                    me = make_obj(ObjKind::InstanceObj, "android/view/MotionEvent");
                    me->int_fields["action"] = t.action;
                    me->int_fields["source"] = 0x1002;
                    me->int_fields["deviceId"] = 1;
                    me->int_fields["pointerId"] = t.pointer_id;
                    me->int_fields["toolType"] = 1;
                    me->int_fields["downTime"] = g_last_down_ms;
                    me->int_fields["eventTime"] = ev_ms;
                    me->float_fields["x"] = t.x;
                    me->float_fields["y"] = t.y;
                }
                jboolean inj = fn_injectEvent(&g_jni_env, g_unity_player_obj, me);
                release_obj(me);
                JLOGI("Touch injected action=%{public}d x=%{public}.1f y=%{public}.1f -> %{public}d",
                      t.action, t.x, t.y, (int)inj);
            }

            bool mouse_pressed_this_frame = false;
            for (size_t mi = 0; mi < mouse_batch.size(); ++mi) {
                const auto& mv = mouse_batch[mi];
                // Pace single-frame PRESS -> RELEASE across two rendered frames so UnityMouseProvider.isPressed sees DOWN.
                if (mv.action == 1 && mouse_pressed_this_frame) {
                    std::lock_guard<std::mutex> lk(g_state_mu);
                    for (size_t ri = mouse_batch.size(); ri > mi; --ri) {
                        g_mouse_queue.push_front(mouse_batch[ri - 1]);
                    }
                    break;
                }

                float mx = mv.x;
                float my = mv.y;
                int64_t ev_ms = mv.timestamp_ns > 0 ? mv.timestamp_ns / 1000000LL : steady_now_ms();
                int32_t prev_btn = g_mouse_btn_state;
                int32_t android_action = 2;
                int32_t action_btn = mv.button;

                if (mv.action == 4) {
                    android_action = 8; /* ACTION_SCROLL */
                    action_btn = 0;
                } else if (mv.action == 0) {
                    if (prev_btn == 0 && (std::fabs(mv.x - g_last_mouse_x) > 1.0f ||
                                          std::fabs(mv.y - g_last_mouse_y) > 1.0f)) {
                        FakeObject* hme = nullptr;
                        {
                            std::lock_guard<std::mutex> jlk(g_jni_mu);
                            hme = make_obj(ObjKind::InstanceObj, "android/view/MotionEvent");
                            hme->int_fields["action"] = 7; /* ACTION_HOVER_MOVE */
                            hme->int_fields["source"] = 0x2002;
                            hme->int_fields["deviceId"] = 3;
                            hme->int_fields["pointerId"] = 0;
                            hme->int_fields["toolType"] = 3;
                            hme->int_fields["buttonState"] = 0;
                            hme->int_fields["actionButton"] = 0;
                            hme->int_fields["metaState"] = g_key_meta_state;
                            hme->int_fields["downTime"] = ev_ms;
                            hme->int_fields["eventTime"] = ev_ms;
                            hme->float_fields["x"] = mx;
                            hme->float_fields["y"] = my;
                        }
                        fn_injectEvent(&g_jni_env, g_unity_player_obj, hme);
                        release_obj(hme);
                    }
                    mouse_pressed_this_frame = true;
                    g_mouse_btn_state |= mv.button;
                    if (prev_btn == 0 || g_last_mouse_down_ms == 0) {
                        g_last_mouse_down_ms = ev_ms;
                        android_action = 0; /* ACTION_DOWN */
                    } else {
                        android_action = 11; /* ACTION_BUTTON_PRESS */
                    }
                } else if (mv.action == 1) {
                    g_mouse_btn_state &= ~mv.button;
                    android_action = (g_mouse_btn_state == 0) ? 1 : 12; /* ACTION_UP : ACTION_BUTTON_RELEASE */
                } else if (mv.action == 2) {
                    android_action = (g_mouse_btn_state != 0) ? 2 : 7; /* ACTION_MOVE : ACTION_HOVER_MOVE */
                } else {
                    g_mouse_btn_state = 0;
                    android_action = 3; /* ACTION_CANCEL */
                }

                g_last_mouse_x = mv.x;
                g_last_mouse_y = mv.y;

                FakeObject* me = nullptr;
                {
                    std::lock_guard<std::mutex> jlk(g_jni_mu);
                    me = make_obj(ObjKind::InstanceObj, "android/view/MotionEvent");
                    me->int_fields["action"] = android_action;
                    me->int_fields["source"] = 0x2002; /* SOURCE_MOUSE */
                    me->int_fields["deviceId"] = 3;
                    me->int_fields["pointerId"] = 0;
                    me->int_fields["toolType"] = 3; /* TOOL_TYPE_MOUSE */
                    me->int_fields["buttonState"] = g_mouse_btn_state;
                    me->int_fields["actionButton"] = action_btn;
                    me->int_fields["metaState"] = g_key_meta_state;
                    me->int_fields["downTime"] = g_last_mouse_down_ms;
                    me->int_fields["eventTime"] = ev_ms;
                    me->float_fields["x"] = mx;
                    me->float_fields["y"] = my;
                    me->float_fields["hscroll"] = mv.scroll_h;
                    me->float_fields["vscroll"] = mv.scroll_v;
                }
                jboolean inj = fn_injectEvent(&g_jni_env, g_unity_player_obj, me);
                release_obj(me);
                if (mv.action == 0 || mv.action == 1 || mv.action == 4) {
                    JLOGI("Mouse injected action=%{public}d btn=%{public}d state=%{public}d (%{public}.1f,%{public}.1f) sv=%{public}.2f -> %{public}d",
                          android_action, mv.button, g_mouse_btn_state, mx, my, mv.scroll_v, (int)inj);
                }
            }

            for (const auto& kv : key_batch) {
                unity_host::MappedKey mk = unity_host::map_ohos_keycode(kv.oh_keycode);
                if (mk.meta_bit != 0) {
                    if (kv.action == 0) g_key_meta_state |= mk.meta_bit;
                    else g_key_meta_state &= ~mk.meta_bit;
                }
                if (mk.android_key <= 0) continue;

                int32_t eff_meta = g_key_meta_state | kv.meta_override;
                int32_t uc = mk.unicode_char;
                if (uc >= 'a' && uc <= 'z' && (eff_meta & 0x1)) {
                    uc = uc - 'a' + 'A';
                }
                int64_t ev_ms = kv.timestamp_ns > 0 ? kv.timestamp_ns / 1000000LL : steady_now_ms();
                if (kv.action == 0 || g_last_key_down_ms == 0) g_last_key_down_ms = ev_ms;

                FakeObject* ke = nullptr;
                {
                    std::lock_guard<std::mutex> jlk(g_jni_mu);
                    ke = make_obj(ObjKind::InstanceObj, "android/view/KeyEvent");
                    ke->int_fields["action"] = kv.action;
                    ke->int_fields["keyCode"] = mk.android_key;
                    ke->int_fields["repeatCount"] = kv.repeat_count;
                    ke->int_fields["metaState"] = eff_meta;
                    ke->int_fields["scanCode"] = kv.oh_keycode;
                    ke->int_fields["unicodeChar"] = uc;
                    ke->int_fields["source"] = 0x101; /* SOURCE_KEYBOARD */
                    ke->int_fields["deviceId"] = 2;
                    ke->int_fields["flags"] = 0;
                    ke->int_fields["downTime"] = g_last_key_down_ms;
                    ke->int_fields["eventTime"] = ev_ms;
                }
                jboolean inj = fn_injectEvent(&g_jni_env, g_unity_player_obj, ke);
                release_obj(ke);
                static std::atomic<int> s_key_log{0};
                if (s_key_log.fetch_add(1) < 20) {
                    JLOGI("Key injected action=%{public}d oh=%{public}d android=%{public}d -> %{public}d",
                          kv.action, kv.oh_keycode, mk.android_key, (int)inj);
                }
            }

            for (const auto& gam : gp_axis_batch) {
                int64_t ev_ms = gam.timestamp_ns > 0 ? gam.timestamp_ns / 1000000LL : steady_now_ms();
                FakeObject* me = nullptr;
                {
                    std::lock_guard<std::mutex> jlk(g_jni_mu);
                    me = make_obj(ObjKind::InstanceObj, "android/view/MotionEvent");
                    me->int_fields["action"] = 2; /* ACTION_MOVE */
                    me->int_fields["source"] = 0x01000411; /* SOURCE_JOYSTICK | SOURCE_GAMEPAD */
                    me->int_fields["deviceId"] = gam.dev_id;
                    me->int_fields["pointerId"] = 0;
                    me->int_fields["toolType"] = 0;
                    me->int_fields["buttonState"] = 0;
                    me->int_fields["actionButton"] = 0;
                    me->int_fields["downTime"] = ev_ms;
                    me->int_fields["eventTime"] = ev_ms;
                    me->float_fields["x"] = gam.x;
                    me->float_fields["y"] = gam.y;
                    me->float_fields["z"] = gam.z;
                    me->float_fields["rz"] = gam.rz;
                    me->float_fields["hat_x"] = gam.hat_x;
                    me->float_fields["hat_y"] = gam.hat_y;
                    me->float_fields["gas"] = gam.gas;
                    me->float_fields["brake"] = gam.brake;
                    me->float_fields["ltrigger"] = gam.brake;
                    me->float_fields["rtrigger"] = gam.gas;
                }
                fn_injectEvent(&g_jni_env, g_unity_player_obj, me);
                release_obj(me);
            }

            for (const auto& gkv : gp_key_batch) {
                int64_t ev_ms = gkv.timestamp_ns > 0 ? gkv.timestamp_ns / 1000000LL : steady_now_ms();
                if (gkv.action == 0 || g_last_gp_down_ms == 0) g_last_gp_down_ms = ev_ms;
                int32_t src = (gkv.android_keycode >= 19 && gkv.android_keycode <= 22) ? 0x601 : 0x401;
                FakeObject* ke = nullptr;
                {
                    std::lock_guard<std::mutex> jlk(g_jni_mu);
                    ke = make_obj(ObjKind::InstanceObj, "android/view/KeyEvent");
                    ke->int_fields["action"] = gkv.action;
                    ke->int_fields["keyCode"] = gkv.android_keycode;
                    ke->int_fields["repeatCount"] = 0;
                    ke->int_fields["metaState"] = 0;
                    ke->int_fields["scanCode"] = gkv.android_keycode;
                    ke->int_fields["unicodeChar"] = 0;
                    ke->int_fields["source"] = src;
                    ke->int_fields["deviceId"] = gkv.dev_id;
                    ke->int_fields["flags"] = 0;
                    ke->int_fields["downTime"] = g_last_gp_down_ms;
                    ke->int_fields["eventTime"] = ev_ms;
                }
                jboolean inj = fn_injectEvent(&g_jni_env, g_unity_player_obj, ke);
                release_obj(ke);
                static std::atomic<int> s_gp_log{0};
                if (s_gp_log.fetch_add(1) < 30) {
                    JLOGI("GamepadKey injected dev=%{public}d act=%{public}d kc=%{public}d -> %{public}d",
                          gkv.dev_id, gkv.action, gkv.android_keycode, (int)inj);
                }
            }
        }

        jboolean keep_going = fn_render(&g_jni_env, g_unity_player_obj);

        // Phase-accumulating high-precision frame pacer for numeric FPS caps below
        // the display's max refresh rate (e.g. 90Hz on a 120Hz MatePad Edge, or 30/60Hz).
        // Android libunity.so snaps targetFrameRate to integer divisors of refreshRate
        // (ignoring 90Hz on 120Hz) and caps -1 to 30fps; pacing here handles all tiers cleanly.
        {
            static auto s_pace_next = std::chrono::steady_clock::now();
            static int32_t s_last_pace_cap = -1;
            int32_t cap = g_fps_cap_target.load();
            int32_t disp_hz = static_cast<int32_t>(g_display_refresh_hz.load() + 0.5f);
            if (disp_hz < 30) disp_hz = 120;
            if (cap > 0 && cap < disp_hz) {
                int64_t period_ns = 1000000000LL / cap;
                // For exact hardware divisors (e.g. 60Hz on 60/120Hz LTPO FIFO), leave 150us
                // headroom so FIFO VSync owns the exact edge without ever missing and halving.
                if (disp_hz % cap == 0 && period_ns > 500000LL) {
                    period_ns -= 150000LL;
                }
                auto period = std::chrono::nanoseconds(period_ns);
                auto now = std::chrono::steady_clock::now();
                if (cap != s_last_pace_cap || now > s_pace_next + period * 2) {
                    s_last_pace_cap = cap;
                    s_pace_next = now + period;
                } else {
                    if (s_pace_next > now) {
                        std::this_thread::sleep_until(s_pace_next);
                    }
                    s_pace_next += period;
                }
            } else {
                s_last_pace_cap = -1;
            }
        }

        uint64_t f = g_frame_count.fetch_add(1) + 1;
        {
            static auto s_fps_tp = std::chrono::steady_clock::now();
            static uint64_t s_fps_base = 0;
            auto now = std::chrono::steady_clock::now();
            auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - s_fps_tp).count();
            if (elapsed_ms >= 500) {
                g_measured_fps.store(static_cast<float>((f - s_fps_base) * 1000.0 / elapsed_ms));
                s_fps_base = f;
                s_fps_tp = now;
            }
        }
        if (f == 1 || f == 10 || f == 60 || f % 300 == 0) {
            JLOGI("Unity nativeRender frame=%{public}llu keepGoing=%{public}d",
                  (unsigned long long)f, (int)keep_going);
        }
        if (!keep_going) {
            JLOGI("Unity nativeRender returned false; stopping loop and requesting ability exit");
            trigger_host_quit("nativeRender=false");
            break;
        }
    }
}

static void notify_ohaudio_pause(bool paused) {
    using set_paused_fn = void (*)(bool);
    static set_paused_fn fn = nullptr;
    if (!fn) {
        void* h = dlopen("libohaudio_shim.so", RTLD_NOW | RTLD_NOLOAD);
        if (h) fn = reinterpret_cast<set_paused_fn>(dlsym(h, "ohaudio_set_app_paused"));
    }
    if (fn) fn(paused);
}

}  // namespace

namespace unity_host {

void set_sandbox_paths(const std::string& resource_dir, const std::string& files_dir) {
    g_resource_dir = resource_dir;
    g_files_dir = files_dir;
    if (!resource_dir.empty()) {
        g_data_apk_path = resource_dir + "/data.apk";
    } else {
        g_data_apk_path = files_dir + "/data.apk";
    }
    JLOGI("Configured sandbox paths: resDir=%{public}s filesDir=%{public}s dataApk=%{public}s",
          g_resource_dir.c_str(), g_files_dir.c_str(), g_data_apk_path.c_str());
}

void set_asset_pack_dirs(const std::vector<std::string>& pack_dirs) {
    {
        std::lock_guard<std::mutex> lk(g_state_mu);
        g_asset_pack_dirs = pack_dirs;
        g_asset_packs_ready = true;
    }
    g_state_cv.notify_all();
    JLOGI("set_asset_pack_dirs: %{public}zu pack(s)", pack_dirs.size());
}

void on_touch_event(int32_t action, int32_t pointer_id, float x, float y, int64_t timestamp_ns) {
    if (g_overlay_open.load()) return;
    std::lock_guard<std::mutex> lk(g_state_mu);
    if (g_touch_queue.size() < 256) {
        g_touch_queue.push_back({action, pointer_id, x, y, timestamp_ns});
    }
}

void on_mouse_event(int32_t action, int32_t button, float x, float y, int64_t timestamp_ns) {
    if (g_overlay_open.load() && action != 1 && action != 3) return;
    std::lock_guard<std::mutex> lk(g_state_mu);
    if (g_mouse_queue.size() < 256) {
        g_mouse_queue.push_back({action, button, x, y, 0.0f, 0.0f, timestamp_ns});
    }
}

void on_mouse_scroll(float x, float y, float hscroll, float vscroll, int64_t timestamp_ns) {
    if (g_overlay_open.load()) return;
    std::lock_guard<std::mutex> lk(g_state_mu);
    if (g_mouse_queue.size() < 256) {
        g_mouse_queue.push_back({4, 0, x, y, hscroll, vscroll, timestamp_ns});
    }
}

void on_key_event(int32_t action, int32_t key_code, int32_t repeat_count, int32_t meta_state) {
    if (g_overlay_open.load() && action == 0) return;
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t now_ns = static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
    std::lock_guard<std::mutex> lk(g_state_mu);
    if (action == 0) {
        // Drop OS/ArkUI auto-repeat DOWN events (even when repeat_count==0) so InputSystem/game stay clean.
        if (repeat_count > 0 || g_pressed_oh_keys.count(key_code) > 0) return;
        g_pressed_oh_keys.insert(key_code);
    } else {
        g_pressed_oh_keys.erase(key_code);
    }
    if (g_key_queue.size() < 256) {
        g_key_queue.push_back({action, key_code, repeat_count, meta_state, now_ns});
    }
}

void on_gamepad_key(int32_t dev_id, int32_t action, int32_t android_keycode) {
    if (g_overlay_open.load() && action == 0) return;
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t now_ns = static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
    std::lock_guard<std::mutex> lk(g_state_mu);
    if (g_gp_key_queue.size() < 256) {
        g_gp_key_queue.push_back({dev_id, action, android_keycode, now_ns});
    }
}

void on_gamepad_axis(int32_t dev_id, float x, float y, float z, float rz,
                     float hat_x, float hat_y, float gas, float brake) {
    bool is_zero = (x == 0.0f && y == 0.0f && z == 0.0f && rz == 0.0f &&
                    hat_x == 0.0f && hat_y == 0.0f && gas == 0.0f && brake == 0.0f);
    if (g_overlay_open.load() && !is_zero) return;
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t now_ns = static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
    std::lock_guard<std::mutex> lk(g_state_mu);
    // Coalesce trailing axis snapshot for the same controller within the same frame to avoid lag.
    if (!g_gp_axis_queue.empty() && g_gp_axis_queue.back().dev_id == dev_id) {
        g_gp_axis_queue.back() = {dev_id, x, y, z, rz, hat_x, hat_y, gas, brake, now_ns};
    } else if (g_gp_axis_queue.size() < 128) {
        g_gp_axis_queue.push_back({dev_id, x, y, z, rz, hat_x, hat_y, gas, brake, now_ns});
    }
}

void on_gamepad_device_changed(int32_t dev_id, bool added) {
    std::lock_guard<std::mutex> lk(g_state_mu);
    g_gp_dev_queue.push_back({dev_id, added});
}

void on_window_focus(bool focused) {
    if (!focused) {
        ohos_gamepad::release_all_inputs();
    }
    std::lock_guard<std::mutex> lk(g_state_mu);
    if (!focused) {
        release_active_kbm_locked();
    }
    if (g_window_focused != focused) {
        g_window_focused = focused;
        g_focus_dirty = true;
    }
}

void set_overlay_open(bool open) {
    bool prev = g_overlay_open.exchange(open);
    if (open && !prev) {
        ohos_gamepad::release_all_inputs();
        std::lock_guard<std::mutex> lk(g_state_mu);
        release_active_kbm_locked();
    }
}

void set_display_refresh_rate(float hz) {
    float clamped = (hz >= 30.0f && hz <= 240.0f) ? hz : 120.0f;
    g_display_refresh_hz.store(clamped);
    int32_t tick_hz = static_cast<int32_t>(clamped + 0.5f);
    if (tick_hz < 60) tick_hz = 60;
    g_target_frame_us.store(1000000 / tick_hz);
    JLOGI("set_display_refresh_rate(%.1f Hz) -> Choreographer tick=%dus", clamped, 1000000 / tick_hz);
}

void set_fps_cap(int32_t fps) {
    int32_t norm = (fps <= 0) ? -1 : ((fps < 30) ? 30 : ((fps > 240) ? 240 : fps));
    g_fps_cap_target.store(norm);
    // Keep Choreographer ticking at the device's display refresh rate (never slower than 60Hz)
    // so it never double-paces against Vulkan FIFO VSync and halves 60Hz to 30 FPS on LTPO.
    int32_t tick_hz = static_cast<int32_t>(g_display_refresh_hz.load() + 0.5f);
    if (tick_hz < 60) tick_hz = 60;
    g_target_frame_us.store(1000000 / tick_hz);
    JLOGI("set_fps_cap(%d) -> target=%d, Choreographer tick=%dus (display=%.1fHz)",
          fps, norm, 1000000 / tick_hz, g_display_refresh_hz.load());
}

void set_cursor_visible_cb(void (*cb)(bool visible)) {
    g_cursor_visible_cb = cb;
}

void set_quit_cb(void (*cb)()) {
    g_quit_cb = cb;
}

void on_surface_created(void* oh_native_window, int32_t width, int32_t height) {
    if (width > 0) g_win_w.store(width);
    if (height > 0) g_win_h.store(height);
    {
        std::lock_guard<std::mutex> lk(g_state_mu);
        g_pending_window = oh_native_window;
        g_surface_dirty = true;
        g_surface_destroyed_flag = false;
        if (!g_thread_started) {
            g_thread_started = true;
            std::thread(unity_main_loop).detach();
        }
    }
    g_state_cv.notify_all();
}

void on_surface_changed(void* oh_native_window, int32_t width, int32_t height) {
    if (width > 0) g_win_w.store(width);
    if (height > 0) g_win_h.store(height);
    {
        std::lock_guard<std::mutex> lk(g_state_mu);
        g_pending_window = oh_native_window;
        g_surface_dirty = true;
        g_last_surface_change_tp = std::chrono::steady_clock::now();
    }
    g_state_cv.notify_all();
}

void on_surface_destroyed() {
    std::lock_guard<std::mutex> lk(g_state_mu);
    g_surface_destroyed_flag = true;
    g_pending_window = nullptr;
}

void on_pause() {
    ohos_gamepad::release_all_inputs();
    notify_ohaudio_pause(true);
    std::lock_guard<std::mutex> lk(g_state_mu);
    release_active_kbm_locked();
    g_paused = true;
}

void on_resume() {
    notify_ohaudio_pause(false);
    std::lock_guard<std::mutex> lk(g_state_mu);
    g_paused = false;
    g_state_cv.notify_all();
}

std::string get_status_summary() {
    std::lock_guard<std::mutex> lk(g_state_mu);
    char buf[320];
    snprintf(buf, sizeof(buf), "%s | %dx%d | %.0f FPS | frames=%llu | pads=%d",
             g_status_text.c_str(), g_win_w.load(), g_win_h.load(),
             g_measured_fps.load(),
             (unsigned long long)g_frame_count.load(),
             ohos_gamepad::connected_count());
    return buf;
}

std::string get_status_json() {
    std::lock_guard<std::mutex> lk(g_state_mu);
    std::string escaped;
    escaped.reserve(g_status_text.size());
    for (char c : g_status_text) {
        if (c == '"' || c == '\\') escaped.push_back('\\');
        if (static_cast<unsigned char>(c) >= 0x20) escaped.push_back(c);
    }
    char buf[512];
    snprintf(buf, sizeof(buf),
             "{\"state\":\"%s\",\"width\":%d,\"height\":%d,\"fps\":%.0f,\"frames\":%llu,"
             "\"pads\":%d,\"physicalPads\":%d,\"vfsFiles\":%zu,\"vfsOverrides\":%zu}",
             escaped.c_str(), g_win_w.load(), g_win_h.load(),
             g_measured_fps.load(),
             (unsigned long long)g_frame_count.load(),
             ohos_gamepad::connected_count(),
             ohos_gamepad::physical_connected_count(),
             g_vfs_file_count.load(),
             g_vfs_override_count.load());
    return buf;
}

}  // namespace unity_host
