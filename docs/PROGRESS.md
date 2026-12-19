# 执行进度日志（PROGRESS.md）

本文件按 Phase 记录实际执行状态、工具链检测结果、报错栈、实测数据与修复记录。严格区分“代码写完”、“交叉编译通过”和“MatePad Edge 真机运行通过”。

---

## Phase 0A：零依赖仓库初始化与上游解剖

- **执行日期**：2026-12-18
- **状态**：**Gate 0A 全部通过**

### 交付物清单与验证状态

| 任务 | 产出物 | 验证状态 | 说明 |
| :--- | :--- | :--- | :--- |
| 0A.1 仓库骨架与合规隔离 | 目录树、`.gitignore`、`.env.example`、`docs/PROGRESS.md` | ✅ 已验证（`git status`） | 初始化 Git 仓库（`main`），严格屏蔽 `references/`、`.env`、游戏资产、`*.so`/`*.hap`、华为签名密钥与 `resfile/` 生成数据。 |
| 0A.2 上游深度解剖 | `docs/upstream-analysis.md` | ✅ 已完成 | 深度解剖 `jakobkhansen/SilksongAndroid`，整理 Unity 6 版本映射、15 类补丁与复用评估、`il2cpp`/Clang 参数与字节级资产改写。 |
| 0A.3 本机工具链与真机通道 | `scripts/check_env.py`、`builder/fetch_depot.py` | ✅ 真机连通实测通过 | Windows 11 + Python 3.14.6 + .NET 10.0.405 + DevEco Studio 26.0.0.851 (API 26) + MatePad Edge (`QXS-W00`, API 26, `270G` 可用) 实测连通。 |

---

## Phase 0B：双轨运行时实测探针与 `ADR-001` 裁决

- **执行日期**：2026-12-18
- **策略调整**：按人类明确指令**跳过路线 A（任务 0B.2）**，全力主攻 **路线 B（原版 Unity 6 Android ARM64 `libunity.so` + 鸿蒙 `patchelf`/Bionic/JNI 兼容层）**。
- **状态**：**Gate 0B 全部通过（MatePad Edge 真机实测验证完成）**，等待人类审阅 `ADR-001` 拍板后进入 Phase 1。

### 交付物清单与验证状态

| 任务 | 产出物 | 验证状态 | 关键实测结论 |
| :--- | :--- | :--- | :--- |
| 0B.1 游戏本体与包体审计 | `builder/inspect_game.py`、`builder/asset_pipeline/AssetInspector/`、`docs/game-inventory.json` | ✅ 本地全量扫描通过 | 精确版本 **`6000.0.61f1`**（与 `UNITY6_EDITOR_DIR` 100% 匹配）；`Unity.InputSystem.dll` = `1.14.2.0`；2226/2226 个 `.bundle` 零失败；237/237 着色器 100% 含单块 Vulkan SPIR-V；1197 张 BCn 纹理（含 1048 张 BC7 计 4045.11 MB，最大 `8192×8192`）；Addressables 总大小 **9.101 GiB**（超单 `.hap` 4 GiB 上限，触发多 HSP 分包兜底）。 |
| 0B.2 路线 A 零水印快筛 | — | ⏭️ 已跳过 | 按人类指示直接跳过路线 A，聚焦路线 B。 |
| 0B.3 符号扫描与签名加载探针 | `builder/scan_unity_symbols.py`、`docs/route-b-symbol-scan.json`、`builder/patchelf_relink.py`、`native-shim/bionic_compat/`、`scripts/stage_phase0b_probe.py`、`ohos-shell/` | ✅ **MatePad Edge 真机实测通过** | `libunity.so` 仅 428 未定义符号（OHOS sysroot 缺失 118）；`baselib.a` 依赖 `std::__ndk1::` 锁定 Android NDK 编译 `libil2cpp.so`；静态符号闭环 0 未解析；**MatePad Edge 真机签名安装并实测 `dlopen(RTLD_NOW)`：`libb.so` ✅、`libohand.so` ✅、`libandroid_smoke.so` ✅（执行返回 `rc=42`）、`libmain.so` ✅、`libunity.so` (26.9 MB) 4 ms 加载成功且 `JNI_OnLoad=FOUND` ✅！** |
| 0B.4 Maleoon GPU Vulkan 探针 | `native-shim/bionic_compat/probe_host.cpp`、`docs/maleoon-probe-report.json` | ✅ **MatePad Edge 真机实测通过** | GPU = **Maleoon 916B**，Vulkan **`1.2.309`**，`maxImageDimension2D = 8192`，`VK_OHOS_surface` OK（`maxExtent=4096×4096`，`presentModes=[MAILBOX, FIFO]`）；**关键发现：`textureCompressionBC=false` 且 `BC7_UNORM/SRGB=0`，`textureCompressionASTC_LDR=true`（4x4/6x6/8x8 全支持）** → Phase 2 必须离线转码 BCn → ASTC。 |
| 0B.5 架构决策记录 | `docs/ADR-001-runtime-strategy.md` | ✅ 已完成 | 汇总全部实测数据，锁定路线 B + Android NDK ABI + BCn→ASTC 转码 + 多 HSP 资产分包。 |

### Phase 0B 排障与修复记录

