# ADR-001：运行时引擎路线、C++ ABI、纹理转码与资产分包架构决策

- **状态**：已裁决（待人类审阅确认后进入 Phase 1）
- **决策日期**：2026-12-18
- **对应阶段**：Phase 0B — 核心 Go/No-Go 门禁
- **实测证据来源**：
  - 游戏本体与资产全量扫描：[docs/game-inventory.json](game-inventory.json)
  - Unity 6 Android 符号表面积扫描：[docs/route-b-symbol-scan.json](route-b-symbol-scan.json)
  - MatePad Edge (`QXS-W00`, HarmonyOS 7 / API 26) 真机探针数据：[docs/maleoon-probe-report.json](maleoon-probe-report.json)

> **后续修正（本文为 Phase 0B 决策快照，最终实现以 [`PROGRESS.md`](PROGRESS.md) 为准）**：
> - **状态**：Phase 1–6 已全部完成并通过真机验收（MatePad Edge + Huawei Mate 60 Pro），文中的"待人类审阅确认后进入 Phase 1"已过时；
> - **资产聚合方式**：文中"首次启动 `filesDir/aa` 符号链接聚合"**未能落地**——HarmonyOS 沙箱禁止跨容器 `symlink`（`el2` → `el1`），最终改为 `libb.so` 内的 **O(1) VFS 哈希索引重定向**（`native-shim/bionic_compat/vfs_pack_redirect.c`），详见 `PROGRESS.md` Phase 2 排障记录；
> - **实际包体**：最终为 **1 个 `entry.hap`（约 259 MB）+ 6 个资产 `.hsp`**（而非预估的 4~6 个）；默认开启 UnityFS LZ4 后 7 包合计 `~3.18 GiB`（未压缩时 6 个 HSP 约 `9.08 GiB`）。

---

## 1. 核心裁决总览（Executive Summary）

| 决策维度 | 最终落地结论 | 决定性实测依据 |
| :--- | :--- | :--- |
| **引擎运行时路线** | **锁定路线 B**（原版 Unity `6000.0.61f1` Android ARM64 `libunity.so` + HarmonyOS `patchelf` / Bionic / JNI 兼容层）；**跳过并淘汰路线 A** | ① 用户确认跳过路线 A（杜绝水印风险与 Unity 6 → 2022.3 资产降级成本）；② 游戏精确版本 `6000.0.61f1` 与原版 Unity 6 100% 对齐；③ MatePad Edge 真机已实测通过 HarmonyOS 7 签名校验与 `ld-musl` 重定位，**26.9 MB 真实 `libunity.so` 4 ms 内 `dlopen(RTLD_NOW)` 成功且 `JNI_OnLoad` 可定位**。 |
| **`libil2cpp.so` 编译 C++ ABI** | **Android NDK 工具链编译 + 统一走 `libb.so`**（与 `libunity.so` 保持 100% Bionic / `std::__ndk1` ABI 一致） | Unity 预编译静态库 `baselib.a` 强依赖 Android NDK `std::__ndk1::this_thread::sleep_for`、`__errno`、`__gnu_strerror_r`；真机已验证 Android NDK ARM64（静态 `libc++`）经 `patchelf_relink.py` 重定向至 `libb.so` 后可在 HarmonyOS 7 正常执行（`smoke_rc=42`）。 |
| **纹理离线转码策略** | **必须执行离线 BCn → ASTC 转码**（推荐默认 **`ASTC_4x4`** 保真或可选 **`ASTC_6x6`** 省显存/包体） | MatePad Edge **Maleoon 916B**（Vulkan `1.2.309`）实测 **`textureCompressionBC = false`** 且 **`BC7_UNORM / BC7_SRGB` 采样支持均为 `0`（完全不支持）**，而 **`textureCompressionASTC_LDR = true`**（4x4/6x6/8x8 全支持且含线性过滤）、`maxImageDimension2D = 8192`。游戏内含 **1,048 张 BC7 纹理（4,045.11 MB，最大 `8192×8192`）**，不转码必然触发粉红/黑屏或 CPU 软解爆内存。 |
| **资产打包与部署策略** | **启用多 HSP 分包兜底**（主 `entry.hap` ~350 MB + 约 4~6 个资产 `HSP` 每包 ≤ 1.8 GiB，单条 `hdc install` 安装 + 首次启动 `filesDir/aa` 符号链接聚合；开发期热更仅重装 `entry.hap`） | 实测 `StreamingAssets/aa`（2,226 个 `.bundle`）总计 **9.101 GiB**（预计单 `.hap` 约 **9.47 GiB**），**超过 ZIP32 4 GiB 硬上限 2.37 倍**；同时实测 `context.filesDir` 为 `/data/storage/el2/base/haps/entry/files`（39 字节），拼接 `/aa` 仅 **42 字节 ≤ 56 字节**，完美满足 `catalog.bin` 56 字节原地路径改写约束。 |

