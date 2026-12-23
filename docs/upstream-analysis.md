# 上游参考项目深度解剖：`jakobkhansen/SilksongAndroid`

> **对应阶段**：Phase 0A — 任务 0A.2  
> **分析来源**：本地克隆 `references/SilksongAndroid/`（不入库，严格遵循 Clean-Room 合规红线）  
> **目标**：为本项目（HarmonyOS 7 / MatePad Edge 2in1 移植）提炼可直接复用的架构经验、精确引擎版本、完整 C# 静态补丁与 IL 编织清单、`il2cpp` 与 C++ 编译链接参数、资产字节级改写规则，以及针对 HarmonyOS 7 与麒麟 X90 / Maleoon GPU 的高风险差异预警。

> **阅读提示**：本文是 Phase 0A 阶段的分析快照，文中标注"待 Phase 0B / Phase 1 实测验证"的开放问题均已在 [`ADR-001-runtime-strategy.md`](ADR-001-runtime-strategy.md) 与 [`PROGRESS.md`](PROGRESS.md) 中得出实测结论（例如 Maleoon GPU 不支持 BCn、必须离线转码 ASTC；`catalog.bin` 路径长度与资产聚合方案等）。阅读这些段落时请以后两份文档的实测结果为准。

---

## 1. 上游核心架构与关键洞察

`jakobkhansen/SilksongAndroid` 的核心工程突破在于**无需 Unity Editor、无需反编译游戏源码**即可实现 Clean-Room 移植：

- **可复用资产（来自正版 Linux Depot `1030303`）**：`globalgamemanagers`、`levelN`、`sharedassetsN.assets`、`.resS`/`.resource`、`unity_builtin_extra`、Addressables `catalog.bin` 以及全部约 **2068 个 `.bundle`（~7.5 GB）**。
- **唯二必须重新生成的游戏衍生二进制**：`libil2cpp.so` 与 `global-metadata.dat`——由游戏自带的 `Managed/*.dll` 经 Unity 便携式 .NET 工具 `il2cpp.dll` 转换并交叉编译生成。
- **其余全部为标准 Unity 引擎模块（与具体游戏无关）**：`libunity.so`、`libmain.so`、`baselib.a`、`unity default resources`、`Variations/il2cpp/Managed/*.dll`、以及 `unityaot-linux` BCL。

> **对 HarmonyOS 移植的启示（路线 B）**：  
> 上游验证了**无需安装完整 4GB+ Unity Editor** 即可按精确版本号和 `changeset` 从 Unity 官方 CDN 获取仅约 ~155 MB 的 `il2cpp` + `unityaot-linux` BCL 以及 ~40 MB 有效负载的 Android Player 模块（`UnityFetcher.ANDROID_KEEP`）。对于 PC 端构建，我们既可以直接读取本地 `UNITY6_EDITOR_DIR`，也可在后续复刻这套轻量拉取与 SHA-256/MD5 校验机制。

---

## 2. 精确 Unity 6 版本与已知依赖插件

### 2.1 Unity 6 精确版本映射与 Animator 关键避坑

上游通过读取 `globalgamemanagers` 头部（format ≥ 22 时从偏移 `48` 读取 NUL 结尾 ASCII 字符串，否则偏移 `20`）自动识别游戏版本，并存在两条**硬性版本约束**（详见 `UnityFetcher.kt` 与 `tools/depot-to-apk/README.md`）：

| 游戏 Linux Depot 头部版本 | 上游实际使用的引擎版本 | Changeset | 关键原因与实测踩坑 |
| :--- | :--- | :--- | :--- |
| `6000.0.50f1-uum-100966-branch1`（早期版本，Team Cherry 私有音频修复分支 `16f07294548e`） | **`6000.0.52f1`** | `9e4086222921` | **严禁使用原版 `6000.0.50f1`！** 原版 `6000.0.50f1` 存在 **UUM-107650** Bug：脚本禁用再启用 Animator 时仅写入默认姿态导致收费钟亭复位、已开大门关闭、沙虫冻结。`6000.0.52f1` 是首个含修复（UUM-109250）且序列化/IL2CPP 与 `6000.0.50f1` 完全兼容的公开版本（`il2cpp.dll` 字节一致）。 |
| **`6000.0.61f1`**（后续更新版本） | **`6000.0.61f1`** | `74a0adb02c31` | **严禁降级使用旧引擎！** `6000.0.61f1` 版游戏的 `UnityEngine.UI.dll` 调用了 `RectTransform.sendChildDimensionsChange`，旧版引擎程序集缺失该方法，会导致 `il2cpp` 直接报错终止（`Found a method reference we cannot resolve to a method definition`）。 |

