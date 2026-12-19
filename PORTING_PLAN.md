# 《空洞骑士：丝之歌》HarmonyOS 7（2in1 / MatePad Edge）原生 IL2CPP 移植执行计划

> **归档提示**：本计划书覆盖的 Phase 0–5（及后续 Phase 6 全形态手机/平板/2in1、N 网 BepInEx 静态织入与 LZ4 体积压缩优化）均已完成实机验收。普通用户请直接阅读 [**`README.md`**](README.md) 与 [**零基础中文傻瓜教程 (`docs/BEGINNER_GUIDE_ZH.md`)**](docs/BEGINNER_GUIDE_ZH.md)，完整里程碑记录见 [**`docs/PROGRESS.md`**](docs/PROGRESS.md)。

> **文档说明**：本计划为面向 AI 编程 Agent 与开发者协作执行的正式蓝图（`PORTING_PLAN.md`），经架构评审确定了以下**不可违背的核心约束**：
> 1. **目标设备与系统**：主力验证设备为 **Huawei MatePad Edge**（麒麟 X90/X90A + Maleoon GPU，14.2" 3K 120Hz，16GB+ RAM），目标系统为 **HarmonyOS 7（`2in1` + `tablet` 双兼容）**。
> 2. **交互形态**：**不开发触控虚拟手柄与折叠屏悬停模式**，专注**物理手柄（HarmonyOS `GameControllerKit`）+ 外接键鼠（`InputKit`）+ 2in1 自由窗口/全屏/120Hz 体验**；应用点击即直启游戏，通过游戏内快捷键（`F10` 或手柄组合键）唤出 ArkUI 悬浮配置与存档备份面板。
> 3. **零水印红线（决定核心路线）**：**绝不接受任何无法合规去除的引擎水印或强制开屏（Splash）**。因此 Phase 0 采用双轨实测：**路线 A（团结引擎 1.11.x OpenHarmony UAAL）**先跑 10 分钟空场景水印门禁，一旦确认个人版存在不可去除的水印/开屏立即淘汰，全力主攻 **路线 B（原版 Unity 6 Android ARM64 `libunity.so` + 鸿蒙 `patchelf`/Bionic/JNI 兼容层）**。
> 4. **资产部署策略**：采用**一体化 `.hap`（`resfile` 直包）**，`hdc install` 一步到位并通过 `context.resourceDir` 原生 POSIX 路径直读资产，避免商用机沙箱权限摩擦；存档统一落盘至 `context.filesDir` 并支持面板内 `DocumentViewPicker` 导入/导出。
> 5. **宿主工具链规范**：面向 **Windows（PowerShell）优先、跨平台兼容**，全套 PC 构建与调试脚本统一采用 **Python 3 CLI + .NET 8 C# 子工具（`Mono.Cecil` / `AssetsTools.NET`）**，彻底淘汰 Bash `.sh` 脚本。

---

## 0. 项目定位与 AI 执行铁律（Guardrails）

* **交付定位**：先以“**开发者自用 / 开源极客 CLI 工具**”完成 MatePad Edge 稳定流畅可玩 MVP（PC 命令行一键构建 `.hap` + `hdc` 部署调试），后续再评估面向普通玩家的桌面端 GUI。
* **绝对合规红线（Clean-Room）**：严格参考 `jakobkhansen/SilksongAndroid` 的 Clean-Room 架构，本仓库**严禁**提交或分发任何 Team Cherry 游戏资产、音频、原版 DLL、Unity/团结专有二进制（`libunity.so` 等）以及华为调试签名私钥/证书（`.p12`、`.p7b`、`.cer`、`material/`）。仓库仅包含构建脚本、C# 静态补丁源码、C/C++ 兼容层和鸿蒙壳工程源码。
* **状态验证纪律**：严格区分“代码写完”、“交叉编译通过”和“MatePad Edge 真机运行通过”三种状态。每个 Phase 结束必须执行**退出门禁（Gate）**，未通过前严禁进入下一阶段；涉及真机安装与 `hilog` 观测的节点必须暂停并向人类确认实测日志。
* **鸿蒙代码签名铁律**：HarmonyOS 7 严格禁止运行时对未签名二进制执行 `mmap(PROT_EXEC)` 或从可写目录 `dlopen`。所有原生动态库（包括路线 B 经 `patchelf` 改写依赖后的 `libunity.so`、`libil2cpp.so` 及兼容垫片 `.so`）必须统一打包进 `.hap` 的 `libs/arm64-v8a/` 并随应用完成鸿蒙签名，由系统 `ld-musl` 动态链接器合法加载。
* **复用优先**：优先研读 `jakobkhansen/SilksongAndroid`（重点查阅其 `COPILOT.md`、`Makefile` 及 `tools/silksong-patches/`），最大限度复用其游戏逻辑 C# 补丁与构建经验；忽略 `SilksongAndroidFold` 的手机触控与折叠屏代码。