1. **Hvigor `targetSdkVersion` 格式校验报错（`00308018`）**：DevEco 26.0.0.851 拒绝 `"targetSdkVersion": "26.0.0(26)"`，移除显式 `targetSdkVersion` 并仅保留 `"compatibleSdkVersion": "6.0.0(20)"` 后编译通过。
2. **CMake `SOVERSION ""` 触发 Windows 符号链接失败**：设置 `SOVERSION ""` 导致生成 `libb.so.` 并调用 `cmake_symlink_library` 失败；移除 `SOVERSION` 属性后零报错产出干净的 `libb.so` / `libohand.so`。
3. **HarmonyOS 沙箱路径实测**：`filesDir` = `/data/storage/el2/base/haps/entry/files`（39 字节），拼接 `/aa` 为 42 字节（≤ `catalog.bin` 56 字节预算）。

---

## Phase 1：最小可启动 HarmonyOS 7 工程壳（2in1 + Vulkan + 路线 B 空场景点亮）

- **执行日期**：2026-12-18
- **状态**：**Gate 1 全部通过（MatePad Edge 真机目视 + 2in1 单边连续拖拽/缩放/全屏切换全部验收通过）**。

### 交付物清单与验证状态

| 任务 | 产出物 | 验证状态 | 关键实测结论 |
| :--- | :--- | :--- | :--- |
| 1.1 HarmonyOS 7 工程壳（2in1/平板） | `ohos-shell/entry/src/main/ets/entryability/GameAbility.ets`、`pages/Index.ets`、`module.json5`、`signing.local.json5`（已 gitignore） | ✅ 真机实测通过 | 直进全屏/2in1 XComponent 游戏画面，移除 Phase 0B 探针面板，预留默认隐藏的 `F10` ArkUI 覆盖层占位；本地调试签名隔离在 gitignored `signing.local.json5`，主工程 `build-profile.json5` 保持 `signingConfigs: []` 零泄露。 |
| 1.2 路线 B 最小原生桥与兼容层 | `native-shim/CMakeLists.txt`、`common/ohos_bridge.cpp`、`common/ohos_log_redirect.c`、`bionic_compat/bionic_libc_shim.c`、`native_window_shim.cpp`、`mini_jni.h`、`android_jni_host.cpp`、`builder/patchelf_relink.py` | ✅ **MatePad Edge 真机实测通过** | 完整打通：非冲突 Bionic 符号重命名（`b_sigact`/`b_dlop`/`b_syscf`/`b_semwt` 等）、零开销 Vulkan WSI 桥（`VK_KHR_android_surface` → `VK_OHOS_surface`）、`ANativeWindow` → `OHNativeWindow`、最小 `JavaVM`/`JNIEnv` 宿主、`AssetManager` zip `boot.config` 直读、`JNIBridge` 反射代理与单线程 120 Hz `Choreographer` 帧同步。 |
| 1.3 Unity 6 最小空场景导出与编译 | `scripts/stage_phase1_empty_scene.py`（产出 gitignored `data.apk` 10.39 MB 及 relink 后 `libmain.so`/`libunity.so`/`libil2cpp.so`） | ✅ **MatePad Edge 真机实测通过** | Unity `6000.0.61f1` Vulkan ARM64 IL2CPP 最小旋转立方体场景（`PlayerSettings.SplashScreen.show = false` 零启动页/零水印）；`libil2cpp.so` 273 未定义符号 0 缺失。 |
| 1.4 自动化构建、部署与日志工具 | `scripts/build_hap.py`、`scripts/deploy_hdc.py`、`scripts/capture_hilog.py` | ✅ 真机实测通过 | `python scripts/build_hap.py`（约 7–9 s 产出 66.91 MB 签名 `.hap` 并自动还原干净 `build-profile.json5`）+ `python scripts/deploy_hdc.py` 一键安装启动；Clean-Room 隔离零污染。 |

### MatePad Edge（`QXS-W00`）真机实测关键日志

- **引擎与硬件识别**：
  - `SystemInfo CPU = ARM64, Cores = 16, Memory = 15803mb`
  - `Built from '6000.0/staging' branch, Version '6000.0.61f1 (74a0adb02c31)', Build type 'Release', Scripting Backend 'il2cpp', CPU 'arm64-v8a'`
- **Vulkan WSI 桥接**：
  - `VulkanWSI: vkCreateInstance(rewrote_android_surface=1, exts=7) -> 0`
  - `VulkanWSI: vkCreateAndroidSurfaceKHR -> vkCreateSurfaceOHOS(win=...) = 0`
  - Maleoon 916B 毕昇着色器编译器成功编译 Unity 6 Vulkan 图形管线（`bisheng_graphic_pipeline_compilation`, 5–15 ms）。
- **C# 托管脚本与帧率实测**：
  - `[EmptyScene] STARTED! GPU=Maleoon 916B API=Vulkan Ver=Vulkan 1.1.0 [598.836.102 (0x95b44066)] Screen=2090x1324`
  - `[EmptyScene] Frame=60 FPS=115.4 Screen=2090x1324`
  - `[EmptyScene] Frame=240 FPS=112.0 Screen=2090x1324`
  - 持续运行超 600+ 帧，零崩溃、零异常、零水印。

### Phase 1 排障与修复记录

