#!/usr/bin/env python3
"""
Real-time & Snapshot HarmonyOS `hilog` Capture CLI (Phase 1+ Task 1.2).

Filters by Silksong / Unity / IL2CPP / Vulkan / BionicShim / OHOSBridge /
AndroidJNI / Crash tags and saves logs into gitignored `logs/`.
"""

from __future__ import annotations

import argparse
import datetime
import os
import platform
import re
import shutil
import subprocess
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parent.parent
LOGS_DIR = REPO_ROOT / "logs"
DEFAULT_TAGS = [
    "Unity",
    "IL2CPP",
    "Vulkan",
    "BionicShim",
    "OHOSBridge",
    "AndroidJNI",
    "SilksongProbe",
    "Silksong",
    "C02D11",
    "JsError",
    "CPP_CRASH",
]


def load_dotenv(env_path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    if not env_path.is_file():
        return values
    for raw in env_path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        values[k.strip()] = v.strip().strip("'\"")
    return values


def find_hdc(env_file: dict[str, str]) -> Path:
    exe_name = "hdc.exe" if platform.system() == "Windows" else "hdc"
    ohos_sdk = env_file.get("OHOS_SDK_HOME") or os.environ.get("OHOS_SDK_HOME")
    studio = env_file.get("DEVECO_STUDIO_HOME") or os.environ.get("DEVECO_STUDIO_HOME") or r"C:\Program Files\Huawei\DevEco Studio"
    candidates = []
    if ohos_sdk:
        candidates.append(Path(ohos_sdk) / "toolchains" / exe_name)
    candidates.append(Path(studio) / "sdk" / "default" / "openharmony" / "toolchains" / exe_name)
    for c in candidates:
        if c.is_file():
            return c
    hit = shutil.which(exe_name)
    if hit:
        return Path(hit)
    raise FileNotFoundError("hdc executable not found")


def resolve_target(hdc: Path, explicit: str | None, env_file: dict[str, str]) -> str | None:
    if explicit:
        return explicit
    env_t = os.environ.get("HDC_TARGET_ID") or env_file.get("HDC_TARGET_ID")
    if env_t:
        return env_t
    out = subprocess.check_output([str(hdc), "list", "targets"], text=True, encoding="utf-8", errors="replace")
    targets = [l.strip() for l in out.splitlines() if l.strip() and l.strip().lower() != "[empty]"]
    return targets[0] if targets else None


def resolve_pid(hdc: Path, target: str, bundle: str) -> str | None:
    proc = subprocess.run(
        [str(hdc), "-t", target, "shell", f"pidof {bundle}"],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if proc.returncode == 0 and proc.stdout.strip():
        return proc.stdout.strip().split()[0]
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description="Capture filtered HarmonyOS hilog for Silksong.")
    parser.add_argument("--bundle", default="com.silksong.harmonyos", help="Target bundle name for PID lookup")
    parser.add_argument("--target", help="Explicit hdc target ID")
    parser.add_argument("--dump", action="store_true", help="Dump existing hilog buffer (`hilog -x`) and exit")
    parser.add_argument("--clear", action="store_true", help="Clear device hilog buffer (`hilog -r`) before streaming")
    parser.add_argument("--seconds", type=int, default=0, help="Stop streaming after N seconds (0 = until Ctrl+C)")
    parser.add_argument("--out", type=Path, help="Output log file path (defaults to logs/hilog_<timestamp>.log)")
    parser.add_argument("--all-pid", action="store_true", help="Capture all lines from app PID without tag filtering")
    args = parser.parse_args()

    env_file = load_dotenv(REPO_ROOT / ".env")
    hdc = find_hdc(env_file)
    target = resolve_target(hdc, args.target, env_file)
    if not target:
        print("[capture_hilog] FAIL: No device connected.", file=sys.stderr)
        return 1

    LOGS_DIR.mkdir(parents=True, exist_ok=True)
    ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    out_path = args.out or (LOGS_DIR / f"hilog_{ts}.log")

    base = [str(hdc), "-t", target]
    if args.clear:
        subprocess.run([*base, "shell", "hilog", "-r"], capture_output=True)

    pid = resolve_pid(hdc, target, args.bundle)
    if pid:
        print(f"[capture_hilog] Target={target} | Bundle={args.bundle} | PID={pid} | Log={out_path}")
    else:
        print(f"[capture_hilog] Target={target} | Bundle={args.bundle} (PID not running yet) | Log={out_path}")

    tag_regex = re.compile(
        "|".join(re.escape(t) for t in DEFAULT_TAGS) + f"|{re.escape(args.bundle)}|FATAL|SIGSEGV|SIGABRT|dlopen",
        re.IGNORECASE,
    )

    hilog_args = ["hilog", "-x"] if args.dump else ["hilog"]
    if pid and args.all_pid:
        hilog_args.extend(["-P", pid])

    cmd = [*base, "shell", *hilog_args]
    proc = subprocess.Popen(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
        bufsize=1,
    )

    lines_written = 0
    try:
        with out_path.open("w", encoding="utf-8") as sink:
            assert proc.stdout is not None
            import time

            deadline = time.monotonic() + args.seconds if args.seconds > 0 else None
            for line in proc.stdout:
                if deadline is not None and time.monotonic() >= deadline:
                    break
                if args.all_pid or tag_regex.search(line) or (pid and f" {pid} " in line):
                    sys.stdout.write(line)
                    sys.stdout.flush()
                    sink.write(line)
                    sink.flush()
                    lines_written += 1
    except KeyboardInterrupt:
        pass
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()

    print(f"\n[capture_hilog] Saved {lines_written} line(s) to {out_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