---

## 1. 目标仓库结构与环境前置

### 1.1 仓库目录规范

```text
hollow_knight_silksong_harmonyos/
├── PORTING_PLAN.md                   # 本文档（唯一正式执行计划）
├── .env.example                      # 本机工具链与签名配置路径模板（.env 已被 gitignore）
├── docs/
│   ├── upstream-analysis.md          # Phase 0A：SilksongAndroid 上游架构与补丁清单
│   ├── game-inventory.json           # Phase 0B：Linux 版《丝之歌》二进制与资产扫描报告
│   ├── ADR-001-runtime-strategy.md   # Phase 0B：路线 A vs 路线 B 实测选型结论（含零水印裁决）
│   └── PROGRESS.md                   # 每个 Phase 的执行日志、报错、实测数据与修复记录
├── references/                       # .gitignore 忽略；仅本地克隆上游参考仓库
│   └── SilksongAndroid/
├── builder/                          # PC 端自动化构建管线（Python 3 + .NET 8 C# 子工具）
│   ├── build.py                      # 端到端一键构建入口（补丁 -> IL2CPP -> 资产 -> 打包 HAP）
│   ├── inspect_game.py               # 校验 Linux 正版目录、提取 Unity 精确版本与资产总大小
│   ├── fetch_depot.py                # 辅助脚本：调用 DepotDownloader 拉取正版 Linux Depot 1030303
│   ├── patch_assemblies/             # .NET 8 CLI（Mono.Cecil）：静态 IL 改写与补丁编织
│   ├── asset_pipeline/               # Python + .NET 8（AssetsTools.NET）：纹理/着色器/包体校验与转换
│   ├── build_il2cpp.py               # 调用对应路线 il2cpp + NDK 交叉编译（支持 .o 增量缓存）
│   └── patchelf_relink.py            # 路线 B 专用：静态改写 Android ELF 的 DT_NEEDED 与 DT_SONAME
├── patches/                          # 注入游戏的 C# 补丁源码（参考 SilksongAndroid）
│   └── src/
├── native-shim/                      # C/C++ 原生适配层（CMake 编译进 ohos-shell）
│   ├── common/
│   │   ├── steam_api_shim.c          # Steamworks.NET P/Invoke 离线桩实现
│   │   ├── ohos_bridge.cpp           # NAPI / XComponent / 键鼠 / GameControllerKit / 悬浮设置桥接
│   │   └── ohos_log_redirect.c       # stdout/stderr 重定向至 OH_LOG_Print (hilog)
│   └── bionic_compat/                # 路线 B 核心：HarmonyOS musl 上的 Android Bionic/JNI 兼容层
│       ├── bionic_libc_shim.c        # errno/pthread/TLS/stat/dlfcn/stdio 等 Bionic->musl 符号桥接
│       ├── android_jni_host.cpp      # 极简 JavaVM/JNIEnv 实现（承载 UnityPlayer 生命周期与回调）
│       ├── native_window_shim.cpp    # ANativeWindow -> OHNativeWindow 与 Vulkan WSI 适配
│       └── audio_ohos_shim.cpp       # AAudio / OpenSLES -> OHAudio 音频后端桥接
├── ohos-shell/                       # DevEco Studio HarmonyOS 7 Stage 模型壳工程（2in1 + tablet）
│   └── entry/                        # 直启 GameAbility、XComponent、F10 ArkUI 悬浮设置与存档面板
└── scripts/                          # 跨平台 Python 3 运维与调试 CLI（彻底无 .sh）
    ├── check_env.py                  # 检查 Python/.NET/DevEco/hdc/MatePad Edge 连接与签名状态
    ├── build_hap.py                  # 调用 hvigorw.bat / hvigorw 构建并签名 .hap
    ├── deploy_hdc.py                 # 调用 hdc install 与 aa start 拉起应用
    └── capture_hilog.py              # 按进程/Tag 过滤 Unity/IL2CPP/Vulkan/BionicShim/Crash 日志
```