---

## 2. 详细实测依据与工程决策推导

### 2.1 运行时路线：路线 B 真机可加载性已被证实

1. **游戏与引擎精确对齐**（`docs/game-inventory.json`）：
   - Linux 正版 Depot `1030303` 头部版本为 **`6000.0.61f1`**（format 22, target 24），`Unity.InputSystem.dll` 为 **`1.14.2.0`**；
   - 全部 **237 / 237** 个着色器均包含单块 Vulkan SPIR-V 切片（`15:GLCore+18:Vulkan`，`multi_chunk=0`，`no_vulkan=0`），无需着色器反编译/重编译。
2. **极窄的符号表面积**（`docs/route-b-symbol-scan.json`）：
   - `libunity.so`（25.68 MB）仅有 **428** 个动态未定义符号，其中 HarmonyOS sysroot 按名缺失仅 **118** 个：
     - **13 个** Bionic 专有 libc 符号（`__errno`, `__sF`, `__gnu_strerror_r`, `__assert2`, `__FD_ISSET_chk`, `__FD_SET_chk`, `__register_atfork`, `__system_property_{find,get,read}`, `android_set_abort_message`, `strtoll_l`, `strtoull_l`）；
     - **4 个** `liblog.so` 符号（`__android_log_*` → `OH_LOG_Print`）；
     - **33 个** `libandroid.so` 符号（`ANativeWindow_*` 7 个、`AChoreographer_*` 3 个、`ALooper_*` 8 个、`ASensor*` 15 个 + `AHardwareBuffer_*` 2 个）；
     - **67 个** `libmediandk.so` 符号（视频解码与相机桩）；
     - **1 个** TLS 弱钩子（`_ZTH15gDeferredAction`）。
   - `libvulkan.so`、`libaaudio.so`、`libOpenSLES.so` 均不在 `DT_NEEDED` 中，而是由 `libunity.so` 通过 **`dlopen()` 动态加载**，这使 Phase 1/3 可以通过拦截 `dlopen` 优雅接管 Vulkan WSI 与 OHAudio 音频后端。
3. **HarmonyOS 7 代码签名与 `ld-musl` 重定位实测通过**（`docs/maleoon-probe-report.json`）：
   - 使用纯 Python 工具 [builder/patchelf_relink.py](../builder/patchelf_relink.py) 在不移动任何 ELF 段表与 16 KB `LOAD` 对齐的前提下，将 `DT_NEEDED` 原地重定向并清除 `DT_VERNEED`/`DT_VERSYM`：
     - `libmain.so`：`[liblog, libm, libdl, libc]` → **`[libb.so]`**
     - `libunity.so`：`[libandroid, liblog, libz, libEGL, libmediandk, libm, libdl, libc]` → **`[libohand.so, libb.so, libz.so, libEGL.so]`**
   - 经 DevEco Studio 自动调试签名打入 `entry-default-signed.hap/libs/arm64-v8a/` 安装至 MatePad Edge（HarmonyOS 7 / API 26）后实测 `hilog`：
     - `dlopen(libb.so)` ✅、`dlopen(libohand.so)` ✅
     - `dlopen(libandroid_smoke.so)` ✅ 并成功执行跨 ABI 函数 `android_smoke_run()`，返回 **`rc=42`**、输出 `AndroidNDK_ARM64_OK|errno=2|sdk=33|sqrt=12.0`、`__android_log_print` 直出 `hilog`
     - `dlopen(libmain.so)` ✅（`JNI_OnLoad=FOUND`）
     - **`dlopen(libunity.so)` ✅（4 ms 完成重定位，`JNI_OnLoad=FOUND`，零崩溃、零签名拦截）**

