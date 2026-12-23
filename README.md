# 《空洞骑士：丝之歌》HarmonyOS 7 原生移植构建器

**简体中文** | [English](README_EN.md)

将你已拥有的正版 **Linux 版《Hollow Knight: Silksong》** 一键构建为 **HarmonyOS 7 全形态（手机 / 平板 / PC·2in1）原生 ARM64 + Vulkan IL2CPP 安装包（`.hap` + 多 `.hsp`）**，已在 **Huawei MatePad Edge**（麒麟 X90 / Maleoon 916B，14.2" 3K 120Hz）与 **Huawei Mate 60 Pro**（HarmonyOS 7 手机）真机实测通过。

**两条上手路线，任选其一：**

| 路线 | 适合谁 | 需要准备 | 耗时 |
| :--- | :--- | :--- | :--- |
| **① 下载预构建测试包**（见下方第一节） | 只想在鸿蒙设备上玩、不想碰编译 | Windows 电脑 + DevEco Studio + 鸿蒙设备 | 约 10 分钟 |
| **② 从源码自行构建**（见「快速上手」） | 想改 Mod / 补丁 / 兼容层的开发者 | Python、.NET、DevEco Studio、Unity、正版 Linux 版游戏 | 首次全量约 5–8 分钟，后续增量约 1 分钟 |

---

## 📦 预构建测试包下载（免编译 · 约 10 分钟装好）

**不想从零构建？直接下载 2026-12-22 构建的未签名测试包**：共 **7 个安装包（约 3.2 GB）** + **1 个签名脚本包**，在自己的 Windows 电脑上用 DevEco Studio 自签名后即可装到鸿蒙设备上。

