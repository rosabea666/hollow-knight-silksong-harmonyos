# `mods/` 用户模组目录说明

本目录用于存放构建期本地模组（所有用户放入的源码/DLL/资产文件均已被 `.gitignore` 忽略，保持仓库 Clean-Room 合规）：

- **`mods/bepinex/`**：**N 网 BepInEx 5 `.dll` 插件静态织入槽位（推荐）**
  - 直接将 Nexus Mods 下载的 BepInEx 5 插件 `.dll`（或其解压子目录）放入 `mods/bepinex/`（若压缩包内附带了 `BepInEx.dll`/`0Harmony.dll` 会自动跳过并替换为本项目的构建期 Shim）；
  - 5 秒兼容性预检（不跑 IL2CPP）：`python builder/check_bepinex_mods.py`（或 `python builder/build.py --check-mods`）
  - 增量织入并仅重装 `entry.hap`（约 1 分钟，不动 9 GiB 资产包）：`python builder/build.py --skip-bundles --skip-hsp-stage --only-entry --deploy`
  - 仅想临时打出干净原版包而不删文件：`python builder/build.py --skip-bundles --skip-hsp-stage --only-entry --no-bepinex-mods --deploy`
  - 插件运行时 `.cfg` 配置文件位于设备沙箱 `/data/storage/el2/base/haps/entry/files/bepinex/config/`；若同时安装 `ConfigurationManager`，游戏中按 `F1`（键鼠）或 `L3+R3`（手柄双摇杆按下）可呼出 Mod 设置菜单。
- **`mods/csharp/`**：PC 构建期静态自定义 C# 代码 Mod 槽位
  - 放入 `*.cs` 源码会自动编译为 `SilksongUserMods.dll` 并静态编织进 `libil2cpp.so`；
  - 放入预编译纯托管 `*.dll` 会自动随程序集参与 IL2CPP 编译；
  - 放入 `*entrypoints.json` 会自动合并进启动入口列表。
- **`mods/assets/`**：本地资产 Mod 暂存目录（真机端推荐直接在游戏内按 `F10 → 模组管理` 导入 `.zip` 或 `.bundle`）。

完整说明与示例请见 [`docs/MODS_AND_UPDATES.md`](../docs/MODS_AND_UPDATES.md)。