1. **JNI `Class.forName` 与 `Object.getClass` 缺失**：导致 `Context`/`Environment` 反射返回空指针并在 `strlen(NULL)` 崩溃；补齐 `Class.forName`、`Object.getClass`、`nativeLibraryDir="/data/storage/el1/bundle/libs/arm64"` 与 `String.length()`（同时修复了 OBB 路径 `alloca` 栈越界）。
2. **`ld-musl` 全局符号抢占 Bionic 包装函数**：HarmonyOS `ld-musl` 解析全局 `libc.so` 优先于局部 `DT_NEEDED`，导致 `libil2cpp.so` 的 `sigaction` 命中 musl 结构体布局（偏移 0 错位引发 Boehm GC `SIGPWR` 跳转 `0x5d10000004` 崩溃）及 `dlopen("libvulkan.so")` 绕过拦截。**根治方案**：在 `builder/patchelf_relink.py` 中将冲突的未定义符号原地重命名为非冲突名（`b_sigact`/`b_dlop`/`b_syscf`/`b_semwt`/`vb_fprt`/`b_fprt` 等）并在 `libb.so` 对应导出，同时修正 Bionic LP64 `struct sigaction` 字段顺序并补齐 `sigsuspend`。
3. **Bionic 与 musl `sysconf(_SC_*)` 编号差异**：Bionic `_SC_NPROCESSORS_ONLN=97`（musl 为 84）导致 C# `Environment.ProcessorCount == 0` 触发 `ConcurrentDictionary` 异常；通过 `sysconf` → `b_syscf` 映射表彻底修复。
4. **`libohand.so` 链接 `libvulkan.so` 导致 `vkCreateInstance` GOT 抢占**：移除 `libohand.so` 对 `vulkan` 的直连并改由 `dlopen("libvulkan.so", RTLD_LOCAL)` 加载真实驱动、内部使用 `static shim_vk*` 函数指针，确保 `VK_KHR_android_surface` → `VK_OHOS_surface` 100% 生效。
5. **`UnityChoreographer` VSync 帧同步等待**：补齐 `JNIBridge.newInterfaceProxy`、`FromReflectedMethod`/`ToReflectedMethod`、`HandlerThread`/`Handler`/`Message` 队列及单线程零分配 120 Hz `Choreographer$FrameCallback.doFrame` + `AChoreographer` 派发后，成功点亮并稳定输出 110+ FPS。
6. **2in1 自由窗口单边连续拖拽闪退根治**：连续拖拽边界时鸿蒙每 ~12 ms 派发一次 `OnSurfaceChanged`，而 Maleoon 重建 Vulkan 交换链耗时 ~14 ms，且 Unity 仍用旧尺寸请求 `vkCreateSwapchainKHR`，导致连续两次 `vkAcquireNextImageKHR -> VK_ERROR_OUT_OF_DATE_KHR (-1000001004)` 触发 Unity 2 次重试上限后空指针崩溃。**根治方案**：在 `libohand.so` 的 `shim_vkCreateSwapchainKHR` 中增加 `wait_for_resize_settle`（120 ms 无新尺寸变化再建交换链）并用 `vkGetPhysicalDeviceSurfaceCapabilitiesKHR` 实时尺寸同步 `imageExtent`，同时移除 UI 线程非线程安全的 `SET_BUFFER_GEOMETRY` 调用。真机连续拖拽验证 `2090×1324 → 2548×1543 → 3120×2080 → 1834×1129` 全部 `vkCreateSwapchainKHR -> 0`、118 FPS 零闪退。

---

## Phase 2：核心资产离线管线 + IL2CPP 编译 + 多 HSP 打包 + 真机主菜单实机点亮

- **执行日期**：2026-12-19
- **状态**：**Gate 2 全部通过（MatePad Edge 真机实测直通 Silksong 主菜单 `Menu_Title` 稳定运行至 `frame=6000+`，ASTC 纹理/文字/粒子/着色器清晰无错色，等待人类审阅进入 Phase 3）**

### 交付物清单与验证状态