> **Phase 1 重点工程提醒（Bionic ↔ musl ABI 结构体差异）**：  
> Phase 0B 探针证实了**加载与重定位闭环**；在 Phase 1 真正调用 `JNI_OnLoad` 与运行 Unity 主循环前，`native-shim/bionic_compat/bionic_libc_shim.c` 必须补齐 **ABI 结构布局不同的高危函数封装**，包括：`pthread_mutex_*` / `pthread_cond_*` / `pthread_rwlock_*` / `sem_*`、`FILE*`（翻译 `&__sF[0..2]` 至 musl `stdin`/`stdout`/`stderr`）、`sigaction`/`sigset_t`、`stat`/`fstat`/`lstat`/`statfs`/`readdir`、`dlopen`/`dlsym` 拦截，以及极简 `JavaVM`/`JNIEnv` 宿主（`android_jni_host.cpp`）。

---

### 2.2 `libil2cpp.so` 编译策略：Android NDK + 静态 `libc++` + `libb.so`

- **实测依据**：`baselib.a`（Unity 预编译 ARM64 静态库）包含对 Android NDK `std::__ndk1::this_thread::sleep_for`、`__errno`、`__gnu_strerror_r` 的未定义引用。若改用 OHOS NDK（`std::__h`）链接会直接产生 C++ 符号不匹配与 `libc` 结构体混用崩溃。
- **决策**：
  1. `builder/build_il2cpp.py` 使用 `ANDROID_NDK_HOME`（`--target=aarch64-linux-android33 -stdlib=libc++ --unwindlib=none`）+ 静态 `-lc++_static -lc++abi` + `baselib.a` 交叉编译 `libil2cpp.so`（完全复用上游 5 阶段编译宏与 SHA-256 增量 `.o` 缓存）；
  2. 产出 `libil2cpp.so` 经 `builder/patchelf_relink.py` 重定向 `DT_NEEDED` 至 `libb.so`；
  3. 最终与 `libunity.so`、`libmain.so`、`libb.so`、`libohand.so` 一同打包进 `entry.hap/libs/arm64-v8a/` 完成鸿蒙签名。

---

### 2.3 MatePad Edge Maleoon 916B GPU 实测与纹理转码裁决

MatePad Edge（`QXS-W00`）真机实测结果：

| 探针项目 | 实测值 | 对移植的影响 |
| :--- | :--- | :--- |
| GPU 型号与驱动 | **Maleoon 916B** (`0x19e5:0x10010000`) | 华为自研架构 |
| Vulkan API 版本 | **`1.2.309`** | 完全满足 Unity 6 Vulkan 后端要求 |
| `maxImageDimension2D` | **`8192`** | 恰好覆盖游戏最大 **`8192×8192`** 图集，**无需缩小贴图分辨率** |
| `VK_OHOS_surface` 能力 | OK，`maxExtent = 4096×4096`，`minImageCount = 3` | 完整支持 MatePad Edge 3K（3120×2080）原生渲染 |
| `VkPresentModeKHR` | **`MAILBOX`, `FIFO`** | **原生支持 `MAILBOX`**，可实现低延迟无撕裂 120Hz 呈帧 |
| `textureCompressionBC` | **`FALSE`** | **关键限制！** |
| `BC7_UNORM` / `BC7_SRGB` | **`sampled=FALSE` (`flags=0x0`)** | **游戏 1,048 张 BC7 纹理（4,045.11 MB）无法被硬件采样！** |
| `BC1` / `BC3 (DXT5)` | `sampled=TRUE` (`flags=0x1d401`) | 虽有部分格式位，但因特性位 `textureCompressionBC=false`，Unity 不会对其启用硬件 BCn |
| **`textureCompressionASTC_LDR`** | **`TRUE`** (`ASTC_4x4/6x6/8x8` 全部 `sampled=TRUE, linear=TRUE`) | **首选目标压缩格式！** |
| `textureCompressionETC2` | `TRUE` (`ETC2_R8G8B8A8_UNORM` `sampled=TRUE`) | 备选兼容格式 |