### 1.2 前置依赖清单（写入本地 `.env`，严禁入库）

| 环境变量 | 所属阶段 | 说明与当前状态 |
| :--- | :--- | :--- |
| `DEVECO_SDK_HOME` / `OHOS_SDK_HOME` | Phase 0A 起必需 | **已就绪**。DevEco Studio（支持 HarmonyOS 7 / API 21+ / 2in1）、OpenHarmony NDK、`hvigorw`、`hdc`。 |
| `PYTHON_EXE` / `DOTNET_ROOT` | Phase 0A 起必需 | Python 3.10+ 与 .NET 8 SDK（用于编译运行 `Mono.Cecil` 与 `AssetsTools.NET` 子工具）。 |
| `SILKSONG_LINUX_DIR` | Phase 0B 起必需 | 待准备。用户自备正版 **Linux 版**《丝之歌》（Steam AppID `1030300` / Linux Depot `1030303`，或 GOG Linux 版；可通过 `builder/fetch_depot.py` 拉取）。 |
| `TUANJIE_EDITOR_DIR` | Phase 0B 路线 A 探针 | 待准备。团结引擎最新 1.11.x（含 OpenHarmony Build Support），仅用于 10 分钟水印红线快筛与备选评估。 |
| `UNITY6_EDITOR_DIR` | Phase 0B 路线 B 主力 | 待准备。与《丝之歌》精确同版本的 Unity 6（`6000.0.x`）及 Android Build Support（含 ARM64 `libunity.so`、`libmain.so` 与 `il2cpp`），路线 B 同时需配套 Android NDK（或经 Phase 0B 验证的 OHOS NDK C++ ABI 方案）。 |

---

## 2. 分阶段执行计划（Phased Execution Plan）

### Phase 0A：零依赖仓库初始化与上游解剖（可立即启动）

**目标**：在不依赖游戏本体与 Unity/团结引擎的前提下，完成项目骨架搭建、上游 `SilksongAndroid` 源码深度拆解、MatePad Edge 真机调试通道校验，以及 Linux 游戏包拉取辅助脚本。

1. **任务 0A.1（仓库骨架与合规 `.gitignore`）**：
   * 创建第 1.1 节规定的目录结构、`.env.example`、`docs/PROGRESS.md` 与严格 `.gitignore`（屏蔽 `references/`、`.env`、游戏资产、`*.so`、`*.hap`、`*.p12`/`*.p7b`/`*.cer`、构建缓存与 `resfile/` 内生成的游戏数据）。
2. **任务 0A.2（上游 `SilksongAndroid` 深度解剖）**：
   * 克隆 `jakobkhansen/SilksongAndroid` 到 `references/SilksongAndroid/`，研读其 `COPILOT.md`、`README.md`、`Makefile` 及 `tools/silksong-patches/`。
   * 输出 `docs/upstream-analysis.md`，逐项列出：
     * 游戏精确 Unity 6 版本与已知依赖插件（Steamworks、InputSystem/InControl/Rewired、FMOD/Unity Audio）；
     * 上游全部 C# 静态补丁清单（分辨率缩放、着色器预热、Animator 修复、存档路径重定向、Steamworks 剥离等）及可 1:1 复用比例；
     * 上游调用 `il2cpp` 的完整命令行参数与 C++ 编译宏定义；
     * 上游对 Shader / AssetBundle / 纹理格式做的字节级改写（如桌面 BCn 到移动 ASTC/ETC2 的处理策略）。
3. **任务 0A.3（开发环境与 MatePad Edge 真机通道验证）**：
   * 编写 `scripts/check_env.py`：自动检测 Windows 本机 Python 3、.NET 8 SDK、DevEco Studio `hvigorw`、OHOS NDK（`aarch64-linux-ohos-clang++`）以及 `hdc list targets` 连接到的 MatePad Edge 设备状态（记录系统 API 版本、芯片/架构及可用存储空间）。
   * 编写 `builder/fetch_depot.py`（封装开源 `DepotDownloader` CLI），方便开发者一键用自己的正版 Steam 账号拉取 Linux Depot `1030303` 至本地。