| 任务 | 产出物 | 验证状态 | 关键实测结论 |
| :--- | :--- | :--- | :--- |
| 2.1 离线 BCn→ASTC_4x4 与 Vulkan 着色器管线 | `builder/asset_pipeline/AssetTranscoder/{AssetTranscoder.csproj,AstcCodec.cs,AssetSurgery.cs,Program.cs}`、`build/tools/astcenc/bin/astcenc-avx2.exe` | ✅ 全量转码通过 | 全量处理 2226 个 Addressables bundle（`rebuilt=2226, failed=0, shadersStripped=169, texturesTranscoded=1195, resRebuilt=435`，耗时 206.7 s），`ASTC_4x4`（`TextureFormat=48`）零 Y 轴翻转、仅保留单块 Vulkan SPIR-V，产出 `build/staged_aa/`（2227 文件，9.075 GiB）；`build-player-image` 同步转换 `unity_builtin_extra`（44 着色器）、`globalgamemanagers.assets`、`resources.assets` 并注入 `entrypoints.json` 与 `catalog.bin` 路径重定位，生成 uncompressed `data.apk`（64.55 MB）。 |
| 2.2 托管补丁、`steam_api` 桩、IL2CPP AArch64 与重链接 | `patches/io/SafeIo.cs`、`patches/src/*.cs`、`patches/entrypoints.json`、`builder/patch_assemblies/{compile_patches.py,SilksongPatcher/}`、`builder/build_il2cpp.py`、`builder/patchelf_relink.py`、`native-shim/common/steam_api_shim.c` | ✅ **静态闭环 + 真机实测通过** | 编出 `Unity.InputSystem.dll`（1043 KB，1.14.2）、`SilksongIo.dll`（4 KB）、`SilksongPatches.dll`（30 KB）；`SilksongPatcher` 重定向 2 处 `File.Replace` 并织入 `SilksongAspectGate`；`il2cpp.exe --convert-to-cpp` 转化 194 个程序集为 970 `.cpp` + 205 `.c` + `global-metadata.dat`（34.26 MB），`--compile-cpp`（Android ARM64 NDK）编出 `libil2cpp.so`（165.21 MB）；生成 952 个 `SteamAPI_*` 离线桩库 `libsteam_api.so`（+ `b_dlop` 重定向）；`patchelf_relink.py` 原地重链接并经 `llvm-nm -Du` 验证 **0 未解析符号**。 |
| 2.3 多 HSP 资源分包与 `libb.so` POSIX VFS 聚合 | `builder/stage_hsp_packs.py`、`ohos-shell/assets_pack_1..6/`、`ohos-shell/entry/src/main/ets/entryability/GameAbility.ets`、`native-shim/common/ohos_bridge.cpp`、`native-shim/bionic_compat/{vfs_pack_redirect.c,vfs_pack_redirect.h,android_jni_host.cpp}` | ✅ **MatePad Edge 真机实测通过** | 贪心均衡硬链接将 `9.075 GiB` 资产分为 6 个独立 `type: "shared"` HSP 模块（每包约 1.513 GiB，打包后 `.hsp` 约 1.624 GB，低于 ZIP32/单包上限）；`GameAbility` 通过 `application.createModuleContext` 异步解析 6 个 `resourceDir`，`unity_main_loop` 等待就绪后在 `libb.so` 构建零锁 O(1) VFS 哈希索引，将 `<filesDir>/aa/...` 的 `b_op`/`b_fop`/`b_st`/`b_lst`/`b_acc`/`b_opd`/`b_stfs`/`b_realp` 透明路由至对应 HSP。 |
| 2.4 统一构建编排、触摸点击与真机主菜单验证 | `builder/build.py`、`scripts/{build_hap.py,deploy_hdc.py}`、`native-shim/bionic_compat/android_jni_host.cpp` | ✅ **MatePad Edge 真机主菜单验收通过** | `scripts/build_hap.py --with-hsp` 27 s 完成 `entry-default-signed.hap`（259.26 MB）+ 6 个 `.hsp` 签名打包；全量部署至 MatePad Edge 并验证 XComponent 触摸 → `MotionEvent` JNI → `nativeInjectEvent` 点击 `"ENGLISH"` → `"YES"` 进入 **Silksong 主菜单（`Menu_Title`, `1.1.33404`）**，通过 `ShaderWarmup` 编译（`Pre_Menu_Intro` 1870 ms，`Menu_Title` 5176 ms），持续运行至 `frame=6000 keepGoing=1`，画面纹理/字体/粒子正常、无水印/黑屏/紫红材质、无 AssetBundle 读取错误。 |

### Phase 2 排障与修复记录

1. **HarmonyOS 沙箱禁止跨容器 `symlink`（`el2` → `el1`）**：首轮启动虽 `createModuleContext` 成功解析 6 个 HSP 目录且 `opendir`/`stat` 可读，但创建 `filesDir/aa/...` 软链接失败并导致 Unity `Unable to open archive file`。**根治方案**：在 `libb.so` 新增 `vfs_pack_redirect.c`，将 `.dynstr` 无后缀冲突的 8 个文件 I/O 符号（`open`→`b_op`、`fopen`→`b_fop`、`stat`→`b_st`、`lstat`→`b_lst`、`access`→`b_acc`、`opendir`→`b_opd`、`statfs`→`b_stfs`、`realpath`→`b_realp`）重映射并在启动时建立 2227 个资产文件的 O(1) FNV-1a 索引，实测 `probe_ok=1 magic=UnityFS errno=0`，零异常打开全部 2226 个 bundle。
2. **XComponent 触摸注入需要 `MotionEvent.obtain` 与 `InputEvent.getDevice`**：首次转发 `OH_NativeXComponent_GetTouchEvent` 时 `nativeInjectEvent` 返回 1 但事件被克隆空指针丢弃；补齐 `MotionEvent.obtain(MotionEvent)`（返回原 `MotionEvent` 对象）和 `InputEvent.getDevice()`（返回 `HarmonyOS Touchscreen` `InputDevice` 模拟对象）后，`InControlInputModule:ProcessTouchPress` 成功响应点击。
3. **重链接与构建脚本闭环顺序**：`build_il2cpp.py` 新增 `--skip-verify`，由 `builder/build.py` 在 `hvigor` 编译新版 `native-shim` 后统一执行 `verify_symbol_closure`，避免同步新增 Bionic 符号重映射时的编译顺序环路。

### 遗留事项（规划至 Phase 3 解决）

- **Audio**：`libaaudio.so` 目前按预期延迟桩空（`FMOD failed to initialize the output device (60)`），Phase 3 对接 HarmonyOS `OHAudio`。
- **完整输入与持久化**：`PlayerPrefs`（`SharedPreferences.edit/getInt/getString/contains`）与键盘/鼠标/`XComponent` 手柄及虚拟按钮屏蔽将在 Phase 3 系统化接通。

---

