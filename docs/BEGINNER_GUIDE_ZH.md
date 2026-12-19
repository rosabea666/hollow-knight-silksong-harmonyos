# 《空洞骑士：丝之歌》HarmonyOS 7 零基础中文傻瓜教程

本教程面向**第一次接触鸿蒙编译与打包的普通玩家**，带你从零开始，把自己在 Steam / GOG 购买的正版《空洞骑士：丝之歌》编译安装到 **HarmonyOS 7 手机 / 平板 / PC（2in1）** 上，并支持 PC 存档互通与 N 网 BepInEx Mod。

> **合规声明**：本开源仓库只提供构建脚本、补丁源码和兼容层，**不包含**游戏本体、Unity 二进制或签名证书。请务必使用你自己购买的正版游戏，且编译出的安装包仅限个人自用。

---

## 一、开始前需要准备什么？

一台 **Windows 10/11 电脑**（建议预留约 25 GB 硬盘空间）+ 一台 **HarmonyOS 7 设备**（手机、平板或 2in1 均可）+ 一根数据线。

在电脑上安装下面 **4 个免费官方软件**（安装路径尽量不要包含中文或空格）：

1. **Python 3.10 或更高版本**：[python.org](https://www.python.org/downloads/)（安装界面的最底部**务必勾选 `Add python.exe to PATH`**）
2. **.NET 10 SDK**（或 .NET 8+ SDK）：[dotnet.microsoft.com](https://dotnet.microsoft.com/download)
3. **DevEco Studio**（HarmonyOS 7 / API 20+）：[华为开发者官网](https://developer.huawei.com/consumer/cn/deveco-studio/)（自带鸿蒙编译工具 `hvigorw` 与装包工具 `hdc`）
4. **Unity Hub + Unity `6000.0.61f1`**：
   - 先安装 Unity Hub，在「安装」页安装 **`6000.0.61f1`**；
   - 安装模块时，**必须勾选 `Android Build Support` 及其下面的 `Android SDK & NDK Tools`**（我们只需要同版本 Unity 的 ARM64 引擎库与 NDK，不需要打开 Unity 写代码）。

> **为什么游戏资源需要 Linux 版？**
> 只有正版 **Linux 版**《丝之歌》（Steam Depot `1030303` / GOG Linux）自带完整的 **Vulkan 着色器**；Windows 版是 Direct3D 着色器，无法在鸿蒙 GPU 上渲染。别担心，即使你平时在 Windows 玩 Steam，第 3 步也可以**一条命令直接从 Steam 下载正版 Linux 版**，不用装 Linux 系统！

---

## 二、一键下载辅助工具 & 自动生成 `.env` 配置

打开 Windows PowerShell，进入本仓库目录，运行一条命令：

```powershell
python builder/setup_tools.py --all --init-env
```

这条命令会自动帮你做完 3 件事：
1. 自动从 GitHub 下载纹理转码工具 **`astcenc`**；
2. 自动从 GitHub 下载正版游戏拉取工具 **`DepotDownloader`**；
3. 自动扫描你电脑上的 DevEco Studio、Unity `6000.0.61f1` 和 Android NDK 路径，生成本地配置文件 **`.env`**。

接着运行环境体检，确认基础工具全部 `[OK]`：

```powershell
python scripts/check_env.py
```

---

## 三、扫码下载正版 Linux 版《丝之歌》

如果你在 **Steam** 拥有正版《丝之歌》，运行以下命令（手机 Steam App 扫码登录即可，脚本不保存密码）：

```powershell
python builder/fetch_depot.py --qr --dir D:\Games\silksong-linux
```

下载完成后，检查一下 `.env` 文件里的 `SILKSONG_LINUX_DIR` 是否指向刚刚下载的目录（例如 `SILKSONG_LINUX_DIR=D:\Games\silksong-linux`）。

*(如果你是 GOG 正版用户，解压 Linux 版安装包后把路径填进 `.env` 的 `SILKSONG_LINUX_DIR` 即可。)*

---

## 四、给鸿蒙设备开 USB 调试 + DevEco 自动签名（只需做一次）

HarmonyOS 7 真机要求应用必须用你自己的华为账号生成调试签名：

1. **开启设备调试**：在手机/平板上打开 `设置 → 关于本机`，连点「软件版本」直到提示开启开发者模式 → 进入 `设置 → 系统 → 开发者选项`，打开 **USB 调试**，用数据线连上电脑并在设备弹窗点「信任/允许调试」。
2. **DevEco 自动签名**：
   - 打开 **DevEco Studio**，点击 `Open` 打开本仓库里的 **`ohos-shell`** 文件夹；
   - 确认右上角设备栏已经识别到你的手机/平板；
   - 顶部菜单点击 **`File → Project Structure... → Signing Configs`**；
   - 勾选 **`Automatically generate signature`**，登录你的华为账号，等几秒生成完点 **`OK`**。
3. **把签名隔离到 `signing.local.json5`（防误传密钥）**：
   - 打开 `ohos-shell/build-profile.json5`，把刚才生成的 `"signingConfigs": [ ... ]` 整段剪切出来；
   - 在 `ohos-shell/` 下新建 **`signing.local.json5`**（已被 `.gitignore` 自动屏蔽），粘贴进去并用一对 `{ ... }` 包起来：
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
   - 把 `ohos-shell/build-profile.json5` 中的 `"signingConfigs"` 改回空数组 `[]` 并保存。

> **想同时装到平板和手机两台设备？**
> 在华为 AGC 开发者后台（或在 DevEco 自动签名时把第二台设备也加入调试设备列表）包含两台设备的 UDID 即可共用同一套签名。

4. **（可选）换上高清游戏图标**：将任意 256×256+ PNG 图标保存为 `ohos-shell/icon.local.png`（已自动屏蔽不入库）。

再次运行体检，确认所有项 `[OK]` 且设备已显示 `CONNECTED`：

```powershell
python scripts/check_env.py
```

---

## 五、一键编译并安装到设备

运行这一条命令，静待完成即可（首次全量转码 + 编译约 5–8 分钟，后续均走缓存仅需 1 分钟左右）：

```powershell
python builder/build.py --setup-tools --deploy
```

- **默认已开启 UnityFS LZ4 无损压缩**：全部 7 个安装包总计仅 **~3.18 GiB**（原版未压缩约 9.33 GiB），装到鸿蒙设备后总占用仅 **~7 GB**，零画质损失！
- **如果你是 128 GB 小容量手机想再进一步瘦身**：可以加上 `--astc-block 5x5`（画质几乎无差别）或 `--astc-block 6x6`（极致小体积）：
  ```powershell
  python builder/build.py --astc-block 6x6 --rebalance-hsp --deploy
  ```
- **如果电脑同时连了平板和手机两台设备**：先运行 `python scripts/check_env.py` 查看每台设备的 `Target ID`，然后单独指定设备安装：
  ```powershell
  python scripts/deploy_hdc.py --target <你的设备TargetID> --with-hsp
  ```

---

## 六、游戏内操作、存档互通与安装 N 网 Mod

### 1. 常用快捷键与面板
- **呼出控制面板**：键盘按 **`F10`** / 手柄按 **`LB + RB + Start`** / 手机平板 **三指同时轻点屏幕**。
- **全屏/窗口切换（2in1/PC）**：**`F11`** 或 **`Alt + Enter`**（手机与平板已强制锁定横屏，防止竖屏比例错乱）。
- **关闭面板**：按 **`Esc`** 或点右上角关闭。

### 2. PC Steam / GOG 存档互通
- PC 存档通常位于：`%USERPROFILE%\AppData\LocalLow\Team Cherry\Hollow Knight Silksong\<数字ID>\`（`user1.dat` ~ `user4.dat`）。
- 把 `.dat` 文件传到手机/平板的「文件管理」里，打开游戏呼出面板 → **存档管理** → 点击对应槽位的 **「导入 `.dat`」** 即可（直接覆盖已有槽位前会自动备份回滚快照）。

### 3. 安装 Nexus Mods（N 网）BepInEx `.dll` 插件
1. 把 N 网下载解压得到的 `.dll` 插件放进仓库的 **`mods/bepinex/`** 文件夹（例如 `AlwaysCompass.dll`、`AlwaysMagnet.dll`、`BonfireTeleport.dll`）。
2. 先做 **5 秒兼容性预检**（不用等编译就能看出每个 Mod 是否兼容）：
   ```powershell
   python builder/check_bepinex_mods.py
   ```
3. 看到 `Ok`（或可接受的 `Partial`）后，增量重编并**只重装 260 MB 的 `entry.hap`**（约 1 分钟，不动 6 个资产包）：
   ```powershell
   python builder/build.py --skip-bundles --skip-hsp-stage --only-entry --deploy
   ```
4. 进游戏后打开面板 → **模组管理**，就能看到所有编入的 BepInEx Mod，并且可以**直接开关启用/禁用**（退出重启生效，无需重编！）。

---

## 七、常见报错速查

| 现象 / 报错 | 原因与解决办法 |
| :--- | :--- |
| `10106102` / `screen is locked` | 设备锁屏了，解锁屏幕后运行 `python scripts/deploy_hdc.py --no-install` 即可拉起。 |
| `9568322` / 签名校验失败 | 当前设备的 UDID 不在你的 `signing.local.json5` 调试证书里，请连上该设备在 DevEco 重新生成自动签名。 |
| `astcenc binary not found` | 运行 `python builder/setup_tools.py --all` 自动下载即可。 |
| `SILKSONG_LINUX_DIR missing` | 请先完成第 3 步下载 Linux 版游戏并在 `.env` 中填对路径。 |
| 游戏官方更新了新版本 | 运行 `python builder/build.py --fetch-depot --steam-qr --dirty-hsp --deploy`，仅增量重编并推送有变动的包。 |