> **Phase 0B.1 行动项**：`builder/inspect_game.py` 必须解析 `globalgamemanagers` 头部精确版本号，确保路线 B 使用的 `UNITY6_EDITOR_DIR` 与游戏版本严格对齐（或遵循上述 `50f1-branch1 -> 52f1` 规则）。

### 2.2 游戏托管程序集与插件依赖清单

根据上游 `tools/silksong-patches/check.ps1`、`PackageCompiler.kt`、`GogInstaller.kt` 和 `CloudSync.kt` 梳理，游戏关键依赖如下：

1. **核心游戏与中间件托管程序集（`Managed/`）**：
   - `Assembly-CSharp.dll`、`Assembly-CSharp-firstpass.dll`
   - `UnityEngine.UI.dll`、`Unity.TextMeshPro.dll`（注意：Team Cherry 使用了自定义修改版 TextMeshPro，部分属性名与原版有差异）
   - `Unity.InputSystem.dll`（已知版本 **`1.14.2`**，版本从 DLL 内 UTF-16LE `Assembly Version` 资源动态读取）
   - `TeamCherry.Localization.dll`、`TeamCherry.SharedUtils.dll`、`TeamCherry.NestedFadeGroup.dll`、`TeamCherry.TK2D.dll`（2D Toolkit 精灵渲染）、`TeamCherry.Cinematics.dll`、`PlayMaker.dll`
   - **平台无关 Unity 包（直接复用 Depot 原件）**：`Addressables`、`ResourceManager`、`Burst`、`Mathematics`、`Unity.InputSystem.ForUI`、`ScriptableBuildPipeline`

2. **输入子系统（关键发现：`InControl` + `Unity.InputSystem` 双层架构）**：
   - 游戏通过 **`InControl`** 读取输入，其底层使用 `InControl.NewUnityInputDevice` 轮询 **`Unity.InputSystem`**（外加少量 Legacy `Input` 兼容）。
   - **致命陷阱**：Linux Depot 自带的 `Unity.InputSystem.dll` 是桌面构建版，只编译了 `LinuxSupport` 与 `SDLDeviceBuilder`，将 `AndroidGamepad`、`XboxOneGamepadAndroid` 和 `AndroidSupport.Initialize` **全部条件编译裁剪掉了**！
   - **上游解法**：从 Unity 官方包仓库（`https://packages.unity.com/com.unity.inputsystem/-/com.unity.inputsystem-<ver>.tgz`）下载精确同版本（如 `1.14.2`）源码，使用 Roslyn `csc.dll` 以 `UNITY_ANDROID;UNITY_ANDROID_API;ENABLE_INPUT_SYSTEM;...` 重新编译出 Android 版 `Unity.InputSystem.dll` 并覆盖 Depot 原件（编译时仅引用 `unityaot-linux` BCL + Android 引擎程序集 + Depot 的 `UnityEngine.UI.dll` & `netstandard.dll`，**严禁**将 `Assembly-CSharp.dll` 加入引用，因为游戏自带同名 `ConditionalAttribute` 会导致编译冲突）。

3. **Steamworks / GOG 在线子系统**：
   - Steam Linux Depot（`1030303`）包含 `libsteam_api.so` 与 `steam_appid.txt`；GOG Linux 版则不含这两个文件。
   - 游戏 `DesktopPlatform.Awake()` 在无在线子系统时会自动降级为离线模式，并将存档路径设为 `Application.persistentDataPath + "/default"`（存档文件为 `userN.dat` 及 `shared.dat`）。
   - 上游在 Android 上并未编译 `libsteam_api.so` 桩也能正常运行；但为防止任何版本/代码路径触发 `DllNotFoundException`，本项目仍按计划在 `native-shim/common/steam_api_shim.c` 保留离线安全桩，并在 Phase 0B.1 扫描全部 P/Invoke 符号确认完整清单。