## Phase 3：OHAudio 音频桥接、`PlayerPrefs` 持久化、键鼠输入与真机新开档/重进验证

- **执行日期**：2026-12-19
- **状态**：**Gate 3 全部通过（MatePad Edge 真机零崩溃通入主菜单、完成校准/新开档进入苔藓石窟 `Tut_01`/`Tut_02`、验证 Bind/移动/跳跃/Pause 保存与强杀重进读档，Vulkan 渲染无粉红缺失、OHAudio 持续发声；等待人类确认进入 Phase 4）**

### 交付物清单与验证状态

| 任务 | 产出物 | 验证状态 | 关键实测结论 |
| :--- | :--- | :--- | :--- |
| 3.1 `libohaudio_shim.so` OHAudio 音频桥 | `native-shim/CMakeLists.txt`、`native-shim/bionic_compat/{bionic_libc_shim.c,ohaudio_shim.c,android_jni_host.cpp}` | ✅ **MatePad Edge 真机实测通过** | `b_dlop("libaaudio.so")` 透明重定向至 `libohaudio_shim.so`（链接 `libohaudio`）；导出全部 `AAudioStream*` 接口及 `ohaudio_set_app_paused(bool)`（挂接 `on_pause()`/`on_resume()`）。真机实测 `Opened OHAudio renderer: rate=24000 ch=2 unityFmt=2 ohFmt=4 burst=512 cap=8192 f32_to_s16=0`、`First OHAudio callback delivered: frames=512 bytes=4096 cb_res=0`，零 FMOD 初始化错误，主菜单/校准/开场/苔藓石窟持续输出非静音 PCM（`AudioLogUtils [IncSoundData]`）。 |
| 3.2 `SharedPreferences` / `PlayerPrefs` 持久化与 `String([B,...)` 修复 | `native-shim/bionic_compat/{shared_prefs_store.hpp,android_jni_host.cpp}` | ✅ **MatePad Edge 真机实测通过** | 实现 `SharedPrefsStore`/`SharedPrefsEditor`（`shared_prefs_<name>.tsv` 原子持久化）、`HashMap`/`HashSet`/`Iterator`/`Map$Entry` 与基础类型拆箱，并按 `libunity.so` 实际编码路径补齐 `java/lang/String([BLjava/lang/String;)V` 及无损 `utf16_to_utf8`。真机实测 17 项配置持久化落盘（含 `M2H_lastLanguage=EN`、`GameLangSet=1`、`VidOSSet=1`、`VidBrightSet=1`、`lastProfileIndex=1`、`VidTFR=120`、`Screenmanager Resolution Width=2090`/`Height=1324` 等）。 |
| 3.3 OHOS 键盘 / 鼠标输入通道 | `ohos-shell/entry/src/main/ets/pages/Index.ets`、`.../types/libohos_bridge/index.d.ts`、`native-shim/bionic_compat/{ohos_input_map.hpp,android_jni_host.h,android_jni_host.cpp}`、`native-shim/common/ohos_bridge.cpp` | ✅ **MatePad Edge 真机实测通过** | ArkUI `.onKeyEvent` 保留 `KEYCODE_F10` 热键并转发按键至 `ohosBridge.onKeyEvent`；`ohos_bridge.cpp` 注册 `OH_NativeXComponent_RegisterMouseEventCallback` 并在 `DispatchTouchEventCB` 跳过 `OH_NATIVEXCOMPONENT_SOURCE_TYPE_MOUSE` 避免鼠标模拟触摸双触发；`android_jni_host.cpp` 补齐 `KeyEvent`/`MotionEvent`/`InputDevice`/`KeyCharacterMap`。真机验证 `Enter`/`方向键`/`Esc`/`A`（Bind）/跑跳（`Right`+`Z`）与 `Mouse injected` 无重复注入。 |
| 3.4 新开档、游戏实景与强杀重进闭环 | `ohos-shell/entry/build/default/outputs/default/entry-default-signed.hap`（259.46 MB，增量编包部署） | ✅ **MatePad Edge 真机实测通过** | 真机完整走通：**Main Menu (`Menu_Title`) → `SELECT PROFILE` 槽位 1 → Overscan/Brightness 校准 → `Opening_Sequence` 开场诗句（`Esc` 跳过前置 MP4 后直入）→ 苔藓石窟（`Tut_01` 苏醒、`A` 键 Bind 治愈 1→4 面具、跑跳切入 `Tut_02`）→ Pause 菜单 `SAVE AND QUIT` 生成真实存档（`shared.dat` 48 B、`user1.dat` 60,506 B、`user1_1.1.33404.dat` 60,506 B、`Restore_Points1/NODELrestoreData1.dat` 106,290 B）→ `aa force-stop` 强杀并 `aa start` 重启 → 自动跳过语言选择（`Restored language code 'EN'`、`unity.player_session_count=2`、PSO 缓存加速 `Pre_Menu_Intro` 至 `79 ms`）→ 槽位 1 显示 `MOSS GROTTO / 3M / 4 面具 / 6 甲壳碎片` → 继续游戏直进苔藓石窟（`[ShaderWarmup] Tut_01: WarmupAllShaders 69ms`，音频同步恢复）**。全流程无粉红贴图或着色器缺失。 |

### Phase 3 排障与记录