* **Phase 0A 退出门禁（Gate 0A）**：`docs/upstream-analysis.md` 完成；`python scripts/check_env.py` 在 Windows 下零报错并通过 MatePad Edge `hdc` 连通性检测；仓库 `.gitignore` 经 `git status` 验证无违规文件泄露。

---

### Phase 0B：双轨运行时实测探针与 `ADR-001` 裁决（核心 Go/No-Go 门禁）

**前置条件**：人类已就绪 `SILKSONG_LINUX_DIR`、`UNITY6_EDITOR_DIR`（路线 B）与 `TUANJIE_EDITOR_DIR`（路线 A 快筛），并填入 `.env`。

**目标**：用最小实测数据（而非猜测）一锤定音选出运行时路线，并提前暴露 HarmonyOS 7 代码签名、Maleoon GPU Vulkan 能力与单 `.hap` 包体大小上限三大风险。

1. **任务 0B.1（游戏本体与包体上限审计）**：
   * 编写并运行 `builder/inspect_game.py`，扫描 `SILKSONG_LINUX_DIR` 并产出 `docs/game-inventory.json`：
     * 精确 Unity 6 版本号、`Managed/*.dll` 列表、所有原生依赖插件（`libsteam_api.so` 等）、纹理压缩格式分布（DXT/BC1-7 vs ASTC/未压缩）与 Vulkan SPIR-V 着色器信息；
     * **关键包体检查**：统计资产总大小并对照 HarmonyOS 7 `app_packing_tool` 单 `.hap` 体积上限（如 4GB ZIP/HAP 限制），在报告中明确“单 `resfile` `.hap` 可直接容纳”还是“需启用多 HSP 分包兜底”。
2. **任务 0B.2（路线 A 10 分钟零水印红线快筛）**：
   * 用团结引擎 1.11.x 创建一个最小空场景（UAAL 导出、Vulkan、ARM64），接入 DevEco Studio 自动调试签名并部署至 MatePad Edge 真机运行。
   * **一票否决判定**：实测观察启动过程与游戏主画面。只要出现**任何无法通过个人版合规设置关闭的水印或强制开屏（Splash）**，立即判定 **路线 A 淘汰**，不再浪费任何时间做 Unity 6 → 2022.3 资产降级与 C# API 垫片。
   * （仅当团结个人版实测彻底零水印零开屏时，才继续执行路线 A 的 `UnityEngine.*.dll` 差异与 `AssetsTools.NET` 反序列化验证。）
3. **任务 0B.3（路线 B 可行性与鸿蒙签名加载实测探针）**：
   * **符号表面积扫描**：用 OHOS NDK `llvm-readelf -d` 与 `llvm-nm -u` 扫描同版本 Unity 6 Android ARM64 `libunity.so` 和 `libmain.so`，自动生成依赖清单，按模块分类统计：
     * Bionic libc 符号（特别标记存在 ABI 结构差异的 `errno`/`__errno`、`pthread_*`、`FILE*`、`struct stat`、`dlopen`/`dlsym`、TLS）；
     * Android NDK 符号（`libandroid.so`、`liblog.so`、`libaaudio.so`/`libOpenSLES.so`、`libEGL.so`、`libvulkan.so`、`libz.so`、`libm.so`）；
     * JNI 调用入口（`JNI_OnLoad`、`UnityPlayer` 类与方法签名）。
   * **鸿蒙代码签名加载冒烟测试（最核心 Spike）**：在最小 DevEco 工程中，使用 `patchelf` 将一个 Android ARM64 测试 `.so`（及 `libunity.so`）的 `DT_NEEDED` 重定向至我们用 OHOS NDK 编译的空桩 `libbionic_compat.so` / `libandroid_compat.so`，全部打入 `.hap/libs/arm64-v8a/` 并签名安装到 MatePad Edge。验证 `dlopen` 能否合法通过 HarmonyOS 7 代码签名与 `ld-musl` 重定位校验，不触发 SIGSEGV/签名拦截。
   * **C++ ABI 策略确认**：确定 `libil2cpp.so` 的编译工具链（直接用同版本 Android NDK 编译再 `patchelf` 走同一套 `libbionic_compat.so` 以确保与 `libunity.so` C++ ABI 100% 一致，还是与 OHOS NDK `libc++` 混链）。
