#!/usr/bin/env python3
"""
Phase 0A+ Environment & MatePad Edge (hdc) Readiness Checker.

Pure Python 3 (stdlib only, Windows PowerShell & cross-platform friendly).
Checks:
  - Python 3.10+
  - .NET 8+ SDK
  - Git
  - DevEco Studio, Hvigor (hvigorw.bat / hvigorw), OpenHarmony SDK / NDK
    (clang++, aarch64-*-linux-ohos-clang++, llvm-readelf, llvm-nm, sysroot)
  - hdc & connected MatePad Edge device status (model, OS/API, ABI, free space)
  - Optional Phase 0B paths from local `.env`
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import re
import shutil
import subprocess
import sys
from pathlib import Path
from typing import Any


REPO_ROOT = Path(__file__).resolve().parent.parent


def load_dotenv(env_path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    if not env_path.is_file():
        return values
    for raw in env_path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        k = k.strip()
        v = v.strip()
        if len(v) >= 2 and v[0] == v[-1] and v[0] in ("'", '"'):
            v = v[1:-1]
        if k:
            values[k] = v
    return values


def get_cfg(env_file: dict[str, str], key: str) -> str:
    return os.environ.get(key) or env_file.get(key, "")


def run_cmd(
    cmd: list[str],
    timeout: int = 15,
    env: dict[str, str] | None = None,
) -> tuple[int, str, str]:
    try:
        proc = subprocess.run(
            cmd,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
            env=env,
        )
        return proc.returncode, proc.stdout.strip(), proc.stderr.strip()
    except FileNotFoundError:
        return 127, "", "file not found"
    except subprocess.TimeoutExpired:
        return 124, "", f"timed out after {timeout}s"
    except OSError as exc:
        return 1, "", str(exc)


def discover_deveco_studio(env_file: dict[str, str]) -> Path | None:
    candidates: list[Path] = []

    explicit = get_cfg(env_file, "DEVECO_STUDIO_HOME")
    if explicit:
        candidates.append(Path(explicit))

    # DevEco Studio installer on Windows often sets env var `DevEco Studio` -> `<root>\bin;`
    deveco_bin_env = os.environ.get("DevEco Studio", "")
    for part in deveco_bin_env.split(os.pathsep):
        part = part.strip()
        if not part:
            continue
        p = Path(part)
        candidates.append(p.parent if p.name.lower() == "bin" else p)

    sdk_explicit = get_cfg(env_file, "DEVECO_SDK_HOME")
    if sdk_explicit:
        p = Path(sdk_explicit)
        if p.name.lower() == "sdk":
            candidates.append(p.parent)

    if platform.system() == "Windows":
        candidates.extend(
            [
                Path(r"C:\Program Files\Huawei\DevEco Studio"),
                Path(r"D:\Program Files\Huawei\DevEco Studio"),
                Path(r"C:\DevEco Studio"),
                Path(r"D:\DevEco Studio"),
            ]
        )
    elif platform.system() == "Darwin":
        candidates.append(Path("/Applications/DevEco-Studio.app/Contents"))
    else:
        candidates.extend(
            [
                Path("/opt/deveco-studio"),
                Path.home() / "deveco-studio",
            ]
        )

    for c in candidates:
        if c.is_dir() and ((c / "sdk").is_dir() or (c / "tools").is_dir() or (c / "bin").is_dir()):
            return c
    return None


def discover_ohos_sdk(studio: Path | None, env_file: dict[str, str]) -> Path | None:
    candidates: list[Path] = []
    for key in ("OHOS_SDK_HOME", "DEVECO_SDK_HOME"):
        val = get_cfg(env_file, key)
        if val:
            p = Path(val)
            candidates.extend(
                [
                    p,
                    p / "default" / "openharmony",
                    p / "openharmony",
                ]
            )
    if studio:
        candidates.extend(
            [
                studio / "sdk" / "default" / "openharmony",
                studio / "sdk" / "openharmony",
            ]
        )
    local_app_data = os.environ.get("LOCALAPPDATA")
    if local_app_data:
        base = Path(local_app_data) / "Huawei" / "Sdk"
        candidates.extend(
            [
                base / "default" / "openharmony",
                base / "openharmony",
            ]
        )

    for c in candidates:
        if (c / "native").is_dir() or (c / "toolchains").is_dir():
            return c
    return None


def find_executable(names: list[str], extra_dirs: list[Path]) -> Path | None:
    for d in extra_dirs:
        if not d.is_dir():
            continue
        for name in names:
            p = d / name
            if p.is_file():
                return p
    for name in names:
        hit = shutil.which(name)
        if hit:
            return Path(hit)
    return None


def check_python() -> dict[str, Any]:
    ver = sys.version_info
    ok = (ver.major, ver.minor) >= (3, 10)
    return {
        "ok": ok,
        "version": f"{ver.major}.{ver.minor}.{ver.micro}",
        "path": sys.executable,
        "requirement": ">= 3.10",
    }


def check_dotnet(env_file: dict[str, str]) -> dict[str, Any]:
    extra: list[Path] = []
    dotnet_root = get_cfg(env_file, "DOTNET_ROOT")
    if dotnet_root:
        extra.append(Path(dotnet_root))
    exe = find_executable(["dotnet.exe", "dotnet"], extra)
    if not exe:
        return {"ok": False, "error": "dotnet not found in PATH or DOTNET_ROOT"}
    rc, out, err = run_cmd([str(exe), "--list-sdks"])
    sdks = [line.strip() for line in out.splitlines() if line.strip()]
    majors: list[int] = []
    for line in sdks:
        m = re.match(r"^(\d+)\.", line)
        if m:
            majors.append(int(m.group(1)))
    has_net8_plus = any(m >= 8 for m in majors)
    has_exact_8 = 8 in majors
    rc_v, v_out, _ = run_cmd([str(exe), "--version"])
    return {
        "ok": rc == 0 and has_net8_plus,
        "path": str(exe),
        "default_version": v_out if rc_v == 0 else "",
        "sdks": sdks,
        "has_net8_exact": has_exact_8,
        "note": (
            ""
            if has_exact_8
            else "Using .NET 9/10+ SDK (can build net8.0/net10.0 tools; install .NET 8 runtime if a net8.0 CLI refuses to roll forward)"
        )
        if has_net8_plus
        else (err or "Requires .NET 8+ SDK"),
    }


def check_git() -> dict[str, Any]:
    exe = find_executable(["git.exe", "git"], [])
    if not exe:
        return {"ok": False, "error": "git not found"}
    rc, out, err = run_cmd([str(exe), "--version"])
    return {"ok": rc == 0, "path": str(exe), "version": out or err}


def check_deveco_and_ndk(env_file: dict[str, str]) -> dict[str, Any]:
    studio = discover_deveco_studio(env_file)
    ohos_sdk = discover_ohos_sdk(studio, env_file)

    studio_version = ""
    if studio and (studio / "product-info.json").is_file():
        try:
            info = json.loads((studio / "product-info.json").read_text(encoding="utf-8"))
            studio_version = f"{info.get('name', 'DevEco Studio')} {info.get('version', '')}".strip()
        except Exception:
            studio_version = ""

    hvigor_dirs: list[Path] = []
    if studio:
        hvigor_dirs.append(studio / "tools" / "hvigor" / "bin")
    hvigor = find_executable(
        ["hvigorw.bat", "hvigorw"] if platform.system() == "Windows" else ["hvigorw", "hvigorw.bat"],
        hvigor_dirs,
    )

    node_dirs: list[Path] = []
    if studio:
        node_dirs.append(studio / "tools" / "node")
    node = find_executable(["node.exe", "node"], node_dirs)

    sdk_meta: dict[str, Any] = {}
    if ohos_sdk:
        pkg_json = ohos_sdk / "native" / "oh-uni-package.json"
        if pkg_json.is_file():
            try:
                sdk_meta = json.loads(pkg_json.read_text(encoding="utf-8"))
            except Exception:
                sdk_meta = {}

    llvm_bin_dirs: list[Path] = []
    if ohos_sdk:
        llvm_bin_dirs.append(ohos_sdk / "native" / "llvm" / "bin")

    clangxx = find_executable(["clang++.exe", "clang++"], llvm_bin_dirs)
    ohos_wrapper = find_executable(
        [
            "aarch64-unknown-linux-ohos-clang++.exe",
            "aarch64-unknown-linux-ohos-clang++",
            "aarch64-linux-ohos-clang++.exe",
            "aarch64-linux-ohos-clang++",
        ],
        llvm_bin_dirs,
    )
    readelf = find_executable(["llvm-readelf.exe", "llvm-readelf"], llvm_bin_dirs)
    llvm_nm = find_executable(["llvm-nm.exe", "llvm-nm"], llvm_bin_dirs)
    sysroot = (ohos_sdk / "native" / "sysroot") if ohos_sdk else None
    sysroot_ok = bool(sysroot and sysroot.is_dir())

    clang_version = ""
    if clangxx:
        rc, out, _ = run_cmd([str(clangxx), "--version"])
        if rc == 0 and out:
            clang_version = out.splitlines()[0]

    toolchains_dirs: list[Path] = []
    if ohos_sdk:
        toolchains_dirs.append(ohos_sdk / "toolchains")
    hdc = find_executable(["hdc.exe", "hdc"], toolchains_dirs)

    ok = all([ohos_sdk is not None, hvigor is not None, clangxx is not None, sysroot_ok, hdc is not None])
    return {
        "ok": ok,
        "studio_dir": str(studio) if studio else None,
        "studio_version": studio_version,
        "ohos_sdk_dir": str(ohos_sdk) if ohos_sdk else None,
        "sdk_api_version": sdk_meta.get("apiVersion"),
        "sdk_platform_version": sdk_meta.get("platformVersion"),
        "sdk_version": sdk_meta.get("version"),
        "hvigorw": str(hvigor) if hvigor else None,
        "node": str(node) if node else None,
        "clangxx": str(clangxx) if clangxx else None,
        "clangxx_version": clang_version,
        "ohos_clang_wrapper": str(ohos_wrapper) if ohos_wrapper else None,
        "llvm_readelf": str(readelf) if readelf else None,
        "llvm_nm": str(llvm_nm) if llvm_nm else None,
        "sysroot": str(sysroot) if sysroot_ok else None,
        "hdc": str(hdc) if hdc else None,
    }


def query_hdc_device(hdc_exe: str, target: str) -> dict[str, Any]:
    def shell(cmd: str) -> str:
        rc, out, _ = run_cmd([hdc_exe, "-t", target, "shell", cmd], timeout=10)
        return out.strip() if rc == 0 else ""

    model = shell("param get const.product.model")
    market_name = shell("param get const.product.name")
    api_ver = shell("param get const.ohos.apiversion")
    os_full = shell("param get const.ohos.fullname")
    sw_ver = shell("param get const.product.software.version")
    abi_list = shell("param get const.product.cpu.abilist")
    hardware = shell("param get const.product.hardwareversion")
    arch = shell("uname -m")
    df_data = shell("df -h /data")

    free_space = ""
    df_lines = [l.strip() for l in df_data.splitlines() if l.strip()]
    if len(df_lines) >= 2:
        cols = df_lines[-1].split()
        if len(cols) >= 5:
            free_space = f"total {cols[1]}, used {cols[2]}, avail {cols[3]} ({cols[4]})"
        else:
            free_space = df_lines[-1]

    return {
        "target_id": target,
        "model": model,
        "product_name": market_name,
        "api_version": api_ver,
        "os_fullname": os_full,
        "software_version": sw_ver,
        "arch": arch,
        "abi_list": abi_list,
        "hardware": hardware,
        "data_storage": free_space,
    }


def check_hdc_devices(hdc_path: str | None) -> dict[str, Any]:
    if not hdc_path:
        return {"ok": False, "hdc_version": "", "targets": [], "error": "hdc executable not found"}

    rc_v, v_out, v_err = run_cmd([hdc_path, "-v"], timeout=10)
    rc_t, t_out, t_err = run_cmd([hdc_path, "list", "targets"], timeout=10)

    targets: list[str] = []
    if rc_t == 0:
        for line in t_out.splitlines():
            s = line.strip()
            if not s or s.lower() == "[empty]" or s.lower().startswith("[fail]"):
                continue
            targets.append(s)

    devices = [query_hdc_device(hdc_path, t) for t in targets]
    return {
        "ok": rc_t == 0,
        "connected": len(devices) > 0,
        "hdc_version": v_out or v_err,
        "targets": devices,
        "raw_output": t_out if not devices else "",
        "error": t_err if rc_t != 0 else "",
    }


def check_phase0b_env(env_file: dict[str, str]) -> dict[str, Any]:
    keys = [
        "SILKSONG_LINUX_DIR",
        "UNITY6_EDITOR_DIR",
        "ANDROID_NDK_HOME",
        "TUANJIE_EDITOR_DIR",
    ]
    result: dict[str, Any] = {}
    for k in keys:
        val = get_cfg(env_file, k)
        exists = bool(val and Path(val).exists())
        result[k] = {"configured": bool(val), "exists": exists, "value": val}
    return result


def check_extra_tools_and_local_files(env_file: dict[str, str]) -> dict[str, Any]:
    astc_dir = REPO_ROOT / "build" / "tools" / "astcenc"
    astc_exe = None
    if astc_dir.is_dir():
        for name in ("astcenc-avx2.exe", "astcenc-sse4.1.exe", "astcenc.exe", "astcenc-avx2", "astcenc"):
            hits = list(astc_dir.rglob(name))
            if hits:
                astc_exe = str(hits[0])
                break
    dd_exe = get_cfg(env_file, "DEPOT_DOWNLOADER_EXE") or None
    if not dd_exe:
        for cand in (
            REPO_ROOT / ".cache" / "DepotDownloader" / "DepotDownloader.exe",
            REPO_ROOT / ".cache" / "DepotDownloader" / "DepotDownloader",
        ):
            if cand.is_file():
                dd_exe = str(cand)
                break
        if not dd_exe:
            dd_exe = shutil.which("DepotDownloader") or shutil.which("DepotDownloader.exe")
    signing_file = REPO_ROOT / "ohos-shell" / "signing.local.json5"
    icon_file = Path(get_cfg(env_file, "APP_ICON_PATH")) if get_cfg(env_file, "APP_ICON_PATH") else (REPO_ROOT / "ohos-shell" / "icon.local.png")
    return {
        "astcenc": {"ok": bool(astc_exe), "value": astc_exe or ""},
        "depot_downloader": {"ok": bool(dd_exe), "value": dd_exe or ""},
        "signing_local": {"ok": signing_file.is_file(), "value": str(signing_file)},
        "icon_local": {"ok": icon_file.is_file(), "value": str(icon_file)},
    }


def print_human_report(report: dict[str, Any]) -> None:
    def badge(ok: bool, pending: bool = False) -> str:
        if pending:
            return "[PENDING]"
        return "[OK]     " if ok else "[FAIL]   "

    print("=" * 72)
    print("Hollow Knight: Silksong HarmonyOS 7 — Environment Check (Phase 0A)")
    print("=" * 72)
    print(f"Host OS      : {report['host']['platform']} ({report['host']['machine']})")
    print(f"Repo Root    : {report['host']['repo_root']}")
    print(f"Local .env   : {'present' if report['host']['dotenv_present'] else 'not created yet (see .env.example)'}")
    print("-" * 72)

    py = report["python"]
    print(f"{badge(py['ok'])} Python       : {py['version']} ({py['path']})")

    dn = report["dotnet"]
    if dn["ok"]:
        print(f"{badge(True)} .NET SDK     : {dn['default_version']} | installed: {', '.join(dn['sdks'])}")
        if dn.get("note"):
            print(f"           Note         : {dn['note']}")
    else:
        print(f"{badge(False)} .NET SDK     : {dn.get('error') or dn.get('note')}")

    gt = report["git"]
    print(f"{badge(gt['ok'])} Git          : {gt.get('version') or gt.get('error')}")

    de = report["deveco_ndk"]
    print(f"{badge(de['ok'])} DevEco / NDK : {de.get('studio_version') or de.get('studio_dir') or 'NOT FOUND'}")
    print(f"           OHOS SDK     : {de.get('ohos_sdk_dir') or 'NOT FOUND'}")
    if de.get("sdk_api_version"):
        print(
            f"           SDK Version  : API {de['sdk_api_version']} "
            f"(platform {de.get('sdk_platform_version')}, build {de.get('sdk_version')})"
        )
    print(f"           hvigorw      : {de.get('hvigorw') or 'NOT FOUND'}")
    print(f"           clang++      : {de.get('clangxx') or 'NOT FOUND'}")
    if de.get("clangxx_version"):
        print(f"           LLVM Info    : {de['clangxx_version']}")
    print(f"           OHOS Wrapper : {de.get('ohos_clang_wrapper') or 'NOT FOUND (use clang++ --target=aarch64-linux-ohos)'}")
    print(f"           readelf / nm : {de.get('llvm_readelf') or 'MISSING'} | {de.get('llvm_nm') or 'MISSING'}")
    print(f"           NDK sysroot  : {de.get('sysroot') or 'NOT FOUND'}")
    print(f"           hdc          : {de.get('hdc') or 'NOT FOUND'}")

    print("-" * 72)
    hdc = report["hdc_devices"]
    if not hdc["ok"]:
        print(f"{badge(False)} hdc Channel  : {hdc.get('error') or 'hdc execution failed'}")
    elif not hdc["connected"]:
        print(f"[WARN]    hdc Channel  : {hdc.get('hdc_version')} — no device connected ({hdc.get('raw_output') or 'Empty'})")
        print("           Action       : Connect MatePad Edge via USB / wireless debugging and authorize USB debugging.")
    else:
        print(f"{badge(True)} hdc Channel  : {hdc.get('hdc_version')} — {len(hdc['targets'])} target(s) connected")
        for dev in hdc["targets"]:
            print(f"           Target ID    : {dev['target_id']}")
            print(f"           Device       : {dev['product_name']} ({dev['model']}) | HW: {dev['hardware']}")
            print(f"           OS / API     : API {dev['api_version']} | {dev['os_fullname']} | {dev['software_version']}")
            print(f"           Arch / ABI   : {dev['arch']} | {dev['abi_list']}")
            print(f"           /data Space  : {dev['data_storage']}")

    print("-" * 72)
    print("Phase 0B Optional Paths (not required for Gate 0A):")
    for k, info in report["phase0b_paths"].items():
        if info["configured"] and info["exists"]:
            print(f"{badge(True)} {k:20s}: {info['value']}")
        elif info["configured"]:
            print(f"{badge(False)} {k:20s}: PATH NOT FOUND -> {info['value']}")
        else:
            print(f"{badge(False, pending=True)} {k:20s}: (unset)")

    print("-" * 72)
    print("Build Tools & Local Overrides (Clean-Room gitignored):")
    ext = report["extra_tools"]
    print(f"{badge(ext['astcenc']['ok'])} astcenc          : {ext['astcenc']['value'] or 'missing (run `python builder/setup_tools.py --astcenc`)'}")
    print(f"{badge(ext['depot_downloader']['ok'], pending=not ext['depot_downloader']['ok'])} DepotDownloader  : {ext['depot_downloader']['value'] or 'optional (run `python builder/setup_tools.py --depot-downloader`)'}")
    print(f"{badge(ext['signing_local']['ok'])} signing.local    : {ext['signing_local']['value'] if ext['signing_local']['ok'] else 'MISSING (configure DevEco auto-signing -> ohos-shell/signing.local.json5)'}")
    print(f"{badge(ext['icon_local']['ok'], pending=not ext['icon_local']['ok'])} icon.local.png   : {ext['icon_local']['value'] if ext['icon_local']['ok'] else 'optional placeholder (drop HD PNG to ohos-shell/icon.local.png)'}")

    print("=" * 72)
    host_ready = report["summary"]["phase0a_host_ready"]
    dev_ready = report["summary"]["device_connected"]
    print(f"Summary: Phase 0A Host Toolchain = {'READY' if host_ready else 'NOT READY'} | MatePad Edge hdc = {'CONNECTED' if dev_ready else 'NOT CONNECTED'}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify Windows/HarmonyOS 7 toolchain and MatePad Edge hdc connectivity.")
    parser.add_argument("--json", action="store_true", help="Emit machine-readable JSON output.")
    parser.add_argument(
        "--strict-device",
        action="store_true",
        help="Return non-zero exit code if no MatePad Edge / HarmonyOS device is connected via hdc.",
    )
    args = parser.parse_args()

    dotenv_path = REPO_ROOT / ".env"
    env_file = load_dotenv(dotenv_path)

    py_info = check_python()
    dotnet_info = check_dotnet(env_file)
    git_info = check_git()
    deveco_info = check_deveco_and_ndk(env_file)
    hdc_info = check_hdc_devices(deveco_info.get("hdc"))
    phase0b_info = check_phase0b_env(env_file)
    extra_tools_info = check_extra_tools_and_local_files(env_file)

    host_ready = all([py_info["ok"], dotnet_info["ok"], git_info["ok"], deveco_info["ok"]])
    device_connected = bool(hdc_info.get("connected"))

    report: dict[str, Any] = {
        "host": {
            "platform": platform.platform(),
            "machine": platform.machine(),
            "repo_root": str(REPO_ROOT),
            "dotenv_present": dotenv_path.is_file(),
        },
        "python": py_info,
        "dotnet": dotnet_info,
        "git": git_info,
        "deveco_ndk": deveco_info,
        "hdc_devices": hdc_info,
        "phase0b_paths": phase0b_info,
        "extra_tools": extra_tools_info,
        "summary": {
            "phase0a_host_ready": host_ready,
            "device_connected": device_connected,
        },
    }

    if args.json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
    else:
        print_human_report(report)

    if not host_ready:
        return 1
    if args.strict_device and not device_connected:
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