**决策**：
- Phase 2 `builder/asset_pipeline/` **必须集成离线 BCn → ASTC 批量转码流水线**（将全部 1,048 张 BC7 + 116 张 DXT5 + 30 张 DXT1 + 3 张 DXT1Crunched 统一离线解码并经 `astcenc` 编码为 ASTC，同步重写 `Texture2D.m_TextureFormat` 与 `.resS`/内联图像数据）：
  - **默认质量档：`ASTC_4x4`（8 bpp，与 BC7 等体积、2D 手绘线条与透明通道近乎无损）**，且支持构建参数 `--astc-block 6x6`（3.56 bpp，可进一步将 4.05 GB BC7 纹理压缩至 **~1.80 GB**，显著降低包体与显存占用）；
  - 全部 1,744 张 `RGBA32`、21 张 `Alpha8`、5 张 `RGB24` 保持原格式零转码直通。

---

### 2.4 资产打包方案：多 HSP 分包兜底（解决 9.10 GiB 超 4 GB 上限）

- **实测体量**：
  - 核心玩家镜像（`globalgamemanagers` + `level0` + `resources.assets` + `global-metadata.dat` + `catalog.bin` 等）：**~28.86 MB**（打包为无压缩 `data.apk` 放入 `entry.hap/resfile/`）；
  - Addressables 资产树（`StreamingAssets/aa/StandaloneLinux64/`，2,226 个 `.bundle`）：**9.101 GiB**（即便采用 `ASTC_6x6` 仍约 **~6.8 GiB**，依然超过 ZIP32 4 GiB 上限）。
- **沙箱路径实测**：
  - 真机实测 `context.filesDir` = `/data/storage/el2/base/haps/entry/files`（**39 字节**），拼接 `/aa` 为 **42 字节 ≤ 56 字节**（`catalog.bin` 令牌预算）。
- **落地分包架构**：
  1. **主包 `entry.hap`（约 350~400 MB）**：包含 ArkUI 壳工程、所有签名原生库（`libs/arm64-v8a/*.so`）及核心 `data.apk`（`catalog.bin` 原地改写指向 `/data/storage/el2/base/haps/entry/files/aa`）。
  2. **资产分包 `assets_1.hsp` ~ `assets_N.hsp`（每包 ≤ 1.8 GiB，约 4~6 个 HSP）**：采用 `resfile` 无压缩存放分片后的 Addressables `.bundle`。
  3. **一步到位部署 + 秒级迭代**：
     - 首次安装：`hdc install -r entry.hap assets_1.hsp ... assets_N.hsp`（一步到位，零商用机外部存储权限摩擦）；
     - 启动聚合：`GameAbility` 首次启动扫描各资产 HSP 的 `resfile/` 目录，在 `filesDir/aa/StandaloneLinux64/` 下建立指向各分片 `.bundle` 的符号链接（零数据拷贝，毫秒级完成；若遇文件系统限制则回退至多路径解析）；
     - **开发期巨幅提速**：后续修改 C# 补丁或 C++ 兼容层时，仅需重新打包并 `hdc install -r entry.hap`（~350 MB，数秒完成），无需重装 9 GB 资产分包！

---

## 3. Gate 0B 结论与进入 Phase 1 准入条件

- **Go/No-Go 结论**：**GO（全绿通过）**——路线 B 在 MatePad Edge HarmonyOS 7 上的核心不确定性（代码签名、`ld-musl` 重定位、Vulkan 1.2 + `VK_OHOS_surface` + `MAILBOX`、Maleoon 纹理压缩支持、包体上限）已全部通过真机实测彻底消除。
- **下一步**：待人类审阅确认本 `ADR-001` 决策后，即刻进入 **Phase 1**（完善 `ohos-shell` 2in1/tablet 直启壳与 `scripts/build_hap.py`/`deploy_hdc.py`/`capture_hilog.py`，并构建 `bionic_compat` + `android_jni_host` 第一版运行时，在 MatePad Edge 上用 Unity 6 `libunity.so` 真正点亮 Vulkan 空场景渲染画面）。