4. **任务 0B.4（MatePad Edge Maleoon GPU Vulkan 能力探针）**：
   * 在真机最小 Vulkan 探针中调用 `vkGetPhysicalDeviceFeatures` 与 `vkGetPhysicalDeviceFormatProperties`，将 Maleoon GPU 实际支持的纹理格式（重点：`textureCompressionBC` vs `textureCompressionASTC_LDR` / `ETC2`）、Vulkan API 版本、最大分辨率（3120×2080）与 120Hz `VkPresentModeKHR` 写入报告。
5. **任务 0B.5（输出架构决策记录）**：
   * 汇总所有实测证据撰写 `docs/ADR-001-runtime-strategy.md`，明确最终落地路线（预期为路线 B）、`libil2cpp.so` 编译 ABI、纹理是否需要转码 ASTC/ETC2 以及单 `.hap` vs HSP 分包方案。

* **Phase 0B 退出门禁（Gate 0B）**：产出 `docs/game-inventory.json`、Maleoon GPU 能力报告与经真机探针实测支撑的 `docs/ADR-001-runtime-strategy.md`；经人类审阅确认后再进入 Phase 1。

---

### Phase 1：最小可启动 HarmonyOS 7 壳工程（2in1 + Vulkan + 空场景引擎启动）

**目标**：不掺杂《丝之歌》资产，先在 MatePad Edge 上跑通 HarmonyOS 7（`2in1` + `tablet`）最小壳工程、自动化构建部署 CLI、以及选定路线的**空场景引擎渲染闭环**。

1. **任务 1.1（HarmonyOS 7 Stage 模型与 2in1 壳工程搭建）**：
   * 在 `ohos-shell/` 初始化 DevEco Studio Stage 模型工程，配置 `module.json5` 的 `deviceTypes: ["2in1", "tablet"]`、全屏/自由窗口与高刷能力。
   * 实现**直启架构**：`GameAbility` 启动直接加载全屏 `XComponent`（`XComponentType.SURFACE`），通过 NAPI 将 `OHNativeWindow*`、`OnSurfaceCreated` / `OnSurfaceChanged` / `OnSurfaceDestroyed`、窗口尺寸变化与 `context.resourceDir` / `context.filesDir` 传入 C++ 层。
   * 预留 `Stack` 顶层容器用于 Phase 4 的 `F10` 悬浮配置面板（Phase 1 保持最简占位，不阻挡焦点与输入）。
   * 在 DevEco Studio 中配置 MatePad Edge 自动调试签名（记录配置步骤至文档，密钥路径留在本地 `.env` / 忽略清单，不入库）。
2. **任务 1.2（Python CLI 构建与真机调试脚本）**：
   * 编写 `scripts/build_hap.py`（跨平台调用 `hvigorw.bat` / `hvigorw assembleHap`）、`scripts/deploy_hdc.py`（自动 `hdc install -r` 并 `aa start` 拉起应用）与 `scripts/capture_hilog.py`（按包名/PID 与 `Unity`/`IL2CPP`/`Vulkan`/`BionicShim`/`OHOSBridge` 标签实时过滤日志并落盘）。
3. **任务 1.3（空场景引擎点亮基线）**：
   * **若采用路线 B（预期主线）**：
     * 搭建 `native-shim/bionic_compat/` 第一版可运行骨架：实现 `libunity.so` 启动空场景所需的 Bionic libc 桥接（`__errno`、线程与互斥锁封装、文件 I/O、动态加载与日志重定向至 `hilog`）、极简 `JavaVM`/`JNIEnv` 宿主（模拟 `UnityPlayer` 初始化与资产路径注入）以及 `ANativeWindow` → `OHNativeWindow` Vulkan Surface 桥接。
     * 用 Unity 6 导出一个最小 Vulkan ARM64 空场景（旋转立方体），经 `patchelf` 打包进 `.hap/resfile` 与 `libs/arm64-v8a/`，验证在 MatePad Edge 上真正由 Unity 6 `libunity.so` 渲染出画面！
   * **若采用路线 A（仅零水印通过时）**：导出团结引擎 1.11.x UAAL（`TuanjieLib` / `ClassesLib`）最小 Vulkan 空场景并集成到 `ohos-shell/`，确保专有 `.so` 由构建脚本动态拷贝而不提交 Git。

* **Phase 1 退出门禁（Gate 1）**：运行 `python scripts/build_hap.py && python scripts/deploy_hdc.py` 零报错生成并安装 `.hap`；MatePad Edge 真机稳定渲染空场景，`hilog` 确认命中 Maleoon Vulkan 后端、无水印/无强制开屏、窗口缩放不闪退。

