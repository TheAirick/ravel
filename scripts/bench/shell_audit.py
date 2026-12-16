#!/usr/bin/env python3
"""RAV-55: measure what Ravel's own shell costs (startup, tab switch, idle, memory).

Standard library only. Every run starts a fresh `ravel-shell` in a throwaway HOME/XDG sandbox
inside its own headless weston (GL), pinned with taskset and run at nice 10, and deletes the
sandbox afterwards. It never touches ~/.config/ravel, never connects to the session D-Bus
(so no MPRIS, no systemd tab scopes, no contact with a Ravel you're running), and never sends
input to your desktop. Tab switches go through the sandboxed shell's own palette socket
(`palette_exec tab:<id>`), the same path an external launcher uses.

Timings come from timestamped stderr lines:
  - Qt's per-frame render log (`qt.scenegraph.time.renderloop`) marks frames on screen;
  - `RAVEL_DEBUG_GRAPHICS=1` marks each web page frame the shell receives (`handleFrameReady`).

Usage:
  shell_audit.py startup  --bin PATH [--tabs 50] [--runs 7]
  shell_audit.py switch   --bin PATH [--tabs 20] [--switches 30]
  shell_audit.py idle     --bin PATH [--tabs 20] [--seconds 30]
  shell_audit.py spaces   --bin PATH [--tabs 200] [--switches 20]   (full sidebar rebuild)
All print a JSON summary on stdout (and progress on stderr); --out FILE also saves it.
Before timing, check the machine is quiet (`uptime`, no compiles); each result records the load.
"""

from __future__ import annotations

import argparse
import base64
import http.server
import json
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
import zlib
from pathlib import Path

CACHE = Path.home() / ".cache" / "ravel" / "bench"
WESTON = CACHE / "weston" / "bin" / "weston"
DEFAULT_CPUS = "4-7,12-15"


def log(msg: str) -> None:
    print(f"[shell_audit] {msg}", file=sys.stderr, flush=True)


# ---------------------------------------------------------------- local test site

def png_solid(w: int, h: int, rgb: tuple[int, int, int]) -> bytes:
    raw = b"".join(b"\x00" + bytes(rgb) * w for _ in range(h))

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def color_for(i: int) -> tuple[int, int, int]:
    return ((i * 67) % 200 + 30, (i * 131) % 200 + 30, (i * 29) % 200 + 30)


PARA = ("Ravel speed audit filler text. " * 12).strip()


class SiteHandler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):  # quiet
        pass

    def do_GET(self):
        m = re.fullmatch(r"/p/(\d+)", self.path)
        if m:
            i = int(m.group(1))
            body = (
                f"<!doctype html><html><head><meta charset=utf-8><title>Audit page {i}</title>"
                f"<link rel=icon href='/f/{i}.png'></head><body style='font:15px sans-serif;margin:24px'>"
                f"<h1>Audit page {i}</h1>" + "".join(f"<p>{PARA}</p>" for _ in range(30)) + "</body></html>"
            ).encode()
            self._send(200, "text/html; charset=utf-8", body)
            return
        m = re.fullmatch(r"/f/(\d+)\.png", self.path)
        if m:
            self._send(200, "image/png", png_solid(32, 32, color_for(int(m.group(1)))))
            return
        self._send(404, "text/plain", b"nope")

    def _send(self, code, ctype, body):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "max-age=3600")
        self.end_headers()
        self.wfile.write(body)


class Site:
    def __init__(self):
        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), SiteHandler)
        self.port = self.httpd.server_address[1]
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def url(self, i: int) -> str:
        return f"http://127.0.0.1:{self.port}/p/{i}"

    def close(self):
        self.httpd.shutdown()


# ---------------------------------------------------------------- session seeding

def favicon_data_url(i: int) -> str:
    return "data:image/png;base64," + base64.b64encode(png_solid(32, 32, color_for(i))).decode()


