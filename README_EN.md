# Hollow Knight: Silksong — HarmonyOS 7 Native Port Builder

[简体中文](README.md) | **English**

Turn your genuine **Linux version of *Hollow Knight: Silksong*** into a **native ARM64 + Vulkan IL2CPP installation package (`.hap` + multiple `.hsp`) for all HarmonyOS 7 form factors (phone / tablet / PC · 2in1)** with one command. Verified on real devices: **Huawei MatePad Edge** (Kirin X90 / Maleoon 916B, 14.2" 3K 120Hz) and **Huawei Mate 60 Pro** (HarmonyOS 7 phone).

> **Clean-Room Compliance Statement**: This repository's **source code** (MIT) **contains no** Team Cherry game assets, audio, original DLLs, Unity proprietary binaries, or Huawei signing private keys. You must own a genuine Steam / GOG Linux copy of *Silksong*, build it on your own PC, self-sign it, and install it on your personal device.
>
> **Prebuilt Test Package Disclaimer**: The prebuilt unsigned test packages (`.hap` + 6 `.hsp`) offered on the Releases page are **for personal study and real-device testing by owners of a genuine copy only**. Please delete them within **24 hours** of downloading; commercial use and redistribution are prohibited. If you enjoy the game, please support [Team Cherry](https://teamcherry.com.au/).

👉 **New here? Start with the step-by-step guide (Chinese)**: [**`docs/BEGINNER_GUIDE_ZH.md`**](docs/BEGINNER_GUIDE_ZH.md)

---

## 📦 Prebuilt Test Packages (GitHub / AtomGit Release)

Don't want to build from scratch? Download the **unsigned** test packages built on 2026-12-22 (corresponding to source commit `2fb0f6a`):

- **Repositories**: GitHub <https://github.com/rosabea666/hollow-knight-silksong-harmonyos> | AtomGit <https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos>
- **Releases**: GitHub [`v1.0.0-harmonyos.20261222`](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/tag/v1.0.0-harmonyos.20261222) | AtomGit [`v1.0.0-harmonyos.20261222`](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/tag/v1.0.0-harmonyos.20261222) (see the release notes for the full SHA-256 table)

| Asset | Size | Description | GitHub | AtomGit |
| :--- | ---: | :--- | :---: | :---: |
| `entry-default-unsigned.hap` | 259.11 MB | Main program (ArkTS + native libraries) | [Download](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/entry-default-unsigned.hap) | [Download](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/entry-default-unsigned.hap) |
| `assets_pack_1` – `assets_pack_6` `.hsp` | 498.76 MB × 6 | Game asset packs 1–6 | [1](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_1-default-unsigned.hsp) · [2](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_2-default-unsigned.hsp) · [3](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_3-default-unsigned.hsp) · [4](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_4-default-unsigned.hsp) · [5](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_5-default-unsigned.hsp) · [6](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_6-default-unsigned.hsp) | [1](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_1-default-unsigned.hsp) · [2](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_2-default-unsigned.hsp) · [3](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_3-default-unsigned.hsp) · [4](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_4-default-unsigned.hsp) · [5](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_5-default-unsigned.hsp) · [6](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/assets_pack_6-default-unsigned.hsp) |
| `silksong-harmonyos-tester-kit-scripts.zip` | 41.3 KB | Tester install guide + one-click signing scripts + `sign-shell/` | [Download](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/silksong-harmonyos-tester-kit-scripts.zip) | [Download](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v1.0.0-harmonyos.20261222/silksong-harmonyos-tester-kit-scripts.zip) |

> **How to install**: unzip the scripts zip → open `sign-shell` in DevEco Studio and enable automatic signing → put the 7 packages into `packages\` → double-click `双击一键签名并安装.bat` (see `测试安装指南（小白必看）.md` inside the zip for the full walkthrough).
>
> ⚠️ The packages are **unsigned** and **contain game assets**. They are for personal study and real-device testing by owners of a genuine copy only; delete within 24 hours of downloading, no commercial use or redistribution.

---

## Key Features & Real-Device Results

- **All HarmonyOS 7 form factors (`phone` / `tablet` / `2in1`)**:
  - Phone and tablet force landscape (`auto_rotation_landscape`) to avoid aspect-ratio issues caused by portrait initialization;
  - 2in1 / PC supports free window resizing, `F11` / `Alt+Enter` fullscreen toggle, edge-to-edge widescreen / 3:2 with no black bars, and `120Hz` HGM high refresh;
  - No engine splash screen, no watermark, no virtual touch joystick layer — built around physical gamepads + external keyboard/mouse + three-finger tap to open the in-game control panel.
- **Complete audio/video & interaction**:
  - Native HarmonyOS `GameControllerKit` gamepad support (hot-plug, dual sticks, triggers, `LB+RB+Start` to open the menu; *note: HarmonyOS 7's public SDK does not yet expose gamepad vibration*);
  - Native external keyboard/mouse support, Chinese IME popup suppression, no stuck keys on `Alt+Tab`, automatic cursor hiding in game;
  - `OHAudio` audio bridge + `AVCodecKit` cutscene decoding (opening cinematic, Bell Beast travel, and story cutscenes all play normally);
  - "Quit Game" in the main menu exits the process cleanly.
- **UnityFS LZ4 lossless size compression (saves ~13 GB)**:
  - Unity's native chunked `LZ4` compression is enabled by default (**zero quality loss**); all 7 packages total only **`~3.18 GiB`** (down from `9.33 GiB`), cutting on-device usage from `~19.9 GB` to **`~7 GB`**;
  - Optional `--astc-block 5x5 / 6x6` modes for further size reduction on small-storage phones.
- **In-game control panel (`F10` / `LB+RB+Start` / three-finger tap)**:
  - **Display & performance**: live switching of `50% / 75% / 100%` render scale, `60 / 120 Hz` frame cap, windowed/fullscreen, widescreen adaptation, and a real-time FPS overlay;
  - **Slot-level save management**: **100% binary compatible with PC Steam / GOG saves**; overwrite existing slots (auto rollback snapshot + live save list refresh), clear / import / export single-slot `.dat`, full `.zip` backup, and one-tap quit;
  - **Dual-track + Nexus Mods BepInEx Mod management**: drop BepInEx 5 `.dll` mods from Nexus Mods into `mods/bepinex/` to statically weave them into `entry.hap` (supports `Prefix`/`Postfix`/`ref __instance`/`AccessTools`/`ConfigFile`/`ConfigurationManager`), with a live list of woven mods and **recompile-free runtime toggles**; on-device VFS hot-loading of asset mods is also supported.

### MatePad Edge 18+ min stress test (Bone Bottom, 72,900 frames in a single process)

| Render scale | Resolution | Avg FPS (range) | `Total Pss` | Battery temp | Recommended use |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`75%` (default)** | `2340×1560` | **`88.0 FPS`** (`72.3–117.0`) | **`2.60 GiB`** (no leak) | `30.0 °C` | Crisp visuals + smooth high refresh; best for daily play |
| **`100%` native 3K** | `3120×2080` | **`57.8 FPS`** (`49.0–75.8`) | **`2.72 GiB`** (no leak) | `30.0 °C` | Maximum 3K pixel-perfect clarity |

---

## Quick Start (6 steps to build & install)

> See [**`docs/BEGINNER_GUIDE_ZH.md`**](docs/BEGINNER_GUIDE_ZH.md) for the detailed walkthrough and troubleshooting (Chinese).

1. **Install prerequisites**: Python 3.10+, .NET 8/10 SDK, DevEco Studio (HarmonyOS 7 / API 20+), Unity Hub + Unity `6000.0.61f1` (with `Android Build Support` and `Android SDK & NDK Tools`).
2. **Auto-prepare tools and generate `.env`**:
   ```powershell
   python builder/setup_tools.py --all --init-env
   ```
3. **Scan the QR code to fetch your genuine Linux copy of *Silksong*** (only the Linux build ships Vulkan shaders):
   ```powershell
   python builder/fetch_depot.py --qr --dir D:\Games\silksong-linux
   ```
4. **One-time DevEco Studio automatic signing**: open `ohos-shell/` in DevEco Studio → `File → Project Structure → Signing Configs → Automatically generate signature`; move the generated `"signingConfigs"` into the gitignored `ohos-shell/signing.local.json5` and keep `build-profile.json5` with an empty array `[]`.
5. **Environment check**:
   ```powershell
   python scripts/check_env.py
   ```
6. **One-click build & deploy**:
   ```powershell
   python builder/build.py --setup-tools --deploy
   ```

---

## Daily Cheat Sheet

| Task | Command | Time |
| :--- | :--- | :--- |
| **5-second BepInEx `.dll` pre-check** | `python builder/check_bepinex_mods.py` | ~5 s |
| **Incremental rebuild & deploy after adding/removing BepInEx / C# mods** | `python builder/build.py --skip-bundles --skip-hsp-stage --only-entry --deploy` | ~1 min |
| **C++ shim or ArkTS (control panel) changes only** | `python scripts/build_hap.py && python scripts/deploy_hdc.py --clear-log` | ~15 s |
| **Extreme slimming build for small-storage phones (`ASTC 6x6 + LZ4`)** | `python builder/build.py --astc-block 6x6 --rebalance-hsp --deploy` | texture transcode only |
| **Deploy to a specific device** | `python scripts/deploy_hdc.py --target <TargetID> --with-hsp` | ~1–2 min |
| **Official game minor update (rebuild changed assets & dirty HSPs only)** | `python builder/build.py --fetch-depot --steam-qr --dirty-hsp --deploy` | fast incremental |
| **Live device logs** | `python scripts/capture_hilog.py` | realtime |

---

## Documentation

| Document | Contents |
| :--- | :--- |
| [**`docs/BEGINNER_GUIDE_ZH.md`**](docs/BEGINNER_GUIDE_ZH.md) | Zero-knowledge Chinese beginner guide (setup, QR download, auto-signing, build & install, saves & mods) |
| [**`docs/MODS_AND_UPDATES.md`**](docs/MODS_AND_UPDATES.md) | BepInEx `.dll` static weaving, hot-loaded asset mods, size reduction & dual-copy analysis, game update guide |
| [**`docs/PROGRESS.md`**](docs/PROGRESS.md) | Phase 0–6 development log, on-device stress tests and troubleshooting notes |
| [**`docs/ADR-001-runtime-strategy.md`**](docs/ADR-001-runtime-strategy.md) | Route-B (stock Unity 6 Android ARM64 + Bionic/JNI/Vulkan compatibility layer) architecture decision record |
| [**`docs/upstream-analysis.md`**](docs/upstream-analysis.md) | Dissection of the upstream `SilksongAndroid` project and static patch reuse analysis |
| [**`PORTING_PLAN.md`**](PORTING_PLAN.md) | Initial phased porting blueprint (archived, completed) |

---

## Acknowledgements

- Thanks to the upstream open-source project [`jakobkhansen/SilksongAndroid`](https://github.com/jakobkhansen/SilksongAndroid) (MIT) for the Clean-Room porting approach, static patches, and the `bepinex-shim` / `mod-weaver` toolchain.
- Thanks to Team Cherry for creating *Hollow Knight: Silksong*. Please support the official release.