---

### Phase 2：PC 端自动化移植、IL2CPP 交叉编译与 `resfile` 打包管线

**目标**：实现 `python builder/build.py --game-dir <SILKSONG_LINUX_DIR>` 一键完成《丝之歌》C# 补丁注入、IL2CPP 交叉编译、资产适配与一体化 `.hap` 打包。

1. **任务 2.1（C# 静态补丁与 .NET 8 编织器）**：
   * 在 `patches/src/` 中参考 `SilksongAndroid` 编写鸿蒙专用 C# 补丁模块：
     * **路径与存档重定向**：将 `Application.persistentDataPath` 及存档读写重定向到鸿蒙可写沙箱目录（`context.filesDir`）；确保只读资产从 `context.resourceDir` 正常加载。
     * **桌面依赖剥离**：安全拦截或桩化 `Steamworks.NET` 及不兼容的桌面窗口/Steam Overlay 调用，防止启动期抛出未捕获异常。
     * **渲染与稳定性补丁**：按 `docs/upstream-analysis.md` 移植分辨率缩放钩子、Shader Warmup 与 Animator 兼容补丁（路线 B 无需 Unity 6 → 2022.3 API 垫片；若路线 A 则在此步通过 `Mono.Cecil` 静态重写缺失 API）。
   * 在 `builder/patch_assemblies/` 使用 .NET 8 + `Mono.Cecil` 实现确定性、可重复执行的 DLL 静态编织 CLI。
2. **任务 2.2（IL2CPP 转换与增量交叉编译）**：
   * 编写 `builder/build_il2cpp.py`：调用与目标 `libunity.so` **严格同源**的 `il2cpp` 工具将打完补丁的 `Managed/*.dll` 转为 C++ 源码与 `global-metadata.dat`。
   * 配置多线程增量编译（保留中间 `.o` 目标文件缓存，后续仅修改少量 C# 补丁时秒级增量重编），产出 `arm64-v8a/libil2cpp.so`。
   * 若走路线 B，通过 `builder/patchelf_relink.py` 对 `libunity.so`、`libmain.so`、`libil2cpp.so` 统一做 `DT_NEEDED` 重定向，并自动校验符号闭环。
3. **任务 2.3（资产/着色器校验与一体化 `resfile` 打包）**：
   * 编写 `builder/asset_pipeline/`（Python + .NET 8 `AssetsTools.NET`）：
     * 根据 Phase 0B 的 Maleoon GPU 报告：若 Maleoon 不支持桌面 BCn（DXT1/DXT5/BC7）纹理，自动将资产中的 BCn 纹理离线批量转码为 Maleoon 原生支持的 **ASTC**（首选，画质与显存最优）或 **ETC2**；若原生支持则零转码直通。
     * 校验 Linux Vulkan SPIR-V 着色器变体完整性，移除非 Vulkan 冗余渲染后端数据以压缩 `.hap` 体积。
     * 将最终游戏数据输出至 `ohos-shell/entry/src/main/resources/resfile/`（采用无压缩或快速打包配置避免重复压缩耗时；若 Phase 0B 判定总大小触及单 `.hap` 上限，则按 `ADR-001` 自动切分为主 `.hap` + 资产 `HSP`）。

* **Phase 2 退出门禁（Gate 2）**：`python builder/build.py` 端到端产出签名 `.hap`；执行 `llvm-readelf -d` 与 `llvm-nm -u` 静态门禁扫描，确认所有 `libs/arm64-v8a/*.so` 的未定义符号均能被 HarmonyOS 系统库或 `native-shim` 完整解析，无悬挂的 `glibc` 或未桥接 Android 符号。

---

### Phase 3：原生适配层完善与 MatePad Edge 首屏点亮

**目标**：在 MatePad Edge 真机上打通库加载、Vulkan 渲染、音频输出与存档读写，让《丝之歌》成功进入主菜单并进入实际游戏场景。

1. **任务 3.1（原生桩与 Bionic/JNI 补齐）**：
   * 完善 `native-shim/common/steam_api_shim.c`：导出游戏 P/Invoke 所需的全部 `SteamAPI_*` / `SteamInternal_*` 符号，返回安全的离线/成功状态，杜绝 `DllNotFoundException` 与空指针崩溃。
   * 结合真机 `hilog` 报错逐项补齐兼容层缺失符号/JNI 回调（如系统语言、屏幕 DPI、内存信息查询、线程命名与信号处理），并在 `docs/PROGRESS.md` 记录每一条崩溃栈与修复提交。
