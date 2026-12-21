#!/usr/bin/env python3
"""RAV-160: Side-by-side X (x.com) performance benchmark: Ravel vs plain Ladybird (and optional Helium).

Standard library only. Runs every browser in a fresh throwaway HOME/XDG sandbox inside a private
headless Weston compositor (never touches the user's live desktop, Ravel profile, cgroups, or
sockets; never signs into X).

Two modes:
  1. `load`: zero-modification black-box comparison of unmodified Ravel (Automation OFF) vs plain
     Ladybird at the exact same engine pin (plus optional Helium). Measures:
       - visual first-paint, first-content, and visual-settled times (weston-screenshooter);
       - per-process CPU time (UI/shell, WebContent/ladybird-render, RequestServer/ladybird-net,
         ladybird-gpu, ladybird-image, total) from /proc/<pid>/stat;
       - network connections, per-host concurrency, bytes, and waits via a zero-MITM HTTP CONNECT
         proxy (no TLS interception).
     Supports `--ravel-preset` to toggle Ravel-only features one at a time (Step 2 isolation).

  2. `interactive`: drives signed-out X pages via DevTools (Firefox RDP for plain Ladybird, CDP
     for Helium; `ravel-shell` does not expose a DevTools port, so `interactive` refuses `ravel`)
     to measure:
       - PerformanceNavigationTiming, first-paint, first-contentful-paint, DOM settle;
       - PerformanceResourceTiming network waits (per-host count, duration, stalled/queue wait,
         slowest requests);
       - timeline scroll smoothness (rAF frame intervals: p50, p95, max, long frames >33/50/100ms);
       - interactive click latency (click to open a post, click "More"/expand, go back).
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import math
import os
import re
import shutil
import signal
import socket
import statistics
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
import zlib
from pathlib import Path

BENCH_DIR = Path(__file__).resolve().parent
REPO_ROOT = BENCH_DIR.parents[1]
sys.path.insert(0, str(BENCH_DIR))
import speedometer as sp  # noqa: E402

DEFAULT_PROFILE_URL = "https://x.com/LadybirdBrowser"
DEFAULT_POST_URL = "https://x.com/ladybirdbrowser/status/2124895696516202969"

CLK_TCK = os.sysconf("SC_CLK_TCK")


# --------------------------------------------------------------------------------------
# Minimal pure-Python PNG decoder (8-bit RGB/RGBA, weston-screenshooter writes colortype=2)
# --------------------------------------------------------------------------------------


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def decode_png_rgb_grid(path: Path, crop: tuple[int, int, int, int], step: int = 8) -> bytes:
    """Decode a PNG and sample every `step`-th pixel inside crop=(x0, y0, x1, y1).

    weston-screenshooter on headless GL writes vertically flipped PNGs, which does not affect
    pixel-diff or uniformity checks (crop is adjusted symmetrically or given in raw PNG coords).
    """
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    pos = 8
    w = h = bd = ct = 0
    idats = []
    while pos < len(data):
        length, ctype = struct.unpack(">I4s", data[pos : pos + 8])
        chunk = data[pos + 8 : pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            w, h, bd, ct = struct.unpack(">IIBB", chunk[:10])
        elif ctype == b"IDAT":
            idats.append(chunk)
        elif ctype == b"IEND":
            break
    if bd != 8 or ct not in (2, 6):
        raise ValueError(f"unsupported PNG bd={bd} ct={ct}")
    bpp = 3 if ct == 2 else 4
    stride = w * bpp
    raw = zlib.decompress(b"".join(idats))
    x0, y0, x1, y1 = crop
    x0 = max(0, min(w, x0))
    x1 = max(x0, min(w, x1))
    y0 = max(0, min(h, y0))
    y1 = max(y0, min(h, y1))

    prev = bytearray(stride)
    out = bytearray()
    row_stride = 1 + stride
    for y in range(y1):
        base = y * row_stride
        flt = raw[base]
        cur = bytearray(raw[base + 1 : base + 1 + stride])
        if flt == 1:
            for i in range(bpp, stride):
                cur[i] = (cur[i] + cur[i - bpp]) & 0xFF
        elif flt == 2:
            for i in range(stride):
                cur[i] = (cur[i] + prev[i]) & 0xFF
        elif flt == 3:
            for i in range(stride):
                left = cur[i - bpp] if i >= bpp else 0
                cur[i] = (cur[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif flt == 4:
            for i in range(stride):
                left = cur[i - bpp] if i >= bpp else 0
                up = prev[i]
                ul = prev[i - bpp] if i >= bpp else 0
                cur[i] = (cur[i] + _paeth(left, up, ul)) & 0xFF
        if y >= y0 and (y - y0) % step == 0:
            for x in range(x0, x1, step):
                o = x * bpp
                out.append(cur[o])
                out.append(cur[o + 1])
                out.append(cur[o + 2])
        prev = cur
    return bytes(out)


def grid_diff_fraction(a: bytes, b: bytes, tol: int = 8) -> float:
    if not a or len(a) != len(b):
        return 1.0
    n = len(a) // 3
    changed = 0
    for i in range(0, len(a), 3):
        if abs(a[i] - b[i]) > tol or abs(a[i + 1] - b[i + 1]) > tol or abs(a[i + 2] - b[i + 2]) > tol:
            changed += 1
    return changed / n if n else 0.0


def grid_non_bg_fraction(grid: bytes, tol: int = 12) -> float:
    """Fraction of sampled pixels that differ from the dominant (background) pixel color."""
    if not grid:
        return 0.0
    # Sample background from corners/edges (first 20 pixels)
    n = len(grid) // 3
    counts: dict[tuple[int, int, int], int] = {}
    for i in range(0, len(grid), 3):
        k = (grid[i] >> 3, grid[i + 1] >> 3, grid[i + 2] >> 3)
        counts[k] = counts.get(k, 0) + 1
    bg_bucket = max(counts, key=counts.get)
    bg = (bg_bucket[0] << 3, bg_bucket[1] << 3, bg_bucket[2] << 3)
    diff = 0
    for i in range(0, len(grid), 3):
        if abs(grid[i] - bg[0]) > tol or abs(grid[i + 1] - bg[1]) > tol or abs(grid[i + 2] - bg[2]) > tol:
            diff += 1
    return diff / n if n else 0.0


# --------------------------------------------------------------------------------------
# Zero-MITM HTTP CONNECT proxy for measuring exact TCP/TLS connection waits & bytes
# --------------------------------------------------------------------------------------


class ConnectProxy:
    def __init__(self) -> None:
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.port = self.sock.getsockname()[1]
        self.sock.listen(128)
        self.t0 = time.monotonic()
        self.lock = threading.Lock()
        self.running = True
        self.active = 0
        self.max_concurrent = 0
        self.records: list[dict] = []
        self._thread = threading.Thread(target=self._accept_loop, daemon=True)
        self._thread.start()

    def reset_t0(self, t0: float) -> None:
        with self.lock:
            self.t0 = t0
            self.records.clear()
            self.max_concurrent = 0

    def _accept_loop(self) -> None:
        self.sock.settimeout(0.5)
        while self.running:
            try:
                client, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            threading.Thread(target=self._handle, args=(client,), daemon=True).start()

    def _handle(self, client: socket.socket) -> None:
        rec: dict | None = None
        remote: socket.socket | None = None
        try:
            client.settimeout(15)
            header = b""
            while b"\r\n\r\n" not in header and len(header) < 16384:
                chunk = client.recv(4096)
                if not chunk:
                    return
                header += chunk
            first = header.split(b"\r\n", 1)[0].decode("latin1", errors="replace")
            parts = first.split()
            if len(parts) < 2 or parts[0].upper() != "CONNECT":
                client.sendall(b"HTTP/1.1 405 Method Not Allowed\r\n\r\n")
                return
            hostport = parts[1]
            host, port_s = hostport.rsplit(":", 1)
            t_req = time.monotonic()
            with self.lock:
                self.active += 1
                if self.active > self.max_concurrent:
                    self.max_concurrent = self.active
                rec = {
                    "host": host,
                    "port": int(port_s),
                    "start_ms": round((t_req - self.t0) * 1000.0, 1),
                    "connect_ms": None,
                    "first_rx_ms": None,
                    "last_rx_ms": None,
                    "end_ms": None,
                    "bytes_tx": 0,
                    "bytes_rx": 0,
                    "error": None,
                }
                self.records.append(rec)
            remote = socket.create_connection((host, int(port_s)), timeout=15)
            rec["connect_ms"] = round((time.monotonic() - t_req) * 1000.0, 1)
            client.sendall(b"HTTP/1.1 200 Connection Established\r\n\r\n")
            client.settimeout(None)
            remote.settimeout(None)

            def pump_tx() -> None:
                try:
                    while True:
                        d = client.recv(32768)
                        if not d:
                            break
                        remote.sendall(d)
                        rec["bytes_tx"] += len(d)
                except OSError:
                    pass
                try:
                    remote.shutdown(socket.SHUT_WR)
                except OSError:
                    pass

            def pump_rx() -> None:
                try:
                    while True:
                        d = remote.recv(32768)
                        if not d:
                            break
                        now_ms = round((time.monotonic() - self.t0) * 1000.0, 1)
                        if rec["first_rx_ms"] is None:
                            rec["first_rx_ms"] = now_ms
                        rec["last_rx_ms"] = now_ms
                        client.sendall(d)
                        rec["bytes_rx"] += len(d)
                except OSError:
                    pass
                try:
                    client.shutdown(socket.SHUT_WR)
                except OSError:
                    pass

            t1 = threading.Thread(target=pump_tx, daemon=True)
            t2 = threading.Thread(target=pump_rx, daemon=True)
            t1.start()
            t2.start()
            t1.join()
            t2.join()
        except Exception as exc:
            if rec is not None:
                rec["error"] = str(exc)
        finally:
            if rec is not None:
                rec["end_ms"] = round((time.monotonic() - self.t0) * 1000.0, 1)
                with self.lock:
                    self.active = max(0, self.active - 1)
            for s in (remote, client):
                if s is not None:
                    try:
                        s.close()
                    except OSError:
                        pass

    def summary(self) -> dict:
        with self.lock:
            recs = list(self.records)
            max_conc = self.max_concurrent
        by_host: dict[str, dict] = {}
        for r in recs:
            h = r["host"]
            e = by_host.setdefault(h, {"conns": 0, "bytes_rx": 0, "bytes_tx": 0, "connect_ms": []})
            e["conns"] += 1
            e["bytes_rx"] += r["bytes_rx"]
            e["bytes_tx"] += r["bytes_tx"]
            if r["connect_ms"] is not None:
                e["connect_ms"].append(r["connect_ms"])
        host_summary = {
            h: {
                "conns": v["conns"],
                "bytes_rx": v["bytes_rx"],
                "median_connect_ms": round(statistics.median(v["connect_ms"]), 1) if v["connect_ms"] else None,
            }
            for h, v in sorted(by_host.items(), key=lambda kv: -kv[1]["bytes_rx"])
        }
        starts = [r["start_ms"] for r in recs if r["start_ms"] is not None]
        lasts = [r["last_rx_ms"] for r in recs if r["last_rx_ms"] is not None]
        connects = [r["connect_ms"] for r in recs if r["connect_ms"] is not None]
        return {
            "total_conns": len(recs),
            "max_concurrent": max_conc,
            "total_bytes_rx": sum(r["bytes_rx"] for r in recs),
            "total_bytes_tx": sum(r["bytes_tx"] for r in recs),
            "first_connect_ms": min(starts) if starts else None,
            "last_rx_ms": max(lasts) if lasts else None,
            "median_tcp_connect_ms": round(statistics.median(connects), 1) if connects else None,
            "by_host": host_summary,
        }

    def close(self) -> None:
        self.running = False
        try:
            self.sock.close()
        except OSError:
            pass


# --------------------------------------------------------------------------------------
# Per-process CPU sampler (/proc/<pid>/stat across entire process tree)
# --------------------------------------------------------------------------------------


def classify_comm(comm: str, browser: str, cmdline: str = "") -> str:
    c = comm.lstrip(".")
    cl = cmdline
    if c.startswith("ladybird-rend") or "ladybird-render" in cl or c == "WebContent":
        return "webcontent"
    if c.startswith("ladybird-net") or "ladybird-net" in cl or c == "RequestServer":
        return "requestserver"
    if c.startswith("ladybird-gpu") or "ladybird-gpu" in cl or c == "Compositor":
        return "gpu"
    if c.startswith("ladybird-imag") or "ladybird-image" in cl or c == "ImageDecoder":
        return "image"
    if c.startswith(("ladybird-audi", "ladybird-medi", "ladybird-vide")) or any(
        x in cl for x in ("ladybird-audio", "ladybird-media", "ladybird-video")
    ):
        return "media"
    if c.startswith(("ravel-shell", "ladybird-hub")) or c == "ladybird" or "ravel-shell" in cl:
        return "shell_ui"
    if browser == "helium":
        if "--type=renderer" in cl:
            return "webcontent"
        if "--type=gpu-process" in cl:
            return "gpu"
        if "network.mojom.NetworkService" in cl:
            return "requestserver"
        return "shell_ui"
    return "other"


class ProcessCpuTracker:
    def __init__(self, root_pid: int, browser: str) -> None:
        self.root_pid = root_pid
        self.browser = browser
        self.seen: dict[int, tuple[str, float, float]] = {}  # pid -> (role, user_ms, sys_ms)

    def sample(self) -> None:
        children: dict[int, list[int]] = {}
        stats: dict[int, tuple[int, str, float, float]] = {}
        for entry in os.scandir("/proc"):
            if not entry.name.isdigit():
                continue
            pid = int(entry.name)
            try:
                raw = Path(f"/proc/{pid}/stat").read_text()
            except OSError:
                continue
            lp = raw.find("(")
            rp = raw.rfind(")")
            if lp < 0 or rp <= lp:
                continue
            comm = raw[lp + 1 : rp]
            fields = raw[rp + 2 :].split()
            if len(fields) < 13:
                continue
            ppid = int(fields[1])
            utime_ms = int(fields[11]) * 1000.0 / CLK_TCK
            stime_ms = int(fields[12]) * 1000.0 / CLK_TCK
            stats[pid] = (ppid, comm, utime_ms, stime_ms)
            children.setdefault(ppid, []).append(pid)

        # Also catch same-pgid processes (e.g. helpers reparented inside session)
        try:
            root_pgid = os.getpgid(self.root_pid)
        except OSError:
            root_pgid = -1

        tree = set()
        stack = [self.root_pid]
        while stack:
            p = stack.pop()
            if p in tree:
                continue
            tree.add(p)
            stack.extend(children.get(p, []))
        if root_pgid > 0:
            for pid in stats:
                try:
                    if os.getpgid(pid) == root_pgid:
                        tree.add(pid)
                except OSError:
                    pass

        for pid in tree:
            if pid not in stats:
                continue
            _, comm, u_ms, s_ms = stats[pid]
            try:
                cmdline = Path(f"/proc/{pid}/cmdline").read_bytes().decode("latin1", errors="replace")
            except OSError:
                cmdline = ""
            role = classify_comm(comm, self.browser, cmdline)
            prev = self.seen.get(pid)
            if prev is None or (u_ms + s_ms) >= (prev[1] + prev[2]):
                self.seen[pid] = (role, u_ms, s_ms)

    def summary(self) -> dict:
        by_role: dict[str, float] = {}
        for role, u_ms, s_ms in self.seen.values():
            by_role[role] = by_role.get(role, 0.0) + u_ms + s_ms
        rounded = {k: round(v, 1) for k, v in sorted(by_role.items())}
        rounded["total"] = round(sum(by_role.values()), 1)
        return rounded


# --------------------------------------------------------------------------------------
# Ravel Step-2 feature toggle presets (written to throwaway XDG_CONFIG_HOME/ravel/config.toml)
# --------------------------------------------------------------------------------------

RAVEL_PRESETS: dict[str, dict] = {
    "default": {"toml": "", "no_session": True},
    "no-blocker": {
        "toml": "[privacy]\nblock_ads_and_trackers = false\nhide_cookie_popups = false\n",
        "no_session": True,
    },
    "no-boosts": {"toml": "[boosts]\nenabled = false\n", "no_session": True},
    "no-media": {"toml": "[media]\nmini_player = false\nauto_pip = false\n", "no_session": True},
    "no-autofill": {
        "toml": "[credentials]\nenabled = false\ninline_popup = false\n",
        "no_session": True,
    },
    "no-vim": {"toml": "[vim]\nenabled = false\n", "no_session": True},
    "no-glass": {"toml": '[window]\nglass = "off"\n', "no_session": True},
    "no-sleep": {"toml": "[performance]\nsleep_enabled = false\n", "no_session": True},
    "automation-on": {"toml": "[automation]\nenabled = true\n", "no_session": True},
    "same-viewport-light": {
        "toml": '[theme]\nmode = "light"\n[sidebar]\ncollapsed = true\n',
        "no_session": True,
    },
    "same-viewport-light-no-blocker": {
        "toml": '[theme]\nmode = "light"\n[sidebar]\ncollapsed = true\n[privacy]\nblock_ads_and_trackers = false\nhide_cookie_popups = false\n',
        "no_session": True,
    },
    "persistent-session": {"toml": "", "no_session": False},
}


# --------------------------------------------------------------------------------------
# Weston + Sandbox runner
# --------------------------------------------------------------------------------------


def resolve_binaries(args) -> dict[str, dict]:
    out: dict[str, dict] = {}
    if "ravel" in args.browsers:
        rbin = args.ravel_bin
        if not rbin:
            p = sp.run_text(["nix", "eval", "--raw", f"{REPO_ROOT}#ravel.outPath"])
            if p and Path(p, "bin", "ravel-shell").exists():
                rbin = str(Path(p, "bin", "ravel-shell"))
            else:
                raise SystemExit("Pass --ravel-bin PATH (or build .#ravel first)")
        out["ravel"] = {"binary": rbin, "launch_env": {}}
    if "ladybird" in args.browsers:
        if args.ladybird_bin:
            out["ladybird"] = {"binary": args.ladybird_bin, "launch_env": {}}
        else:
            eng = args.ladybird_engine or sp.run_text(
                ["nix", "eval", "--raw", f"{REPO_ROOT}#ladybird-engine.outPath"]
            )
            if not eng or not Path(eng).exists():
                raise SystemExit("Pass --ladybird-engine or --ladybird-bin")
            sp.CACHE_DIR.mkdir(parents=True, exist_ok=True)
            shim_bin, shim_env, _ = sp.ladybird_prefix_shim(Path(eng))
            out["ladybird"] = {"binary": str(shim_bin), "launch_env": shim_env, "engine": eng}
    if "helium" in args.browsers:
        hbin = args.helium_bin or shutil.which("helium")
        if not hbin:
            raise SystemExit("helium not found on PATH; pass --helium-bin")
        out["helium"] = {"binary": hbin, "launch_env": {}}
    return out


def start_weston(weston_bin: Path, sandbox: Path, env: dict, renderer: str, window: tuple[int, int]) -> tuple[subprocess.Popen, str]:
    sock = f"wayland-xbench-{os.getpid()}"
    w, h = window
    wlog = sandbox / "weston.log"
    proc = subprocess.Popen(
        [
            str(weston_bin),
            "--backend=headless",
            f"--renderer={renderer}",
            f"--width={w}",
            f"--height={h}",
            "--shell=kiosk",
            f"--socket={sock}",
            "--idle-time=0",
            "--debug",
            f"--log={wlog}",
        ],
        env=env,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.STDOUT,
        start_new_session=True,
    )
    deadline = time.monotonic() + 20
    while not (sandbox / "run" / sock).exists():
        if proc.poll() is not None or time.monotonic() > deadline:
            raise RuntimeError("weston failed to start: " + (wlog.read_text(errors="replace") if wlog.exists() else ""))
        time.sleep(0.05)
    time.sleep(0.25)
    return proc, sock


def make_sandbox(prefix: str) -> tuple[Path, dict[str, str]]:
    sb = Path(tempfile.mkdtemp(prefix=prefix, dir="/tmp"))
    for d in ("home", "config", "data", "state", "cache", "run", "tmp", "shots"):
        (sb / d).mkdir()
    os.chmod(sb / "run", 0o700)
    env = {
        k: v
        for k, v in os.environ.items()
        if k in ("PATH", "LANG", "TZ", "XDG_DATA_DIRS", "LIBVA_DRIVERS_PATH") or k.startswith("LC_")
    }
    env.update(
        HOME=str(sb / "home"),
        XDG_CONFIG_HOME=str(sb / "config"),
        XDG_DATA_HOME=str(sb / "data"),
        XDG_STATE_HOME=str(sb / "state"),
        XDG_CACHE_HOME=str(sb / "cache"),
        XDG_RUNTIME_DIR=str(sb / "run"),
        TMPDIR=str(sb / "tmp"),
    )
    return sb, env


def build_cmd_and_env(
    browser: str,
    binfo: dict,
    url: str,
    sb: Path,
    base_env: dict,
    sock: str | None,
    window: tuple[int, int],
    ravel_preset: str = "default",
    devtools_port: int | None = None,
    proxy_port: int | None = None,
) -> tuple[list[str], dict[str, str]]:
    env = dict(base_env)
    for k, v in binfo.get("launch_env", {}).items():
        env[k] = v + (":" + env[k] if env.get(k) and k.endswith(("PATH", "DIRS")) else "")
    if sock:
        env.update(WAYLAND_DISPLAY=sock, QT_QPA_PLATFORM="wayland", XDG_SESSION_TYPE="wayland")
    else:
        env.update(QT_QPA_PLATFORM="offscreen")
    if proxy_port:
        purl = f"http://127.0.0.1:{proxy_port}"
        env["HTTPS_PROXY"] = purl
        env["https_proxy"] = purl
        env["HTTP_PROXY"] = purl
        env["http_proxy"] = purl

    w, h = window
    exe = binfo["binary"]
    if browser == "ravel":
        preset = RAVEL_PRESETS[ravel_preset]
        if preset["toml"]:
            (sb / "config" / "ravel").mkdir(parents=True, exist_ok=True)
            (sb / "config" / "ravel" / "config.toml").write_text(preset["toml"])
        if preset["no_session"]:
            env["RAVEL_NO_SESSION"] = "1"
        cmd = [exe, url]
        return cmd, env
    if browser == "ladybird":
        prof = sb / "ladybird-profile"
        (prof / "config").mkdir(parents=True, exist_ok=True)
        (prof / "config" / "Settings.json").write_text(json.dumps({"firstRunComplete": True}) + "\n")
        cmd = [exe, "--profile-path", str(prof)]
        if devtools_port:
            cmd.append(f"--devtools={devtools_port}")
        cmd.append(url)
        return cmd, env
    if browser == "helium":
        prof = sb / "helium-profile"
        (prof / "Default").mkdir(parents=True, exist_ok=True)
        (prof / "Default" / "Preferences").write_text(
            json.dumps(
                {
                    "helium": {"completed_onboarding": True},
                    "extensions": {
                        "settings": {sp.HELIUM_UBLOCK_ID: {"disable_reasons": [sp.DISABLE_USER_ACTION]}}
                    },
                }
            )
            + "\n"
        )
        cmd = [
            exe,
            f"--user-data-dir={prof}",
            "--no-first-run",
            "--no-default-browser-check",
            "--disable-sync",
            "--disable-background-networking",
            "--disable-component-update",
            "--password-store=basic",
            f"--window-size={w},{h}",
            "--disable-extensions",
            "--ozone-platform=wayland" if sock else "--headless=new",
        ]
        if proxy_port:
            cmd.append(f"--proxy-server=http://127.0.0.1:{proxy_port}")
        if devtools_port:
            cmd.append(f"--remote-debugging-port={devtools_port}")
        cmd.append(url)
        return cmd, env
    raise ValueError(browser)


def kill_tree(procs: list[subprocess.Popen | None]) -> None:
    for p in procs:
        if p is not None:
            try:
                os.killpg(p.pid, signal.SIGTERM)
            except OSError:
                pass
    time.sleep(0.4)
    for p in procs:
        if p is not None:
            try:
                os.killpg(p.pid, signal.SIGKILL)
            except OSError:
                pass


# --------------------------------------------------------------------------------------
# Mode 1: Black-box Load + CPU + Network benchmark
# --------------------------------------------------------------------------------------


def run_load_once(
    browser: str,
    binfo: dict,
    url: str,
    weston_bin: Path,
    shooter_bin: Path,
    renderer: str,
    window: tuple[int, int],
    max_wait_s: float,
    settle_quiet_s: float,
    ravel_preset: str,
    cpus: str | None,
    use_proxy: bool,
    keep_sandbox: bool,
) -> dict:
    sb, env = make_sandbox(f"rav160-load-{browser}-")
    proxy = ConnectProxy() if use_proxy else None
    weston = proc = None
    try:
        weston, sock = start_weston(weston_bin, sb, env, renderer, window)
        cmd, benv = build_cmd_and_env(
            browser,
            binfo,
            url,
            sb,
            env,
            sock,
            window,
            ravel_preset=ravel_preset,
            proxy_port=proxy.port if proxy else None,
        )
        if cpus:
            cmd = ["taskset", "-c", cpus] + cmd

        w, h = window
        # Crop strictly to the web content viewport (ignore sidebar/toolbar chrome).
        if browser == "ravel" and "same-viewport" not in ravel_preset:
            crop = (320, 40, w - 20, h - 40)
        elif browser == "ladybird":
            crop = (20, 90, w - 20, h - 90)
        else:
            crop = (20, 40, w - 20, h - 40)

        shot_env = dict(env, WAYLAND_DISPLAY=sock)
        logf = open(sb / "browser.log", "wb")
        t0 = time.monotonic()
        if proxy:
            proxy.reset_t0(t0)
        proc = subprocess.Popen(
            cmd,
            env=benv,
            stdin=subprocess.DEVNULL,
            stdout=logf,
            stderr=subprocess.STDOUT,
            start_new_session=True,
            cwd=sb / "home",
        )
        cpu = ProcessCpuTracker(proc.pid, browser)

        first_paint_ms: float | None = None
        first_content_ms: float | None = None
        last_change_ms: float | None = None
        baseline_grid: bytes | None = None
        prev_grid: bytes | None = None
        frames = 0
        shot_dir = sb / "shots"

        while True:
            now = time.monotonic()
            elapsed = now - t0
            cpu.sample()
            if proc.poll() is not None:
                return {
                    "ok": False,
                    "browser": browser,
                    "preset": ravel_preset if browser == "ravel" else None,
                    "error": f"exited early rc={proc.returncode}",
                    "log_tail": (sb / "browser.log").read_text(errors="replace")[-600:],
                }
            if elapsed > max_wait_s:
                break

            # Capture frame
            for old in shot_dir.glob("*.png"):
                old.unlink(missing_ok=True)
            t_shot = time.monotonic()
            r = subprocess.run([str(shooter_bin)], env=shot_env, cwd=str(shot_dir), timeout=5, check=False)
            pngs = list(shot_dir.glob("*.png"))
            if r.returncode == 0 and pngs:
                shot_ms = round((t_shot - t0) * 1000.0, 1)
                grid = decode_png_rgb_grid(pngs[0], crop, step=10)
                non_bg = grid_non_bg_fraction(grid)
                frames += 1
                # Wait until network has started + 120ms so initial window chrome isn't counted as page content.
                fc_so_far = proxy.records[0]["start_ms"] if (proxy and proxy.records) else None
                net_started = (proxy is None and shot_ms >= 600) or (
                    fc_so_far is not None and shot_ms >= fc_so_far + 120.0
                )
                if not net_started:
                    baseline_grid = grid
                else:
                    if baseline_grid is None:
                        baseline_grid = grid
                    diff_from_base = grid_diff_fraction(baseline_grid, grid)
                    if first_paint_ms is None and diff_from_base > 0.005:
                        first_paint_ms = shot_ms
                    if first_content_ms is None and diff_from_base > 0.04:
                        first_content_ms = shot_ms
                if prev_grid is not None:
                    diff = grid_diff_fraction(prev_grid, grid)
                    if diff > 0.002:
                        last_change_ms = shot_ms
                else:
                    last_change_ms = shot_ms
                prev_grid = grid

                if (
                    first_content_ms is not None
                    and last_change_ms is not None
                    and (shot_ms - last_change_ms) >= settle_quiet_s * 1000.0
                    and elapsed >= 4.0
                ):
                    break

            time.sleep(0.08)

        cpu.sample()
        net = proxy.summary() if proxy else None
        fc_net = net["first_connect_ms"] if net else None
        logf.close()
        return {
            "ok": first_content_ms is not None,
            "browser": browser,
            "preset": ravel_preset if browser == "ravel" else None,
            "url": url,
            "first_paint_ms": first_paint_ms,
            "first_content_ms": first_content_ms,
            "settled_ms": last_change_ms,
            "net_to_content_ms": round(first_content_ms - fc_net, 1) if (first_content_ms and fc_net) else None,
            "net_to_settled_ms": round(last_change_ms - fc_net, 1) if (last_change_ms and fc_net) else None,
            "frames_sampled": frames,
            "cpu_ms": cpu.summary(),
            "network": net,
            "load_1m": round(os.getloadavg()[0], 2),
        }
    finally:
        kill_tree([proc, weston])
        if proxy:
            proxy.close()
        if not keep_sandbox:
            shutil.rmtree(sb, ignore_errors=True)


# --------------------------------------------------------------------------------------
# Mode 2: Interactive DevTools (Firefox RDP for Ladybird/Ravel, CDP for Helium)
# --------------------------------------------------------------------------------------


class FirefoxRdpClient:
    def __init__(self, port: int, timeout: float = 15.0) -> None:
        deadline = time.monotonic() + timeout
        self.sock = None
        while time.monotonic() < deadline:
            try:
                self.sock = socket.create_connection(("127.0.0.1", port), timeout=2.0)
                break
            except OSError:
                time.sleep(0.15)
        if not self.sock:
            raise RuntimeError(f"could not connect to DevTools RDP on port {port}")
        self.sock.settimeout(15.0)
        self.recv()  # greeting
        self.console_actor: str | None = None

    def send(self, obj: dict) -> None:
        raw = json.dumps(obj).encode()
        self.sock.sendall(f"{len(raw)}:".encode() + raw)

    def recv(self) -> dict:
        buf = b""
        while b":" not in buf:
            c = self.sock.recv(1)
            if not c:
                raise EOFError("RDP closed")
            buf += c
        n = int(buf[:-1])
        data = b""
        while len(data) < n:
            chunk = self.sock.recv(n - len(data))
            if not chunk:
                raise EOFError("RDP closed mid-packet")
            data += chunk
        return json.loads(data)

    def attach(self, timeout: float = 15.0) -> None:
        deadline = time.monotonic() + timeout
        tab = None
        while time.monotonic() < deadline:
            self.send({"to": "root", "type": "listTabs"})
            tabs = self.recv().get("tabs") or []
            if tabs:
                tab = tabs[0]["actor"]
                break
            time.sleep(0.2)
        if not tab:
            raise RuntimeError("no tabs listed by DevTools")
        self.send({"to": tab, "type": "getWatcher", "isServerTargetSwitchingEnabled": True})
        watcher = self.recv()["actor"]
        self.send({"to": watcher, "type": "watchTargets", "targetType": "frame"})
        for _ in range(20):
            m = self.recv()
            if m.get("type") == "target-available-form":
                self.console_actor = m["target"]["consoleActor"]
                return
        raise RuntimeError("no frame target available")

    def eval_json(self, expr: str, timeout: float = 15.0):
        assert self.console_actor
        self.sock.settimeout(timeout)
        self.send({"to": self.console_actor, "type": "evaluateJSAsync", "text": expr})
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            m = self.recv()
            if m.get("type") == "target-available-form":
                self.console_actor = m["target"]["consoleActor"]
                self.send({"to": self.console_actor, "type": "evaluateJSAsync", "text": expr})
                continue
            if m.get("type") == "evaluationResult":
                res = m.get("result")
                if isinstance(res, str):
                    return json.loads(res)
                if isinstance(res, dict) and res.get("type") == "longString":
                    actor = res["actor"]
                    length = res["length"]
                    self.send({"to": actor, "type": "substring", "start": 0, "end": length})
                    sub = self.recv()
                    return json.loads(sub.get("substring", "null"))
                return res
        raise TimeoutError("evaluateJSAsync timed out")

    def close(self) -> None:
        if self.sock:
            try:
                self.sock.close()
            except OSError:
                pass


class CdpClient:
    """Minimal stdlib-only WebSocket client for Chromium/Helium CDP."""

    def __init__(self, port: int, timeout: float = 15.0) -> None:
        deadline = time.monotonic() + timeout
        ws_url = None
        while time.monotonic() < deadline:
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{port}/json", timeout=2) as resp:
                    pages = json.loads(resp.read())
                for p in pages:
                    if p.get("type") == "page" and p.get("webSocketDebuggerUrl"):
                        ws_url = p["webSocketDebuggerUrl"]
                        break
                if ws_url:
                    break
            except Exception:
                time.sleep(0.15)
        if not ws_url:
            raise RuntimeError(f"could not connect to CDP on port {port}")
        m = re.match(r"ws://([^:/]+):(\d+)(/.*)", ws_url)
        assert m
        host, pnum, path = m.group(1), int(m.group(2)), m.group(3)
        self.sock = socket.create_connection((host, pnum), timeout=15)
        key = base64.b64encode(os.urandom(16)).decode()
        req = (
            f"GET {path} HTTP/1.1\r\nHost: {host}:{pnum}\r\nUpgrade: websocket\r\n"
            f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n"
        )
        self.sock.sendall(req.encode())
        hdr = b""
        while b"\r\n\r\n" not in hdr:
            hdr += self.sock.recv(4096)
        self._id = 0

    def _ws_send(self, text: str) -> None:
        payload = text.encode()
        mask = os.urandom(4)
        header = bytearray([0x81])
        n = len(payload)
        if n < 126:
            header.append(0x80 | n)
        elif n < 65536:
            header.append(0x80 | 126)
            header.extend(struct.pack("!H", n))
        else:
            header.append(0x80 | 127)
            header.extend(struct.pack("!Q", n))
        header.extend(mask)
        masked = bytes(b ^ mask[i & 3] for i, b in enumerate(payload))
        self.sock.sendall(bytes(header) + masked)

    def _ws_recv(self) -> str:
        def exact(k: int) -> bytes:
            out = bytearray()
            while len(out) < k:
                c = self.sock.recv(k - len(out))
                if not c:
                    raise EOFError("CDP closed")
                out.extend(c)
            return bytes(out)

        while True:
            b1, b2 = exact(2)
            opcode = b1 & 0x0F
            length = b2 & 0x7F
            if length == 126:
                length = struct.unpack("!H", exact(2))[0]
            elif length == 127:
                length = struct.unpack("!Q", exact(8))[0]
            data = exact(length)
            if opcode == 1:
                return data.decode()
            if opcode == 8:
                raise EOFError("CDP close frame")

    def eval_json(self, expr: str, timeout: float = 15.0):
        self.sock.settimeout(timeout)
        self._id += 1
        mid = self._id
        self._ws_send(
            json.dumps(
                {
                    "id": mid,
                    "method": "Runtime.evaluate",
                    "params": {"expression": expr, "returnByValue": True, "awaitPromise": False},
                }
            )
        )
        while True:
            msg = json.loads(self._ws_recv())
            if msg.get("id") == mid:
                val = ((msg.get("result") or {}).get("result") or {}).get("value")
                return json.loads(val) if isinstance(val, str) else val

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass


JS_READY_CHECK = """(() => JSON.stringify({
    ready: document.readyState,
    title: document.title,
    url: location.href,
    articles: document.querySelectorAll('article').length,
    nodes: document.querySelectorAll('*').length,
    scrollH: document.documentElement ? document.documentElement.scrollHeight : 0,
    resCount: performance.getEntriesByType('resource').length
}))()"""

JS_NETWORK_AND_LOAD = """(() => {
    const nav = performance.getEntriesByType('navigation')[0];
    const paints = {};
    for (const p of performance.getEntriesByType('paint')) paints[p.name] = Math.round(p.startTime);
    const res = performance.getEntriesByType('resource').map(r => {
        let host = '';
        try { host = new URL(r.name).host; } catch (_) {}
        const queue = (r.requestStart > 0 && r.startTime >= 0) ? Math.max(0, r.requestStart - r.startTime) : 0;
        const ttfb = (r.responseStart > 0 && r.requestStart > 0) ? Math.max(0, r.responseStart - r.requestStart) : 0;
        const dl = (r.responseEnd > 0 && r.responseStart > 0) ? Math.max(0, r.responseEnd - r.responseStart) : 0;
        return {
            host,
            name: r.name.replace(/^https?:\\/\\//, '').slice(0, 80),
            it: r.initiatorType,
            s: Math.round(r.startTime),
            d: Math.round(r.duration),
            queue: Math.round(queue),
            ttfb: Math.round(ttfb),
            dl: Math.round(dl),
            sz: r.transferSize || 0
        };
    });
    const byHost = {};
    for (const r of res) {
        const h = byHost[r.host] || (byHost[r.host] = { count: 0, maxD: 0, sumD: 0, sumQueue: 0 });
        h.count++;
        if (r.d > h.maxD) h.maxD = r.d;
        h.sumD += r.d;
        h.sumQueue += r.queue;
    }
    const durs = res.map(r => r.d).sort((a, b) => a - b);
    const pct = (arr, q) => arr.length ? arr[Math.min(arr.length - 1, Math.floor(arr.length * q))] : 0;
    return JSON.stringify({
        url: location.href,
        title: document.title,
        nodes: document.querySelectorAll('*').length,
        articles: document.querySelectorAll('article').length,
        inputs: document.querySelectorAll('input').length,
        nav: nav ? {
            ttfb: Math.round(nav.responseStart),
            dcl: Math.round(nav.domContentLoadedEventEnd),
            load: Math.round(nav.loadEventEnd)
        } : null,
        paints,
        resCount: res.length,
        resP50: pct(durs, 0.5),
        resP95: pct(durs, 0.95),
        resMax: durs.length ? durs[durs.length - 1] : 0,
        lastResEnd: res.length ? Math.max(...res.map(r => r.s + r.d)) : 0,
        byHost,
        slowest: [...res].sort((a, b) => b.d - a.d).slice(0, 10)
    });
})()"""

JS_START_SCROLL = """(() => {
    window.__xScroll = { done: false, deltas: [], startY: window.scrollY, endY: 0, steps: 0 };
    let last = performance.now();
    let step = 0;
    const totalSteps = 75;
    function tick(now) {
        const dt = now - last;
        last = now;
        if (step > 0) window.__xScroll.deltas.push(Math.round(dt * 10) / 10);
        window.scrollBy(0, 36);
        step++;
        window.__xScroll.steps = step;
        if (step < totalSteps) {
            requestAnimationFrame(tick);
        } else {
            window.__xScroll.endY = Math.round(window.scrollY);
            window.__xScroll.done = true;
        }
    }
    requestAnimationFrame(tick);
    return JSON.stringify({ started: true });
})()"""

JS_POLL_SCROLL = """(() => {
    const s = window.__xScroll;
    if (!s || !s.done) return JSON.stringify({ done: false });
    const d = [...s.deltas].sort((a, b) => a - b);
    const pct = (q) => d.length ? d[Math.min(d.length - 1, Math.floor(d.length * q))] : 0;
    return JSON.stringify({
        done: true,
        frames: d.length,
        movedY: s.endY - s.startY,
        p50_ms: pct(0.5),
        p95_ms: pct(0.95),
        max_ms: d.length ? d[d.length - 1] : 0,
        over_33ms: d.filter(x => x > 33.3).length,
        over_50ms: d.filter(x => x > 50).length,
        over_100ms: d.filter(x => x > 100).length
    });
})()"""

JS_CLICK_AUTHOR_TO_PROFILE = """(() => {
    window.scrollTo(0, 0);
    const link = document.querySelector('article a[href="/ladybirdbrowser"], article a[href="/LadybirdBrowser"]');
    if (!link) return JSON.stringify({ ok: false, reason: 'no_author_link' });
    const href = link.getAttribute('href');
    window.__xAction = { kind: 'open_profile', t0: performance.now(), startUrl: location.href, targetHref: href, routeMs: null, domMs: null, paintMs: null, done: false };
    const poll = () => {
        const a = window.__xAction;
        const dt = performance.now() - a.t0;
        if (a.routeMs === null && location.pathname.toLowerCase() === '/ladybirdbrowser') a.routeMs = Math.round(dt);
        const curArticles = document.querySelectorAll('article').length;
        if (a.routeMs !== null && a.domMs === null && curArticles >= 2 && document.title.toLowerCase().includes('@ladybirdbrowser')) {
            a.domMs = Math.round(dt);
            requestAnimationFrame(() => {
                a.paintMs = Math.round(performance.now() - a.t0);
                a.articles = document.querySelectorAll('article').length;
                a.done = true;
            });
            return;
        }
        if (dt > 12000) { a.timeout = true; a.articles = curArticles; a.url = location.href; a.done = true; return; }
        setTimeout(poll, 20);
    };
    link.click();
    setTimeout(poll, 16);
    return JSON.stringify({ ok: true, href });
})()"""

JS_CLICK_EXPAND = """(() => {
    const candidates = [...document.querySelectorAll('[role=button], button, a')].filter(el => {
        const t = (el.innerText || el.getAttribute('aria-label') || '').trim();
        return /^(More|Show more|Show replies|Show additional replies|Show this thread)$/i.test(t);
    });
    if (!candidates.length) return JSON.stringify({ ok: false, reason: 'no_expand_btn' });
    const btn = candidates[0];
    const beforeNodes = document.querySelectorAll('*').length;
    window.__xAction = { kind: 'expand', label: (btn.innerText || btn.getAttribute('aria-label') || '').trim(), t0: performance.now(), beforeNodes, domMs: null, paintMs: null, done: false };
    const mo = new MutationObserver(() => {
        const a = window.__xAction;
        if (a.domMs === null) {
            a.domMs = Math.round(performance.now() - a.t0);
            mo.disconnect();
            requestAnimationFrame(() => {
                a.paintMs = Math.round(performance.now() - a.t0);
                a.afterNodes = document.querySelectorAll('*').length;
                a.done = true;
            });
        }
    });
    mo.observe(document.body, { childList: true, subtree: true, attributes: true });
    setTimeout(() => {
        const a = window.__xAction;
        if (!a.done) { mo.disconnect(); a.timeout = true; a.done = true; }
    }, 5000);
    btn.click();
    return JSON.stringify({ ok: true, label: window.__xAction.label });
})()"""

JS_CLOSE_MENU = """(() => {
    document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true }));
    if (document.body) document.body.click();
    return JSON.stringify({ ok: true });
})()"""

JS_GO_BACK = """(() => {
    window.__xAction = { kind: 'back', t0: performance.now(), startUrl: location.href, routeMs: null, domMs: null, paintMs: null, done: false };
    const poll = () => {
        const a = window.__xAction;
        const dt = performance.now() - a.t0;
        if (a.routeMs === null && location.href !== a.startUrl) a.routeMs = Math.round(dt);
        if (a.routeMs !== null && a.domMs === null && location.pathname.includes('/status/') && document.querySelectorAll('article').length >= 1) {
            a.domMs = Math.round(dt);
            requestAnimationFrame(() => {
                a.paintMs = Math.round(performance.now() - a.t0);
                a.url = location.href;
                a.articles = document.querySelectorAll('article').length;
                a.done = true;
            });
            return;
        }
        if (dt > 10000) { a.timeout = true; a.url = location.href; a.done = true; return; }
        setTimeout(poll, 20);
    };
    history.back();
    setTimeout(poll, 16);
    return JSON.stringify({ ok: true });
})()"""

JS_POLL_ACTION = "(() => JSON.stringify(window.__xAction || {done: false}))()"


def find_free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def run_interactive_once(
    browser: str,
    binfo: dict,
    profile_url: str,
    post_url: str,
    weston_bin: Path,
    renderer: str,
    window: tuple[int, int],
    ravel_preset: str,
    cpus: str | None,
    keep_sandbox: bool,
) -> dict:
    sb, env = make_sandbox(f"rav160-inter-{browser}-")
    weston = proc = client = None
    try:
        weston, sock = start_weston(weston_bin, sb, env, renderer, window)
        dt_port = find_free_port()
        cmd, benv = build_cmd_and_env(
            browser,
            binfo,
            post_url,
            sb,
            env,
            sock,
            window,
            ravel_preset=ravel_preset,
            devtools_port=dt_port,
        )
        if cpus:
            cmd = ["taskset", "-c", cpus] + cmd
        logf = open(sb / "browser.log", "wb")
        t0 = time.monotonic()
        proc = subprocess.Popen(
            cmd,
            env=benv,
            stdin=subprocess.DEVNULL,
            stdout=logf,
            stderr=subprocess.STDOUT,
            start_new_session=True,
            cwd=sb / "home",
        )
        cpu = ProcessCpuTracker(proc.pid, browser)

        if browser == "helium":
            client = CdpClient(dt_port, timeout=20.0)
        else:
            client = FirefoxRdpClient(dt_port, timeout=20.0)
            client.attach(timeout=20.0)
            time.sleep(1.0)

        # Wait until profile articles appear and network settles
        first_article_ms = None
        last_res_count = -1
        last_res_change = time.monotonic()
        deadline = t0 + 30.0
        while time.monotonic() < deadline:
            cpu.sample()
            st = client.eval_json(JS_READY_CHECK, timeout=12.0)
            if isinstance(st, dict):
                if first_article_ms is None and st.get("articles", 0) >= 1:
                    first_article_ms = round((time.monotonic() - t0) * 1000.0, 1)
                rc = st.get("resCount", 0)
                if rc != last_res_count:
                    last_res_count = rc
                    last_res_change = time.monotonic()
                if first_article_ms is not None and (time.monotonic() - last_res_change) >= 2.0:
                    break
            time.sleep(0.25)

        profile_load = client.eval_json(JS_NETWORK_AND_LOAD)
        profile_load["wall_first_article_ms"] = first_article_ms
        cpu_after_load = cpu.summary()

        # 1. Scroll post + replies
        client.eval_json(JS_START_SCROLL)
        scroll_post_res = None
        scroll_deadline = time.monotonic() + 15.0
        while time.monotonic() < scroll_deadline:
            cpu.sample()
            r = client.eval_json(JS_POLL_SCROLL)
            if isinstance(r, dict) and r.get("done"):
                scroll_post_res = r
                break
            time.sleep(0.15)

        # 2. Click expand / More button
        exp_start = client.eval_json(JS_CLICK_EXPAND)
        expand_res = exp_start
        if isinstance(exp_start, dict) and exp_start.get("ok"):
            dl = time.monotonic() + 7.0
            while time.monotonic() < dl:
                cpu.sample()
                r = client.eval_json(JS_POLL_ACTION)
                if isinstance(r, dict) and r.get("done"):
                    expand_res = r
                    break
                time.sleep(0.1)
        client.eval_json(JS_CLOSE_MENU)
        time.sleep(0.3)

        # 3. Click author link -> SPA transition to profile
        click_start = client.eval_json(JS_CLICK_AUTHOR_TO_PROFILE)
        open_profile_res = None
        if isinstance(click_start, dict) and click_start.get("ok"):
            dl = time.monotonic() + 14.0
            while time.monotonic() < dl:
                cpu.sample()
                r = client.eval_json(JS_POLL_ACTION)
                if isinstance(r, dict) and r.get("done"):
                    open_profile_res = r
                    break
                time.sleep(0.1)

        # 4. Scroll profile timeline
        time.sleep(0.5)
        client.eval_json(JS_START_SCROLL)
        scroll_profile_res = None
        scroll_deadline = time.monotonic() + 15.0
        while time.monotonic() < scroll_deadline:
            cpu.sample()
            r = client.eval_json(JS_POLL_SCROLL)
            if isinstance(r, dict) and r.get("done"):
                scroll_profile_res = r
                break
            time.sleep(0.15)

        # 5. Go back to post
        client.eval_json(JS_GO_BACK)
        back_res = None
        dl = time.monotonic() + 12.0
        while time.monotonic() < dl:
            cpu.sample()
            r = client.eval_json(JS_POLL_ACTION)
            if isinstance(r, dict) and r.get("done"):
                back_res = r
                break
            time.sleep(0.1)

        cpu.sample()
        logf.close()
        return {
            "ok": first_article_ms is not None,
            "browser": browser,
            "preset": ravel_preset if browser == "ravel" else None,
            "post_load": profile_load,
            "scroll_post": scroll_post_res,
            "expand": expand_res,
            "open_profile": open_profile_res,
            "scroll_profile": scroll_profile_res,
            "back": back_res,
            "cpu_after_load_ms": cpu_after_load,
            "cpu_total_ms": cpu.summary(),
            "load_1m": round(os.getloadavg()[0], 2),
        }
    except Exception as exc:
        return {
            "ok": False,
            "browser": browser,
            "preset": ravel_preset if browser == "ravel" else None,
            "error": str(exc),
            "log_tail": (sb / "browser.log").read_text(errors="replace")[-600:] if (sb / "browser.log").exists() else "",
        }
    finally:
        if client:
            client.close()
        kill_tree([proc, weston])
        if not keep_sandbox:
            shutil.rmtree(sb, ignore_errors=True)


# --------------------------------------------------------------------------------------
# CLI & aggregation
# --------------------------------------------------------------------------------------


def med(vals: list[float | None]) -> float | None:
    xs = [v for v in vals if v is not None]
    return round(statistics.median(xs), 1) if xs else None


def summarize_load(runs: list[dict]) -> dict:
    groups: dict[str, list[dict]] = {}
    for r in runs:
        if not r.get("ok"):
            continue
        key = f"{r['browser']}" + (f":{r['preset']}" if r.get("preset") else "")
        groups.setdefault(key, []).append(r)
    out = {}
    for k, rs in groups.items():
        out[k] = {
            "n": len(rs),
            "first_paint_ms": med([r["first_paint_ms"] for r in rs]),
            "first_content_ms": med([r["first_content_ms"] for r in rs]),
            "settled_ms": med([r["settled_ms"] for r in rs]),
            "net_first_connect_ms": med([r["network"]["first_connect_ms"] for r in rs if r.get("network")]),
            "net_to_content_ms": med([r.get("net_to_content_ms") for r in rs]),
            "net_to_settled_ms": med([r.get("net_to_settled_ms") for r in rs]),
            "cpu_total_ms": med([r["cpu_ms"]["total"] for r in rs]),
            "cpu_shell_ui_ms": med([r["cpu_ms"].get("shell_ui", 0.0) for r in rs]),
            "cpu_webcontent_ms": med([r["cpu_ms"].get("webcontent", 0.0) for r in rs]),
            "cpu_requestserver_ms": med([r["cpu_ms"].get("requestserver", 0.0) for r in rs]),
            "cpu_gpu_ms": med([r["cpu_ms"].get("gpu", 0.0) for r in rs]),
            "net_conns": med([r["network"]["total_conns"] for r in rs if r.get("network")]),
            "net_max_conc": med([r["network"]["max_concurrent"] for r in rs if r.get("network")]),
            "net_last_rx_ms": med([r["network"]["last_rx_ms"] for r in rs if r.get("network")]),
            "net_bytes_rx": med([r["network"]["total_bytes_rx"] for r in rs if r.get("network")]),
        }
    return out


def summarize_interactive(runs: list[dict]) -> dict:
    groups: dict[str, list[dict]] = {}
    for r in runs:
        if not r.get("ok"):
            continue
        key = f"{r['browser']}" + (f":{r['preset']}" if r.get("preset") else "")
        groups.setdefault(key, []).append(r)
    out = {}
    for k, rs in groups.items():
        out[k] = {
            "n": len(rs),
            "fcp_ms": med([(r["post_load"].get("paints") or {}).get("first-contentful-paint") for r in rs]),
            "load_ms": med([(r["post_load"].get("nav") or {}).get("load") for r in rs]),
            "first_article_ms": med([r["post_load"].get("wall_first_article_ms") for r in rs]),
            "res_count": med([r["post_load"].get("resCount") for r in rs]),
            "res_p95_ms": med([r["post_load"].get("resP95") for r in rs]),
            "res_max_ms": med([r["post_load"].get("resMax") for r in rs]),
            "last_res_end_ms": med([r["post_load"].get("lastResEnd") for r in rs]),
            "scroll_post_p50_ms": med([(r.get("scroll_post") or {}).get("p50_ms") for r in rs]),
            "scroll_post_p95_ms": med([(r.get("scroll_post") or {}).get("p95_ms") for r in rs]),
            "scroll_post_max_ms": med([(r.get("scroll_post") or {}).get("max_ms") for r in rs]),
            "scroll_post_over_33ms": med([(r.get("scroll_post") or {}).get("over_33ms") for r in rs]),
            "expand_paint_ms": med([(r.get("expand") or {}).get("paintMs") for r in rs]),
            "open_profile_route_ms": med([(r.get("open_profile") or {}).get("routeMs") for r in rs]),
            "open_profile_paint_ms": med([(r.get("open_profile") or {}).get("paintMs") for r in rs]),
            "scroll_profile_p50_ms": med([(r.get("scroll_profile") or {}).get("p50_ms") for r in rs]),
            "scroll_profile_p95_ms": med([(r.get("scroll_profile") or {}).get("p95_ms") for r in rs]),
            "scroll_profile_max_ms": med([(r.get("scroll_profile") or {}).get("max_ms") for r in rs]),
            "scroll_profile_over_33ms": med([(r.get("scroll_profile") or {}).get("over_33ms") for r in rs]),
            "back_route_ms": med([(r.get("back") or {}).get("routeMs") for r in rs]),
            "back_paint_ms": med([(r.get("back") or {}).get("paintMs") for r in rs]),
            "cpu_total_ms": med([r["cpu_total_ms"]["total"] for r in rs]),
            "cpu_shell_ui_ms": med([r["cpu_total_ms"].get("shell_ui", 0.0) for r in rs]),
            "cpu_webcontent_ms": med([r["cpu_total_ms"].get("webcontent", 0.0) for r in rs]),
            "cpu_requestserver_ms": med([r["cpu_total_ms"].get("requestserver", 0.0) for r in rs]),
        }
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description="RAV-160: X (x.com) benchmark harness")
    ap.add_argument("mode", choices=["load", "interactive"])
    ap.add_argument("--browsers", default="ravel,ladybird", help="Comma-separated: ravel,ladybird,helium")
    ap.add_argument("--ravel-bin", default=None)
    ap.add_argument("--ladybird-bin", default=None)
    ap.add_argument("--ladybird-engine", default=None)
    ap.add_argument("--helium-bin", default=None)
    ap.add_argument("--ravel-presets", default="default", help="Comma-separated presets from RAVEL_PRESETS")
    ap.add_argument("--url", default=DEFAULT_PROFILE_URL)
    ap.add_argument("--post-url", default=DEFAULT_POST_URL)
    ap.add_argument("--iterations", type=int, default=5)
    ap.add_argument("--renderer", choices=["gl", "pixman"], default="gl")
    ap.add_argument("--weston", default=None)
    ap.add_argument("--cpus", default=None)
    ap.add_argument("--window", default="1280x800")
    ap.add_argument("--max-wait", type=float, default=22.0)
    ap.add_argument("--settle-quiet", type=float, default=2.5)
    ap.add_argument("--no-proxy", action="store_true")
    ap.add_argument("--keep-sandbox", action="store_true")
    ap.add_argument("--out", default=None)
    args = ap.parse_args()

    args.browsers = [b.strip() for b in args.browsers.split(",") if b.strip()]
    if args.mode == "interactive" and "ravel" in args.browsers:
        raise SystemExit(
            "interactive mode uses DevTools (RDP/CDP), which ravel-shell does not expose; "
            "pass --browsers ladybird,helium (or use 'load' mode for ravel)"
        )
    presets = [p.strip() for p in args.ravel_presets.split(",") if p.strip()]
    for p in presets:
        if p not in RAVEL_PRESETS:
            raise SystemExit(f"unknown ravel preset {p!r}; choices: {', '.join(RAVEL_PRESETS)}")

    w_s, h_s = args.window.split("x")
    window = (int(w_s), int(h_s))
    weston_bin = sp.find_weston(args.weston)
    if not weston_bin or not weston_bin.exists():
        raise SystemExit("weston not found; pass --weston PATH or run speedometer.sh fetch")
    shooter_bin = weston_bin.parent / "weston-screenshooter"

    bins = resolve_binaries(args)

    # Build the list of (browser, preset) targets to alternate each round.
    targets: list[tuple[str, str]] = []
    for b in args.browsers:
        if b == "ravel":
            for p in presets:
                targets.append(("ravel", p))
        else:
            targets.append((b, "default"))

    runs: list[dict] = []
    for rd in range(args.iterations):
        # Rotate order every round to cancel network/cache/thermal drift.
        order = targets[rd % len(targets) :] + targets[: rd % len(targets)]
        for b, p in order:
            tag = f"{b}:{p}" if b == "ravel" else b
            print(f"[x_bench] round {rd + 1}/{args.iterations} -> {tag}", file=sys.stderr, flush=True)
            if args.mode == "load":
                res = run_load_once(
                    b,
                    bins[b],
                    args.url,
                    weston_bin,
                    shooter_bin,
                    args.renderer,
                    window,
                    args.max_wait,
                    args.settle_quiet,
                    p,
                    args.cpus,
                    not args.no_proxy,
                    args.keep_sandbox,
                )
            else:
                res = run_interactive_once(
                    b,
                    bins[b],
                    args.url,
                    args.post_url,
                    weston_bin,
                    args.renderer,
                    window,
                    p,
                    args.cpus,
                    args.keep_sandbox,
                )
            res["round"] = rd + 1
            runs.append(res)
            print(f"[x_bench]   ok={res.get('ok')} cpu={res.get('cpu_ms', res.get('cpu_total_ms', {})).get('total')}ms", file=sys.stderr, flush=True)

    summary = summarize_load(runs) if args.mode == "load" else summarize_interactive(runs)
    report = {
        "mode": args.mode,
        "url": args.url,
        "post_url": args.post_url,
        "window": args.window,
        "renderer": args.renderer,
        "iterations": args.iterations,
        "summary": summary,
        "runs": runs,
    }
    text = json.dumps(report, indent=2)
    if args.out:
        Path(args.out).write_text(text + "\n")
    print(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
