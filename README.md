# 《空洞骑士：丝之歌》HarmonyOS 7 原生移植构建器

**简体中文** | [English](README_EN.md)

将你已拥有的正版 **Linux 版《Hollow Knight: Silksong》** 一键构建为 **HarmonyOS 7 全形态（手机 / 平板 / PC·2in1）原生 ARM64 + Vulkan IL2CPP 轻量单启动器（`.hap`，~258 MiB）+ 远端分片资源包**，已在 **Huawei MatePad Edge**（麒麟 X90 / Maleoon 916B，14.2" 3K 120Hz）与 **Huawei Mate 60 Pro**（HarmonyOS 7 手机）真机实测通过。

**两条上手路线，任选其一：**

| 路线 | 适合谁 | 需要准备 | 耗时 |
| :--- | :--- | :--- | :--- |
| **① 安装单启动器 HAP（推荐 · 见下方第一节）** | 只想在鸿蒙设备上玩、不想碰编译 | 任意签名侧载工具（如 HAP Store / DevEco）+ 鸿蒙设备 | 约 3 分钟装启动器，首次打开在线自动下资源 |
| **② 从源码自行构建**（见「快速上手」） | 想改 Mod / 补丁 / 兼容层的开发者 | Python、.NET、DevEco Studio、Unity、正版 Linux 版游戏 | 首次全量约 8–12 分钟，后续增量约 1 分钟 |

---

## 📦 预构建单启动器测试包下载（免编译 · 单 HAP < 2 GB）

**全新 `v2.0.2` 轻量更新（2026-12-30）**：修复 **Pura X Max 等 LTPO 屏选 60Hz 掉 30 帧**、**120Hz 屏选 90Hz 仍跑 120Hz** 及 **开启垂直同步后掉 30 帧** 三个底层帧率 Bug；打通 **游戏内「选项 → 画面」↔ 控制面板 ↔ 鸿蒙 Display / HGM / Vulkan** 双向同步；重构控制面板固定高度布局（切标签不再跳动）并新增 **系统日志（支持运行诊断与导出 `.log`）** 与 **关于** 页面。**已安装 `v2.0.0` / `v2.0.1` 的用户只需下载最新 `entry-default-unsigned.hap`（258.40 MiB）同签名覆盖安装，已解压的 ~3.5 GB 游戏资源、存档与 Mod 100% 保留，零重复下载！**

新用户同样只需安装 **1 个未签名启动器 `entry-default-unsigned.hap`（258.40 MiB）**（通过 HAP Store 等侧载签名工具直接签名安装），首次打开后启动器会自动从 **AtomGit（国内高速）/ GitHub（国际备源）** 分片断点续传、校验 SHA-256 并解压至应用沙箱（实机总占用仅 **~3.5 GB**），后续启动**纯离线秒进游戏**。

