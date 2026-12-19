#!/usr/bin/env python3
"""
MatePad Edge Performance, Memory & Thermal Benchmark Collector (Gate 4+).

Samples real device telemetry via `hdc`:
  - Process liveness (`pidof com.silksong.harmonyos`)
  - Exact rendered FPS from `Unity nativeRender frame=<N>` hilog timestamps
  - Memory breakdown (`hidumper --mem <pid>`: Total Pss, GL, Graph, native heap)
  - Battery temperature & level (`hidumper -s 3302 -a -i`)
  - Optional filtered hilog diagnostics (e.g. OHOSMedia, ShaderWarmup, errors)
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent
PKG = "com.silksong.harmonyos"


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


def resolve_hdc(env_file: dict[str, str]) -> Path:
    sdk = env_file.get("DEVECO_SDK_HOME") or os.environ.get("DEVECO_SDK_HOME") or r"C:\Program Files\Huawei\DevEco Studio\sdk"
    candidates = [
        Path(sdk) / "default" / "openharmony" / "toolchains" / "hdc.exe",
        Path(sdk) / "default" / "openharmony" / "toolchains" / "hdc",
    ]
    for c in candidates:
        if c.is_file():
            return c
    raise FileNotFoundError(f"hdc not found under {sdk}")


def run_hdc(hdc: Path, shell_cmd: str, target_id: str = "") -> str:
    cmd = [str(hdc)]
    if target_id:
        cmd.extend(["-t", target_id])
    cmd.extend(["shell", shell_cmd])
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=20)
    return proc.stdout


def parse_mem(mem_out: str) -> dict[str, int]:
    res: dict[str, int] = {}
    patterns = {
        "total_pss_kb": r"^\s*Total\s+(\d+)\s+",
        "gl_kb": r"^\s*GL\s+(\d+)\s+",
        "graph_kb": r"^\s*Graph\s+(\d+)\s+",
        "native_heap_kb": r"^\s*native heap\s+(\d+)\s+",
        "anon_other_kb": r"^\s*AnonPage other\s+(\d+)\s+",
    }
    for line in mem_out.splitlines():
        for key, pat in patterns.items():
            if key not in res:
                m = re.match(pat, line)
                if m:
                    res[key] = int(m.group(1))
    return res


def parse_battery(bat_out: str) -> dict[str, float]:
    res: dict[str, float] = {}
    for line in bat_out.splitlines():
        m_t = re.search(r"temperature:\s*(-?\d+)", line)
        if m_t:
            res["temp_c"] = int(m_t.group(1)) / 10.0
        m_c = re.search(r"capacity:\s*(\d+)", line)
        if m_c:
            res["battery_pct"] = float(m_c.group(1))
    return res


FRAME_RE = re.compile(r"(\d{2})-(\d{2})\s+(\d{2}):(\d{2}):(\d{2})\.(\d{3}).*Unity nativeRender frame=(\d+)")


def parse_latest_frames(hilog_out: str) -> list[tuple[float, int]]:
    frames: list[tuple[float, int]] = []
    for line in hilog_out.splitlines():
        m = FRAME_RE.search(line)
        if not m:
            continue
        hh, mm, ss, ms = int(m.group(3)), int(m.group(4)), int(m.group(5)), int(m.group(6))
        t_sec = hh * 3600 + mm * 60 + ss + ms / 1000.0
        frames.append((t_sec, int(m.group(7))))
    return frames


def main() -> int:
    parser = argparse.ArgumentParser(description="Collect MatePad Edge perf/mem/thermal samples.")
    parser.add_argument("--duration-sec", type=int, default=60)
    parser.add_argument("--interval-sec", type=int, default=15)
    parser.add_argument("--label", default="bench")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--hilog-grep", default="")
    parser.add_argument("--keep-alive-key", type=int, default=0, help="Optional OHOS keycode to tap gently each interval")
    args = parser.parse_args()

    env_file = load_dotenv(REPO_ROOT / ".env")
    hdc = resolve_hdc(env_file)
    target_id = env_file.get("HDC_TARGET_ID", "")

    samples: list[dict[str, Any]] = []
    captured_logs: list[str] = []
    seen_logs: set[str] = set()
    prev_frame: tuple[float, int] | None = None
    start_mono = time.monotonic()

    num_steps = max(1, (args.duration_sec // args.interval_sec) + 1)
    for step in range(num_steps):
        elapsed = time.monotonic() - start_mono
        pid_str = run_hdc(hdc, f"pidof {PKG}", target_id).strip()
        if not pid_str:
            print(f"[{args.label}] t={elapsed:5.1f}s PROCESS NOT RUNNING!", flush=True)
            samples.append({"t_sec": round(elapsed, 1), "alive": False})
            break
        pid = pid_str.split()[0]

        mem = parse_mem(run_hdc(hdc, f"hidumper --mem {pid}", target_id))
        bat = parse_battery(run_hdc(hdc, "hidumper -s 3302 -a -i", target_id))
        hl = run_hdc(hdc, f"hilog -x -P {pid} | tail -n 120", target_id)
        frames = parse_latest_frames(hl)

        fps: float | None = None
        latest_frame_num: int | None = None
        if frames:
            latest = frames[-1]
            latest_frame_num = latest[1]
            # Prefer recent window inside current hilog buffer (>=2 entries)
            if len(frames) >= 2:
                f0, f1 = frames[0], frames[-1]
                dt = f1[0] - f0[0]
                if dt < 0:
                    dt += 86400.0
                if dt > 0.5 and f1[1] > f0[1]:
                    fps = (f1[1] - f0[1]) / dt
            if fps is None and prev_frame is not None:
                dt = latest[0] - prev_frame[0]
                if dt < 0:
                    dt += 86400.0
                if dt > 0.5 and latest[1] > prev_frame[1]:
                    fps = (latest[1] - prev_frame[1]) / dt
            prev_frame = latest

        if args.hilog_grep:
            rx = re.compile(args.hilog_grep)
            extra_hl = run_hdc(hdc, f"hilog -x -P {pid}", target_id)
            for line in extra_hl.splitlines():
                if rx.search(line) and line not in seen_logs:
                    seen_logs.add(line)
                    captured_logs.append(line)

        rec: dict[str, Any] = {
            "t_sec": round(elapsed, 1),
            "alive": True,
            "pid": int(pid),
            "frame": latest_frame_num,
            "fps": round(fps, 1) if fps is not None else None,
            **mem,
            **bat,
        }
        samples.append(rec)
        print(
            f"[{args.label}] t={rec['t_sec']:5.1f}s pid={pid} frame={latest_frame_num} "
            f"fps={rec['fps']} pss={mem.get('total_pss_kb', 0)/1024:.1f}MB "
            f"gl={mem.get('gl_kb', 0)/1024:.1f}MB temp={bat.get('temp_c', -1):.1f}C "
            f"bat={bat.get('battery_pct', -1):.0f}%",
            flush=True,
        )

        if step + 1 < num_steps:
            if args.keep_alive_key > 0:
                run_hdc(hdc, f"uinput -K -d {args.keep_alive_key} -u {args.keep_alive_key}", target_id)
            next_target = start_mono + (step + 1) * args.interval_sec
            sleep_s = max(0.2, next_target - time.monotonic())
            time.sleep(sleep_s)

    fps_vals = [s["fps"] for s in samples if s.get("fps") is not None]
    pss_vals = [s["total_pss_kb"] for s in samples if s.get("total_pss_kb") is not None]
    temp_vals = [s["temp_c"] for s in samples if s.get("temp_c") is not None]

    summary = {
        "label": args.label,
        "duration_sec": args.duration_sec,
        "sample_count": len(samples),
        "all_alive": all(s.get("alive", False) for s in samples),
        "fps_min": round(min(fps_vals), 1) if fps_vals else None,
        "fps_avg": round(sum(fps_vals) / len(fps_vals), 1) if fps_vals else None,
        "fps_max": round(max(fps_vals), 1) if fps_vals else None,
        "pss_start_kb": pss_vals[0] if pss_vals else None,
        "pss_peak_kb": max(pss_vals) if pss_vals else None,
        "pss_end_kb": pss_vals[-1] if pss_vals else None,
        "temp_start_c": temp_vals[0] if temp_vals else None,
        "temp_peak_c": max(temp_vals) if temp_vals else None,
        "temp_end_c": temp_vals[-1] if temp_vals else None,
        "samples": samples,
        "captured_logs": captured_logs,
    }
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(summary, indent=2, ensure_ascii=False), encoding="utf-8")
    print(f"[{args.label}] SUMMARY: {json.dumps({k: v for k, v in summary.items() if k not in ('samples', 'captured_logs')}, ensure_ascii=False)}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
