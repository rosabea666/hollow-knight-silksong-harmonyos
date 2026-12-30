# Hollow Knight: Silksong — HarmonyOS 7 Native Port Builder

[简体中文](README.md) | **English**

Turn your genuine **Linux version of *Hollow Knight: Silksong*** into a **lightweight single HarmonyOS 7 launcher (`.hap`, ~258 MiB) + remote chunked asset packs** for all HarmonyOS 7 form factors (phone / tablet / PC · 2in1) with one command. Verified on real devices: **Huawei MatePad Edge** (Kirin X90 / Maleoon 916B, 14.2" 3K 120Hz) and **Huawei Mate 60 Pro** (HarmonyOS 7 phone).

**Two ways to get started — pick one:**

| Route | Who it's for | What you need | Time |
| :--- | :--- | :--- | :--- |
| **① Install the single launcher HAP (Recommended · section 1 below)** | Players who just want to run it on a HarmonyOS device — no compiling | Any HarmonyOS sideload/signing tool (e.g. HAP Store / DevEco) + a HarmonyOS device | ~3 min install; first launch auto-downloads assets |
| **② Build from source** (see "Quick Start") | Developers who want to change mods / patches / the compatibility layer | Python, .NET, DevEco Studio, Unity, a genuine Linux copy of the game | ~8–12 min first full build, ~1 min incremental afterwards |

---

## 📦 Prebuilt Single-HAP Launcher (no compiling · < 2 GB single HAP)

**New `v2.0.2` Lightweight Update (2026-12-30)**: Fixes **60Hz dropping to 30 FPS on LTPO devices (e.g. Pura X Max)**, **90Hz staying at 120 FPS on 120Hz panels**, and **VSync capping at 30 FPS**; adds full **2-way sync between the in-game Video Menu, F10 Control Panel, and HarmonyOS Display / HGM / Vulkan**; upgrades the control panel to a fixed-height layout (no more tab-bar jumping) with new **System Logs (live diagnostics & `.log` export)** and **About** tabs. **Existing `v2.0.0` / `v2.0.1` users only need to install the updated `entry-default-unsigned.hap` (258.40 MiB) over the existing app with the same signing cert — all ~3.5 GB extracted assets, saves, and mods are 100% preserved with zero re-downloading!**

New users simply install **one single unsigned launcher `entry-default-unsigned.hap` (258.40 MiB)** using HAP Store or any HarmonyOS signing tool. On first launch, the launcher automatically downloads the 7 chunked resource packs from **AtomGit (China mirror) / GitHub Releases (global fallback)** with HTTP Range resume, verifies SHA-256, and unpacks directly into the app sandbox (cutting on-device storage to **~3.5 GB**). Subsequent launches boot **completely offline**.

> ⚠️ **Prerequisites & disclaimer**: the launcher is **unsigned** and the remote packs **contain game assets**. They are **for personal study and real-device testing by owners of a genuine copy only**; please delete them within **24 hours** of downloading — no commercial use, no redistribution. If you enjoy the game, please support [Team Cherry](https://teamcherry.com.au/).

### 1. Where to download (GitHub / AtomGit — use either site)

- **Latest lightweight release (`v2.0.2` · launcher update only)**: GitHub [`v2.0.2-harmonyos.20261230`](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/tag/v2.0.2-harmonyos.20261230) | AtomGit [`v2.0.2-harmonyos.20261230`](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/tag/v2.0.2-harmonyos.20261230)
- **Base asset packs release (`v2.0.0` · auto-fetched by launcher)**: GitHub [`v2.0.0-harmonyos.20261226`](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/tag/v2.0.0-harmonyos.20261226) | AtomGit [`v2.0.0-harmonyos.20261226`](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/tag/v2.0.0-harmonyos.20261226)
- **Repositories**: GitHub <https://github.com/rosabea666/hollow-knight-silksong-harmonyos> | AtomGit <https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos>

| Asset | Size | Description | GitHub | AtomGit |
| :--- | ---: | :--- | :---: | :---: |
| `entry-default-unsigned.hap` (`v2.0.2`) | 258.40 MiB | **Single lightweight launcher (FPS/VSync/2-way sync fixes, System Logs & About tabs; only package needed to install or upgrade!)** | [Download](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.2-harmonyos.20261230/entry-default-unsigned.hap) | [Download](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.2-harmonyos.20261230/entry-default-unsigned.hap) |
| `assets_pack_1.zip` – `assets_pack_7.zip` | 427.47 MiB × 7 | Remote asset packs (**unchanged in `v2.0.2`; auto-downloaded on first install, zero re-download on upgrade**; offline ZIP import supported) | [1](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_1.zip) · [2](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_2.zip) · [3](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_3.zip) · [4](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_4.zip) · [5](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_5.zip) · [6](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_6.zip) · [7](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_7.zip) | [1](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_1.zip) · [2](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_2.zip) · [3](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_3.zip) · [4](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_4.zip) · [5](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_5.zip) · [6](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_6.zip) · [7](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets_pack_7.zip) |
| `assets-manifest.json` / `SHA256SUMS.txt` | 0.17 MiB | Asset pack manifest & latest `v2.0.2` checksums | [manifest](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets-manifest.json) · [SHA256](https://github.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.2-harmonyos.20261230/SHA256SUMS.txt) | [manifest](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.0-harmonyos.20261226/assets-manifest.json) · [SHA256](https://atomgit.com/rosabea666/hollow-knight-silksong-harmonyos/releases/download/v2.0.2-harmonyos.20261230/SHA256SUMS.txt) |

### 2. Install in two steps (no code required)

1. **Sign and install the single launcher**: download `entry-default-unsigned.hap` (258 MiB) and sign/install it onto your HarmonyOS 7 phone / tablet / 2in1 via **HAP Store** or DevEco Studio.
2. **Download assets on first launch**: open the app and tap **"Download & Launch"** (supports AtomGit / GitHub auto-fallback, HTTP Range resume, custom mirror URLs, and offline local `.zip` import). Each pack is SHA-256 verified, unpacked, and temp-cleaned immediately; once done, the game launches automatically and boots offline on subsequent launches.

> 🔄 **Future game updates**: simply install the new `entry-default-unsigned.hap` over the existing app; the launcher compares the baked manifest and **incrementally re-downloads only changed packs**, keeping all saves and mods intact.

### 3. Check before installing

| Item | Requirement |
| :--- | :--- |
| **Device** | HarmonyOS 7 phone / tablet / 2in1 with ≥ 4.5 GB free storage (~3.5 GB installed, ~450 MB peak temp overhead) |
| **Network** | Internet needed on first launch (~2.92 GB, resumable, or offline `.zip` import); offline play thereafter |
| **Signing** | Package is **unsigned** — sign via HAP Store or DevEco Studio; works even if sideloading rewrites `bundleName` |
| **Saves** | Overwriting an install keeps your saves; before uninstalling/reinstalling (e.g. changing certificate), export a `.zip` backup via `F10 → Saves` |

### 4. Once it's installed

- **Open the in-game control panel**: **`F10`** on keyboard/mouse / **`LB + RB + Start`** on a gamepad / tap the mini **`⚙`** button at top-center on phone or tablet (three-finger tap automatically re-enables whenever the touch overlay is hidden/off). Configure render scale, 60/120 Hz cap, virtual touch gamepad & layout editor, windowed/fullscreen, live FPS, PC save import/export, and mod toggles.
- **Virtual Touch Gamepad (`v2.0.1`)**: enabled by default on phones/tablets, disabled on PC/2in1, and auto-hides when a physical controller connects. Switch between Fixed Stick, Floating Stick, and 8-way D-Pad in the **Touch** tab, or enter the full-screen WYSIWYG layout editor to drag, resize, change opacity, or hide/show individual controls.
- **Fullscreen toggle on 2in1 / PC**: **`F11`** or **`Alt + Enter`** (phones and tablets are locked to landscape).
- **Quality**: **`75%` render scale** is the recommended default on tablets / 2in1; on a phone that runs hot or drops frames, switch to `50%` or cap the frame rate at `60 Hz` in the panel.

---

## Clean-Room Compliance Statement

This repository's **source code** (MIT) **contains no** Team Cherry game assets, audio, original DLLs, Unity proprietary binaries, or Huawei signing private keys. You must own a genuine Steam / GOG Linux copy of *Silksong*, build it on your own PC, self-sign it, and install it on your personal device. The prebuilt unsigned test packages on the Releases page are likewise for personal study and real-device testing only (see the disclaimer above).

👉 **Want to build it yourself? Start with the step-by-step guide (Chinese)**: [**`docs/BEGINNER_GUIDE_ZH.md`**](docs/BEGINNER_GUIDE_ZH.md)

---

## Key Features & Real-Device Results

- **All HarmonyOS 7 form factors (`phone` / `tablet` / `2in1`)**:
  - Phone and tablet force landscape (`auto_rotation_landscape`) to avoid aspect-ratio issues caused by portrait initialization;
  - 2in1 / PC supports free window resizing, `F11` / `Alt+Enter` fullscreen toggle, edge-to-edge widescreen / 3:2 with no black bars, and `120Hz` HGM high refresh;
  - No engine splash screen, no watermark, with a **toggleable & customizable Virtual Touch Gamepad** (default ON on phones/tablets, OFF on PC/2in1, auto-hides on physical gamepad connection), alongside full physical gamepad and keyboard/mouse support.
- **Complete audio/video & interaction**:
  - **Virtual Touch Gamepad (ArkUI + C++ Virtual Gamepad Device)**: reuses the native gamepad pipeline with `TapLatch`/`TriggerClick` patches so the game renders native gamepad prompts; pure gamepad labels (`A/B/X/Y/LB/RB/LT/RT/SEL/STR` + optional `D-Pad/Right Stick/L3/R3`), Fixed/Floating Stick & 8-way D-Pad modes, unified multi-touch pointer lock, blank-area passthrough, haptic vibration feedback, and a full-screen WYSIWYG per-button layout editor persisted in `touch-layout.json`;
  - Native HarmonyOS `GameControllerKit` gamepad support (hot-plug, dual sticks, triggers, `LB+RB+Start` to open the menu; *note: HarmonyOS 7's public SDK does not yet expose gamepad vibration*);
  - Native external keyboard/mouse support, Chinese IME popup suppression, no stuck keys on `Alt+Tab`, automatic cursor hiding in game;
  - `OHAudio` audio bridge + `AVCodecKit` cutscene decoding (opening cinematic, Bell Beast travel, and story cutscenes all play normally);
  - "Quit Game" in the main menu exits the process cleanly.
- **UnityFS LZ4 lossless size compression (saves ~13 GB)**:
  - Unity's native chunked `LZ4` compression is enabled by default (**zero quality loss**); all 7 packages total only **`~3.18 GiB`** (down from `9.33 GiB`), cutting on-device usage from `~19.9 GB` to **`~7 GB`**;
  - Optional `--astc-block 5x5 / 6x6` modes for further size reduction on small-storage phones.
- **In-game control panel (`F10` / `LB+RB+Start` / top `⚙` button or 3-finger tap)**:
  - **Display & performance**: live switching of `50% / 75% / 100%` render scale, full frame-rate cap tiers (`Off / 30 / 60 / 90 / 120 / 144 Hz`, auto-matched to device max refresh rate), VSync (wired to Vulkan `presentMode`), windowed/fullscreen, widescreen adaptation, and real-time FPS HUD — with full 2-way sync to the in-game Video Menu;
  - **System Logs & About (`v2.0.2`)**: one-tap device/asset diagnostics, temp download cache cleanup, level-filtered live runtime log viewer with copy & `.log` export, plus version and clean-room open-source attribution;
  - **Touch controls & layout editor**: master toggle, auto-hide on physical gamepad, Fixed/Floating Stick & 8-way D-Pad selector, optional button toggles, global opacity/scale/deadzone sliders, haptic toggle, and full-screen WYSIWYG per-button layout editor;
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
| **Incremental rebuild of single HAP after Mod changes** | `python builder/build.py --skip-bundles --skip-asset-packs --unsigned` | ~1 min |
| **C++ shim or ArkTS (launcher / control panel) changes only** | `python scripts/build_hap.py && python scripts/deploy_hdc.py --clear-log` | ~15 s |
| **Local HTTP Range asset server for testing** | `python scripts/serve_assets.py` (with `hdc rport tcp:8765 tcp:8765`) | realtime |
| **Extreme slimming build (`ASTC 6x6 + LZ4`)** | `python builder/build.py --astc-block 6x6 --rebalance-packs --unsigned` | texture transcode only |
| **Official game minor update (dirty packs only)** | `python builder/build.py --fetch-depot --steam-qr --unsigned --release-tag <Tag>` | fast incremental |
| **Live device logs** | `python scripts/capture_hilog.py` | realtime |

---

## Documentation

| Document | Contents |
| :--- | :--- |
| [**`docs/BEGINNER_GUIDE_ZH.md`**](docs/BEGINNER_GUIDE_ZH.md) | Zero-knowledge Chinese beginner guide (setup, QR download, auto-signing, build & install, saves & mods) |
| [**`docs/MODS_AND_UPDATES.md`**](docs/MODS_AND_UPDATES.md) | BepInEx `.dll` static weaving, hot-loaded asset mods, size reduction & dual-copy analysis, game update guide |
| [**`docs/PROGRESS.md`**](docs/PROGRESS.md) | Phase 0–6 development log, on-device stress tests and troubleshooting notes — the project's single milestone & measurement archive |
| [**`docs/ADR-001-runtime-strategy.md`**](docs/ADR-001-runtime-strategy.md) | Route-B (stock Unity 6 Android ARM64 + Bionic/JNI/Vulkan compatibility layer) architecture decision record |
| [**`docs/upstream-analysis.md`**](docs/upstream-analysis.md) | Dissection of the upstream `SilksongAndroid` project: patch inventory, `il2cpp` & compiler flags, byte-level asset rewrite rules |
| [**`mods/README.md`**](mods/README.md) | How to use the three local mod slots under `mods/` (`bepinex` / `csharp` / `assets`) |

> `docs/` also holds three pieces of measured evidence (`game-inventory.json`, `route-b-symbol-scan.json`, `maleoon-probe-report.json`) referenced by `ADR-001` and `PROGRESS.md`; two of them can be regenerated by `builder/inspect_game.py` and `builder/scan_unity_symbols.py`.

---

## Acknowledgements

- Thanks to the upstream open-source project [`jakobkhansen/SilksongAndroid`](https://github.com/jakobkhansen/SilksongAndroid) (MIT) for the Clean-Room porting approach, static patches, and the `bepinex-shim` / `mod-weaver` toolchain.
- Thanks to Team Cherry for creating *Hollow Knight: Silksong*. Please support the official release.