2. **任务 3.2（Maleoon GPU Vulkan 渲染与着色器攻坚）**：
   * 验证 `OHNativeWindow` → `VkSurfaceKHR` 完整渲染链路；完善应用切后台、锁屏、窗口尺寸变化与 2in1 模式切换时的 `VK_ERROR_OUT_OF_DATE_KHR` / `VK_SUBOPTIMAL_KHR` 交换链安全重建，杜绝黑屏或卡死。
   * 针对 `hilog` 暴露的任何着色器编译报错、粉红贴图、混合模式异常或后处理缺陷，逐条沉淀为 `builder/asset_pipeline/` 中的自动化修复规则（严禁手改临时产物）。
3. **任务 3.3（OHAudio 音频桥接验证）**：
   * 验证游戏音频引擎（Unity Audio / FMOD，经路线 B `AAudio`/`OpenSLES` → `OHAudio` 桥接或路线 A 原生后端）在 MatePad Edge 扬声器与蓝牙耳机下的输出质量，解决无声、爆音、采样率不匹配或切后台音频线程死锁问题。

* **Phase 3 退出门禁（Gate 3）**：MatePad Edge 真机零崩溃加载《丝之歌》进入主菜单，可新建存档进入初始游玩场景，画面无明显粉红贴图或着色器缺失，背景音乐与音效正常，彻底杀进程重启后存档可完整读取。

---

### Phase 4：桌面级交互（手柄 / 键鼠 / 2in1 窗口）、`F10` 悬浮面板与高刷调优

**目标**：发挥 MatePad Edge（2in1 + 3K 120Hz + 麒麟 X90）硬件优势，打造完整、跟手、可长时间稳定游玩的桌面级体验（**不实现虚拟触控与折叠屏悬停**）。

1. **任务 4.1（HarmonyOS `GameControllerKit` 物理手柄原生接入）**：
   * 在 `native-shim/common/ohos_bridge.cpp` 中链接 `libohgame_controller.z.so`（`<GameControllerKit/game_controller_type.h>`、`game_device.h`），监听手柄热插拔、双摇杆轴、十字键、扳机键与肩键事件。
   * 将事件映射并注入游戏输入后端（Unity InputSystem / InControl / Android `AInputEvent` 模拟），真机验证主流蓝牙/USB 手柄（Xbox / DualSense / Switch Pro）零死区异常与断连重连稳定性。
2. **任务 4.2（外接键鼠原生接入与焦点管理）**：
   * 对接鸿蒙 `InputKit` / `XComponent` 的原生 `KeyEvent` 与 `MouseEvent`，精准映射键盘扫描码/键码（方向键、WASD、Z/X/C、ESC、Shift、Space 等）与鼠标按键，妥善处理 2in1 窗口失焦暂停、输入法中文状态拦截（防止按键触发系统中文候选框）与全屏鼠标光标自动隐藏。
3. **任务 4.3（MatePad Edge 2in1 双形态与 3K 120Hz 窗口适配）**：
   * 适配 MatePad Edge **平板模式 ↔ 桌面 PC（2in1）模式**热切换、自由窗口拖拽缩放、全屏/窗口化快捷键切换（如 `Alt+Enter` / `F11`）以及 3:2 屏幕比例（3120×2080）下的视野与 UI 缩放适配。
   * 对接鸿蒙高刷帧率策略（60Hz / 120Hz 可切换），确保 `VkSwapchainKHR` 帧步调稳定无撕裂。
4. **任务 4.4（游戏内 `F10` ArkUI 悬浮配置与存档管理面板）**：
   * 在 `GameAbility` 的 `XComponent` 顶层 `Stack` 实现轻量级 ArkUI 悬浮配置面板，支持键盘 `F10`（或手柄组合键 `LB+RB+Start`）随时呼出/收起（呼出时自动暂停输入透传给游戏）：
     * **画质与性能**：实时切换渲染分辨率缩放比例（如 50% / 75% / 100%）、帧率上限（60 / 120 FPS）、全屏/窗口切换与可选 FPS/帧时间 HUD；
     * **存档导入与导出**：通过 HarmonyOS `DocumentViewPicker` 一键将 `context.filesDir` 中的《丝之歌》存档打包导出至用户目录，或从外部目录导入 PC/备份存档（防止重装或重签丢档）；
     * 所有配置持久化保存为 JSON 存于 `context.filesDir`。
