#!/usr/bin/env python3
"""
Local HTTP Asset Pack Server with HTTP Range (206 Partial Content) support.

Use this during local HarmonyOS development so your device can download
`dist/release/assets_pack_*.zip` over LAN Wi-Fi or USB (`hdc rport`) without
uploading to AtomGit/GitHub first.
"""

from __future__ import annotations

import argparse
import os
import re
import socket
from http import HTTPStatus
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_DIR = REPO_ROOT / "dist" / "release"
RANGE_RE = re.compile(r"^bytes=(\d*)-(\d*)$")


class RangeHTTPRequestHandler(SimpleHTTPRequestHandler):
    """SimpleHTTPRequestHandler extended with RFC 7233 single-range resume support."""

    def send_head(self):
        path = self.translate_path(self.path)
        if os.path.isdir(path):
            return super().send_head()
        if not os.path.isfile(path):
            self.send_error(HTTPStatus.NOT_FOUND, "File not found")
            return None

        f = open(path, "rb")
        try:
            fs = os.fstat(f.fileno())
            total = fs.st_size
            ctype = self.guess_type(path)
            range_hdr = self.headers.get("Range")

            if range_hdr:
                m = RANGE_RE.match(range_hdr.strip())
                if not m:
                    f.close()
                    self.send_error(HTTPStatus.REQUESTED_RANGE_NOT_SATISFIABLE, "Invalid Range header")
                    return None
                start_s, end_s = m.group(1), m.group(2)
                if start_s == "" and end_s == "":
                    f.close()
                    self.send_error(HTTPStatus.REQUESTED_RANGE_NOT_SATISFIABLE, "Empty Range")
                    return None
                if start_s == "":
                    length = int(end_s)
                    start = max(0, total - length)
                    end = total - 1
                else:
                    start = int(start_s)
                    end = int(end_s) if end_s else total - 1
                if start >= total or end < start:
                    f.close()
                    self.send_response(HTTPStatus.REQUESTED_RANGE_NOT_SATISFIABLE)
                    self.send_header("Content-Range", f"bytes */{total}")
                    self.end_headers()
                    return None
                end = min(end, total - 1)
                content_len = end - start + 1
                self.send_response(HTTPStatus.PARTIAL_CONTENT)
                self.send_header("Content-Type", ctype)
                self.send_header("Accept-Ranges", "bytes")
                self.send_header("Content-Range", f"bytes {start}-{end}/{total}")
                self.send_header("Content-Length", str(content_len))
                self.send_header("Last-Modified", self.date_time_string(fs.st_mtime))
                self.end_headers()
                self._range_start = start
                self._range_len = content_len
                return f

            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", ctype)
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("Content-Length", str(total))
            self.send_header("Last-Modified", self.date_time_string(fs.st_mtime))
            self.end_headers()
            self._range_start = 0
            self._range_len = total
            return f
        except Exception:
            f.close()
            raise

    def copyfile(self, source, outputfile):
        start = getattr(self, "_range_start", 0)
        remaining = getattr(self, "_range_len", None)
        if start:
            source.seek(start)
        buf_size = 256 * 1024
        while remaining is None or remaining > 0:
            to_read = buf_size if remaining is None else min(buf_size, remaining)
            chunk = source.read(to_read)
            if not chunk:
                break
            outputfile.write(chunk)
            if remaining is not None:
                remaining -= len(chunk)


def detect_lan_ips() -> list[str]:
    ips: list[str] = []
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("8.8.8.8", 80))
        primary = s.getsockname()[0]
        s.close()
        if primary and not primary.startswith("127."):
            ips.append(primary)
    except Exception:
        pass
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            ip = info[4][0]
            if ip and not ip.startswith("127.") and ip not in ips:
                ips.append(ip)
    except Exception:
        pass
    return ips


def main() -> int:
    parser = argparse.ArgumentParser(description="Serve dist/release/ asset packs over HTTP with Range resume support.")
    parser.add_argument("--dir", type=Path, default=DEFAULT_DIR, help=f"Directory to serve (default: {DEFAULT_DIR})")
    parser.add_argument("--host", default="0.0.0.0", help="Bind address (default: 0.0.0.0)")
    parser.add_argument("--port", type=int, default=8765, help="Port to listen on (default: 8765)")
    args = parser.parse_args()

    serve_dir = args.dir.resolve()
    if not serve_dir.is_dir():
        raise FileNotFoundError(f"Asset release directory not found: {serve_dir}")

    handler = lambda *h_args, **h_kwargs: RangeHTTPRequestHandler(*h_args, directory=str(serve_dir), **h_kwargs)
    server = ThreadingHTTPServer((args.host, args.port), handler)

    print(f"[serve_assets] Serving {serve_dir} on {args.host}:{args.port}")
    for ip in detect_lan_ips():
        print(f"  LAN URL (paste into Launcher Custom URL): http://{ip}:{args.port}")
    print(f"  USB Reverse Tunnel Tip: hdc rport tcp:{args.port} tcp:{args.port}")
    print(f"    -> Then paste into Launcher Custom URL: http://127.0.0.1:{args.port}")
    print("[serve_assets] Press Ctrl+C to stop.")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\n[serve_assets] Stopped.")
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