def write_session(state_home: Path, site: Site, tabs: int, folders: int, active: int = 1,
                  unloaded_all: bool = False, spaces: int = 1) -> None:
    now = int(time.time() * 1000)
    groups = []
    for g in range(folders):
        groups.append({
            "id": f"g{g + 1}", "name": f"Folder {g + 1}", "color": "", "isPinned": True,
            "isExpanded": True, "parentGroupId": "", "workspaceId": "default", "viewMode": "list",
        })
    tab_list = []
    per_space = max(1, tabs // spaces)
    space_ids = ["default"] + [f"ws{k + 1}" for k in range(1, spaces)]
    for i in range(1, tabs + 1):
        ws = space_ids[min(spaces - 1, (i - 1) // per_space)]
        gid = f"g{(i - 1) % folders + 1}" if folders and ws == "default" else ""
        tab_list.append({
            "id": i, "title": f"Audit page {i}", "url": site.url(i), "faviconSource": favicon_data_url(i),
            "isPinned": bool(gid), "isEssential": False, "groupId": gid, "stackId": "", "splitGroupId": "",
            "workspaceId": ws, "lastActiveMs": now - i * 1000, "unloaded": unloaded_all and i != active,
        })
    root = {
        "version": 1,
        "sidebar": {"width": 308, "collapsed": False, "pinnedCollapsed": False},
        "activeWorkspaceId": "default",
        "workspaces": [{"id": w, "name": "Personal" if w == "default" else w, "icon": "", "accent": "",
                        "lastActiveTabId": active if w == "default" else -1,
                        "profileKey": "space-default" if w == "default" else f"space-{w}"} for w in space_ids],
        "nextWorkspaceId": 2,
        "groups": groups, "stacks": [], "splitGroups": [], "essentialSlots": [],
        "tabs": tab_list, "activeTabId": active, "archivedTabs": [],
    }
    d = state_home / "ravel"
    d.mkdir(parents=True, exist_ok=True)
    (d / "session.json").write_text(json.dumps(root, indent=2))


# ---------------------------------------------------------------- one shell run

# Render thread: one line per frame actually rendered and swapped (on screen).
FRAME_RE = re.compile(r"frame rendered in (\d+)ms, sync=(\d+), render=(\d+), swap=(\d+)")
# GUI thread: polish (layout) and how long the GUI thread waited for the render thread.
PREP_RE = re.compile(r"Frame prepared, polish=(\d+) ms, lock=(\d+) ms, blockedForSync=(\d+) ms, animations=(\d+) ms")
PAGE_RE = re.compile(r"handleFrameReady tab=(\d+) presented=(\d+)x(\d+)")


class ShellRun:
    def __init__(self, binary: str, cpus: str, keep: bool = False, extra_env: dict | None = None,
                 window=(1280, 800), offscreen: bool = False, wayland_display: str | None = None):
        self.binary = binary
        self.wayland_display = wayland_display
        self.cpus = cpus
        self.keep = keep
        self.window = window
        self.offscreen = offscreen
        self.sb = Path(tempfile.mkdtemp(prefix="rav55-sb-"))
        for d in ("home", "config", "data", "state", "cache", "run", "tmp"):
            (self.sb / d).mkdir()
        os.chmod(self.sb / "run", 0o700)
        self.extra_env = extra_env or {}
        self.wrap: list[str] = []  # e.g. a profiler command placed in front of the binary
        self.lines: list[tuple[float, str]] = []
        self.lock = threading.Lock()
        self.weston = None
        self.proc = None
        self.t0 = 0.0

    @property
    def state_home(self) -> Path:
        return self.sb / "state"

    @property
    def config_home(self) -> Path:
        return self.sb / "config"

    def env(self) -> dict:
        env = {k: v for k, v in os.environ.items() if k in ("PATH", "LANG", "TZ", "XDG_DATA_DIRS", "LIBVA_DRIVERS_PATH")
               or k.startswith("LC_")}
        env.update(
            HOME=str(self.sb / "home"), XDG_CONFIG_HOME=str(self.config_home), XDG_DATA_HOME=str(self.sb / "data"),
            XDG_STATE_HOME=str(self.state_home), XDG_CACHE_HOME=str(self.sb / "cache"),
            XDG_RUNTIME_DIR=str(self.sb / "run"), TMPDIR=str(self.sb / "tmp"),
            DBUS_SESSION_BUS_ADDRESS="disabled:", RAVEL_DISABLE_MPRIS="1", RAVEL_DISABLE_HYPRLAND_PIP_IPC="1",
            RAVEL_DEBUG_GRAPHICS="1",
            QT_LOGGING_RULES="qt.scenegraph.time.renderloop=true", QT_FORCE_STDERR_LOGGING="1",
            QT_LOGGING_TO_CONSOLE="1",
        )
        env.update(self.extra_env)
        return env

    def prefix(self) -> list[str]:
        return ["taskset", "-c", self.cpus, "nice", "-n", "10"]

    def start(self, args: list[str] | None = None) -> None:
        env = self.env()
        if not self.offscreen and self.wayland_display:
            # A compositor someone else started (scripts/matrix): an absolute socket path.
            env.update(WAYLAND_DISPLAY=self.wayland_display, QT_QPA_PLATFORM="wayland")
        elif not self.offscreen:
            if self.weston is None:
                w, h = self.window
                wlog = self.sb / "weston.log"
                self.weston = subprocess.Popen(
                    self.prefix() + [str(WESTON), "--backend=headless", "--renderer=gl", f"--width={w}",
                                     f"--height={h}", "--shell=kiosk", "--socket=wl-audit", "--idle-time=0",
                                     f"--log={wlog}"],
                    env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                    start_new_session=True)
                sock = self.sb / "run" / "wl-audit"
                deadline = time.monotonic() + 10
                while not sock.exists():
                    if self.weston.poll() is not None or time.monotonic() > deadline:
                        raise RuntimeError("weston did not start")
                    time.sleep(0.02)
            env.update(WAYLAND_DISPLAY="wl-audit", QT_QPA_PLATFORM="wayland")
        else:
            env.update(QT_QPA_PLATFORM="offscreen")
        with self.lock:
            self.lines = []
        self.t0 = time.monotonic()
        self.proc = subprocess.Popen(
            self.prefix() + self.wrap + [self.binary] + (args or []), env=env, stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, start_new_session=True)
        threading.Thread(target=self._reader, args=(self.proc,), daemon=True).start()

    def stop_shell(self) -> None:
        p = self.proc
        if p and p.poll() is None:
            try:
                os.killpg(p.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
            try:
                p.wait(timeout=10)
            except subprocess.TimeoutExpired:
                try:
                    os.killpg(p.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                p.wait()
        self.proc = None

    def _reader(self, proc) -> None:
        for raw in iter(proc.stderr.readline, b""):
            if proc is not self.proc:
                break
            t = time.monotonic() - self.t0
            with self.lock:
                self.lines.append((t, raw.decode(errors="replace").rstrip()))

    def snapshot(self) -> list[tuple[float, str]]:
        with self.lock:
            return list(self.lines)

    def wait_for(self, pred, timeout: float, start_index: int = 0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            lines = self.snapshot()
            for idx in range(start_index, len(lines)):
                if pred(lines[idx][1]):
                    return idx, lines[idx][0]
            if self.proc and self.proc.poll() is not None:
                return None
            time.sleep(0.005)
        return None

    def now(self) -> float:
        return time.monotonic() - self.t0

    def shell_pid(self) -> int:
        """The ravel-shell pid (taskset/nice exec, so it's the Popen pid)."""
        return self.proc.pid

    def palette(self, cmd: dict, timeout: float = 5.0) -> dict:
        path = str(self.sb / "run" / "ravel" / "palette.sock")
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.settimeout(timeout)
        s.connect(path)
        s.sendall((json.dumps({"version": 1, "id": 1, "command": cmd}) + "\n").encode())
        buf = b""
        while True:
            chunk = s.recv(65536)
            if not chunk:
                break
            buf += chunk
        s.close()
        return json.loads(buf.decode() or "{}")

    def stop(self) -> None:
        self.stop_shell()
        for p in (self.weston,):
            if p and p.poll() is None:
                try:
                    os.killpg(p.pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
        for p in (self.weston,):
            if p:
                try:
                    p.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    try:
                        os.killpg(p.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                    p.wait()
        if not self.keep:
            shutil.rmtree(self.sb, ignore_errors=True)


# ---------------------------------------------------------------- /proc helpers

def proc_tree(root: int) -> list[int]:
    children: dict[int, list[int]] = {}
    for p in Path("/proc").iterdir():
        if not p.name.isdigit():
            continue
        try:
            st = (p / "stat").read_text()
        except OSError:
            continue
        ppid = int(st.rsplit(")", 1)[1].split()[1])
        children.setdefault(ppid, []).append(int(p.name))
    out, todo = [], [root]
    while todo:
        pid = todo.pop()
        out.append(pid)
        todo.extend(children.get(pid, []))
    return out


def comm(pid: int) -> str:
    try:
        return Path(f"/proc/{pid}/comm").read_text().strip()
    except OSError:
        return "?"


def smaps_rollup(pid: int) -> dict:
    out = {}
    try:
        for line in Path(f"/proc/{pid}/smaps_rollup").read_text().splitlines()[1:]:
            k, v = line.split(":", 1)
            out[k.strip()] = int(v.split()[0])
    except OSError:
        pass
    return out


def cpu_ticks(pid: int) -> int:
    try:
        f = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
        return int(f[11]) + int(f[12])
    except OSError:
        return 0


def thread_switches(pid: int) -> dict[str, int]:
    """Per-thread voluntary+involuntary context switches: a wakeup count."""
    out: dict[str, int] = {}
    try:
        for t in Path(f"/proc/{pid}/task").iterdir():
            try:
                name = (t / "comm").read_text().strip()
                st = (t / "status").read_text()
                v = int(re.search(r"voluntary_ctxt_switches:\s+(\d+)", st).group(1))
                nv = int(re.search(r"nonvoluntary_ctxt_switches:\s+(\d+)", st).group(1))
                key = f"{name}#{t.name}"
                out[key] = v + nv
            except (OSError, AttributeError):
                continue
    except OSError:
        pass
    return out


def summarize(values: list[float]) -> dict:
    if not values:
        return {"n": 0}
    s = sorted(values)
    q = lambda p: s[min(len(s) - 1, int(round(p * (len(s) - 1))))]
    return {
        "n": len(s), "median": round(statistics.median(s), 2), "min": round(s[0], 2), "max": round(s[-1], 2),
        "p90": round(q(0.9), 2), "mean": round(statistics.fmean(s), 2),
        "sd": round(statistics.stdev(s), 2) if len(s) > 1 else 0.0,
    }


def load_snapshot() -> dict:
    la = os.getloadavg()
    busy = subprocess.run(["pgrep", "-fc", "ninja|cc1plus|rustc|clang\\+\\+|ld.lld|nix-build"], capture_output=True,
                          text=True).stdout.strip()
    return {"load1": round(la[0], 2), "build_procs": int(busy or 0)}


# ---------------------------------------------------------------- scenarios

def first_frame_after(lines, t_after: float):
    for t, l in lines:
        if t >= t_after and FRAME_RE.search(l):
            return t
    return None


def startup_metrics(lines) -> dict:
    out = {}
    first = None
    for t, l in lines:
        m = FRAME_RE.search(l)
        if m and (int(m.group(2)) + int(m.group(3))) > 0:
            first = (t, m)
            break
    if first:
        out["first_frame_ms"] = first[0] * 1000
        out["first_frame_render_ms"] = int(first[1].group(3))
        out["first_frame_swap_ms"] = int(first[1].group(4))
    prep = next((PREP_RE.search(l) for t, l in lines if PREP_RE.search(l)), None)
    if prep:
        out["first_frame_polish_ms"] = int(prep.group(1))
        out["first_frame_blocked_for_sync_ms"] = int(prep.group(3))
    pf = next((t for t, l in lines if (m := PAGE_RE.search(l)) and m.group(2) != "0"), None)
    if pf is not None:
        out["first_page_frame_ms"] = pf * 1000
        on = first_frame_after(lines, pf)
        if on is not None:
            out["first_page_on_screen_ms"] = on * 1000
    out["viewport_resizes_first_3s"] = sum(1 for t, l in lines if t < 3 and "dispatchViewportResize" in l)
    out["page_frames_first_3s"] = sum(1 for t, l in lines if t < 3 and PAGE_RE.search(l))
    return out


def scenario_startup(a) -> dict:
    keys = ("first_frame_ms", "first_frame_render_ms", "first_frame_swap_ms", "first_frame_polish_ms",
            "first_frame_blocked_for_sync_ms", "first_page_frame_ms", "first_page_on_screen_ms",
            "viewport_resizes_first_3s", "page_frames_first_3s")
    results: dict[str, list[float]] = {k: [] for k in keys}
    site = Site()
    def new_run() -> ShellRun:
        return ShellRun(a.bin, a.cpus, keep=a.keep, offscreen=a.offscreen, extra_env=dict(e.split('=', 1) for e in a.env),
                        wayland_display=a.wayland_display)

    shared = new_run() if a.warm_cache else None
    total = a.runs + (1 if a.warm_cache else 0)
    try:
        for run in range(total):
            r = shared or new_run()
            try:
                if a.tabs > 0:
                    write_session(r.state_home, site, a.tabs, a.folders)
                if a.drop_system_facts:
                    for f in r.sb.rglob("SystemFacts.json"):
                        f.unlink()
                r.start([] if a.tabs > 0 else [site.url(1)])
                r.wait_for(lambda l: (m := PAGE_RE.search(l)) is not None and m.group(2) != "0", 30)
                time.sleep(3.2)
                lines = r.snapshot()
                if a.dump and run == total - 1:
                    Path(a.dump).write_text("\n".join(f"{t * 1000:9.1f} {l}" for t, l in lines))
                m = startup_metrics(lines)
                discard = a.warm_cache and run == 0
                log(f"startup run {run + 1}{' (cache fill, discarded)' if discard else ''}: "
                    + ", ".join(f"{k}={v:.0f}" for k, v in m.items()))
                if not discard:
                    for k in keys:
                        if k in m:
                            results[k].append(m[k])
            finally:
                if shared:
                    r.stop_shell()
                else:
                    r.stop()
    finally:
        if shared:
            shared.stop()
        site.close()
    return {k: summarize(v) for k, v in results.items()}


def wait_idle_frames(r: ShellRun, quiet: float = 0.6, timeout: float = 20) -> None:
    """Wait until no frame has been rendered for `quiet` seconds."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        lines = r.snapshot()
        last = max((t for t, l in lines if FRAME_RE.search(l) or PAGE_RE.search(l)), default=0)
        if r.now() - last >= quiet:
            return
        time.sleep(0.05)


def scenario_switch(a) -> dict:
    site = Site()
    r = ShellRun(a.bin, a.cpus, keep=a.keep, offscreen=a.offscreen, extra_env=dict(e.split('=', 1) for e in a.env))
    out = {"awake_switch_ms": [], "awake_switch_frames": [], "cold_switch_ms": [], "palette_rtt_ms": []}
    try:
        write_session(r.state_home, site, a.tabs, a.folders)
        r.start()
        if not r.wait_for(lambda l: PAGE_RE.search(l) is not None, 30):
            raise RuntimeError("first page never presented")
        wait_idle_frames(r, 1.0)
        # Wake a set of tabs once (cold: first visit loads the page), then switch among them (awake).
        warm = list(range(2, min(a.tabs, a.warm + 1) + 1))
        for tid in warm:
            idx0 = len(r.snapshot())
            t_send = r.now()
            resp = r.palette({"type": "palette_exec", "item_id": f"tab:{tid}"})
            rtt = (r.now() - t_send) * 1000
            ok = (resp.get("result") or {}).get("status") == "ok"
            got = r.wait_for(lambda l, tid=tid: (m := PAGE_RE.search(l)) is not None and int(m.group(1)) == tid
                             and m.group(2) != "0", 15, idx0)
            if got and ok:
                on = first_frame_after(r.snapshot(), got[1])
                out["cold_switch_ms"].append(((on or got[1]) - t_send) * 1000)
            wait_idle_frames(r, 0.5)
        seq = [warm[i % len(warm)] for i in range(a.switches)] if warm else []
        for k, tid in enumerate(seq):
            idx0 = len(r.snapshot())
            t_send = r.now()
            resp = r.palette({"type": "palette_exec", "item_id": f"tab:{tid}"})
            out["palette_rtt_ms"].append((r.now() - t_send) * 1000)
            # The switch is on screen at the first rendered frame after the request.
            got = r.wait_for(lambda l: FRAME_RE.search(l) is not None, 5, idx0)
            if got:
                out["awake_switch_ms"].append((got[1] - t_send) * 1000)
            wait_idle_frames(r, 0.4)
            seg = [l for t, l in r.snapshot()[idx0:] if FRAME_RE.search(l)]
            out["awake_switch_frames"].append(len(seg))
        if a.dump:
            Path(a.dump).write_text("\n".join(f"{t * 1000:9.1f} {l}" for t, l in r.snapshot()))
    finally:
        r.stop()
        site.close()
    return {k: summarize(v) for k, v in out.items()}


def frames_between(lines, t_a: float, t_b: float):
    out = []
    for t, l in lines:
        if t_a <= t <= t_b:
            m = FRAME_RE.search(l)
            if m:
                out.append((t, int(m.group(1)), int(m.group(2)), int(m.group(3))))
    return out


def scenario_spaces(a) -> dict:
    """Alternate between two Spaces (a full new page of sidebar rows each time) via palette tab activation."""
    site = Site()
    r = ShellRun(a.bin, a.cpus, keep=a.keep, offscreen=a.offscreen, extra_env=dict(e.split('=', 1) for e in a.env))
    out = {"space_switch_first_frame_ms": [], "space_switch_settle_ms": [], "space_switch_max_gui_polish_ms": [],
           "space_switch_max_blocked_for_sync_ms": [], "space_switch_frames": [], "space_switch_max_frame_gap_ms": []}
    try:
        write_session(r.state_home, site, a.tabs, a.folders, spaces=2)
        r.start()
        if not r.wait_for(lambda l: PAGE_RE.search(l) is not None, 30):
            raise RuntimeError("first page never presented")
        wait_idle_frames(r, 1.0)
        half = a.tabs // 2
        targets = [half + 1, 1]
        # warm both pages once (the first visit loads the other Space's page)
        for tid in targets:
            r.palette({"type": "palette_exec", "item_id": f"tab:{tid}"})
            time.sleep(1.5)
            wait_idle_frames(r, 0.6)
        for k in range(a.switches):
            tid = targets[k % 2]
            idx0 = len(r.snapshot())
            t_send = r.now()
            r.palette({"type": "palette_exec", "item_id": f"tab:{tid}"})
            got = r.wait_for(lambda l: FRAME_RE.search(l) is not None, 5, idx0)
            wait_idle_frames(r, 0.5)
            lines = r.snapshot()
            fr = frames_between(lines, t_send, r.now())
            if got:
                out["space_switch_first_frame_ms"].append((got[1] - t_send) * 1000)
            if fr:
                out["space_switch_settle_ms"].append((fr[-1][0] - t_send) * 1000)
                gaps = [(fr[i][0] - fr[i - 1][0]) * 1000 for i in range(1, len(fr))] or [0]
                out["space_switch_max_frame_gap_ms"].append(max(gaps))
            out["space_switch_frames"].append(len(fr))
            preps = [PREP_RE.search(l) for t, l in lines[idx0:] if PREP_RE.search(l)]
            if preps:
                out["space_switch_max_gui_polish_ms"].append(max(int(p.group(1)) for p in preps))
                out["space_switch_max_blocked_for_sync_ms"].append(max(int(p.group(3)) for p in preps))
        if a.dump:
            Path(a.dump).write_text("\n".join(f"{t * 1000:9.1f} {l}" for t, l in r.snapshot()))
    finally:
        r.stop()
        site.close()
    return {k: summarize(v) for k, v in out.items()}


def scenario_idle(a) -> dict:
    site = Site()
    r = ShellRun(a.bin, a.cpus, keep=a.keep, offscreen=a.offscreen, extra_env=dict(e.split('=', 1) for e in a.env))
    try:
        write_session(r.state_home, site, a.tabs, a.folders)
        r.start()
        if not r.wait_for(lambda l: PAGE_RE.search(l) is not None, 30):
            raise RuntimeError("first page never presented")
        # Visit a few tabs so they're awake (live WebContent) like a real session, then go back.
        for tid in list(range(2, min(a.tabs, a.warm + 1) + 1)) + [1]:
            r.palette({"type": "palette_exec", "item_id": f"tab:{tid}"})
            time.sleep(1.0)
        log(f"settling {a.settle}s")
        time.sleep(a.settle)
        pid = r.shell_pid()
        tree = proc_tree(pid)
        hz = os.sysconf("SC_CLK_TCK")
        before_cpu = {p: cpu_ticks(p) for p in tree}
        before_sw = thread_switches(pid)
        frames_before = sum(1 for t, l in r.snapshot() if FRAME_RE.search(l))
        page_before = sum(1 for t, l in r.snapshot() if PAGE_RE.search(l))
        t0 = time.monotonic()
        time.sleep(a.seconds)
        dt = time.monotonic() - t0
        after_cpu = {p: cpu_ticks(p) for p in tree}
        after_sw = thread_switches(pid)
        frames = sum(1 for t, l in r.snapshot() if FRAME_RE.search(l)) - frames_before
        pages = sum(1 for t, l in r.snapshot() if PAGE_RE.search(l)) - page_before
        per_proc = {}
        for p in tree:
            name = comm(p)
            d = (after_cpu.get(p, 0) - before_cpu.get(p, 0)) / hz / dt * 100
            per_proc.setdefault(name, 0.0)
            per_proc[name] += d
        threads = {}
        for k, v in after_sw.items():
            dv = v - before_sw.get(k, 0)
            if dv:
                threads[k] = round(dv / dt, 2)
        mem = {}
        for p in tree:
            sr = smaps_rollup(p)
            if sr:
                name = comm(p)
                m = mem.setdefault(name, {"count": 0, "pss_kb": 0, "rss_kb": 0, "private_kb": 0})
                m["count"] += 1
                m["pss_kb"] += sr.get("Pss", 0)
                m["rss_kb"] += sr.get("Rss", 0)
                m["private_kb"] += sr.get("Private_Clean", 0) + sr.get("Private_Dirty", 0)
        shell = smaps_rollup(pid)
        return {
            "seconds": round(dt, 1),
            "shell_cpu_pct": round((after_cpu[pid] - before_cpu[pid]) / hz / dt * 100, 3),
            "cpu_pct_by_process": {k: round(v, 3) for k, v in sorted(per_proc.items(), key=lambda x: -x[1])},
            "shell_wakeups_per_s_by_thread": dict(sorted(threads.items(), key=lambda x: -x[1])),
            "shell_wakeups_per_s_total": round(sum(threads.values()), 1),
            "frames_rendered": frames, "page_frames_received": pages,
            "shell_pss_kb": shell.get("Pss"), "shell_rss_kb": shell.get("Rss"),
            "shell_private_dirty_kb": shell.get("Private_Dirty"), "shell_anon_kb": shell.get("Anonymous"),
            "memory_by_process": mem,
        }
    finally:
        r.stop()
        site.close()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("scenario", choices=("startup", "switch", "idle", "spaces"))
    ap.add_argument("--bin", required=True)
    ap.add_argument("--cpus", default=DEFAULT_CPUS)
    ap.add_argument("--tabs", type=int, default=20)
    ap.add_argument("--folders", type=int, default=0)
    ap.add_argument("--runs", type=int, default=5)
    ap.add_argument("--switches", type=int, default=30)
    ap.add_argument("--warm", type=int, default=5, help="tabs woken before measuring")
    ap.add_argument("--seconds", type=float, default=30)
    ap.add_argument("--settle", type=float, default=10)
    ap.add_argument("--offscreen", action="store_true")
    ap.add_argument("--wayland-display", help="startup: use this running compositor (absolute socket path) instead of "
                    "starting a headless weston")
    ap.add_argument("--drop-system-facts", action="store_true",
                    help="startup: delete Ladybird's cached SystemFacts.json before each start (experiment)")
    ap.add_argument("--warm-cache", action="store_true", help="startup: reuse one sandbox (warm Qt shader cache); first run discarded")
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--env", action="append", default=[], help="extra KEY=VALUE for the shell (experiments)")
    ap.add_argument("--dump", help="write the timestamped stderr log of the (first) run here")
    ap.add_argument("--out", help="also write the JSON summary to this file")
    a = ap.parse_args()
    env_before = load_snapshot()
    fn = {"startup": scenario_startup, "switch": scenario_switch, "idle": scenario_idle,
          "spaces": scenario_spaces}[a.scenario]
    res = fn(a)
    out = {"scenario": a.scenario, "bin": a.bin, "tabs": a.tabs, "folders": a.folders, "cpus": a.cpus,
           "load_before": env_before, "load_after": load_snapshot(), "result": res}
    text = json.dumps(out, indent=2)
    print(text)
    if a.out:
        Path(a.out).write_text(text + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
