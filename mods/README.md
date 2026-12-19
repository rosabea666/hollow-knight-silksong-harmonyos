# `mods/` 用户模组目录说明

本目录用于存放构建期本地模组（所有用户放入的源码/DLL/资产文件均已被 `.gitignore` 忽略，保持仓库 Clean-Room 合规）：

- **`mods/csharp/`**：PC 构建期静态 C# 代码 Mod 槽位
  - 放入 `*.cs` 源码会自动编译为 `SilksongUserMods.dll` 并静态编织进 `libil2cpp.so`；
  - 放入预编译纯托管 `*.dll` 会自动随程序集参与 IL2CPP 编译；
  - 放入 `*entrypoints.json` 会自动合并进启动入口列表。
  - 编译部署命令：`python builder/build.py --skip-bundles --skip-hsp-stage --only-entry --deploy`
- **`mods/assets/`**：本地资产 Mod 暂存目录（真机端推荐直接在游戏内按 `F10 → 模组管理` 导入 `.zip` 或 `.bundle`）。

完整说明与示例请见 [`docs/MODS_AND_UPDATES.md`](../docs/MODS_AND_UPDATES.md)。
