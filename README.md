# 《空洞骑士：丝之歌》HarmonyOS 7 原生移植构建器

将你已拥有的正版 **Linux 版《Hollow Knight: Silksong》** 一键构建为 **HarmonyOS 7（2in1 / 平板）原生 ARM64 + Vulkan IL2CPP 安装包（`.hap` + 多 `.hsp`）**，专为 **Huawei MatePad Edge**（麒麟 X90 / Maleoon 916B，14.2" 3K 120Hz）及 HarmonyOS 7 桌面级设备打造。

> **Clean-Room 合规声明**：本仓库**不包含、不分发**任何 Team Cherry 游戏资产、音频、原版 DLL、Unity 专有二进制或华为签名私钥。你必须自备正版 Steam / GOG Linux 版《丝之歌》，在本地 PC 上完成编译与自签名并安装至个人设备。

---

## 核心特性与真机实测（MatePad Edge）

- **零水印 / 零引擎启动页**：原生 Unity 6000.0.61f1 ARM64 Vulkan 管线 + Bionic/JNI/WSI 兼容层，无任何强制开屏水印。
- **桌面级外设体验**：
  - 原生接入 HarmonyOS `GameControllerKit` 物理手柄（热插拔、双摇杆、扳机、`LB+RB+Start` 呼出菜单；*注：HarmonyOS 7 当前公开 SDK 尚未开放手柄震动 API*）。
  - 外接键鼠原生支持、屏蔽中文输入法候选框、`Alt+Tab` 不卡键、游戏内自动隐藏鼠标指针。
  - 2in1 自由窗口拖拽缩放、`F11` / `Alt+Enter` 一键全屏、3:2 原生满屏无黑边、`120Hz` HGM 高刷。
- **完整影音体验**：`OHAudio` 音频桥接（外放/蓝牙耳机）+ `AVCodecKit` 开场预渲染动画（VP8 + Vorbis）完整解码。
- **游戏内 `F10` 中文多标签控制面板**（支持中/英一键切换）：
  - **显示与性能**：实时切换 `50% / 75% / 100%` 渲染缩放、`60 / 120 Hz` 帧率上限、窗口/全屏、3:2 宽屏、实时 FPS 浮窗。
  - **槽位级存档管理**：与 **PC Steam / GOG 存档 100% 二进制互通**；可视化展示槽位 1–4 状态与回溯点数，支持单槽位 `.dat` 直接导入/导出、含 `Restore_Points` 的全量 `.zip` 备份，以及覆盖前自动回滚快照保护。
  - **双轨 Mod 体系**：真机端通过 VFS 覆盖层免重包热加载资产/汉化/贴图 Mod；PC 端通过 `mods/csharp/` 静态编织 C# 代码 Mod。

### MatePad Edge 18+ 分钟实景压测数据（骸底镇，单进程 72,900 帧）

| 渲染档位 | 分辨率 | 平均帧率（区间） | 内存 `Total Pss` | 电池温度 | 推荐用途 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`75%`（默认推荐）** | `2340×1560` | **`88.0 FPS`**（`72.3–117.0`） | **`2.60 GiB`**（零泄漏） | `30.0 °C` | 画质细腻 + 高刷丝滑，日常游玩首选 |
| **`100%` 原生 3K** | `3120×2080` | **`57.8 FPS`**（`49.0–75.8`） | **`2.72 GiB`**（零泄漏） | `30.0 °C` | 极致 3K 点对点清晰度 |

---

## 零基础分步构建与安装教程（Windows 推荐）

### 第一步：准备基础环境

在 PC 上安装以下软件（建议路径尽量不含中文与空格）：

1. **Python 3.10+**（勾选 Add to PATH）
2. **.NET 8 / 10 SDK**（用于编译资产转码与 DLL 编织子工具）
3. **DevEco Studio**（HarmonyOS 7 / API 20+，自带 OpenHarmony NDK、`hvigorw`、`hdc`）
4. **Unity Hub + Unity `6000.0.61f1`**，安装时勾选 **Android Build Support**（同时勾选其子项 **Android SDK & NDK Tools**，以获取同版本 `libunity.so`、`il2cpp` 与 Android NDK）
5. 平板开启 **开发者选项 → USB 调试**，用数据线连接 PC 并授权调试。

克隆仓库后，运行环境体检确认基础工具已就绪：

```powershell
python scripts/check_env.py
```

---

### 第二步：自动下载开源辅助工具（`astcenc` 与 `DepotDownloader`）

运行以下命令自动从 GitHub 官方 Release 拉取纹理转码工具 `astcenc` 与正版拉取工具 `DepotDownloader`（均存于 `.gitignore` 忽略目录）：