5. **任务 4.5（性能与热功耗调优）**：
   * 使用 DevEco Profiler / HiSmartPerf 采集 MatePad Edge 连续游玩时的帧率曲线、着色器编译卡顿点（PSO Cache 持久化至 `context.filesDir`）、CPU 核调度与内存峰值（RSS），消除明显掉帧与内存泄漏。

* **Phase 4 退出门禁（Gate 4）**：在 MatePad Edge 上使用物理手柄与外接键鼠均可流畅完成移动、跳跃、攻击、地图与菜单操作（无输入法弹窗干扰）；平板/PC 模式切换与自由窗口缩放不黑屏不闪退；`F10` 悬浮面板调参和存档导入导出功能验证通过；连续游玩 15 分钟帧率稳定、无 OOM 或明显热降频卡顿。

---

### Phase 5（可选扩展）：`DepotDownloader` 全自动资产拉取集成

完成 Phase 4 稳定游玩后，按需将 Phase 0A 的辅助脚本升级为 `builder/build.py` 的内置子命令：
* 在 PC 构建器中正式集成开源 `DepotDownloader` CLI 流程，支持开发者在命令行交互式登录自己的 Steam（含 Steam Guard 2FA）或 GOG 账号，自动校验并拉取正版 Linux Depot `1030303` 后直接衔接 Phase 2 构建出 `.hap`（凭据不落盘、不入库）。

---

## 3. 给 AI Agent 的分阶段启动提示词（Kickoff Prompts）

### 3.1 立即可用：启动 Phase 0A（仅需当前已就绪的 DevEco Studio）

```text
请仔细阅读项目根目录下的 PORTING_PLAN.md，严格遵守其中的“零水印红线”、“绝对合规红线”、“鸿蒙代码签名铁律”和“状态验证纪律”。

当前仅 DevEco Studio（HarmonyOS 7 / NDK / hdc）已就绪，正版 Linux 版丝之歌与引擎尚未下载。
现在请严格只执行 Phase 0A：
1. 按第 1.1 节初始化仓库目录结构、.env.example、docs/PROGRESS.md 与严格 .gitignore。
2. 克隆 jakobkhansen/SilksongAndroid 到 references/SilksongAndroid/ 并完成任务 0A.2，输出详尽的 docs/upstream-analysis.md。
3. 编写并运行 scripts/check_env.py（纯 Python 3，无 .sh）检测本机 Windows 工具链与 MatePad Edge 的 hdc 连通状态；编写 builder/fetch_depot.py 辅助脚本。

完成 Gate 0A 的全部产出物并验证通过后立即停止向我汇报，等待我补齐 Linux 游戏目录与引擎路径后再进入 Phase 0B。
```

### 3.2 待依赖就绪后：启动 Phase 0B（双轨探针与 ADR-001 裁决）

```text
请继续按照 PORTING_PLAN.md 执行 Phase 0B，本地 .env 中的以下路径已就绪（请先校验路径有效性）：
- SILKSONG_LINUX_DIR: <填入正版 Linux 版丝之歌目录>
- UNITY6_EDITOR_DIR: <填入与游戏同版本的 Unity 6 目录>
- TUANJIE_EDITOR_DIR: <填入团结引擎 1.11.x 目录，若决定直接跳过路线 A 请注明>

请严格完成 Phase 0B：
1. 编写并运行 builder/inspect_game.py，产出 docs/game-inventory.json（含资产总大小与单 .hap 包体上限核验）。
2. 执行路线 A 10 分钟零水印红线快筛（需我配合真机确认画面时请暂停并告知）。
3. 执行路线 B 的 Unity 6 Android libunity.so 符号表面积扫描、patchelf 签名加载冒烟测试与 MatePad Edge Maleoon GPU Vulkan 能力探针。
4. 输出经过实测数据支撑的 docs/ADR-001-runtime-strategy.md 并更新 docs/PROGRESS.md。

完成 Gate 0B 后立即停止并向我汇报 ADR-001 选型结论，经我拍板后再进入 Phase 1。
```