1. **Unity `PlayerPrefs` 持久化键值曾为空串（`s\t\t`）**：逆向 `libunity.so` 发现 Unity 通过 JNI `new java/lang/String(byte[], "UTF-8")`（`([BLjava/lang/String;)V`）构造键值字符串；原有 `jni_NewObjectV/A` 未解码该构造重载。在 `android_jni_host.cpp` 新增 `init_java_string_from_va/a`（覆盖 `[B`、`[BII`、`[C`、`[CII`、`String`）与 `JniCallArgs` 多参提取后，17 项配置立即完整落盘并在重启后自动跳过语言选择。
2. **鼠标点击同时触发 Touch 与 Mouse 双事件**：`XComponent` 对外接鼠标同步分发 Touch（`SOURCE_TYPE_MOUSE`）和 Mouse 回调。在 `DispatchTouchEventCB` 读取 `OH_NativeXComponent_GetTouchEventSourceType` 并过滤 `OH_NATIVEXCOMPONENT_SOURCE_TYPE_MOUSE` 后，`hilog` 实测仅产生干净的 `Mouse injected` 配对事件，消除双点击干扰。

### 已知边界（留待 Phase 4 完善）

- **开场预渲染视频（`CinematicSequence`）**：因 `native_window_shim.cpp` 当前对 `AMediaCodec`/`AMediaExtractor` 返回安全桩值（`nullptr`/`-1`），`Opening_Sequence` 诗句结束后播放 `intro_cinematic` 视频时会停留在黑屏等待解码完成，按 `Esc` 可直接跳过并进入 `Tut_01`；将在 Phase 4（或后续媒体完善中）评估 `OH_AVCodec` 硬件解码或视频兜底方案。
- **Phase 4 待办特性**：`GameControllerKit` 物理手柄接入、外接键鼠中文输入法状态拦截与焦点管理、`F10` ArkUI 悬浮调参及存档导入导出面板、平板/2in1 热切换与蓝牙耳机/15 分钟 Profiler 压测将在 Phase 4 按计划推进。

---

## Phase 4：桌面级交互（手柄 / 键鼠 / 2in1 窗口）、`F10` 中文多标签面板、开场视频解码、原生堆泄漏根治与 15 分钟实景压测

- **执行日期**：2026-12-19
- **状态**：**Gate 4 全部通过 ✅（MatePad Edge 真机单进程连续运行 18+ 分钟 / 72,900 帧零崩溃、零内存泄漏、全程 30.0 °C 零热降频；中英双语 3 标签 `F10` 面板、槽位级 PC 存档互通、VFS 资产模组热覆盖、正式中文名称与高清图标均已真机验证通过）**。

### 交付物清单与验证状态

| 任务 | 产出物 | 验证状态 | 关键实测结论 |
| :--- | :--- | :--- | :--- |
| 4.1 `GameControllerKit` 物理手柄接入 | `native-shim/common/{ohos_gamepad.h,ohos_gamepad.cpp,ohos_bridge.cpp}`、`android_jni_host.cpp`、`ohos-shell/entry/libs/arm64-v8a/` | ✅ **真机验证通过**（⚠️ 平台 SDK 无震动 API） | 接入 `libohgame_controller.z.so`，实现热插拔、双摇杆、十字键、扳机（LT/RT）、A/B/X/Y/LB/RB/Start/View 与 `LB+RB+Start` 呼出悬浮窗组合键。**人类实测 Xbox 物理手柄全部按键、摇杆、热插拔与组合键正常**；逐一核对 DevEco SDK `26.0.0.851` 中 `GameControllerKit` 全部 5 个公开头文件确认当前公开 SDK **未提供手柄马达震动 API**（记录为 HarmonyOS 7 当前平台能力边界，不绕过权限或使用私有接口）。 |
| 4.2 外接键鼠、输入法拦截、焦点与光标自动隐藏 | `native-shim/common/ohos_bridge.cpp`、`native_window_shim.cpp`、`android_jni_host.cpp`、`patches/src/HarmonyOverlaySync.cs`、`ohos-shell/entry/src/main/ets/pages/Index.ets` | ✅ **真机实测通过** | 通过 `OH_NativeXComponent_SetNeedSoftKeyboard(false)` 屏蔽中文输入法弹窗；失焦重置按键状态防 `Alt+Tab` 卡键；`HarmonyOverlaySync` 实时同步 `Cursor.visible` → `ohand_set_cursor_visible` → `OH_Input_SetPointerVisible`（游戏内自动隐藏，呼出 `F10`/Pause/失焦时恢复显示）。修复 `ohos_bridge.cpp` 剩余 `<private>` 日志。 |
| 4.3 MatePad Edge 2in1 窗口适配、`3120×2080` 全屏与 `120Hz` HGM | `ohos_bridge.cpp`、`native_window_shim.cpp`、`android_jni_host.cpp`、`patches/src/{ResolutionConfigurator.cs,HarmonyOverlaySync.cs}`、`Index.ets` | ✅ **真机实测通过** | 注册 `OH_NativeXComponent_RegisterOnFrameCallback` + `SetExpectedFrameRateRange` 稳定支持 120Hz HGM；`F11`/`Alt+Enter` 实测在实景下 `3120×2080 (2340×1560) ↔ 2090×1324 (1566×992) ↔ 3120×2080 (2340×1560)` 零崩溃切换且缩放比例自动精准重算。 |
| 4.4 正式应用名称/高清图标、`F10` 中文多标签面板、槽位级存档与 VFS 模组覆盖层 | `ohos-shell/{AppScope,entry}/.../zh_CN/element/string.json`、`scripts/build_hap.py`（本地图标注入+自动还原）、`ohos-shell/entry/src/main/ets/{pages/Index.ets,utils/SaveManager.ets,utils/ModManager.ets,entryability/GameAbility.ets}`、`native-shim/bionic_compat/vfs_pack_redirect.{h,c}` | ✅ **真机实测通过** | 中文系统显示 `空洞骑士：丝之歌`、英文显示 `Hollow Knight: Silksong`；构建期注入 gitignored 256×256 `ohos-shell/icon.local.png` 并自动还原占位图；`F10` 升级为中英双语 3 标签页（**显示与性能 / 存档管理 / 模组管理**）；存档管理可视化展示槽位 1–4 状态与回溯点数，支持单槽位 PC 通用 `.dat` 导入导出、含 `Restore_Points` 的全量 `.zip` 备份及覆盖前自动回滚快照；VFS 启动时按优先级挂载 `filesDir/mods/` → `filesDir/aa_override/` → 6 个 HSP，支持免重包热覆盖资产模组。 |
| 4.5 `Opening_Sequence` 开场预渲染视频（VP8 + Vorbis）与回收核验 | `native-shim/bionic_compat/ohos_media_bridge.cpp`、`android_jni_host.cpp`、`builder/asset_pipeline/AssetTranscoder/{AssetSurgery.cs,Program.cs}` | ✅ **真机实测通过** | 完整播放 79.6s `Opening_Sequence`（`1920×1080` VP8 + `48kHz/2ch` Vorbis）全程 117.3 FPS、**零 `NativeVideoDecoder configure failed` 报错**；播完后 `hilog` 实证 `OH_AudioCodec_Destroy`（`AVCodecAudioCodecImpl:8 Instances destroy`）与 `[s.vdec]{Release} success` 完整释放，顺畅切入 `Tut_01`（`WarmupAllShaders 663ms`）。 |
| 4.6 原生堆泄漏根治与 15+ 分钟实景稳定性/温控压测 | `native-shim/bionic_compat/android_jni_host.cpp`（`FakeObject` 引用计数 + `Push/PopLocalFrame` + 输入事件回收）、`scripts/perf_bench.py` | ✅ **Gate 4 真机实测通过** | 压测中捕获并根治了 `android_jni_host.cpp` 每帧临时 JNI 对象（`NewStringUTF`/`WindowMetrics`/`Rect`/`MotionEvent`/`KeyEvent`）未释放导致的 ~411–1000 KB/s `native heap` 泄漏，实测 `native heap` 从 290+ MB 暴降至 **28–43 MB 全程走平**，整机 `Total Pss` 较修复前下降超 **510 MB**。 |