```powershell
python builder/setup_tools.py --all
```

---

### 第三步：拉取正版 Linux 版《丝之歌》

> **为什么必须是 Linux 版？** 只有 Linux 版（Steam Depot `1030303` / GOG Linux）自带完整的 **Vulkan SPIR-V 着色器**，Windows 版仅含 Direct3D 着色器无法在鸿蒙 Vulkan GPU 上渲染。

使用手机 Steam 扫码登录（脚本不保存任何账号密码或令牌），将 Linux Depot 拉取到仓库外的目录（如 `D:\Games\silksong-linux`）：

```powershell
python builder/fetch_depot.py --qr --dir D:\Games\silksong-linux
```

*(若使用 GOG 正版 Linux 版，解压后跳过此步，直接记下目录路径即可。)*

---

### 第四步：配置 `.env` 与可选高清游戏图标

1. 复制 `.env.example` 为 `.env`，填入你的本机路径：

```ini
DEVECO_STUDIO_HOME=C:\Program Files\Huawei\DevEco Studio
DEVECO_SDK_HOME=C:\Program Files\Huawei\DevEco Studio\sdk
OHOS_SDK_HOME=C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony

SILKSONG_LINUX_DIR=D:\Games\silksong-linux
UNITY6_EDITOR_DIR=C:\Program Files\Unity\Hub\Editor\6000.0.61f1\Editor
ANDROID_NDK_HOME=C:\Program Files\Unity\Hub\Editor\6000.0.61f1\Editor\Data\PlaybackEngines\AndroidPlayer\NDK
```

2. **（可选）设置高清游戏图标**：
   仓库默认只保留开源占位图；你可以将任意 256×256+ 高清 PNG 图标保存为 `ohos-shell/icon.local.png`（已自动 gitignore），或在 `.env` 中配置 `APP_ICON_PATH=...`。
   如果你在 PC Steam 已安装了 Windows 版《丝之歌》，也可以用一行 PowerShell 直接提取 256×256 官方大黄蜂图标到 `ohos-shell/icon.local.png`：

```powershell
# 将路径替换为你本机 Steam 的 Hollow Knight Silksong.exe 路径
$exe = 'D:\SteamLibrary\steamapps\common\Hollow Knight Silksong\Hollow Knight Silksong.exe'
Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition 'using System; using System.Runtime.InteropServices; public class Ico { [DllImport("user32.dll", CharSet=CharSet.Auto)] public static extern uint PrivateExtractIcons(string f, int i, int w, int h, IntPtr[] p, uint[] id, uint n, uint fl); }'
$h = New-Object IntPtr[] 1; $id = New-Object uint32[] 1
[Ico]::PrivateExtractIcons($exe, 0, 256, 256, $h, $id, 1, 0) | Out-Null
[System.Drawing.Icon]::FromHandle($h[0]).ToBitmap().Save((Resolve-Path 'ohos-shell').Path + '\icon.local.png', [System.Drawing.Imaging.ImageFormat]::Png)
```

---

### 第五步：DevEco Studio 首次自动签名（仅需做一次）

HarmonyOS 7 商用机强制要求应用使用你的华为开发者调试证书签名（绑定设备 UDID）：

1. 用 **DevEco Studio** 打开本仓库的 `ohos-shell/` 目录；
2. 保持平板已 USB 连接并解锁，在 DevEco Studio 顶部菜单点击 **`File` → `Project Structure...` → `Signing Configs`**；
3. 勾选 **`Automatically generate signature`**，登录你的个人华为账号并等待生成调试签名，点击 **`OK`**；
4. DevEco 会把签名块写入 `ohos-shell/build-profile.json5` 的 `"signingConfigs": [ ... ]` 中。为了防止密钥误提交到 Git：
   - 新建 **`ohos-shell/signing.local.json5`**（已被 `.gitignore` 屏蔽），把刚刚生成的整段 `"signingConfigs": [ ... ]` 复制进去，包在一对 `{ ... }` 里：
     ```json5
     {
       "signingConfigs": [
         {
           "name": "default",
           "type": "HarmonyOS",
           "material": { ... }
         }
       ]
     }
     ```
   - 再把 `ohos-shell/build-profile.json5` 中的 `"signingConfigs"` 改回空数组 `[]`；
5. 再次运行 `python scripts/check_env.py`，确认 `signing.local` 与所有依赖项均为 `[OK]`。

---

### 第六步：一键全量构建并安装到平板

```powershell
python builder/build.py --setup-tools --deploy
```