> ⚠️ **使用前提与免责声明**：测试包**未签名**且远端分片**包含游戏资源**，仅供**已购买正版**的个人学习与真机测试使用；请于下载后 **24 小时内删除**，禁止商用和二次分发。喜欢请支持 [Team Cherry](https://teamcherry.com.au/) 正版。

### 1. 下载地址（GitHub / AtomGit 双站点，任选其一）

- **最新轻量发行版（`v2.0.2` · 仅更新主程序）**：GitHub [`v2.0.2-harmonyos.20261230`](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/tag/v2.0.2-harmonyos.20261230) ｜ AtomGit [`v2.0.2-harmonyos.20261230`](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/tag/v2.0.2-harmonyos.20261230)
- **基础资源发行版（`v2.0.0` · 启动器自动拉取）**：GitHub [`v2.0.0-harmonyos.20261226`](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/tag/v2.0.0-harmonyos.20261226) ｜ AtomGit [`v2.0.0-harmonyos.20261226`](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/tag/v2.0.0-harmonyos.20261226)
- **代码仓库**：GitHub <https://github.com/rosabea666/hollow-knight-silksong-harmonyos> ｜ AtomGit <https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos>

| 附件 | 大小 | 说明 | GitHub | AtomGit |
| :--- | ---: | :--- | :---: | :---: |
| `entry-default-unsigned.hap` (`v2.0.2`) | 258.40 MiB | **单体轻量启动器（含帧率/VSync/双向同步修复、系统日志与关于页；只需安装/覆盖这 1 个包！）** | [下载](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.2-harmonyos.20261230/entry-default-unsigned.hap) | [下载](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.2-harmonyos.20261230/entry-default-unsigned.hap) |
| `assets_pack_1.zip` ～ `assets_pack_7.zip` | 427.47 MiB × 7 | 游戏资源分片（**`v2.0.2` 零变动，启动器自动下载，老用户覆盖升级无需重下**；亦支持本地导入） | [1](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_1.zip) · [2](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_2.zip) · [3](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_3.zip) · [4](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_4.zip) · [5](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_5.zip) · [6](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_6.zip) · [7](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_7.zip) | [1](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_1.zip) · [2](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_2.zip) · [3](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_3.zip) · [4](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_4.zip) · [5](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_5.zip) · [6](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_6.zip) · [7](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_7.zip) |
| `assets-manifest.json` / `SHA256SUMS.txt` | 0.17 MiB | 资源分片清单与最新 `v2.0.2` 校验表 | [manifest](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets-manifest.json) · [SHA256](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.2-harmonyos.20261230/SHA256SUMS.txt) | [manifest](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets-manifest.json) · [SHA256](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.2-harmonyos.20261230/SHA256SUMS.txt) |

### 2. 两步上手（无需写代码）

1. **签名安装单个启动器**：下载 `entry-default-unsigned.hap`（258 MiB），使用 **HAP Store 等鸿蒙侧载签名工具**（或 DevEco Studio）自签名后安装到手机 / 平板 / 2in1。
2. **首次启动自动下载资源**：打开应用进入启动器，点击 **「开始下载并启动游戏」**（默认优先 AtomGit，失败自动切 GitHub；支持断点续传、自定义镜像 URL 及「从本地导入分包 `.zip`」）。每片下载完毕会自动校验 SHA-256、解压并删除临时压缩包，全部就绪后自动进入游戏；以后打开**纯离线秒进**。

> 🔄 **以后游戏更新时**：只需覆盖安装新版单个 `entry-default-unsigned.hap`，启动器会自动比对内置清单哈希，**仅增量重下有变动的少数脏分片**，存档与 Mod 完整保留。

### 3. 安装前请确认

| 项目 | 要求 |
| :--- | :--- |
| **设备** | HarmonyOS 7 手机 / 平板 / 2in1，剩余存储 ≥ 4.5 GB（解压后约占 ~3.5 GB，峰值额外仅 ~450 MB） |
| **网络** | 首次进入需联网下载 ~2.92 GB 资源（支持暂停/断点续传与离线导入 `.zip`）；下载完成后可纯离线游玩 |
| **签名** | 包**未签名**，通过 HAP Store 等侧载签名工具或 DevEco Studio 自签名即可；即使侧载工具修改 `bundleName` 也可正常运行 |
| **存档** | 覆盖安装不会丢存档；若需卸载重装（例如换签名证书），请先在游戏内 `F10 → 存档管理 → 导出全量备份 (.zip)` |

### 4. 装好之后

- **呼出游戏内控制面板**：键鼠按 **`F10`** ／ 手柄按 **`LB + RB + Start`** ／ 手机平板点击顶部迷你 **`⚙`** 按钮（关闭虚拟触控层后自动恢复**三指轻点屏幕**呼出）。面板支持渲染缩放、60/120 Hz 帧率上限、虚拟触控手柄与布局编辑、全屏/窗口、实时 FPS、导入导出 PC 存档、开关 Mod。
- **虚拟触控手柄（`v2.0.1` 新增）**：手机/平板端默认开启、PC/2in1 默认关闭，接入物理手柄自动隐藏；可在控制面板「触控手柄」Tab 自由切换固定摇杆 / 浮动摇杆 / 十字方向键，并进入全屏所见即所得布局编辑器拖拽调整每个按键的位置、大小、透明度与显隐。
- **2in1 / PC 全屏切换**：**`F11`** 或 **`Alt + Enter`**（手机与平板已强制锁定横屏）。
- **画质建议**：平板 / 2in1 默认推荐 **`75%` 渲染缩放**；手机发热或帧率偏低时可在面板里切到 `50%` 或把帧率上限设为 `60 Hz`。

---

## 合规声明（Clean-Room）

本仓库**源码**（MIT）**不包含**任何 Team Cherry 游戏资产、音频、原版 DLL、Unity 专有二进制或华为签名私钥；你必须自备正版 Steam / GOG Linux 版《丝之歌》，在本地 PC 上完成编译与自签名并安装至个人设备。发行版页提供的预构建未签名测试包同样仅限个人学习与真机测试（详见上方免责声明）。

👉 **想自己从零构建？推荐阅读保姆级图文文档**：[**零基础中文傻瓜教程 (`docs/BEGINNER_GUIDE_ZH.md`)**](docs/BEGINNER_GUIDE_ZH.md)

---

## 核心特性与实测表现

- **全形态兼容 HarmonyOS 7（`phone` / `tablet` / `2in1`）**：
  - 手机与平板端强制锁定横屏（`auto_rotation_landscape`），防止竖屏初始化导致比例错乱；
  - 2in1 / PC 支持自由窗口拖拽缩放、`F11` / `Alt+Enter` 一键全屏、宽屏/3:2 满屏无黑边与 `120Hz` HGM 高刷；
  - 零引擎启动页、零水印，内置**可开关/可自定义布局的虚拟触控手柄**（手机/平板默认开启、PC/2in1 默认关闭、连接物理手柄自动隐藏），同时完整支持物理手柄与外接键鼠。
- **完整影音与交互体验**：
  - **虚拟触控手柄（ArkUI + C++ 虚拟手柄设备注入）**：完全复用底层手柄管线与 `TapLatch`/`TriggerClick` 补丁，游戏内自动显示手柄键位图标；支持纯手柄键位（`A/B/X/Y/LB/RB/LT/RT/SEL/STR` 及可选 `D-Pad/右摇杆/L3/R3`）、固定摇杆 / 浮动摇杆 / 8 向十字方向键切换、全屏多指按指锁定防滑脱、空白区透传、线性马达轻震动反馈，以及全屏所见即所得布局编辑器（逐键拖拽定位、调大小/透明度/显隐，持久化至 `touch-layout.json`）；
  - 原生接入 HarmonyOS `GameControllerKit` 物理手柄（热插拔、双摇杆、扳机、`LB+RB+Start` 呼出菜单；*注：HarmonyOS 7 当前公开 SDK 尚未开放手柄震动 API*）；
  - 外接键鼠原生支持、屏蔽中文输入法弹窗、`Alt+Tab` 不卡键、游戏内自动隐藏鼠标指针；
  - `OHAudio` 音频桥接 + `AVCodecKit` 全流程过场动画解码（开场动画、钟兽旅行及剧情播片全部正常播放）；
  - 主菜单「退出游戏」直接干净结束进程。
- **UnityFS LZ4 无损体积压缩（节省 ~13 GB）**：
  - 默认开启 Unity 原生分块 `LZ4` 压缩（**零画质损失**），全部 7 个安装包总计仅 **`~3.18 GiB`**（压缩前 `9.33 GiB`），鸿蒙实机总占用由 `~19.9 GB` 直降至 **`~7 GB`**；
  - 可选 `--astc-block 5x5 / 6x6` 档位面向小容量手机进一步瘦身。
- **游戏内控制面板（`F10` / `LB+RB+Start` / 顶部 `⚙` 按钮或三指轻点）**：
  - **显示与性能**：支持 `50% / 75% / 100%` 渲染缩放、全档位帧率上限（`不限 / 30 / 60 / 90 / 120 / 144 Hz`，按设备最高刷自动适配）、垂直同步（VSync 直通 Vulkan `presentMode`）、窗口/全屏、宽屏自适应与实时 FPS 浮窗，并与游戏内「选项 → 画面」实时双向同步；
  - **系统日志与关于（`v2.0.2` 新增）**：一键运行设备/资源诊断、清理临时下载缓存、按等级实时查看并复制/导出 `.log` 运行日志，以及版本信息与开源声明；
  - **触控手柄与布局编辑**：总开关、物理手柄自动隐藏、固定/浮动摇杆与 8 向十字键切换、附加按键开关、全局透明度/大小/死区、线性马达轻震动开关，以及一键进入全屏所见即所得逐键布局编辑器；
  - **槽位级存档管理**：与 **PC Steam / GOG 存档 100% 二进制互通**；支持直接覆盖已有槽位（覆盖前自动生成回滚快照并实时刷新游戏存档列表）、单槽位清空/导入/导出 `.dat`、全量 `.zip` 备份与一键直接退出；
  - **双轨 + N 网 BepInEx Mod 管理**：直接将 Nexus Mods 的 BepInEx 5 `.dll` 放入 `mods/bepinex/` 静态织入 `entry.hap`（支持 `Prefix`/`Postfix`/`ref __instance`/`AccessTools`/`ConfigFile`/`ConfigurationManager`），并在面板内实时展示所有已编入 Mod 及**免重编实时开关**；同时支持真机 VFS 热加载资产类 Mod。

### MatePad Edge 18+ 分钟实景压测数据（骸底镇，单进程 72,900 帧）

| 渲染档位 | 分辨率 | 平均帧率（区间） | 内存 `Total Pss` | 电池温度 | 推荐用途 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`75%`（默认推荐）** | `2340×1560` | **`88.0 FPS`**（`72.3–117.0`） | **`2.60 GiB`**（零泄漏） | `30.0 °C` | 画质细腻 + 高刷丝滑，日常游玩首选 |
| **`100%` 原生 3K** | `3120×2080` | **`57.8 FPS`**（`49.0–75.8`） | **`2.72 GiB`**（零泄漏） | `30.0 °C` | 极致 3K 点对点清晰度 |

---

## 快速上手（6 步完成构建与安装）

> 详细分步说明与排障请见 [**`docs/BEGINNER_GUIDE_ZH.md`**](docs/BEGINNER_GUIDE_ZH.md)。

1. **安装基础环境**：Python 3.10+、.NET 8/10 SDK、DevEco Studio（HarmonyOS 7 / API 20+）、Unity Hub + Unity `6000.0.61f1`（勾选 `Android Build Support` 与 `Android SDK & NDK Tools`）。
2. **一键自动准备工具并生成 `.env`**：
   ```powershell
   python builder/setup_tools.py --all --init-env
   ```
3. **扫码拉取正版 Linux 版《丝之歌》**（仅 Linux 版包含 Vulkan 着色器）：
   ```powershell
   python builder/fetch_depot.py --qr --dir D:\Games\silksong-linux
   ```
4. **DevEco Studio 首次自动签名**（仅需一次）：用 DevEco 打开 `ohos-shell/` → `File → Project Structure → Signing Configs → Automatically generate signature`，将生成的 `"signingConfigs"` 移入 gitignored 的 `ohos-shell/signing.local.json5` 并保持 `build-profile.json5` 中为空数组 `[]`。
5. **环境体检**：
   ```powershell
   python scripts/check_env.py
   ```
6. **一键构建并安装到设备**：
   ```powershell
   python builder/build.py --setup-tools --deploy
   ```

---

## 日常高频命令速查

| 场景 | 推荐命令 | 耗时 |
| :--- | :--- | :--- |
| **N 网 BepInEx `.dll` 5 秒预检** | `python builder/check_bepinex_mods.py` | ~5 秒 |
| **增删 BepInEx / C# Mod 增量重编单 HAP** | `python builder/build.py --skip-bundles --skip-asset-packs --unsigned` | 增量 ~1 分钟 |
| **仅改 C++ 兼容层或 ArkTS（启动器/控制面板）** | `python scripts/build_hap.py && python scripts/deploy_hdc.py --clear-log` | ~15 秒 |
| **本地真机调试远端分片（支持断点续传）** | `python scripts/serve_assets.py`（配合 `hdc rport tcp:8765 tcp:8765`） | 实时 |
| **小容量手机极限瘦身构建（`ASTC 6x6 + LZ4`）** | `python builder/build.py --astc-block 6x6 --rebalance-packs --unsigned` | 仅转码纹理 |
| **游戏官方小版本更新（仅重编变动资产与脏分片）** | `python builder/build.py --fetch-depot --steam-qr --unsigned --release-tag <Tag>` | 增量极快 |
| **查看真机实时日志** | `python scripts/capture_hilog.py` | 实时 |

---

## 文档导航

| 文档 | 内容说明 |
| :--- | :--- |
| [**`docs/BEGINNER_GUIDE_ZH.md`**](docs/BEGINNER_GUIDE_ZH.md) | 零基础中文傻瓜教程（环境安装、扫码下载、自动签名、构建安装、存档与 Mod） |
| [**`docs/MODS_AND_UPDATES.md`**](docs/MODS_AND_UPDATES.md) | N 网 BepInEx `.dll` 静态织入、热加载资产 Mod、体积精简与双份机制分析、游戏版本更新指南 |
| [**`docs/PROGRESS.md`**](docs/PROGRESS.md) | Phase 0–6 完整开发进度、实机压测与排障记录（项目唯一的里程碑与实测档案） |
| [**`docs/ADR-001-runtime-strategy.md`**](docs/ADR-001-runtime-strategy.md) | Route-B（原版 Unity 6 Android ARM64 + Bionic/JNI/Vulkan 兼容层）架构决策记录 |
| [**`docs/upstream-analysis.md`**](docs/upstream-analysis.md) | 上游 `SilksongAndroid` 解剖与静态补丁复用分析（补丁清单、`il2cpp` 与编译参数、资产字节级改写规则） |
| [**`mods/README.md`**](mods/README.md) | `mods/` 三个本地模组槽位（`bepinex` / `csharp` / `assets`）的使用说明 |

> `docs/` 下另有 3 份实测证据数据（`game-inventory.json`、`route-b-symbol-scan.json`、`maleoon-probe-report.json`），由 `ADR-001` 与 `PROGRESS.md` 引用，供复核决策依据；`builder/inspect_game.py` 与 `builder/scan_unity_symbols.py` 可重新生成其中两份。

---

## 致谢

- 感谢上游开源项目 [`jakobkhansen/SilksongAndroid`](https://github.com/jakobkhansen/SilksongAndroid)（MIT）的 Clean-Room 移植思路、静态补丁以及 `bepinex-shim` / `mod-weaver` 工具链。
- 感谢 Team Cherry 创作了《空洞骑士：丝之歌》，请支持正版。