4. **音频引擎（确认：原生 Unity Audio，非 FMOD）**：
   - 游戏使用 Unity 原生音频模块（`UnityEngine.AudioModule`）与流式 `.resource` 音频资产（历史私有分支 `UUM-100966` 也是 Unity 引擎自身的音频修复），不依赖第三方 FMOD 动态库。
   - 路线 B 只需在 `native-shim/bionic_compat/audio_ohos_shim.cpp` 中承接 `libunity.so` 对 Android `AAudio` / `OpenSLES` 的调用并桥接至 HarmonyOS `OHAudio`。

5. **渲染与纹理（重要预警！）**：
   - 上游在 `DsProbe.cs` 中明确证实：Linux Depot 中的图集纹理为 **BC7 压缩格式**（不可 CPU 读取）。
   - 上游 `bundle-surgery` **未进行任何纹理转码**（因主流骁龙 Adreno Vulkan 驱动原生支持 `textureCompressionBC`）。
   - **MatePad Edge 高风险点**：麒麟 X90 的 **Maleoon GPU** 是否在 Vulkan 驱动中暴露 `textureCompressionBC = VK_TRUE` 未知！**Phase 0B.4 的真机 Vulkan 探针将直接决定 Phase 2 是否必须实现 BCn → ASTC/ETC2 离线批量转码。**

---

## 3. 上游 C# 静态补丁与 IL 编织清单（含鸿蒙复用评估）

上游采用**三层无侵入补丁架构**（零反编译、零修改原版源码）：
1. **底层保存 I/O 静态 IL 重定向**（`Mono.Cecil`：`BundleSurgery redirect-file-replace` + 独立 `SilksongIo.dll`）
2. **内建 IL 编织门控**（`Mono.Cecil`：`ModWeaver Builtin.cs` 注入 `SilksongAspectGate`）
3. **自举附加程序集**（`SilksongPatches.dll` + 手动注册 `ScriptingAssemblies.json` 与 `RuntimeInitializeOnLoads.json`）

> **极其关键的 Unity 引擎机制**：  
> 在已构建的 Player 中，Unity **不会**在运行时扫描 `[RuntimeInitializeOnLoadMethod]` 特性！必须做两处清单注册，否则补丁会被编进 `libil2cpp.so` 但静默永远不执行：
> 1. 在 `ScriptingAssemblies.json` 的 `names` 数组追加 `SilksongPatches.dll`（同时向平行数组 `types` 追加 `16`）；
> 2. 在 `RuntimeInitializeOnLoads.json` 的 `root` 数组追加每个入口点的 `{assemblyName, nameSpace, className, methodName, loadTypes, isUnityClass: false}`（`0=AfterSceneLoad, 1=BeforeSceneLoad, 2=AfterAssembliesLoaded, 3=BeforeSplashScreen, 4=SubsystemRegistration`）。
> 3. 重新生成 `unity_app_guid`（基于 `global-metadata.dat` 的哈希），防止 IL2CPP 复用旧版元数据缓存导致崩溃。

### 3.1 逐项补丁清单与 HarmonyOS 7（MatePad Edge）复用比例评估

