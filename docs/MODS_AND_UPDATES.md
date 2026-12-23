# 游戏版本更新与双轨 Mod 扩展指南

由于 HarmonyOS 7 强制代码签名（严禁运行时 `mmap(PROT_EXEC)` 或从可写沙箱 `dlopen`），且本移植采用 **IL2CPP AOT** 运行时，本项目设计了**混合双轨架构**来同时兼顾「游戏更新效率」与「Mod 可扩展性」：

| 类别 | 运行机制 | 是否需要 PC 重编 | 生效方式 |
| :--- | :--- | :--- | :--- |
| **启动器 / 面板 / 兼容层更新** | 仅涉及 `entry.hap`（~260 MB） | 仅需 10 秒重编 `entry.hap` | `build_hap.py` + `deploy_hdc.py` |
| **资产类 Mod**（汉化、贴图、音频、UI、`.bundle`） | 真机 VFS 高优先级覆盖层（`filesDir/mods/`） | **无需重编，免动 6 个资产 HSP** | `F10 → 模组管理` 直接导入，重启游戏生效 |
| **BepInEx 5 插件 Mod**（Nexus Mods 现成 `.dll`） | PC 构建期 `mods/bepinex/` + `bepinex-shim` + `mod-weaver` 静态织入 `libil2cpp.so` | 增量编织（仅重装 `entry.hap`，约 1 分钟） | `build.py --check-mods` 预检 → `build.py --skip-bundles --skip-hsp-stage --only-entry --deploy` |
| **自定义 C# 代码 Mod**（手写 `.cs` 脚本） | PC 构建期 `mods/csharp/` 静态编织进 `libil2cpp.so` | 增量编织（仅重装 `entry.hap`） | `build.py --skip-bundles --skip-hsp-stage --only-entry --deploy` |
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

## 二、PC 端静态 BepInEx `.dll` 与 C# 代码 Mod

### 2.1 为什么 BepInEx 插件需要构建期静态织入？
PC 上常见的 BepInEx / Harmony 插件依赖 Mono JIT 与运行时动态生成 IL/机器码，在 **IL2CPP AOT + HarmonyOS 7 签名沙箱** 上无法动态加载。本项目集成了移植自 `SilksongAndroid`（MIT）的 **`builder/bepinex_shim/`** 与 **`builder/mod_weaver/`**：在 `il2cpp.exe` 运行前，通过 Mono.Cecil 将插件声明的 Harmony `Prefix`/`Postfix` 补丁**静态织入** `Assembly-CSharp.dll`，并将插件与 `BepInEx.dll`、`0Harmony.dll` 一同 AOT 编译进 `libil2cpp.so` 随 `entry.hap` 签名。

### 2.2 直接安装 Nexus Mods 的 BepInEx 5 `.dll` 插件（`mods/bepinex/`）
1. 将从 Nexus Mods 下载解压得到的插件 `.dll`（或整个插件文件夹，支持子目录）直接放入仓库的 **`mods/bepinex/`** 目录（已被 `.gitignore` 屏蔽）。
   - 如果压缩包里附带了 `BepInEx.dll`、`0Harmony.dll`、`Mono.Cecil.dll`，织入器会自动跳过它们并使用本项目的静态 Shim，无需手动删。
2. **先做 5 秒兼容性预检**（不跑 IL2CPP，立即可知每个插件是否完全兼容）：
   ```powershell
   python builder/check_bepinex_mods.py
   # 或指定尚未复制的任意路径：
   python builder/check_bepinex_mods.py D:\Downloads\SomeMod.dll
   ```
   - `Ok`：所有声明的 Harmony 补丁均可静态织入，可直接构建；
   - `Partial`：插件本体可加载，但其中部分特性（如 `Transpiler`、`Finalizer`、运行时 `Harmony.Patch`）在 AOT 下不会生效，报告会逐条列出；
   - `Failed`：缺少依赖程序集/类型/成员，将被自动跳过不破坏游戏本体（如需遇错即中止可加 `--strict-mods`）。
3. **增量织入并仅重装 `entry.hap`**（不动 6 个资产 HSP，依赖 `build/il2cpp_cache` 增量缓存约 1 分钟）：
   ```powershell
   python builder/build.py --skip-bundles --skip-hsp-stage --only-entry --deploy
   ```
   - 卸载 Mod：从 `mods/bepinex/` 移走或删除对应 `.dll` 后重新执行上述命令即可（或加 `--no-bepinex-mods` 临时打出无 Mod 原版包）。
   - **游戏内查看与免重编开关**：安装后打开游戏控制面板（`F10` / `LB+RB+Start` / 三指轻点）→ **模组管理**，顶部即列出所有已静态编入的 BepInEx Mod 及其补丁数，并可直接拨动开关启用/禁用（写入沙箱 `bepinex/disabled-assemblies.txt`，重启生效，无需在 PC 重编）。
   - 配置文件：插件生成的 `.cfg` 位于设备沙箱 `/data/storage/el2/base/haps/entry/files/bepinex/config/`；若同时放入 BepInEx `ConfigurationManager.dll`，游戏内键鼠按 **`F1`** 或手柄同时按下 **`L3+R3`** 即可打开 Mod 参数界面。