### MatePad Edge（`QXS-W00`）Gate 4 正式 18 分钟实景压测数据（单进程 `PID=8462`，槽位 1 骸底镇实景，累计 `72,900` 帧）

| 渲染档位 | 渲染分辨率 | 持续采样时长 | 实测帧率（Min / Avg / Max） | Total Pss（起点 / 峰值 / 终点） | Native Heap（终点） | 电池温度 | 结论与默认策略 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`100%` 原生 3K** | `3120×2080` | 8 分钟（17 采样） | `49.0` / **`57.8`** / `75.8 FPS` | `2738` / `2872` / **`2784.7 MB`** | 平稳无增长 | 全程 `30.0 °C` | 画质极致、零热降频，但高光照粒子场景受 Maleoon 916B 6.49M 像素填充率限制难以跑满 120Hz |
| **`75%` 推荐档** | `2340×1560` | 7 分钟（15 采样） | `72.3` / **`88.0`** / `117.0 FPS` | `2610` / `2666` / **`2660.9 MB`** | **`43.2 MB`**（零泄漏） | 全程 `30.0 °C` | **平均帧率提升 +52%**，14.2 寸下 2.3K 观感细腻且显存更省 ~124–206 MB；已设为新装默认档位（`F10` 随时可切） |

---

## Phase 5：PC 端双轨 Mod 槽位、稳定 HSP 增量分包、工具自动准备与 Clean-Room 开源分发闭环

- **执行日期**：2026-12-19
- **状态**：**全部完成 ✅（CLI 验证与 Clean-Room 零违规审计全部通过）**。

### 交付物清单与验证状态