| 序号 | 上游模块 / 文件 | 机制与作用 | 鸿蒙 2in1 复用策略 | 预计 1:1 复用比例 |
| :---: | :--- | :--- | :--- | :---: |
| 1 | `SilksongIo` (`SafeIo.cs`) + `RedirectFileReplace.cs` | 用 `Mono.Cecil` 将 `Assembly-CSharp.dll` 中 `DesktopPlatform.WriteSaveSlot` 和 `JsonSharedData.WriteAllBytesSafe` 对 `File.Replace` 的调用重定向到独立程序集 `SafeIo.Replace`（避免循环引用），失败时安全降级为“备份+重命名”，防止 FUSE/沙箱不支持硬链接导致二次存档永久失败。 | **强烈复用**。配合启动前清理残留 `.dat.new` 临时文件（修复游戏自身写入失败后仍 rename 覆盖存档的原生缺陷）。 | **100%** |
| 2 | `ModWeaver/Builtin.cs` + `AspectGate.cs` | 用 `Mono.Cecil` 将 `ForceCameraAspect.AutoScaleViewportShared` 中硬编码的 `1.6f`/`2.3916667f` 替换为对注入静态类 `SilksongAspectGate.GetFloor()`/`GetCeiling()` 的调用，运行时通过配置动态开关。 | **核心必选！** MatePad Edge 为 **3120×2080（3:2 = 1.50:1）**，低于游戏 `1.60:1` 下限！不打此补丁全屏会出现上下黑边；接入我们的 `F10` 面板后可一键开启 3:2 满屏视野。 | **100%** |
| 3 | `Settings.cs` | 从 `Application.persistentDataPath/game-settings.txt` 读取简单 `key=value` 配置，零 JNI 依赖、零 JSON 解析开销。 | **直接复用**。由鸿蒙 ArkUI `F10` 悬浮面板写入配置并热更新/下次生效。 | **100%** |
| 4 | `ShaderWarmup.cs` | 监听 `SceneManager.sceneLoaded`，延迟 1 帧调用 `Shader.WarmupAllShaders()`，将 Vulkan PSO 首次编译卡顿前置到场景切换加载期。 | **直接复用**。对 Maleoon Vulkan 驱动同样适用，并结合 Phase 4 PSO Cache 持久化。 | **100%** |
| 5 | `IntroSkipper.cs` | 轮询 `StartManager.startManagerAnimator` 并直接跳转至 `LoadingIcon` 状态，跳过开发商 Logo 与开场引言。 | **直接复用**。作为 `F10` 面板可选 QoL 开关，也大幅加速开发期启动回归测试。 | **100%** |
| 6 | `InjectionProbe.cs` | 零游戏依赖探针，在 5 个 `RuntimeInitializeLoadType` 节点打印日志并回显 `Settings`。 | **直接复用**。作为 Phase 2/3 补丁链路首屏冒烟验证。 | **100%** |
| 7 | `ResolutionConfigurator.cs`（含 `FrameCapHolder` / `ResolutionGuard` / `ResolutionMenuOptions` / `ResolutionChoice` / `AndroidWindow`） | ① **`FrameCapHolder` 极关键**：游戏默认 `VidVSync=1` 且写入 `targetFrameRate=-1`，Unity Android 会将 `-1` 钳制为 **30 FPS**！每帧强制 `vSyncCount=0` 并保持 `targetFrameRate=60/120`；② 修复 Android 每次冷启动重置分辨率与 16:9 强行拉伸；③ 动态按窗口实际宽高比重建游戏内分辨率菜单。 | **高复用 + 窗口适配**。`FrameCapHolder` 直接 1:1 复用以解锁 MatePad Edge 120Hz；将 `AndroidWindow` 的 Android JNI 查询改为 P/Invoke 调用 `ohos_bridge` 获取 2in1 自由窗口/全屏实时像素尺寸，并对接 `F10` 分辨率缩放滑块。 | **~80%** |
| 8 | `GamepadCommandAlias.cs` | 修复游戏因不识别 Android 平台而退回 Xbox 360 映射导致 PlayStation（Share/Options）与 Xbox（View/Menu）手柄中间键失效的问题，将 `ControlsByTarget` 指向 `Select`/`Start`。 | **高度复用**。物理手柄是本项目核心交互形态，在路线 B 复刻 Android 手柄布局时同样需要。 | **~90%** |
| 9 | `TapLatch.cs` | 监听 `InputSystem.onBeforeUpdate`/`onEvent`/`onAfterUpdate`，确保短于单帧的极速按键点击/松开重按至少保留 1 帧，防止 `InControl` 轮询丢键。 | **高度复用**。直接提升动作游戏（丝之歌）物理手柄操作跟手度。 | **~90%** |
| 10 | `TriggerClick.cs` & `PadEventOrder.cs` | ① `TriggerClick`：监听 `'AGC '` 格式状态中 `L2/R2` 数字位（bit 104/105），修复 Switch Pro 等纯数字扳机或轻触死区丢冲刺；② `PadEventOrder`：绕过 Unity Android `'AGC '` 事件时间戳微秒抖动导致双键同时按丢弃事件的问题。 | **按需适配**。若路线 B 的 `GameControllerKit` → Unity 桥接走 `'AGC '` 事件流则直接复用；若直接构造标准化模拟量与单调时间戳则可简化为原生层内建保障。 | **~70%** |
| 11 | `PerfOverlay.cs` | 基于 `OnGUI` + `ProfilerRecorder` + `/proc/stat` 实现的 FPS/帧耗时/主线程/渲染线程/DrawCall/RAM 监控与 CSV 落盘。 | **部分复用**。剔除高通 Adreno 专属 `/sys/class/kgsl/*` 与 Android `BatteryManager` JNI，保留 FPS/帧时间/Unity `ProfilerRecorder` 数据供 Phase 4 `F10` HUD 与性能调优使用。 | **~60%** |
| 12 | `ProfilerTopMarkers.cs` / `TrapProbe.cs` / `InputProbe.cs` | 默认关闭（零开销）的诊断探针，通过配置开关按需抓取消耗热点、Animator 状态或输入丢帧链路。 | **选择性复用**。作为 Phase 3/4 真机排障利器按需引入。 | **~90%** |
| 13 | `AndroidRumble.cs` | 读取游戏已混音好的 `VibrationManager.GetMixer().CurrentValues`（绕过 InControl `UnityInputDevice.Vibrate` 空实现），驱动震动马达。 | **思路复用，底层重写**。保留 `GamepadVibrationMixer` 读值逻辑，将 Android `Vibrator` JNI 替换为 P/Invoke 调用 HarmonyOS 物理手柄震动 / `Vibrator` API。 | **~30%** |
| 14 | `FrameDeadlineHint.cs` + `DirectPresent` | 针对 Android 12+ `BLASTBufferQueue` 背压与 ADPF 性能提示的帧截止上报。 | **不复用（替换为鸿蒙原生方案）**。HarmonyOS 7 通过 `OH_NativeVSync` / 帧率策略与 Vulkan Swapchain 调优实现低延迟呈帧。 | **0%** |
| 15 | `InventoryTouchInput.cs` & `dualscreen/*` | 触控背包点击手势与双屏/副屏渲染（约 15+ 文件）。 | **明确剔除**（遵循本项目交互铁律：不开发触控虚拟手柄与折叠屏悬停/双屏模式）。 | **0%** |

