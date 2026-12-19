# 游戏版本更新与双轨 Mod 扩展指南

由于 HarmonyOS 7 强制代码签名（严禁运行时 `mmap(PROT_EXEC)` 或从可写沙箱 `dlopen`），且本移植采用 **IL2CPP AOT** 运行时，本项目设计了**混合双轨架构**来同时兼顾「游戏更新效率」与「Mod 可扩展性」：

| 类别 | 运行机制 | 是否需要 PC 重编 | 生效方式 |
| :--- | :--- | :--- | :--- |
| **启动器 / 面板 / 兼容层更新** | 仅涉及 `entry.hap`（~260 MB） | 仅需 10 秒重编 `entry.hap` | `build_hap.py` + `deploy_hdc.py` |
| **资产类 Mod**（汉化、贴图、音频、UI、`.bundle`） | 真机 VFS 高优先级覆盖层（`filesDir/mods/`） | **无需重编，免动 9 GiB HSP** | `F10 → 模组管理` 直接导入，重启游戏生效 |
| **代码类 C# Mod**（玩法修改、钩子、工具脚本） | PC 构建期 `mods/csharp/` 静态编织进 `libil2cpp.so` | 增量编织（仅重装 `entry.hap`） | `build.py --skip-bundles --skip-hsp-stage --only-entry --deploy` |
| **官方游戏版本升级**（如 `v1.1 → v1.2` / DLC） | ASTC 哈希缓存 + 稳定粘性 HSP 分包 | 仅转码变动 `.bundle`，仅重装脏 HSP | `build.py --fetch-depot --dirty-hsp --deploy` |

---

## 一、真机热加载资产类 Mod（免重包）

### 1.1 工作原理
启动时 [GameAbility.ets](../ohos-shell/entry/src/main/ets/entryability/GameAbility.ets) 与 [vfs_pack_redirect.c](../native-shim/bionic_compat/vfs_pack_redirect.c) 按以下优先级构建 O(1) VFS 虚拟文件索引（**先命中者优先**）：

1. `filesDir/mods/<modId>/aa/...`（按 `F10 → 模组管理` 列表从上到下的顺序，仅加载已启用项）
2. `filesDir/aa_override/aa/...`（面向高级用户/脚本的手动热补丁覆写目录）
3. `assets_pack_1..6`（6 个基础 HSP 底包）

任何与基础 HSP 同相对路径的文件（例如 `StandaloneLinux64/xxx.bundle` 或 `catalog.bin`）都会被无侵入透明替换，且顶部状态栏会实时显示「`模组覆盖 N`」。

### 1.2 资产 Mod 打包规范
在游戏内按 **`F10` → 模组管理 → 「导入资产模组 (`.zip` / `.bundle`)」**，自动识别以下 3 种格式：

- **单个 `.bundle` 文件**：直接导入，系统会自动归位到 `aa/StandaloneLinux64/<文件名>.bundle`。
- **包含 `aa/` 或 `StandaloneLinux64/` 的 `.zip` 压缩包**：
  ```text
  my_texture_mod.zip
  └── aa/
      ├── catalog.bin                    # 可选（若新增了资源或变更了哈希）
      └── StandaloneLinux64/
          └── some_sprite_pack.bundle    # 注意：贴图须为 Maleoon GPU 支持的 ASTC 或未压缩格式！
  ```
- **平铺 `.bundle` 的 `.zip` 压缩包**：根目录的 `.bundle` 会自动归类到 `aa/StandaloneLinux64/`。

> **重要提示（纹理格式）**：MatePad Edge 的 Maleoon 916B GPU **不支持桌面端 BC1–BC7/DXT 压缩纹理**，仅支持 **ASTC** 与未压缩格式。若你从 PC 端移植含新贴图的 `.bundle` Mod，请先用本项目的 `AssetTranscoder` 对其做一次 BCn→ASTC 转码后再打包为 `.zip` 导入。

---

## 二、PC 端静态 C# 代码 Mod（`mods/csharp/`）

### 2.1 为什么不能直接放 BepInEx DLL 到平板？
PC 上常见的 BepInEx / Harmony 插件依赖 Mono JIT 与运行时动态生成 IL/机器码，在 **IL2CPP AOT + HarmonyOS 7 签名沙箱** 上无法动态加载。因此代码类 Mod 必须在 PC 构建期静态编译为 ARM64 机器码并随 `entry.hap` 完成签名。