脚本会自动完成：
1. 将 2226 个游戏 AssetBundle 的 BCn 纹理离线批量转码为 Maleoon GPU 原生 `ASTC_4x4` 并剔除非 Vulkan 着色器（首次约 3–4 分钟，带内容哈希缓存，后续增量极快）；
2. 编译托管补丁与用户 C# Mod → `il2cpp` 交叉编译生成 `libil2cpp.so` → `patchelf` 重链接与静态符号闭环校验；
3. 生成 `data.apk` 并将 ~9.08 GiB 资产自动均分硬链接到 6 个共享 `HSP`（`assets_pack_1..6`）；
4. 构建期自动临时注入你的 `signing.local.json5` 与 `icon.local.png`，签出 `entry.hap` + 6 个 `.hsp` 后自动还原仓库干净状态；
5. 通过 `hdc install -r` 安装全部包体并自动拉起游戏！

---

## 日常高频命令速查

| 场景 | 推荐命令 | 耗时 |
| :--- | :--- | :--- |
| **仅改 C++ 兼容层或 ArkTS（F10 面板）** | `python scripts/build_hap.py && python scripts/deploy_hdc.py --clear-log` | ~15 秒 |
| **增删/修改 PC 端 C# Mod 或补丁** | `python builder/build.py --skip-bundles --skip-hsp-stage --only-entry --deploy` | 增量 ~1 分钟 |
| **游戏官方小版本更新（增量重编+仅装脏 HSP）** | `python builder/build.py --fetch-depot --steam-qr --dirty-hsp --deploy` | 仅重编变动资产 |
| **查看真机实时日志** | `python scripts/capture_hilog.py` | 实时 |
| **运行真机性能/内存/温控采样** | `python scripts/perf_bench.py --duration-sec 300 --interval-sec 30 --out build/bench.json` | 自定义 |

---

## 游戏内操作与存档互通

- **快捷键**：
  - **`F10`** 或手柄 **`LB + RB + Start`**：打开/关闭中文控制面板
  - **`F11`** 或 **`Alt + Enter`**：全屏 / 窗口化切换
  - **`Esc`**：关闭控制面板 / 游戏内暂停菜单
- **与 PC Steam / GOG 存档互通**：
  - PC 存档位置通常在 `%USERPROFILE%\AppData\LocalLow\Team Cherry\Hollow Knight Silksong\<SteamID>\`（`user1.dat`~`user4.dat`、`shared.dat`、`Restore_Points1~4\`）。
  - 在游戏内按 **`F10` → 存档管理**：
    - 点击任意槽位的 **「导入 `.dat`」** 即可直接把 PC 的 `userX.dat` 写入指定槽位（自动重命名并清理残留 `.dat.new`，覆盖前自动在沙箱保存回滚快照）；
    - 点击 **「导出 `.dat`」** 导出的文件可直接放回 PC 存档目录继续游玩；
    - 点击 **「导出全量备份 (`.zip`)」** 会完整打包所有槽位、配置与 `Restore_Points` 回溯点。

---

## 游戏更新与 Mod 扩展

详见专门指南：[**`docs/MODS_AND_UPDATES.md`**](docs/MODS_AND_UPDATES.md)（涵盖真机热加载资产 Mod、PC 端 `mods/csharp/` 静态 C# Mod 编写与 BepInEx 迁移思路、以及官方版本更新的增量重包流程）。

---

## 常见问题 FAQ

1. **部署时报错 `10106102` / 拉起失败**：平板处于锁屏状态，解锁屏幕后重新运行 `python scripts/deploy_hdc.py --no-install` 即可。
2. **为什么手柄没有震动反馈？**：已核查 HarmonyOS 7 DevEco SDK `26.0.0.851` 中 `GameControllerKit` 全部公开头文件，当前系统公开 SDK 暂未开放手柄马达震动接口；待未来系统 SDK 开放后即可直接对接。
3. **重装后桌面快捷方式名称仍显示旧名**：HarmonyOS 2in1 桌面会缓存同 `versionCode` 应用的快捷方式标签，但窗口标题栏已立即显示「空洞骑士：丝之歌」；切换平板/桌面模式或整包重装后桌面缓存即自动刷新。
4. **`75%` 还是 `100%` 渲染缩放更好？**：MatePad Edge 14.2" 上 `75%`（`2340×1560`）实景平均 **`88 FPS`（峰值 117 FPS）**，清晰度已接近原生 3K 且更省显存；追求极致静态清晰度可在 `F10` 随时切换 `100%`（`3120×2080`，约 `58 FPS`）。

---

## 致谢

- 感谢上游开源项目 [`jakobkhansen/SilksongAndroid`](https://github.com/jakobkhansen/SilksongAndroid) 的 Clean-Room 移植思路与静态补丁参考。
- 感谢 Team Cherry 创作了《空洞骑士：丝之歌》，请支持正版。