> **综合复用率结论**：剔除双屏/触控代码后，上游核心移植逻辑（存档安全、3:2 视野解锁、120Hz 帧率解锁、着色器预热、手柄防丢键与映射、配置系统、诊断探针）在 HarmonyOS 7 路线 B 下的**综合复用率约 85%+**。

---

## 4. 上游 `il2cpp` 完整命令行与 C++ 交叉编译/链接参数

### 4.1 托管程序集编排顺序（错序必崩）

上游 `Il2cppConverter.kt` 明确规定了不可违背的合并优先级（**先写入者胜出，不覆盖**，仅第 4 步显式覆写）：

1. **BCL 类库**：`Editor/Data/MonoBleedingEdge/lib/mono/unityaot-linux/*.dll`（绝不能使用 Depot 自带的 Mono 版 `mscorlib.dll`，否则 `il2cpp` 会在 `BuildSharedEnumTypes` 报晦涩的 `NullReferenceException`）。
2. **引擎程序集**：`android/Variations/il2cpp/Managed/*.dll`（覆盖 Depot 的 Linux 版 `UnityEngine.*.dll`）。
3. **游戏程序集**：Linux Depot `*_Data/Managed/*.dll` 中尚未存在的 DLL（正常 Linux Depot 合并后约 **186 个程序集**；若误用 Windows Depot 会多出约 14 个非 `unityaot` 类库 DLL 达到 ~200 个，直接导致 `il2cpp` 崩溃）。
4. **重编译覆盖与自研追加**：
   - 用 Roslyn 重编译的 Android 版 `Unity.InputSystem.dll` **覆盖**同名文件；
   - **追加** `SilksongIo.dll` 与 `SilksongPatches.dll`。
5. **转换前 Cecil 静态织入**：
   - 执行 `redirect-file-replace` 改写 `Assembly-CSharp.dll`；
   - 执行 `Builtin` 织入 `SilksongAspectGate` 到 `Assembly-CSharp.dll`。

### 4.2 `il2cpp` 完整命令行参数

直接运行 Unity 自带的便携式 `il2cpp.dll`（PC 端可直接调用 `il2cpp.exe` 或 `dotnet il2cpp.dll`，工作目录设为 `Editor/Data/il2cpp/build/deploy`）：