> ⚠️ **使用前提与免责声明**：测试包**未签名**且**包含游戏资源**，仅供**已购买正版**的个人学习与真机测试使用；请于下载后 **24 小时内删除**，禁止商用和二次分发。喜欢请支持 [Team Cherry](https://teamcherry.com.au/) 正版。

### 1. 下载地址（GitHub / AtomGit 双站点，任选其一）

- **发行版页面**（内含完整 SHA-256 校验表）：GitHub [`v1.0.0-harmonyos.20261222`](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/tag/v1.0.0-harmonyos.20261222) ｜ AtomGit [`v1.0.0-harmonyos.20261222`](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/tag/v1.0.0-harmonyos.20261222)
- **代码仓库**：GitHub <https://github.com/rosabea666/hollow-knight-silksong-harmonyos> ｜ AtomGit <https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos>
- **对应源码提交**：`2fb0f6a`

| 附件 | 大小 | 说明 | GitHub | AtomGit |
| :--- | ---: | :--- | :---: | :---: |
| `entry-default-unsigned.hap` | 259.11 MB | 主程序（ArkTS + 原生库） | [下载](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/entry-default-unsigned.hap) | [下载](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/entry-default-unsigned.hap) |
| `assets_pack_1` ～ `assets_pack_6` `.hsp` | 498.76 MB × 6 | 游戏资源分包 1–6 | [1](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_1-default-unsigned.hsp) · [2](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_2-default-unsigned.hsp) · [3](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_3-default-unsigned.hsp) · [4](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_4-default-unsigned.hsp) · [5](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_5-default-unsigned.hsp) · [6](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_6-default-unsigned.hsp) | [1](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_1-default-unsigned.hsp) · [2](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_2-default-unsigned.hsp) · [3](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_3-default-unsigned.hsp) · [4](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_4-default-unsigned.hsp) · [5](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_5-default-unsigned.hsp) · [6](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_6-default-unsigned.hsp) |
| `silksong-harmonyos-tester-kit-scripts.zip` | 41.3 KB | 《测试安装指南（小白必看）.md》+ 一键签名脚本 + `sign-shell/` | [下载](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/silksong-harmonyos-tester-kit-scripts.zip) | [下载](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/silksong-harmonyos-tester-kit-scripts.zip) |

> **下载提示**：**7 个安装包 + 脚本 zip 全部都要下载，缺一不可**（`entry` 主程序不含资源，6 个 `.hsp` 是游戏资源分包）。建议使用支持断点续传的下载工具，避免 3.2 GB 传输中断后重头再来。

### 2. 三步安装（无需写任何代码）

1. **解压并摆放文件**：把脚本 zip 解压到**不含中文、不含空格的纯英文路径**（例如 `D:\silksong-test`），再把下载好的 7 个包全部放进解压目录下的 `packages\`。
2. **DevEco Studio 自动签名（仅首次）**：电脑上只需安装 [DevEco Studio](https://developer.huawei.com/consumer/cn/deveco-studio/)（HarmonyOS 7 / API 20+，无需 Python、Unity、.NET）。打开 `sign-shell` 文件夹 → `File → Project Structure... → Signing Configs` → 勾选 `Automatically generate signature` → 登录华为账号 → 点 `OK`。
3. **双击一键安装**：鸿蒙设备开启 **USB 调试**并用数据线连上电脑（保持屏幕解锁），双击 **`双击一键签名并安装.bat`**——脚本会自动校验 7 个包、批量签名、推送安装并启动游戏。

> 📖 **详细图文步骤与常见报错速查表**：见脚本 zip 内的 **《测试安装指南（小白必看）.md》**（设备要求、`9568322` / `9568347` / `10106102` 等报错排查、后续小版本更新方法都在里面）。
>
> 🔄 **以后只更新主程序时**：把新的 `entry-default-unsigned.hap` 覆盖进 `packages\`，双击 **`仅重签并更新主程序(entry).bat`** 即可（约十几秒，无需重下 6 个资源包，存档完整保留）。

### 3. 安装前请确认

| 项目 | 要求 |
| :--- | :--- |
| **电脑** | Windows 10 / 11，硬盘剩余空间 ≥ 10 GB；只需安装 DevEco Studio |
| **设备** | HarmonyOS 7 手机 / 平板 / 2in1，剩余存储 ≥ 10 GB，已开启「开发者选项 → USB 调试」 |
| **数据线** | 必须能传数据（部分附赠充电线只能充电） |
| **路径** | 解压目录必须为**纯英文、无空格**（否则鸿蒙官方工具可能报错） |
| **签名** | 包**未签名**，必须用自己的华为账号在 DevEco 中生成调试签名；换另一台设备安装需重新签名（把该设备加入签名白名单） |
| **存档** | 覆盖安装不会丢存档；若要卸载重装（例如换签名证书），请先在游戏内 `F10 → 存档管理 → 导出全量备份 (.zip)` |

### 4. 装好之后

- **呼出游戏内控制面板**：键鼠按 **`F10`** ／ 手柄按 **`LB + RB + Start`** ／ 手机平板 **三指同时轻点屏幕**（可调渲染缩放、60/120 Hz 帧率上限、全屏/窗口、实时 FPS、导入导出 PC 存档、开关 Mod）。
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
  - 零引擎启动页、零水印，无多余触控虚拟摇杆层，专注物理手柄 + 外接键鼠 + 三指轻点呼出控制面板。
- **完整影音与交互体验**：
  - 原生接入 HarmonyOS `GameControllerKit` 物理手柄（热插拔、双摇杆、扳机、`LB+RB+Start` 呼出菜单；*注：HarmonyOS 7 当前公开 SDK 尚未开放手柄震动 API*）；
  - 外接键鼠原生支持、屏蔽中文输入法弹窗、`Alt+Tab` 不卡键、游戏内自动隐藏鼠标指针；
  - `OHAudio` 音频桥接 + `AVCodecKit` 全流程过场动画解码（开场动画、钟兽旅行及剧情播片全部正常播放）；
  - 主菜单「退出游戏」直接干净结束进程。
- **UnityFS LZ4 无损体积压缩（节省 ~13 GB）**：
  - 默认开启 Unity 原生分块 `LZ4` 压缩（**零画质损失**），全部 7 个安装包总计仅 **`~3.18 GiB`**（压缩前 `9.33 GiB`），鸿蒙实机总占用由 `~19.9 GB` 直降至 **`~7 GB`**；
  - 可选 `--astc-block 5x5 / 6x6` 档位面向小容量手机进一步瘦身。
- **游戏内控制面板（`F10` / `LB+RB+Start` / 三指轻点屏幕）**：
  - **显示与性能**：实时切换 `50% / 75% / 100%` 渲染缩放、`60 / 120 Hz` 帧率上限、窗口/全屏、宽屏自适应、实时 FPS 浮窗；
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
| **增删 BepInEx / C# Mod 增量重编并安装** | `python builder/build.py --skip-bundles --skip-hsp-stage --only-entry --deploy` | 增量 ~1 分钟 |
| **仅改 C++ 兼容层或 ArkTS（控制面板）** | `python scripts/build_hap.py && python scripts/deploy_hdc.py --clear-log` | ~15 秒 |
| **小容量手机极限瘦身构建（`ASTC 6x6 + LZ4`）** | `python builder/build.py --astc-block 6x6 --rebalance-hsp --deploy` | 仅转码纹理 |
| **多设备指定安装目标** | `python scripts/deploy_hdc.py --target <TargetID> --with-hsp` | ~1–2 分钟 |
| **游戏官方小版本更新（仅重编变动资产与脏 HSP）** | `python builder/build.py --fetch-depot --steam-qr --dirty-hsp --deploy` | 增量极快 |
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