> **支持与不支持的能力边界**：
> - ✅ 支持：`[BepInPlugin]` / `[BepInDependency]`、`BaseUnityPlugin`、`ConfigFile` / `.cfg`、`BepInEx.Logging`、`UnityInput`、`ConfigurationManager`、`[HarmonyPatch]` 特性驱动的 `Prefix`（含 `ref __instance`、`ref __result`、`__state`、返回 `bool` 拦截）与 `Postfix`、`TargetMethod` / `TargetMethods`（静态常量目标）、`AccessTools` / `Traverse`。
> - ❌ 不支持（IL2CPP AOT 物理限制）：`HarmonyTranspiler`、`HarmonyFinalizer`、`HarmonyReversePatch`、运行时动态调用 `Harmony.Patch(...)`、`System.Reflection.Emit`、`Assembly.LoadFrom(...)`、依赖 Windows 原生 DLL（P/Invoke）的插件。

### 2.3 如何使用自定义 `mods/csharp/` 槽位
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
3. 增量重编并**仅重装 `entry.hap`**（不动 6 个资产 HSP）：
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
   - `deploy_hdc.py --dirty-hsp` 仅重新推送 `entry.hap` 和实际发生变动的 1–2 个 `.hsp`，避免反复传输全部 6 个资产 HSP。

### 3.2 大型 DLC 升级（新增体积 > 1 GiB 时）
如果大型 DLC 导致某单个 HSP 超过 `1.75 GiB` 安全上限，`stage_hsp_packs.py` 会明确提示。此时可增加分包数或重新均衡并全量装包：

```powershell
python builder/build.py --rebalance-hsp --deploy
```
*(若调整了 `--num-packs` 不再为 6，需同步修改 `GameAbility.ets` 中的 `ASSET_PACK_COUNT`。)*

---

## 四、鸿蒙安装包体积精简与 `resfile` 双份存储机制说明

### 4.1 为什么鸿蒙端体积约为 `.hap + .hsp` 总大小的 2 倍？
在 HarmonyOS Stage 模型中，放置在 `resources/resfile/` 目录下的文件在 `bm install` 安装时会被系统**解压释放**到 `/data/app/el1/bundle/public/<bundleName>/<module>/resources/resfile/`，同时系统仍保留原始 `.hap` / `.hsp` 归档用于完整性校验与包管理。

| 方案 | 优点 | 缺点 |
| :--- | :--- | :--- |
| **HSP `resfile` 双份机制（当前默认）** | 1. 一次 `hdc install` 装完即玩，零手动导入；<br>2. `resourceDir` 原生 POSIX 只读直通，零权限弹窗、零虚拟 FD 风险；<br>3. 卸载应用即自动彻底清理干净；<br>4. 配合粘性分包，改 Mod/补丁只重装 260 MB `entry.hap`。 | 机端 `el1` 同时存原包与解压副本，体积约为包体总和的 ~2 倍。 |
| **单份沙箱资源模式（`el2/files/aa/`）** | 机端仅保留 1 份原始资产文件，理论上比 `resfile` 少占一半空间。 | 商用机 `hdc` 无法直写 `el2` 沙箱，必须先拷到「文件管理」再在 App 内二次导入并手动删临时文件，导入期间仍需 2 倍临时空间，且体验繁琐。 |

### 4.2 本项目如何实现“保留一键装包 + 体积直降 65%”？
本项目在 `AssetTranscoder` 中默认启用了 **UnityFS 原生分块 `LZ4` 压缩**（`--bundle-compression lz4`，**零画质损失**，且降低 UFS 闪存读取 I/O）：

| 构建档位 | 命令参数 | 7 包总大小（`entry.hap` + 6 HSP） | 鸿蒙实机总占用（含双份） | 画质影响 |
| :--- | :--- | :--- | :--- | :--- |
| 旧版未压缩（已弃用） | `--bundle-compression none` | `~9.33 GiB` | `~19.9 GB` | 无损 |
| **`LZ4 + ASTC 4x4`（当前默认）** | 默认（无需参数） | **`~3.18 GiB`** | **`~7.0 GB`** | **零画质损失** |
| `LZ4 + ASTC 5x5`（平衡瘦身） | `--astc-block 5x5 --rebalance-hsp` | `~2.4–2.6 GiB` | `~5.3–5.8 GB` | 肉眼几乎无差别 |
| `LZ4 + ASTC 6x6`（极致瘦身） | `--astc-block 6x6 --rebalance-hsp` | `~2.0–2.3 GiB` | `~4.5–5.1 GB` | 手机小屏观感依然清晰 |

---

## 五、卸载重装前如何保护存档？

覆盖安装（`hdc install -r` / `deploy_hdc.py`）**不会**清除沙箱存档；但如果你需要彻底卸载重装（例如更换签名证书），请务必先在游戏内按 **`F10` → 存档管理 → 导出全量备份 (`.zip`)** 到平板本地「文件管理」，重装后再一键导入还原。