```text
il2cpp --convert-to-cpp \
  --assembly=<staged_asm_dir>/Assembly-CSharp.dll \
  --assembly=<staged_asm_dir>/... (全部 ~188 个 DLL 逐一传入) \
  --generatedcppdir=<build_dir>/cpp \
  --data-folder=<build_dir>/data \
  --dotnetprofile=unityaot-linux \
  --emit-null-checks \
  --enable-array-bounds-check \
  --static-lib-il2-cpp
```

产出：约 **950 个 `.cpp`** + **197 个 `.c`** 生成源码、`data/Metadata/global-metadata.dat` 及 `data/Resources/*.dat`。

### 4.3 `libil2cpp.so` 五阶段 C/C++ 编译宏与链接参数（还原自 Unity Bee Build Graph）

来自 `tools/ondevice-il2cpp/build-il2cpp.sh`（实测验证，任何关键宏缺失都会导致编译或 `dlopen` 失败）：

- **目标三元组与运行时**：
  ```text
  --target=aarch64-linux-android33 --sysroot=<NDK_SYSROOT> -stdlib=libc++ --unwindlib=none
  ```
- **头文件路径（`INC`）**：
  ```text
  -I<CPPDIR> -I<LIBIL2CPP> -I<LIBIL2CPP>/pch
  -I<EXTERNAL>/baselib/Include
  -I<EXTERNAL>/baselib/Platforms/Android/Include
  -I<EXTERNAL>/bdwgc/include
  -I<LIBIL2CPP>/os/ClassLibraryPAL/brotli/include
  ```
- **核心宏定义（`DEF`）**：
  ```text
  -DANDROID -DHAVE_INTTYPES_H -DNDEBUG -DTARGET_ARM64 -DGC_NOT_DLL
  -DBASELIB_INLINE_NAMESPACE=il2cpp_baselib
  -DIL2CPP_MONO_DEBUGGER_DISABLED -DRUNTIME_IL2CPP
  -DIL2CPP_ENABLE_WRITE_BARRIERS=1 -DIL2CPP_INCREMENTAL_TIME_SLICE=3
  -DIL2CPP_DEFAULT_DATA_DIR_PATH=Data
  -D__ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__
  ```
  > 关键说明：缺少 `-DBASELIB_INLINE_NAMESPACE=il2cpp_baselib` 会立刻触发 `reference to 'ReentrantLock' is ambiguous`。
- **通用编译选项（`CXXFLAGS`）**：
  ```text
  -march=armv8-a -O2 -fPIC -fexceptions -fno-rtti -funwind-tables
  -fvisibility=hidden -fomit-frame-pointer -fno-strict-overflow
  -ffunction-sections -fdata-sections -fstack-protector -no-canonical-prefixes
  -Wno-invalid-offsetof -Wno-missing-declarations -Wno-unused-value
  -Wno-unknown-warning-option -Wno-pragma-once-outside-header
  -Wno-tautological-compare -Wno-null-conversion -Wno-undef-prefix
  ```
- **五阶段编译细节（必须严格保留）**：
  1. **Phase A（生成 `.cpp`）**：`-x c++ -std=c++11` + 预编译头 `pch-cpp.hpp`（大幅缩短 ~950 TU 编译耗时）。
  2. **Phase B（生成 `.c`）**：`-x c -std=c11` + 预编译头 `pch-c.h`。
  3. **Phase C（`libil2cpp` 运行时 `.cpp`，~360 TU）**：`-x c++ -std=c++11`，**不启用 PCH**；**目标文件 `.o` 命名必须基于相对路径而非 basename**（`os/Posix/Thread.cpp` 与 `os/Win32/Thread.cpp` 同名会相互覆盖）。
  4. **Phase C2（Boehm GC `bdwgc`）**：**必须编译为单个合并翻译单元** `external/bdwgc/extra/gc.c`（`-x c -std=gnu99`），附带宏：
     ```text
     -DANDROID -DHAVE_INTTYPES_H -DNDEBUG -DGC_NOT_DLL -DHAVE_BOEHM_GC
     -DALL_INTERIOR_POINTERS=1 -DGC_GCJ_SUPPORT=1 -DJAVA_FINALIZATION=1
     -DNO_EXECUTE_PERMISSION=1 -DGC_NO_THREADS_DISCOVERY=1
     -DIGNORE_DYNAMIC_LOADING=1 -DGC_DONT_REGISTER_MAIN_STATIC_DATA=1
     -DGC_VERSION_MAJOR=7 -DGC_VERSION_MINOR=7 -DGC_VERSION_MICRO=0
     -DGC_THREADS=1 -DUSE_MMAP=1 -DUSE_MUNMAP=1
     -DIL2CPP_ENABLE_WRITE_BARRIERS=1 -DIL2CPP_INCREMENTAL_TIME_SLICE=3
     -D__ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__
     ```
     （若拆分编译会导致 `static` 跨文件辅助函数缺失，在 `dlopen` 时报 `cannot locate symbol maybe_finalize`。）
  5. **Phase C3（`zlib`）**：`external/zlib/*.c` 必须加 **`-DZ_PREFIX -DHAVE_HIDDEN`**（Unity 将符号重命名为 `il2cpp_z_*`）。
  6. **Phase C4（`brotli`）**：`libil2cpp/os/ClassLibraryPAL/brotli/**/*.c` 必须包含 `-I<LIBIL2CPP>`（否则 `BrotliDecoderCreateInstance` 在 `dlopen` 时缺失）。