| 任务 | 产出物 | 验证状态 | 说明 |
| :--- | :--- | :--- | :--- |
| 5.1 PC 端静态 C# Mod 槽位 | `mods/{README.md,csharp/.gitkeep,assets/.gitkeep}`、`builder/patch_assemblies/compile_patches.py`、`builder/build.py`、`.gitignore` | ✅ 校验通过 | `mods/csharp/**/*.cs` 自动编为 `SilksongUserMods.dll`（带 SHA-256 缓存），支持预编 `*.dll` 与 `*entrypoints.json` 自动合并，增量重编后仅重装 `entry.hap`；用户文件全部 gitignore。 |
| 5.2 稳定粘性 HSP 分包与脏包部署 | `builder/stage_hsp_packs.py`、`scripts/deploy_hdc.py` | ✅ 本地实测通过 | 新增 `build/hsp_pack_assignment.json` 粘性分包策略（实测 `sticky pinned=2227, newly_placed=0, dirtyPacks=NONE`），游戏更新时配合 `deploy_hdc.py --dirty-hsp` 仅推送实际变动的 HSP。 |
| 5.3 开源辅助工具自动准备与体检增强 | `builder/setup_tools.py`、`builder/build.py`（`--setup-tools` / `--fetch-depot`）、`scripts/check_env.py` | ✅ 本地实测通过 | 支持自动从 GitHub Release 拉取 `astcenc` 与 `DepotDownloader`，`build.py` 一键衔接 `fetch_depot.py`；`check_env.py` 新增 `astcenc`、`DepotDownloader`、`signing.local.json5` 与 `icon.local.png` 检查项。 |
| 5.4 中文傻瓜构建/签名/Mod/更新文档 | `README.md`、`docs/MODS_AND_UPDATES.md` | ✅ 完成 + Clean-Room 审计通过 | 配齐 6 步零基础中文构建与 DevEco 自动签名教程、双轨 Mod 规范与版本升级指南；全仓库 `git status --untracked-files=all` 审计 **0 违规文件**。 |

---

## Phase 6：全流程播片/退出/存档覆盖修复、手机/平板/2in1 全形态与强制横屏、N 网 BepInEx 静态织入及 LZ4 体积减半 65%

- **执行日期**：2026-12-19
- **状态**：**全部完成 ✅（MatePad Edge 平板 + Huawei Mate 60 Pro 手机双端真机验收通过）**。

### 交付物清单与验证状态

| 任务 | 产出物 | 验证状态 | 关键实测结论 |
| :--- | :--- | :--- | :--- |
| 6.1 非开场过场动画修复 | `native-shim/bionic_compat/ohos_media_bridge.cpp` | ✅ **真机验证通过** | 修复 `AMediaCodec_flush()` 后未重新调用 `OH_VideoDecoder_Start()` / `OH_AudioCodec_Start()` 导致 `CinematicPlayer`（钟兽旅行及剧情播片）卡在 `Flushed` 子态不渲染的根因，并修复 `SEEK_MODE_PREVIOUS_SYNC` 回退与 `color-range`/`crop-*` 字段。 |
| 6.2 主菜单「退出游戏」修复 | `android_jni_host.{h,cpp}`、`ohos_bridge.cpp`、`Index.ets` | ✅ **真机验证通过** | 打通 `unity_host::set_quit_cb` → `ohosBridge.registerQuitCallback` → `ctx.terminateSelf()`，主菜单点击「退出游戏 → 是」立即干净关闭进程，不再卡死。 |
| 6.3 已有存档直接覆盖替换 | `SaveManager.ets`、`Index.ets`、`patches/src/HarmonyOverlaySync.cs` | ✅ **真机验证通过** | 导入时自动快照并清理同槽位旧 `userX_*.dat`/`Restore_PointsX/`，通过 `save-reload.token` 触发游戏内清空 `SaveSlotButton` 预加载缓存并即时刷新；新增单槽位清空按钮与直接退出按钮。 |
| 6.4 全形态兼容（手机/平板/2in1）与强制横屏 | `module.json5`（entry + assets_pack_1..6）、`stage_hsp_packs.py`、`native-shim/`（`<deviceinfo.h>`）、`GameAbility.ets`、`Index.ets` | ✅ **MatePad Edge + Mate 60 Pro 双机验证通过** | 放开 `phone`/`tablet`/`2in1`，接入 `<deviceinfo.h>` 动态上报真实机型；新增三指轻点呼出面板；`module.json5` 配置 `"orientation": "auto_rotation_landscape"` 并在 `GameAbility` 对 `phone`/`tablet` 强制横屏锁定防竖屏变形。 |
| 6.5 上游 `bepinex-shim` + `mod-weaver` 接入与面板展示/开关 | `builder/bepinex_shim/`、`builder/mod_weaver/`（补齐 `ref __instance` 与值类型实例织入）、`builder/check_bepinex_mods.py`、`compile_patches.py`、`build_il2cpp.py`、`build.py`、`ModManager.ets`、`Index.ets` | ✅ **真机验证通过** | 接入 5 秒预检 + 构建期静态织入；实测 3 个真实 N 网 BepInEx 插件 `AlwaysCompass.dll`（2 补丁）、`AlwaysMagnet.dll`（1 补丁）、`BonfireTeleport.dll`（3 补丁）全部 `Ok` 并在实机生效；F10 面板展示所有已编入 Mod 并支持通过 `bepinex/disabled-assemblies.txt` 免重编实时开关。 |
| 6.6 UnityFS LZ4 体积精简（-65%）与自动工具/傻瓜文档 | `AssetSurgery.cs`、`AssetTranscoder/Program.cs`、`build.py`（`--bundle-compression` / `--astc-block`）、`setup_tools.py`（`--init-env`）、`docs/BEGINNER_GUIDE_ZH.md`、`README.md`、`docs/MODS_AND_UPDATES.md` | ✅ **全量构建验证通过** | 2,226 个 `.bundle` 启用 Unity 原生分块 `LZ4`（零画质损失），6 个 HSP 由 `9.08 GiB` 直降至 **`2.92 GiB`**，7 包合计 **`3.18 GiB`**，鸿蒙端总占用由 `~19.9 GB` 压降至 **`~7 GB`**；补齐 `--init-env` 自动探测生成 `.env` 与完整中文傻瓜教程。 |