### 2.2 如何使用 `mods/csharp/` 槽位
1. 将你的 C# Mod 源码文件（`*.cs`）放入仓库的 **`mods/csharp/`** 目录（该目录内用户文件已被 `.gitignore` 屏蔽，不会污染 Git 仓库）。
   - 编译时会自动引用 `UnityEngine.*`、`Unity.InputSystem.dll`、`Assembly-CSharp.dll` 与 `SilksongPatches.dll`，并定义条件编译宏 `HARMONYOS_SILKSONG_MOD` 与 `UNITY_ANDROID`。
   - 若有预编译的纯托管库（不依赖动态 Emit），也可直接将 `.dll` 放入 `mods/csharp/`。
2. 如需在游戏启动时自动调用你的初始化静态方法，在 `mods/csharp/` 新建一个 **`my_mod.entrypoints.json`**（文件名以 `entrypoints.json` 结尾即可）：
   ```json
   {
     "entryPoints": [
       {
         "nameSpace": "MySilksongMod",
         "className": "ModMain",
         "methodName": "Init",
         "loadTypes": 0
       }
     ]
   }
   ```
   > `loadTypes` 对应 Unity `RuntimeInitializeLoadType`：`0 = AfterSceneLoad`，`1 = BeforeSceneLoad`，`2 = AfterAssembliesLoaded`，`3 = BeforeSplashScreen`，`4 = SubsystemRegistration`。
3. 增量重编并**仅重装 `entry.hap`**（不动 9 GiB 资产包）：
   ```powershell
   python builder/build.py --skip-bundles --skip-hsp-stage --only-entry --deploy
   ```
   受益于 `build/il2cpp_cache` 的 `.o` 增量编译缓存，通常只需约 1 分钟即可完成编译并安装生效。删除 `mods/csharp/` 下对应文件再执行上述命令即可干净卸载。

### 2.3 简单 BepInEx Mod 改写建议
- 将 `[BepInPlugin]` + `Awake()` 改为无参 `public static void Init()`（配合 `entrypoints.json` 挂载一个 `DontDestroyOnLoad` 的 `MonoBehaviour`）。
- 若原 Mod 使用 `Harmony` 仅为了修改某字段/开关（如伤害倍率、掉率、移动速度、解锁物品），可直接在 `Update()` 或 `SceneManager.sceneLoaded` 回调中访问 `HeroController.instance` / `PlayerData.instance` 实现，无需动态 IL Patch。
- 若原 Mod 必须修改 `Assembly-CSharp.dll` 中某个方法体，可参考 `builder/patch_assemblies/SilksongPatcher/` 使用 `Mono.Cecil` 做构建期静态 IL 改写。

---

## 三、官方游戏版本升级流程（增量高效更新）

当 Team Cherry 发布《丝之歌》新版本或 DLC 时：

### 3.1 小版本升级（推荐增量流）
1. 拉取最新 Linux Depot（DepotDownloader 会自动仅增量下载变化文件）：
   ```powershell
   python builder/fetch_depot.py --qr --dir <你的 SILKSONG_LINUX_DIR>
   ```
2. 核对 Unity 引擎版本是否变化：
   ```powershell
   python builder/inspect_game.py
   ```
   - 若 Unity 版本仍为 `6000.0.61f1`：直接执行第 3 步；
   - 若官方升级了 Unity 小版本：在 Unity Hub 安装对应版本的 Unity 6 + Android Build Support，并更新 `.env` 中的 `UNITY6_EDITOR_DIR`。
3. 执行增量构建与脏包部署：
   ```powershell
   python builder/build.py --dirty-hsp --deploy
   ```
   - `AssetTranscoder` 会通过 `build/asset_cache` 内容哈希自动跳过未变更的 2000+ 个 `.bundle`；
   - `stage_hsp_packs.py` 会通过 `build/hsp_pack_assignment.json` **粘性分包策略**将未变文件固定在原有 HSP 中，仅把发生变化的少数文件标为脏包（`dirtyPacks`）；
   - `deploy_hdc.py --dirty-hsp` 仅重新推送 `entry.hap` 和实际发生变动的 1–2 个 `.hsp`，避免反复传输 9 GiB。

### 3.2 大型 DLC 升级（新增体积 > 1 GiB 时）
如果大型 DLC 导致某单个 HSP 超过 `1.75 GiB` 安全上限，`stage_hsp_packs.py` 会明确提示。此时可增加分包数或重新均衡并全量装包：

```powershell
python builder/build.py --rebalance-hsp --deploy
```
*(若调整了 `--num-packs` 不再为 6，需同步修改 `GameAbility.ets` 中的 `ASSET_PACK_COUNT`。)*

---

## 四、卸载重装前如何保护存档？

覆盖安装（`hdc install -r` / `deploy_hdc.py`）**不会**清除沙箱存档；但如果你需要彻底卸载重装（例如更换签名证书），请务必先在游戏内按 **`F10` → 存档管理 → 导出全量备份 (`.zip`)** 到平板本地「文件管理」，重装后再一键导入还原。