- **Phase D（链接 `libil2cpp.so`）**：
  ```text
  clang++ $TGT -shared -fPIC -fuse-ld=lld -nostdlib++ \
    -Wl,-soname,libil2cpp.so \
    -Wl,-z,max-page-size=16384 \
    -Wl,--no-undefined \
    -o libil2cpp.so obj/*.o <android_player>/StaticLibs/arm64-v8a/baselib.a \
    -lc++_static -lc++abi -llog -lm -ldl -lc \
    -Wl,--allow-shlib-undefined
  ```
  > **工程加速技巧**：上游采用 **文件内容 SHA-256 增量 `.o` 缓存 + 编译选项签名校验 + 大文件优先调度（Largest-First） + 过期 `.o` 自动清理**，并强制 `-Wl,--no-undefined` 防止残缺编译静默链接通过。`builder/build_il2cpp.py` 应完整继承这套机制。

---

## 5. 上游资产 / 着色器 / 序列化文件字节级改写规则

全部改写由基于 `AssetsTools.NET` 的 `tools/bundle-surgery` 完成，总结如下：

| 改写目标 | 原始状态（Linux Depot） | 改写后状态（Android / 路线 B） | 关键技术细节 |
| :--- | :--- | :--- | :--- |
| **Shader 字节码切片**（顶层 `.assets` 及全部 `.bundle` 内 `AssetClassID.Shader`） | `platforms = [15 (GLCore), 18 (Vulkan)]` | `platforms = [18 (Vulkan)]` | 从 `compressedBlob` 切出 platform 18 对应区间，将 `offsets[0]` 置 0，截断 4 个平行数组为长度 1。**注意**：上游 `ShaderReport` 提示需验证所有着色器是否均为单 chunk（`offsets[platform].size == 1`），若发现多 chunk 着色器需增强切片逻辑防止静默渲染错误。 |
| **`SerializedFile` 目标平台** | `TargetPlatform = 24` (`StandaloneLinux64`) | `TargetPlatform = 13` (`Android`) | 需递归遍历 `StreamingAssets/aa/` 下**全部子目录**（2068 个 bundle 中有 911 个含 590 个场景在子目录里），同时覆盖 `globalgamemanagers`、`levelN`、`sharedassetsN.assets` 与 `Resources/unity_builtin_extra`。 |
| **Unity 版本号标准化** | `6000.0.50f1-uum-100966-branch1` 等 | 目标引擎标准版本号（如 `6000.0.61f1`） | 版本号为 NUL 结尾变长字符串，**不可原地覆盖**，必须经 `AssetsTools.NET` 重新序列化；且 `BuildSettings.m_Version` 必须同步修改。 |
| **`BuildSettings.m_GraphicsAPIs`** | `[17 (OpenGLCore), 21 (Vulkan)]` | `[21]`（仅 Vulkan） | 位于 `globalgamemanagers` 中 `AssetClassID.BuildSettings`；不剔除 17 会导致初始化图形 API 直接失败。 |
| **引擎内置资源替换** | Linux 版 `Resources/unity default resources` (5.59 MB) | Android 版 `Resources/unity default resources` (3.57 MB) | 必须取自 Android Player 模块，否则报 `File's Build target is: 5`；而 `unity_builtin_extra` 属于游戏资产，保留 Depot 原件并改写版本与平台号。 |
| **`boot.config`** | 桌面 Mono 配置 | 追加/覆写 `scripting-backend=il2cpp` | 确保 IL2CPP 运行时走正确初始化路径。 |
| **Addressables `catalog.bin`** | 56 字节长度前缀令牌 `{UnityEngine.AddressableAssets.Addressables.RuntimePath}` | 原地替换为等长绝对路径（末尾用 `/` 补齐至 56 字节） | 保持原 `StandaloneLinux64/` 子目录名不变，免去重写数千条 bundle 路径；POSIX 自动折叠多余的 `////`。 |
| **纹理压缩格式（BC7）** | 桌面 **BC7** 压缩纹理 | 上游 **零转码直通**（依赖 Adreno `textureCompressionBC`） | **HarmonyOS 差异重点**：需在 Phase 0B.4 实测 MatePad Edge Maleoon GPU 是否支持 `textureCompressionBC`；若不支持，Phase 2 `asset_pipeline/` 需补充 BCn → ASTC/ETC2 批量离线转码。 |

---

## 6. 针对 HarmonyOS 7 路线 B 的额外核心发现与风险预警

通过对 `GameActivity.java`、`PlayerActivity.java` 和 `PlayerImage.kt` 的源码审计，提前锁定 3 个直接决定 Phase 0B / Phase 1 成败的关键接口与约束：

1. **包体大小预警（单 `.hap` vs 多 HSP 分包）**：
   - 上游实测 Linux Depot 的 Addressables `.bundle` 树约 **7.5 GB**（2068 个文件），核心玩家镜像仅 ~55 MB。
   - 这远远超过传统 ZIP32 的 4 GB 上限！因此在 **Phase 0B.1** 扫描真实游戏目录后，必须立刻实测 HarmonyOS 7 `app_packing_tool` 与 MatePad Edge `hdc install` 对 >4 GB `resfile` `.hap` 的实际行为，并在 `ADR-001` 中决定“单 `.hap`（ZIP64）”还是“主 `.hap` + 多资产 HSP 分包”。
2. **`catalog.bin` 56 字节路径长度限制与 HarmonyOS `resfile` 路径契合度**：
   - HarmonyOS 沙箱中 `context.resourceDir` 通常为 `/data/storage/el1/bundle/entry/resources/resfile`（48 字节），拼接 `/aa` 后为 **51 字节 ≤ 56 字节**！这意味着 `resfile/aa` 可以**直接原地写入 `catalog.bin` 而无需任何符号链接**（需在 Phase 1 真机打印 `context.resourceDir` 实测确认确切字节长度）。
3. **路线 B `android_jni_host.cpp` 的精确宿主契约**：
   - `libunity.so` 启动期间通过 JNI 向宿主发起的关键查询已在上游 `GameActivity.java` / `PlayerActivity.java` 中暴露：
     - `Activity.mUnityPlayer` 字段名固定，不可更改；
     - `Context.getClassLoader().findLibrary("il2cpp")`（决定 `libil2cpp.so` 加载路径，路线 B 中直接返回鸿蒙签名打包的 `libs/arm64-v8a/libil2cpp.so`）；
     - `Context.getPackageCodePath()`（`libunity.so` 据此拼接 `jar:file://<path>!/assets/bin/Data` 加载核心 55 MB `data.apk` 未压缩 ZIP 镜像，或经 `AssetManager` 读取）；
     - `Context.getExternalFilesDir(null)` / `getFilesDir()`（映射为 Unity `Application.persistentDataPath`，在鸿蒙侧统一指向 `context.filesDir`）；
     - 字符串资源 `game_view_content_description`（缺失会导致 `UnityPlayer` 构造抛异常）。
   - 此外，上游 `PlayerActivity.java` 发现了一个隐蔽的手柄 Bug：系统长按产生的 `ACTION_DOWN` 重复事件（`repeatCount > 0`）会触发 Unity Input System 丢弃随后到达的松开事件（导致轻按变成蓄力斩）。在 Phase 4 接入 HarmonyOS `GameControllerKit` 时需提前过滤手柄按键重复事件。
