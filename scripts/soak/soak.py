#!/usr/bin/env python3
"""RAV-48 cloud soak: a live, long run of a real Ravel build with a realistic profile.

Runs on the cloud builder (started by scripts/soak/cloud-soak.sh), never on a desktop. Python 3
standard library only. What it does:

  * starts a headless weston (a real Wayland compositor, CPU compositing) and Ravel inside it, in a
    throwaway HOME, with the user's systemd manager and D-Bus session bus, so tab freezing uses the
    real cgroup v2 backend (one ravel-tab-process-<shell>-<n>.scope unit per renderer, labelled
    with the tabs it serves in the user.ravel.tabs xattr; older shells: ravel-tab-<shell>-<tab>.scope);
  * writes a profile of 3 Spaces and about 40 tabs (Essentials, Pinned, folders, Today) of real
    public sites plus four probe pages (scripts/soak/profile.py) and short sleep timers;
  * opens every tab once through the palette socket (the same socket a launcher uses), then leaves
    them alone so they doze, freeze and unload on their timers;
  * every 30 s records each tab's state and memory (private, PSS and swapped, from smaps_rollup of
    the processes in the tab's cgroup scope), the browser's total, CPU, process count, and checks
    that the shell still answers (samples.csv, tabs.csv);
  * wakes tabs through the palette socket and measures how fast a frozen tab thaws and whether an
    unloaded probe page comes back at the same scroll and video position (events.jsonl);
  * runs `ravel read` against public URLs every few minutes and checks the reader leaves nothing
    running afterwards;
  * with --churn, also opens, closes, sleeps and wakes tabs and runs fuzz-like CLI calls.

Nothing here sends synthetic input, and nothing touches any browser but the one it started.
"""

from __future__ import annotations

import argparse
import csv
import glob
import json
import os
import random
import re
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import probe_server  # noqa: E402
import profile as soak_profile  # noqa: E402

CLK_TCK = os.sysconf("SC_CLK_TCK")
PAGE_SIZE_KB = os.sysconf("SC_PAGE_SIZE") // 1024
UID = os.getuid()
APP_SLICE = Path(f"/sys/fs/cgroup/user.slice/user-{UID}.slice/user@{UID}.service/app.slice")
CRASH_RE = re.compile(r"crash|SIGSEGV|SIGABRT|Segmentation fault|ASSERTION FAILED|VERIFICATION FAILED|"
                      r"terminate called|Aborted|core dumped|panicked", re.I)
UNAVAILABLE_RE = re.compile(r"tab freezing unavailable|falls back to discard-only", re.I)


def log(msg: str) -> None:
    print(f"[soak {time.strftime('%H:%M:%S')}] {msg}", flush=True)


# ------------------------------------------------------------------------------------------ /proc

def read(path, default: str = "") -> str:
    try:
        with open(path, "r", errors="replace") as f:
            return f.read()
    except OSError:
        return default


def proc_stat(pid: int):
    """(ppid, comm, utime+stime ticks, state, threads) or None."""
    s = read(f"/proc/{pid}/stat")
    if not s:
        return None
    o, c = s.find("("), s.rfind(")")
    if o < 0 or c < 0:
        return None
    comm = s[o + 1:c]
    f = s[c + 2:].split()
    try:
        return int(f[1]), comm, int(f[11]) + int(f[12]), f[0], int(f[17])
    except (IndexError, ValueError):
        return None


def smaps(pid: int) -> dict:
    out = {"pss": 0, "private": 0, "swap_pss": 0, "rss": 0}
    for line in read(f"/proc/{pid}/smaps_rollup").splitlines():
        k, _, rest = line.partition(":")
        parts = rest.split()
        if not parts:
            continue
        try:
            kb = int(parts[0])
        except ValueError:
            continue
        if k == "Pss":
            out["pss"] = kb
        elif k in ("Private_Clean", "Private_Dirty"):
            out["private"] += kb
        elif k == "SwapPss":
            out["swap_pss"] = kb
        elif k == "Rss":
            out["rss"] = kb
    return out


def anon_kb(pid: int) -> int:
    for line in read(f"/proc/{pid}/smaps_rollup").splitlines():
        if line.startswith("Anonymous:"):
            try:
                return int(line.split()[1])
            except (IndexError, ValueError):
                return 0
    return 0


def all_procs() -> dict[int, tuple]:
    out = {}
    for d in os.listdir("/proc"):
        if d.isdigit():
            st = proc_stat(int(d))
            if st:
                out[int(d)] = st
    return out


# The shell's direct-placement placeholders (CgroupFreezer::kPlaceholderComm) share its address space,
# so /proc shows each with the shell's whole private memory. They are never counted.
PLACEHOLDER_COMM = "ravel-scopehold"
_KCMP_SYSCALL = {"x86_64": 312, "aarch64": 272}.get(os.uname().machine)
_libc = None


def shares_memory(a: int, b: int) -> bool:
    """kcmp(KCMP_VM): whether two processes share one address space (False if the kernel can't say)."""
    global _libc
    if _KCMP_SYSCALL is None:
        return False
    if _libc is None:
        import ctypes
        _libc = ctypes.CDLL(None, use_errno=True)
    return _libc.syscall(_KCMP_SYSCALL, a, b, 1, 0, 0) == 0


def descendants(root: int, procs: dict[int, tuple]) -> list[int]:
    children: dict[int, list[int]] = {}
    for pid, st in procs.items():
        children.setdefault(st[0], []).append(pid)
    out, stack = [], [root]
    while stack:
        p = stack.pop()
        for c in children.get(p, []):
            if procs[c][1] == PLACEHOLDER_COMM or shares_memory(root, c):
                continue
            out.append(c)
            stack.append(c)
    return out


def cmdline(pid: int) -> str:
    return read(f"/proc/{pid}/cmdline").replace("\0", " ")


def kind_of(comm: str) -> str:
    """Process kind from its comm (cut at 15 bytes; the Nix wrappers add a leading dot)."""
    c = comm.lstrip(".")
    if c.startswith("ravel-shell"):
        return "shell"
    for prefix, key in (("WebContent", "renderer"), ("ladybird-rend", "renderer"), ("ladybird-webco", "renderer"),
                        ("RequestServer", "network"), ("ladybird-net", "network"), ("ladybird-req", "network"),
                        ("ImageDecoder", "image"), ("ladybird-imag", "image"),
                        ("WebWorker", "worker"), ("ladybird-work", "worker"), ("ladybird-webw", "worker"),
                        ("ladybird-medi", "media"), ("ladybird-audi", "media"), ("ladybird-vide", "media"),
                        ("GPU", "gpu"), ("WebGPU", "gpu"), ("ladybird-gpu", "gpu")):
        if c.startswith(prefix):
            return key
    return "other:" + c


def meminfo() -> dict:
    out = {}
    for line in read("/proc/meminfo").splitlines():
        k, _, rest = line.partition(":")
        try:
            out[k] = int(rest.split()[0])
        except (IndexError, ValueError):
            pass
    return out


def zram_stat() -> tuple[int, int]:
    """(orig_data_size, compr_data_size) in KB over every zram device."""
    orig = compr = 0
    for p in glob.glob("/sys/block/zram*/mm_stat"):
        f = read(p).split()
        if len(f) >= 2:
            orig += int(f[0]) // 1024
            compr += int(f[1]) // 1024
    return orig, compr


# ------------------------------------------------------------------------------------------ cgroups

class Scope:
    """One cgroup scope directory: since the RAV-48 soak fix, one renderer process each."""
    __slots__ = ("tabs", "path", "procs", "frozen", "cpu_weight", "mem_current", "swap_current")

    def __init__(self, tabs: list[int], path: Path):
        self.tabs = tabs
        self.path = path
        self.procs = [int(x) for x in read(path / "cgroup.procs").split() if x.isdigit()]
        ev = read(path / "cgroup.events")
        self.frozen = "frozen 1" in ev
        try:
            self.cpu_weight = int(read(path / "cpu.weight", "0").strip() or 0)
        except ValueError:
            self.cpu_weight = 0
        try:
            self.mem_current = int(read(path / "memory.current", "0").strip() or 0) // 1024
        except ValueError:
            self.mem_current = 0
        try:
            self.swap_current = int(read(path / "memory.swap.current", "0").strip() or 0) // 1024
        except ValueError:
            self.swap_current = 0


class TabScopes:
    """Every scope holding a process of one tab. A scope shared by two tabs (a same-site renderer)
    counts for both. Frozen only when all of them are; dozing (weight < 100) only when all are."""
    __slots__ = ("tab", "scopes")

    def __init__(self, tab: int, scopes: list[Scope]):
        self.tab = tab
        self.scopes = scopes

    @property
    def path(self) -> Path:
        return self.scopes[0].path

    @property
    def procs(self) -> list[int]:
        return sorted({p for sc in self.scopes for p in sc.procs})

    @property
    def frozen(self) -> bool:
        return bool(self.scopes) and all(sc.frozen for sc in self.scopes)

    @property
    def cpu_weight(self) -> int:
        return max((sc.cpu_weight for sc in self.scopes), default=0)

    @property
    def mem_current(self) -> int:
        return sum(sc.mem_current for sc in self.scopes)

    @property
    def swap_current(self) -> int:
        return sum(sc.swap_current for sc in self.scopes)


def scope_tabs(path: Path, shell_pid: int) -> list[int] | None:
    """The tabs a scope serves: the user.ravel.tabs xattr of a per-process scope, or the tab id in
    an older per-tab scope's name. None when the scope is not this shell's."""
    if re.fullmatch(rf"ravel-tab-process-{shell_pid}-\d+\.scope", path.name):
        try:
            label = os.getxattr(path, "user.ravel.tabs").decode()
        except OSError:
            label = ""
        return [int(x) for x in label.split(",") if x.strip().isdigit()]
    m = re.fullmatch(rf"ravel-tab-{shell_pid}-(\d+)\.scope", path.name)
    return [int(m.group(1))] if m else None


def all_scopes(shell_pid: int) -> list[Scope]:
    out = []
    for p in sorted(APP_SLICE.glob(f"ravel-tab-*{shell_pid}-*.scope")):
        tabs = scope_tabs(p, shell_pid)
        if tabs is not None:
            out.append(Scope(tabs, p))
    return out


def scopes_for(shell_pid: int) -> dict[int, TabScopes]:
    by_tab: dict[int, list[Scope]] = {}
    for sc in all_scopes(shell_pid):
        for tab in sc.tabs:
            by_tab.setdefault(tab, []).append(sc)
    return {tab: TabScopes(tab, scs) for tab, scs in by_tab.items()}


def scope_frozen(path: Path) -> bool:
    return "frozen 1" in read(path / "cgroup.events")


# ------------------------------------------------------------------------------------------ the browser

class Browser:
    def __init__(self, args, sandbox: Path, ravel: Path, weston: Path):
        self.args = args
        self.sb = sandbox
        self.ravel = ravel
        self.weston_bin = weston
        self.weston = None
        self.proc = None
        self.log_path = None
        self.log_pos = 0
        self.starts = 0

    def env(self) -> dict:
        env = {k: v for k, v in os.environ.items() if k in ("PATH", "LANG", "TZ") or k.startswith("LC_")}
        env.update(
            HOME=str(self.sb / "home"), XDG_CONFIG_HOME=str(self.sb / "config"), XDG_DATA_HOME=str(self.sb / "data"),
            XDG_STATE_HOME=str(self.sb / "state"), XDG_CACHE_HOME=str(self.sb / "cache"),
            XDG_RUNTIME_DIR=str(self.sb / "run"), TMPDIR=str(self.sb / "tmp"),
            # The real user bus: systemd's user manager is there, so the freezer is the real one.
            DBUS_SESSION_BUS_ADDRESS=f"unix:path=/run/user/{UID}/bus",
            RAVEL_DISABLE_MPRIS="1", RAVEL_DISABLE_HYPRLAND_PIP_IPC="1",
            LANG=os.environ.get("LANG", "C.UTF-8"),
        )
        return env

    def start_weston(self) -> None:
        wlog = self.sb / "weston.log"
        self.weston = subprocess.Popen(
            [str(self.weston_bin), "--backend=headless", "--renderer=pixman", "--width=1600", "--height=1000",
             "--shell=kiosk", "--socket=wl-soak", "--idle-time=0", f"--log={wlog}"],
            env=self.env(), stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            start_new_session=True)
        sock = self.sb / "run" / "wl-soak"
        deadline = time.monotonic() + 20
        while not sock.exists():
            if self.weston.poll() is not None or time.monotonic() > deadline:
                raise RuntimeError("weston did not start: " + read(wlog)[-2000:])
            time.sleep(0.05)

    def start(self) -> None:
        env = self.env()
        # The builder has no GPU and no EGL: Qt Quick's OpenGL backend aborts there, so the shell draws
        # with Qt Quick's software backend. Tabs (Ladybird) are unaffected.
        env.update(WAYLAND_DISPLAY="wl-soak", QT_QPA_PLATFORM="wayland", QT_QUICK_BACKEND="software")
        self.starts += 1
        self.log_path = self.args.out / f"shell-{self.starts}.log"
        self.log_pos = 0
        logf = open(self.log_path, "ab")
        self.proc = subprocess.Popen([str(self.ravel / "bin" / "ravel-shell")], env=env, stdin=subprocess.DEVNULL,
                                     stdout=logf, stderr=subprocess.STDOUT, start_new_session=True)
        logf.close()

    @property
    def pid(self) -> int:
        return self.proc.pid if self.proc else 0

    def alive(self) -> bool:
        return self.proc is not None and self.proc.poll() is None

    def new_log_lines(self) -> list[str]:
        if not self.log_path or not self.log_path.exists():
            return []
        with open(self.log_path, "rb") as f:
            f.seek(self.log_pos)
            data = f.read()
            self.log_pos = f.tell()
        return data.decode(errors="replace").splitlines()

    def socket_call(self, name: str, cmd: dict, timeout: float = 10.0) -> dict:
        path = str(self.sb / "run" / "ravel" / name)
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.settimeout(timeout)
        try:
            s.connect(path)
            s.sendall((json.dumps({"version": 1, "id": 1, "command": cmd}) + "\n").encode())
            buf = b""
            while not buf.endswith(b"\n"):
                chunk = s.recv(1 << 20)
                if not chunk:
                    break
                buf += chunk
        finally:
            s.close()
        return json.loads(buf.decode() or "{}")

    def palette(self, cmd: dict, timeout: float = 10.0) -> dict:
        return self.socket_call("palette.sock", cmd, timeout)

    def palette_tabs(self, timeout: float = 10.0) -> list[dict]:
        r = self.palette({"type": "palette_list", "query": "", "kind": "tab", "limit": 200}, timeout)
        res = r.get("result") or {}
        payload = res.get("payload") or {}
        items = payload.get("items")
        if items is None and isinstance(payload, list):
            items = payload
        return [i for i in (items or []) if str(i.get("id", "")).startswith("tab:")]

    def exec_item(self, item: str, timeout: float = 10.0) -> dict:
        return self.palette({"type": "palette_exec", "item_id": item}, timeout)

    def cli(self, *argv: str, timeout: float = 90.0) -> tuple[int, str, str, float]:
        t0 = time.monotonic()
        try:
            p = subprocess.run([str(self.ravel / "bin" / "ravel"), *argv], env=self.env(), capture_output=True,
                               text=True, timeout=timeout)
            return p.returncode, p.stdout, p.stderr, (time.monotonic() - t0) * 1000
        except subprocess.TimeoutExpired as e:
            return 124, (e.stdout or "") if isinstance(e.stdout, str) else "", "timeout", (time.monotonic() - t0) * 1000

    def stop(self, timeout: float = 20.0) -> int | None:
        rc = None
        if self.proc and self.proc.poll() is None:
            try:
                os.killpg(self.proc.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
            try:
                rc = self.proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                os.killpg(self.proc.pid, signal.SIGKILL)
                rc = self.proc.wait()
        elif self.proc:
            rc = self.proc.returncode
        return rc

    def stop_weston(self) -> None:
        if self.weston and self.weston.poll() is None:
            try:
                os.killpg(self.weston.pid, signal.SIGTERM)
                self.weston.wait(timeout=10)
            except (ProcessLookupError, subprocess.TimeoutExpired):
                try:
                    os.killpg(self.weston.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass


# ------------------------------------------------------------------------------------------ the soak

SAMPLE_FIELDS = [
    "run_s", "wall", "phase", "shell_alive", "shell_starts", "palette_ok", "palette_rtt_ms", "tabs",
    "active", "awake", "doze", "frozen", "unloaded", "scopes", "frozen_scopes",
    "total_pss_mb", "total_private_mb", "total_swap_mb", "tabs_private_mb", "tabs_pss_mb", "tabs_swap_mb",
    "shell_pss_mb", "shell_private_mb", "renderers", "renderers_unscoped", "unscoped_renderer_pss_mb",
    "network_pss_mb", "image_pss_mb", "worker_pss_mb", "gpu_pss_mb", "gpu_procs", "other_pss_mb",
    "media_procs", "media_unscoped", "media_unscoped_pss_mb", "media_pss_mb",
    "shell_cg_anon_mb", "scopes_anon_mb", "renderer_anon_mb",
    "automation_tabs", "automation_private_mb", "reader_procs", "reader_pss_mb",
    "procs", "threads", "cpu_pct", "shell_cpu_pct", "mem_available_mb", "swap_used_mb",
    "zram_orig_mb", "zram_compr_mb", "load1", "log_crash_lines",
    "shell_fds", "shell_fd_limit", "shell_fd_pipe", "shell_fd_socket", "shell_fd_deleted", "shell_fd_pidfd",
    "family_fds", "riders",
]
TAB_FIELDS = [
    "run_s", "tab", "title", "site", "space", "kind", "level", "state", "badges", "cg_frozen", "cpu_weight", "procs",
    "private_mb", "pss_mb", "swap_mb", "rss_mb", "cg_mem_mb", "cg_swap_mb", "cpu_pct", "kept_loaded",
]


def exec_ok(resp: dict) -> bool:
    res = resp.get("result") or {}
    return res.get("status") == "ok" and bool((res.get("payload") or {}).get("ok", True))


def fd_stats(pid: int) -> dict:
    out = {"n": 0, "pipe": 0, "socket": 0, "deleted": 0, "pidfd": 0}
    try:
        names = os.listdir(f"/proc/{pid}/fd")
    except OSError:
        return out
    for n in names:
        try:
            t = os.readlink(f"/proc/{pid}/fd/{n}")
        except OSError:
            continue
        out["n"] += 1
        if t.startswith("pipe:"):
            out["pipe"] += 1
        elif t.startswith("socket:"):
            out["socket"] += 1
        elif t.endswith("(deleted)"):
            out["deleted"] += 1
        elif t == "anon_inode:[pidfd]":
            out["pidfd"] += 1
    return out


def fd_limit(pid: int) -> str:
    for line in read(f"/proc/{pid}/limits").splitlines():
        if line.startswith("Max open files"):
            return line.split()[3]
    return ""


def site_of(url: str) -> str:
    """The registrable part of a URL's host (good enough here: the last two labels, or the IP)."""
    host = re.sub(r"^[a-z]+://", "", url or "").split("/")[0].split(":")[0]
    if re.fullmatch(r"[0-9.]+", host):
        return host
    parts = host.split(".")
    return ".".join(parts[-2:]) if len(parts) >= 2 else host


def mb(kb: float) -> float:
    return round(kb / 1024.0, 2)


class Soak:
    def __init__(self, args):
        self.args = args
        self.out: Path = args.out
        self.sb = self.out / "sandbox"
        for d in ("home", "config", "data", "state", "cache", "run", "tmp"):
            (self.sb / d).mkdir(parents=True, exist_ok=True)
        os.chmod(self.sb / "run", 0o700)
        self.timers = {"freeze_after": args.freeze_after, "pinned_unload": args.pinned_unload,
                       "today_unload": args.today_unload}
        self.browser = Browser(args, self.sb, Path(args.ravel), Path(args.weston))
        self.t0 = time.monotonic()
        self.phase = "setup"
        self.lock = threading.Lock()
        self.meta: dict[int, dict] = {}
        self.latest_tabs: dict[int, dict] = {}   # tab id -> last tabs.csv row
        self.prev_ticks: dict[int, int] = {}
        self.prev_ticks_t = 0.0
        self.crash_lines = 0
        self.events = open(self.out / "events.jsonl", "a", buffering=1)
        self.samples_f = open(self.out / "samples.csv", "a", newline="", buffering=1)
        self.tabs_f = open(self.out / "tabs.csv", "a", newline="", buffering=1)
        self.samples_w = csv.DictWriter(self.samples_f, SAMPLE_FIELDS)
        self.tabs_w = csv.DictWriter(self.tabs_f, TAB_FIELDS)
        self.samples_w.writeheader()
        self.tabs_w.writeheader()
        self.stop_flag = threading.Event()
        self.reader_pids: set[int] = set()
        self.rng = random.Random(args.seed)
        self.home_id = -1
        self.churn_opened: list[int] = []
        self.palette_fail_streak = 0

    def now(self) -> float:
        return time.monotonic() - self.t0

    def event(self, kind: str, /, **kw) -> dict:
        e = {"run_s": round(self.now(), 1), "wall": time.strftime("%Y-%m-%dT%H:%M:%S"), "phase": self.phase,
             "event": kind, **kw}
        self.events.write(json.dumps(e) + "\n")
        return e

    # -------------------------------------------------------------- sampling

    def sample(self) -> None:
        b = self.browser
        row = {k: "" for k in SAMPLE_FIELDS}
        row.update(run_s=round(self.now(), 1), wall=time.strftime("%Y-%m-%dT%H:%M:%S"), phase=self.phase,
                   shell_alive=int(b.alive()), shell_starts=b.starts)
        # Crash lines in the shell log.
        for line in b.new_log_lines():
            if UNAVAILABLE_RE.search(line):
                self.event("freezer_unavailable", line=line[:300])
            if CRASH_RE.search(line):
                self.crash_lines += 1
                if self.crash_lines <= 200:
                    self.event("log_crash_line", line=line[:400])
        row["log_crash_lines"] = self.crash_lines
        # Does the shell still answer?
        items: list[dict] = []
        t0 = time.monotonic()
        try:
            items = b.palette_tabs(timeout=10)
            row["palette_ok"] = 1
            self.palette_fail_streak = 0
        except (OSError, ValueError) as e:
            row["palette_ok"] = 0
            self.palette_fail_streak += 1
            self.event("palette_unresponsive", error=str(e), streak=self.palette_fail_streak, shell_alive=b.alive())
        row["palette_rtt_ms"] = round((time.monotonic() - t0) * 1000, 1)

        procs = all_procs()
        shell = b.pid
        desc = descendants(shell, procs) if b.alive() else []
        family = ([shell] if b.alive() else []) + desc
        mem = {pid: smaps(pid) for pid in family}
        now_t = time.monotonic()
        ticks = {pid: procs[pid][2] for pid in family if pid in procs}
        dt = now_t - self.prev_ticks_t if self.prev_ticks_t else 0

        def cpu(pids) -> float:
            if not dt:
                return 0.0
            d = sum(max(0, ticks.get(p, 0) - self.prev_ticks.get(p, ticks.get(p, 0))) for p in pids)
            return round(d / CLK_TCK / dt * 100.0, 1)

        raw_scopes = all_scopes(shell) if shell else []
        scopes = scopes_for(shell) if shell else {}
        pid_tab = {}  # renderers in any of this shell's scopes (with or without tabs yet)
        for sc in raw_scopes:
            for p in sc.procs:
                pid_tab[p] = sc.tabs[0] if sc.tabs else -1
        groups: dict[str, list[int]] = {}
        for pid in family:
            groups.setdefault(kind_of(procs[pid][1]) if pid in procs else "gone", []).append(pid)

        def sum_kb(pids, key="pss"):
            return sum(mem.get(p, {}).get(key, 0) for p in pids)

        row["total_pss_mb"] = mb(sum_kb(family))
        row["total_private_mb"] = mb(sum_kb(family, "private"))
        row["total_swap_mb"] = mb(sum_kb(family, "swap_pss"))
        row["shell_pss_mb"] = mb(sum_kb([shell]))
        row["shell_private_mb"] = mb(sum_kb([shell], "private"))
        rends = groups.get("renderer", [])
        unscoped = [p for p in rends if p not in pid_tab]
        row["renderers"] = len(rends)
        row["renderers_unscoped"] = len(unscoped)
        row["unscoped_renderer_pss_mb"] = mb(sum_kb(unscoped))
        for key in ("network", "image", "worker", "gpu"):
            row[f"{key}_pss_mb"] = mb(sum_kb(groups.get(key, [])))
        row["gpu_procs"] = len(groups.get("gpu", []))
        media = groups.get("media", [])
        media_out = [p for p in media if p not in pid_tab]
        row["media_procs"], row["media_unscoped"] = len(media), len(media_out)
        row["media_pss_mb"], row["media_unscoped_pss_mb"] = mb(sum_kb(media)), mb(sum_kb(media_out))
        # Where renderer memory is charged: the shell's own cgroup vs the tab scopes (cgroup v2 never
        # moves a charge when a process moves, and memory.reclaim on a scope reaches only its charges).
        own_cg = read(f"/proc/{shell}/cgroup").strip().split("::")[-1] if b.alive() else ""
        if own_cg:
            st = read(f"/sys/fs/cgroup{own_cg}/memory.stat")
            m_anon = re.search(r"^anon (\d+)", st, re.M)
            row["shell_cg_anon_mb"] = round(int(m_anon.group(1)) / 1048576, 1) if m_anon else ""
        sc_anon = 0
        for sc in raw_scopes:
            m_anon = re.search(r"^anon (\d+)", read(sc.path / "memory.stat"), re.M)
            sc_anon += int(m_anon.group(1)) if m_anon else 0
        row["scopes_anon_mb"] = round(sc_anon / 1048576, 1)
        row["renderer_anon_mb"] = mb(sum(anon_kb(p) for p in rends))
        row["other_pss_mb"] = mb(sum(sum_kb(v) for k, v in groups.items() if k.startswith("other:") or k == "gone"))
        row["procs"] = len(family)
        if b.alive():
            fs = fd_stats(shell)
            row.update(shell_fds=fs["n"], shell_fd_pipe=fs["pipe"], shell_fd_socket=fs["socket"],
                       shell_fd_deleted=fs["deleted"], shell_fd_pidfd=fs["pidfd"], shell_fd_limit=fd_limit(shell))
            row["family_fds"] = sum(fd_stats(p)["n"] for p in family)
        row["threads"] = sum(procs[p][4] for p in family if p in procs)
        row["cpu_pct"] = cpu(family)
        row["shell_cpu_pct"] = cpu([shell])
        mi = meminfo()
        row["mem_available_mb"] = mb(mi.get("MemAvailable", 0))
        row["swap_used_mb"] = mb(mi.get("SwapTotal", 0) - mi.get("SwapFree", 0))
        zo, zc = zram_stat()
        row["zram_orig_mb"], row["zram_compr_mb"] = mb(zo), mb(zc)
        row["load1"] = read("/proc/loadavg").split()[0] if read("/proc/loadavg") else ""
        # Headless public-read processes (children of `ravel read`, not of the shell).
        readers = [p for p in procs if "--headless-public-read" in cmdline(p)]
        rmem = [smaps(p) for p in readers]
        row["reader_procs"] = len(readers)
        row["reader_pss_mb"] = mb(sum(m["pss"] for m in rmem))

        # Per tab.
        counts = {"active": 0, "awake": 0, "doze": 0, "frozen": 0, "unloaded": 0}
        tabs_priv = tabs_pss = tabs_swap = 0
        auto_tabs = auto_priv = 0
        tab_rows = {}
        for it in items:
            try:
                tid = int(str(it["id"]).split(":", 1)[1])
            except (ValueError, IndexError):
                continue
            badges = it.get("badges") or []
            sc = scopes.get(tid)
            pids = sc.procs if sc else []
            for q in pids:
                if q not in mem:  # a scope member that is not (or no longer) the shell's descendant
                    mem[q] = smaps(q)
            priv = sum_kb(pids, "private")
            pss = sum_kb(pids)
            swp = sum_kb(pids, "swap_pss")
            rss = sum_kb(pids, "rss")
            if "Unloaded" in badges:
                state = "unloaded"
            elif "Active" in badges:
                state = "active"
            elif "Frozen" in badges or (sc and sc.frozen):
                state = "frozen"
            elif sc and sc.cpu_weight and sc.cpu_weight < 100:
                state = "doze"
            else:
                state = "awake"
            counts[state] += 1
            m = self.meta.get(tid)
            space = it.get("workspace", "")
            site = site_of(m["url"]) if m and m.get("url") else site_of(it.get("subtitle", ""))
            if m is None:
                m = {"title": it.get("title", ""), "space": space, "kind": "today",
                     "level": f"unload {self.timers['today_unload']}"}
                if space.lower() == "automation":
                    m["kind"] = "agent"
                self.meta[tid] = m
            r = {
                "run_s": row["run_s"], "tab": tid, "title": m.get("title") or it.get("title", ""), "site": site,
                "space": space,
                "kind": m["kind"], "level": m["level"], "state": state, "badges": "|".join(badges),
                "cg_frozen": int(bool(sc and sc.frozen)), "cpu_weight": sc.cpu_weight if sc else "",
                "procs": len(pids), "private_mb": mb(priv), "pss_mb": mb(pss), "swap_mb": mb(swp), "rss_mb": mb(rss),
                "cg_mem_mb": mb(sc.mem_current) if sc else 0, "cg_swap_mb": mb(sc.swap_current) if sc else 0,
                "cpu_pct": cpu(pids),
                "kept_loaded": it.get("kept_loaded", ""),
            }
            tab_rows[tid] = r
            self.tabs_w.writerow(r)
            prev = self.latest_tabs.get(tid)
            if state == "unloaded" and pids and self.phase != "load" and prev and prev["state"] == "unloaded" \
                    and int(prev["procs"]) > 0:
                self.event("unloaded_tab_has_processes", tab=tid, title=r["title"], procs=len(pids),
                           pss_mb=r["pss_mb"])
            tabs_priv += priv
            tabs_pss += pss
            tabs_swap += swp
            if space.lower() == "automation":
                auto_tabs += 1
                auto_priv += priv
        row.update(tabs=len(tab_rows), **counts)
        # Loaded tabs whose renderer lives in another tab's scope (same site, one shared renderer).
        row["riders"] = sum(1 for r in tab_rows.values() if r["state"] != "unloaded" and r["procs"] == 0)
        row["scopes"] = len(scopes)
        row["frozen_scopes"] = sum(1 for s in scopes.values() if s.frozen)
        row["tabs_private_mb"], row["tabs_pss_mb"], row["tabs_swap_mb"] = mb(tabs_priv), mb(tabs_pss), mb(tabs_swap)
        row["automation_tabs"], row["automation_private_mb"] = auto_tabs, mb(auto_priv)
        self.samples_w.writerow(row)
        with self.lock:
            if tab_rows:
                self.latest_tabs = tab_rows
        self.prev_ticks, self.prev_ticks_t = ticks, now_t

    def sampler_loop(self) -> None:
        nxt = time.monotonic()
        while not self.stop_flag.is_set():
            try:
                self.sample()
            except Exception as e:  # keep sampling whatever happens
                self.event("sampler_error", error=repr(e))
            nxt += self.args.interval
            self.stop_flag.wait(max(0.0, nxt - time.monotonic()))

    # -------------------------------------------------------------- tab helpers

    def tab_rows(self) -> dict[int, dict]:
        with self.lock:
            return dict(self.latest_tabs)

    def fresh_state(self, tid: int) -> tuple[str, Scope | None]:
        try:
            items = self.browser.palette_tabs(timeout=10)
        except (OSError, ValueError):
            return "unknown", None
        sc = scopes_for(self.browser.pid).get(tid)
        for it in items:
            if it.get("id") == f"tab:{tid}":
                badges = it.get("badges") or []
                if "Unloaded" in badges:
                    return "unloaded", sc
                if "Active" in badges:
                    return "active", sc
                if "Frozen" in badges or (sc and sc.frozen):
                    return "frozen", sc
                if sc and sc.cpu_weight and sc.cpu_weight < 100:
                    return "doze", sc
                return "awake", sc
        return "gone", sc

    def go_home(self) -> None:
        try:
            self.browser.exec_item(f"tab:{self.home_id}")
        except (OSError, ValueError) as e:
            self.event("go_home_failed", error=str(e))

    def wake(self, tid: int, reason: str, hold: float = 12.0) -> dict:
        """Wake a tab through the palette socket (the launcher path), measure, then go back home."""
        b = self.browser
        state, sc = self.fresh_state(tid)
        m = self.meta.get(tid, {})
        probe = m.get("probe", "")
        ps: probe_server.ProbeState = self.probe_state
        load_before = ps.current_load(probe) if probe else 0
        before_beacons = ps.beacons(probe, load_before) if probe else []
        last_before = before_beacons[-1] if before_beacons else None
        result = {"tab": tid, "title": m.get("title", ""), "kind": m.get("kind", ""), "level": m.get("level", ""),
                  "reason": reason, "state_before": state, "probe": probe}
        thaw = {}
        frozen_path = sc.path if (sc and sc.frozen) else None
        poller = None
        t_send = time.monotonic()
        if frozen_path:
            def poll():
                deadline = t_send + 5
                while time.monotonic() < deadline:
                    if not scope_frozen(frozen_path):
                        thaw["ms"] = (time.monotonic() - t_send) * 1000
                        return
                    time.sleep(0.0002)
            poller = threading.Thread(target=poll)
            poller.start()
        try:
            resp = b.exec_item(f"tab:{tid}")
            ok = exec_ok(resp)
        except (OSError, ValueError) as e:
            ok, resp = False, {"error": str(e)}
        result["exec_rtt_ms"] = round((time.monotonic() - t_send) * 1000, 2)
        result["exec_ok"] = ok
        if poller:
            poller.join()
            result["thaw_ms"] = round(thaw["ms"], 2) if "ms" in thaw else None
            result["thaw_under_50ms"] = bool("ms" in thaw and thaw["ms"] < 50)
        # An unloaded tab reloads: time until its renderer is in its scope again.
        if state == "unloaded":
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline:
                s2 = scopes_for(b.pid).get(tid)
                if s2 and s2.procs:
                    result["renderer_back_ms"] = round((time.monotonic() - t_send) * 1000, 1)
                    break
                time.sleep(0.05)
        # Probe pages: did the page come back where it was?
        if probe:
            result.update(self.check_probe(probe, load_before, last_before, state, t_send))
        time.sleep(hold)
        after_state, _ = self.fresh_state(tid)
        result["state_while_shown"] = after_state
        if tid != self.home_id:
            self.go_home()
        self.event("wake", **result)
        log(f"wake tab {tid} ({result['title']}) {state} -> {after_state}: thaw={result.get('thaw_ms')} ms "
            f"rtt={result['exec_rtt_ms']} ms resume={result.get('resume_ok')}")
        return result

    def check_probe(self, probe: str, load_before: int, last_before: dict | None, state: str, t_send: float) -> dict:
        ps = self.probe_state
        out = {"probe_load_before": load_before}
        if last_before:
            out["before_y"] = last_before.get("y")
            out["before_vt"] = round(float(last_before.get("vt", -1)), 2)
            out["before_paused"] = last_before.get("paused")
            out["before_age_s"] = round(time.time() - last_before.get("recv", time.time()), 1)
        deadline = time.monotonic() + 30
        after = None
        if state == "unloaded":
            # The reload: first beacon of the next load at least 4 s after it started (restore done).
            while time.monotonic() < deadline:
                bs = ps.beacons(probe, load_before + 1)
                good = [x for x in bs if x.get("since_load_ms", 0) >= 4000]
                if good:
                    after = good[0]
                    break
                time.sleep(0.25)
            out["reloaded"] = ps.current_load(probe) > load_before
        else:
            # Frozen or awake: the same page should simply carry on.
            while time.monotonic() < deadline:
                bs = ps.beacons(probe, load_before)
                fresh = [x for x in bs if x.get("recv", 0) > time.time() - (time.monotonic() - t_send) + 0.5]
                if fresh:
                    after = fresh[0]
                    break
                time.sleep(0.1)
            out["reloaded"] = ps.current_load(probe) > load_before
        if after and last_before:
            out["after_y"] = after.get("y")
            out["after_vt"] = round(float(after.get("vt", -1)), 2)
            out["after_paused"] = after.get("paused")
            out["after_since_load_s"] = round(after.get("since_load_ms", 0) / 1000.0, 1)
            y_ok = abs(int(after.get("y", -1)) - int(last_before.get("y", -2))) <= 8
            vt_b = float(last_before.get("vt", -1))
            vt_a = float(after.get("vt", -1))
            if vt_b < 0:
                v_ok = None
            elif last_before.get("paused") is False and after.get("paused") is False:
                # Still playing: allow the time it has played since it came back.
                v_ok = vt_b - 2.0 <= vt_a <= vt_b + out["after_since_load_s"] + 3.0
            else:
                v_ok = vt_b - 2.0 <= vt_a <= vt_b + (out["after_since_load_s"] + 3.0 if after.get("paused") is False else 2.0)
            out["scroll_ok"] = y_ok
            out["video_ok"] = v_ok
            out["resume_ok"] = bool(y_ok and v_ok is not False)
        else:
            out["resume_ok"] = None
            out["resume_note"] = "no beacon before" if not last_before else "no beacon after waking"
        return out

    def pick(self, want: str, exclude: set[int] | None = None, probe: bool | None = None) -> int | None:
        rows = self.tab_rows()
        cands = []
        for tid, r in rows.items():
            if tid == self.home_id or (exclude and tid in exclude):
                continue
            if r["space"].lower() == "automation":
                continue
            if probe is not None and bool(self.meta.get(tid, {}).get("probe")) != probe:
                continue
            if want == "any" or r["state"] == want:
                cands.append(tid)
        if want in ("frozen", "doze", "awake"):
            owners = [t for t in cands if int(rows[t]["procs"]) > 0]
            cands = owners or cands
        return self.rng.choice(cands) if cands else None

    # -------------------------------------------------------------- agent path

    def agent_read(self) -> dict:
        url = soak_profile.READ_URLS[self.reads % len(soak_profile.READ_URLS)]
        self.reads += 1
        b = self.browser
        t0 = time.monotonic()
        p = subprocess.Popen([str(b.ravel / "bin" / "ravel"), "--json", "read", url, "--space", "automation",
                              "--max-chars", "4000"], env=b.env(), stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                             text=True)
        peak_pss = peak_n = 0
        while p.poll() is None and time.monotonic() - t0 < 120:
            kids = descendants(p.pid, all_procs())
            pss = sum(smaps(k)["pss"] for k in kids)
            peak_pss, peak_n = max(peak_pss, pss), max(peak_n, len(kids))
            time.sleep(0.5)
        if p.poll() is None:
            p.kill()
        out, err = p.communicate()
        ms = (time.monotonic() - t0) * 1000
        ok = False
        chars = 0
        status = ""
        try:
            j = json.loads(out)
            payload = j.get("payload") or j
            content = payload.get("content") or payload.get("markdown") or payload.get("text") or ""
            chars = len(content) if isinstance(content, str) else 0
            status = str(payload.get("status", "")) or ("ok" if chars else "")
            ok = chars > 0
        except (ValueError, AttributeError):
            status = (err or out).strip().splitlines()[-1][:200] if (err or out).strip() else f"exit {p.returncode}"
        time.sleep(10)
        leftovers = [q for q in all_procs() if "--headless-public-read" in cmdline(q)]
        left_pss = sum(smaps(q)["pss"] for q in leftovers)
        auto_rows = [r for r in self.tab_rows().values() if r["space"].lower() == "automation"]
        res = {"url": url, "rc": p.returncode, "ok": ok, "status": status, "chars": chars, "ms": round(ms),
               "peak_reader_procs": peak_n, "peak_reader_pss_mb": mb(peak_pss),
               "leftover_reader_procs": len(leftovers), "leftover_reader_pss_mb": mb(left_pss),
               "automation_tabs_after": len(auto_rows),
               "automation_private_mb_after": round(sum(float(r["private_mb"]) for r in auto_rows), 1)}
        if not ok:
            res["stderr"] = (err or "")[-400:]
        self.event("agent_read", **res)
        log(f"read {url}: ok={ok} {chars} chars in {ms / 1000:.1f}s, peak {mb(peak_pss)} MB, leftovers {len(leftovers)}")
        return res

    # -------------------------------------------------------------- churn (Run B)

    @staticmethod
    def cli_ok(rc: int, out: str, err: str) -> bool:
        text = (out or "") + (err or "")
        return rc == 0 and not re.search(r'"ok"\s*:\s*false|^denied|"status"\s*:\s*"(denied|error)"|ravel error', text, re.M)

    def space_of(self, tid: int) -> str:
        r = self.tab_rows().get(tid)
        return (r or {}).get("space", "") or self.meta.get(tid, {}).get("space", "")

    def churn_once(self) -> None:
        b = self.browser
        rows = self.tab_rows()
        n = len([r for r in rows.values() if r["space"].lower() != "automation"])
        actions = ["wake", "sleep", "fuzz", "switch_space", "agent_tab"]
        if n < 44:
            actions += ["open", "open"]
        if self.churn_opened and n > 36:
            actions += ["close", "close"]
        act = self.rng.choice(actions)
        if act == "open":
            # A Today tab opened the way a launcher does it: switch to a Space, open a history entry.
            space = self.rng.choice([s for s, _ in soak_profile.SPACES])
            try:
                b.exec_item(f"space:{space}")
                url = self.rng.choice(soak_profile.CHURN_URLS)
                host = re.sub(r"^https?://(www\.)?", "", url).split("/")[0]
                r = b.palette({"type": "palette_list", "query": host, "kind": "history", "limit": 5})
                items = ((r.get("result") or {}).get("payload") or {}).get("items") or []
                before = set(self.tab_rows())
                if items:
                    resp = b.exec_item(items[0]["id"])
                    msg = ((resp.get("result") or {}).get("payload") or {}).get("message", "")
                    m = re.search(r"tab (\d+)", str(msg)) or re.search(r"tab (\d+)", json.dumps(resp))
                    if m:
                        self.churn_opened.append(int(m.group(1)))
                    self.event("churn", action="open_history", space=space, item=items[0].get("title", ""),
                               ok=exec_ok(resp), resp=str(msg)[:200])
                else:
                    resp = b.exec_item("action:new-tab")
                    self.event("churn", action="open_new_tab", space=space,
                               ok=exec_ok(resp))
                    m = re.search(r"new tab (\d+)", json.dumps(resp))
                    if m:
                        self.churn_opened.append(int(m.group(1)))
                del before
            except (OSError, ValueError, KeyError) as e:
                self.event("churn", action="open", ok=False, error=str(e))
            time.sleep(8)
            self.go_home()
        elif act == "close":
            tid = self.rng.choice(self.churn_opened)
            space = self.space_of(tid) or "default"
            rc, out, err, ms = b.cli("close-tab", str(tid), "--space", space)
            ok = self.cli_ok(rc, out, err)
            if ok or tid not in self.tab_rows():
                self.churn_opened.remove(tid)
            self.event("churn", action="close_tab", tab=tid, space=space, rc=rc, ok=ok, ms=round(ms),
                       out=(out or err).strip()[-300:])
        elif act == "sleep":
            tid = self.pick("awake") or self.pick("frozen") or self.pick("doze")
            if tid:
                space = self.space_of(tid)
                before, _ = self.fresh_state(tid)
                rc, out, err, ms = b.cli("sleep-tab", "--tab", str(tid), "--space", space)
                time.sleep(2)
                after, _ = self.fresh_state(tid)
                self.event("churn", action="sleep_tab", tab=tid, space=space, rc=rc, ok=self.cli_ok(rc, out, err),
                           state_before=before, state_after=after, ms=round(ms), out=(out or err).strip()[-300:])
        elif act == "wake":
            want = self.rng.choice(["frozen", "frozen", "unloaded", "doze"])
            tid = self.pick(want) or self.pick("any")
            if tid:
                self.wake(tid, f"churn wake ({want})", hold=6)
        elif act == "switch_space":
            space = self.rng.choice([s for s, _ in soak_profile.SPACES if s != "default"])
            try:
                resp = b.exec_item(f"space:{space}")
                self.event("churn", action="switch_space", space=space,
                           ok=exec_ok(resp))
            except (OSError, ValueError) as e:
                self.event("churn", action="switch_space", space=space, ok=False, error=str(e))
            time.sleep(5)
            self.go_home()
        elif act == "agent_tab":
            url = self.rng.choice(soak_profile.READ_URLS)
            rc, out, err, ms = b.cli("--json", "open-tab", url, "--space", "automation")
            tid = None
            try:
                tid = int(json.loads(out).get("payload", {}).get("tab_id"))
            except (ValueError, TypeError, AttributeError):
                m = re.search(r'"tab_id"\s*:\s*"?(\d+)', out or "")
                tid = int(m.group(1)) if m else None
            self.event("churn", action="agent_open_tab", url=url, rc=rc, ok=self.cli_ok(rc, out, err) and bool(tid),
                       ms=round(ms), tab=tid, out=(out or err).strip()[-300:])
            if tid:
                time.sleep(15)
                rc2, out2, err2, ms2 = b.cli("--json", "close-tab", str(tid), "--space", "automation")
                self.event("churn", action="agent_close_tab", tab=tid, rc=rc2, ok=self.cli_ok(rc2, out2, err2),
                           ms=round(ms2), out=(out2 or err2).strip()[-300:])
        elif act == "fuzz":
            self.fuzz()

    def fuzz(self) -> None:
        """Fuzz-like CLI and socket calls. Each one names what must happen; anything else is logged."""
        b = self.browser
        rows = self.tab_rows()
        ids = list(rows) or [1]
        cases = [
            ("exec bogus tab id", lambda: b.exec_item("tab:999999"), "error"),
            ("exec malformed id", lambda: b.exec_item("tab:-1"), "error"),
            ("exec unknown prefix", lambda: b.exec_item("nope:1"), "error"),
            ("exec control chars", lambda: b.exec_item("tab:1\n2"), "error"),
            ("exec huge id", lambda: b.exec_item("tab:" + "9" * 200), "error"),
            ("list unicode query", lambda: b.palette({"type": "palette_list", "query": "Ravel ☃ ‮", "kind": "all",
                                                      "limit": 50}), "ok"),
            ("list huge limit", lambda: b.palette({"type": "palette_list", "query": "", "kind": "all", "limit": 100000}),
             "any"),
            ("list bad kind", lambda: b.palette({"type": "palette_list", "query": "a", "kind": "bogus", "limit": 5}), "any"),
            ("palette junk frame", lambda: b.palette({"type": "does_not_exist"}), "error"),
            ("wake storm", lambda: [b.exec_item(f"tab:{self.rng.choice(ids)}") for _ in range(12)], "any"),
            ("cli read localhost (must refuse)", lambda: b.cli("--json", "read", "http://127.0.0.1:1/",
                                                                "--space", "automation", timeout=60), "refuse"),
            ("cli read file: (must refuse)", lambda: b.cli("--json", "read", "file:///etc/passwd", "--space",
                                                            "automation", timeout=60), "refuse"),
            ("cli read 10.0.0.1 (must refuse)", lambda: b.cli("--json", "read", "http://10.0.0.1/", "--space",
                                                               "automation", timeout=60), "refuse"),
            ("cli tabs unknown space", lambda: b.cli("--json", "tabs", "--space", "no-such-space"), "any"),
            ("cli close-tab unknown", lambda: b.cli("--json", "close-tab", "987654", "--space", "default"), "refuse"),
            ("cli sleep-tab active", lambda: b.cli("--json", "sleep-tab", "--tab", str(self.home_id), "--space",
                                                    "default"), "any"),
            ("cli switch-space", lambda: b.cli("--json", "switch-space", "work"), "any"),
            ("cli status", lambda: b.cli("--json", "status"), "ok"),
            ("cli open-tab ravel: (must refuse)", lambda: b.cli("--json", "open-tab", "ravel://settings", "--space",
                                                                 "automation"), "refuse"),
        ]
        picks = self.rng.sample(cases, k=min(len(cases), self.rng.randint(4, 8)))
        for name, fn, expect in picks:
            t0 = time.monotonic()
            try:
                r = fn()
            except Exception as e:  # noqa: BLE001 - a fuzz call may fail any way; record it
                r = {"exception": repr(e)}
            ms = (time.monotonic() - t0) * 1000
            verdict = "ok"
            summary = ""
            if isinstance(r, tuple):  # cli
                rc, out, err, _ = r
                summary = (out or err).strip()[-200:]
                text = (out or "") + (err or "")
                refused = rc != 0 or re.search(r'"status"\s*:\s*"(denied|error)"|denied|blocked|refus|not allowed|'
                                               r'invalid|unsupported', text, re.I)
                if expect == "refuse" and not refused:
                    verdict = "UNEXPECTED_SUCCESS"
                if expect == "ok" and rc != 0:
                    verdict = "unexpected_failure"
            elif isinstance(r, dict):
                st = (r.get("result") or {}).get("status")
                summary = json.dumps(r)[:200]
                if "exception" in r:
                    verdict = "exception"
                elif expect == "error" and st == "ok" and (r.get("result") or {}).get("payload", {}).get("ok", True):
                    verdict = "unexpected_ok"
            else:
                summary = f"{len(r)} calls" if isinstance(r, list) else str(r)[:100]
            self.event("fuzz", case=name, expect=expect, verdict=verdict, ms=round(ms), summary=summary,
                       shell_alive=b.alive())
        self.go_home()

    # -------------------------------------------------------------- main flow

    def setup(self) -> None:
        a = self.args
        servers, state, bases = probe_server.start(self.out / "probes.jsonl", Path(a.video),
                                                    hosts=len(soak_profile.PROBE_NAMES))
        self.probe_servers, self.probe_state, self.probe_bases = servers, state, bases
        base = ", ".join(bases)
        if a.video_seconds < 600:
            probe_server.FIRST_LOAD["video-paused"]["seek_to"] = min(83.0, a.video_seconds * 0.8)
            probe_server.FIRST_LOAD["video-playing"]["seek_to"] = 2.0
        meta = soak_profile.write_profile(self.sb, bases, self.timers)
        for m in meta:
            m["level"] = soak_profile.effective_level(m["kind"], m["folder_level"], m["tab_level"], self.timers)
            self.meta[m["id"]] = m
            if m["title"] == soak_profile.HOME_TITLE:
                self.home_id = m["id"]
        (self.out / "profile.json").write_text(json.dumps({"timers": self.timers, "tabs": meta}, indent=2))
        # A config the parser rejects would silently run on defaults (automation off, normal timers).
        chk = subprocess.run([str(Path(a.ravel) / "bin" / "raveld"), "--check-config", "--config",
                              str(self.sb / "config" / "ravel" / "config.toml")], capture_output=True, text=True)
        if chk.returncode != 0:
            raise RuntimeError("generated config.toml is invalid: " + (chk.stderr or chk.stdout)[-500:])
        self.reads = 0
        log(f"profile: {len(meta)} tabs in {len(soak_profile.SPACES)} Spaces; probe server {base}")

    def wait_for_palette(self, timeout: float = 90) -> bool:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if not self.browser.alive():
                return False
            try:
                if self.browser.palette_tabs(timeout=5):
                    return True
            except (OSError, ValueError):
                pass
            time.sleep(1)
        return False

    def start_browser(self) -> None:
        b = self.browser
        if b.weston is None or b.weston.poll() is not None:
            b.start_weston()
        b.start()
        if not self.wait_for_palette():
            raise RuntimeError("ravel-shell did not come up:\n" + read(b.log_path)[-3000:])
        self.event("shell_started", pid=b.pid, start=b.starts)
        log(f"ravel-shell pid {b.pid} is up")

    def load_all(self) -> None:
        """Open every tab once (restored tabs only load when shown), then go home."""
        self.phase = "load"
        order = [m["id"] for m in self.meta.values() if m["id"] != self.home_id]
        if self.args.load_limit:
            # A check run: open only the first N tabs (probes first, so wakes still check resume).
            order.sort(key=lambda t: 0 if self.meta[t].get("probe") else 1)
            order = order[:self.args.load_limit]
        for tid in order:
            m = self.meta[tid]
            if self.past_deadline():
                self.event("deadline_reached", during="load", left_unopened=len(order) - order.index(tid))
                log("deadline reached while opening tabs; ending the run")
                return
            # Other workers build on this VM: never push it below a few GB of available memory.
            waited = 0
            while meminfo().get("MemAvailable", 0) < self.args.min_available_gb * 1024 * 1024 and waited < 900:
                if waited == 0:
                    self.event("memory_guard_wait", mem_available_mb=mb(meminfo().get("MemAvailable", 0)))
                time.sleep(15)
                waited += 15
            t0 = time.monotonic()
            try:
                resp = self.browser.exec_item(f"tab:{tid}")
                ok = exec_ok(resp)
            except (OSError, ValueError) as e:
                ok, resp = False, {"error": str(e)}
            dwell = 14 if "heavy" in m.get("note", "") or m.get("probe") else 9
            time.sleep(dwell)
            sc = scopes_for(self.browser.pid).get(tid)
            self.event("load_tab", tab=tid, title=m["title"], ok=ok, scoped=bool(sc and sc.procs),
                       procs=len(sc.procs) if sc else 0, secs=round(time.monotonic() - t0, 1))
            if not self.browser.alive():
                raise RuntimeError("ravel-shell exited while opening tabs")
        self.go_home()
        scopes = all_scopes(self.browser.pid)
        backend = "systemd-cgroup-v2 (ravel-tab scopes present)" if scopes else "NO TAB SCOPES: freezer not working"
        self.event("load_done", scopes=len(scopes), tabs_with_scopes=len(scopes_for(self.browser.pid)), backend=backend)
        log(f"all tabs opened; {len(scopes)} renderer scopes; {backend}")

    def check_alive(self) -> None:
        b = self.browser
        if not b.alive():
            rc = b.proc.returncode if b.proc else None
            tail = read(b.log_path)[-3000:] if b.log_path else ""
            self.event("shell_crash", rc=rc, signal=-rc if isinstance(rc, int) and rc < 0 else None, log_tail=tail)
            log(f"ravel-shell exited (rc {rc}); restarting it")
            leftover = all_scopes(b.pid)
            if leftover:
                self.event("stale_scopes_after_crash", count=len(leftover))
            if b.starts < 5:
                self.start_browser()
                self.go_home()
        elif self.palette_fail_streak >= 6:
            self.event("shell_hang", streak=self.palette_fail_streak)

    def past_deadline(self) -> bool:
        """The absolute end (--deadline-epoch: the VM's forced stop minus a margin) has passed."""
        return bool(self.args.deadline_epoch) and time.time() >= self.args.deadline_epoch

    def low_memory(self) -> bool:
        return meminfo().get("MemAvailable", 0) < self.args.min_available_gb * 1024 * 1024

    def run(self) -> int:
        a = self.args
        self.setup()
        self.start_browser()
        sampler = threading.Thread(target=self.sampler_loop, daemon=True)
        sampler.start()
        try:
            self.load_all()
            self.phase = "soak"
            t_soak = time.monotonic()
            end = t_soak + a.minutes * 60
            if a.deadline_epoch:
                end = min(end, t_soak + max(0.0, a.deadline_epoch - time.time()))
            paused = False
            next_wake = t_soak + a.first_wake * 60
            next_read = t_soak + 2 * 60
            next_churn = t_soak + a.churn_every * 60 if a.churn else float("inf")
            wake_plan = ["frozen", "unloaded-probe", "doze", "frozen-probe", "unloaded", "frozen",
                         "unloaded-probe", "frozen", "unloaded-probe", "frozen-probe"]
            wakes = 0
            while time.monotonic() < end:
                self.check_alive()
                now = time.monotonic()
                if a.quiet_tail and end - now < a.quiet_tail * 60:
                    self.phase = "steady"
                    time.sleep(5)
                    continue
                # Other workers share the VM: no wakes, reads or churn (each can add GBs) while it is
                # short of memory; the sampler keeps recording.
                if self.low_memory():
                    if not paused:
                        self.event("memory_guard_pause", mem_available_mb=mb(meminfo().get("MemAvailable", 0)))
                        paused = True
                    time.sleep(15)
                    continue
                if paused:
                    self.event("memory_guard_resume", mem_available_mb=mb(meminfo().get("MemAvailable", 0)))
                    paused = False
                if now >= next_read:
                    self.agent_read()
                    next_read = now + a.read_every * 60
                elif now >= next_wake:
                    want = wake_plan[wakes % len(wake_plan)]
                    wakes += 1
                    if want == "unloaded-probe":
                        tid = self.pick("unloaded", probe=True) or self.pick("frozen", probe=True)
                    elif want == "frozen-probe":
                        tid = self.pick("frozen", probe=True) or self.pick("frozen")
                    else:
                        tid = self.pick(want) or self.pick("frozen") or self.pick("any")
                    if tid:
                        self.wake(tid, f"scheduled ({want})")
                    next_wake = now + a.wake_every * 60
                elif now >= next_churn:
                    self.churn_once()
                    next_churn = now + a.churn_every * 60 * self.rng.uniform(0.6, 1.4)
                else:
                    time.sleep(2)
            self.phase = "end"
        finally:
            self.finish(sampler)
        return 0

    def finish(self, sampler: threading.Thread) -> None:
        b = self.browser
        self.stop_flag.set()
        sampler.join(timeout=60)
        pid = b.pid
        alive = b.alive()
        rc = b.stop()
        time.sleep(3)
        left = all_scopes(pid) if pid else []
        self.event("shell_stopped", was_alive=alive, rc=rc, stale_scopes=len(left),
                   stale_scope_procs=sum(len(s.procs) for s in left),
                   stale_frozen=sum(1 for s in left if s.frozen))
        # Clean up what a graceful exit left behind, so the next run starts clean.
        for s in left:
            try:
                (s.path / "cgroup.freeze").write_text("0")
            except OSError:
                pass
            subprocess.run(["systemctl", "--user", "stop", s.path.name], capture_output=True, timeout=30)
        b.stop_weston()
        for srv in self.probe_servers:
            srv.shutdown()
        summary = {"label": self.args.label, "minutes": self.args.minutes, "timers": self.timers,
                   "shell_starts": b.starts, "home_tab": self.home_id, "ended": time.strftime("%Y-%m-%dT%H:%M:%S")}
        (self.out / "summary.json").write_text(json.dumps(summary, indent=2))
        log("done")


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--ravel", required=True, help="the .#ravel store path")
    p.add_argument("--weston", required=True, help="weston binary")
    p.add_argument("--video", required=True, help="webm the probe pages play")
    p.add_argument("--video-seconds", type=float, default=3600)
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--label", default="soak")
    p.add_argument("--minutes", type=float, default=60, help="soak length after every tab was opened")
    p.add_argument("--interval", type=float, default=30)
    p.add_argument("--freeze-after", default="1m")
    p.add_argument("--pinned-unload", default="10m")
    p.add_argument("--today-unload", default="5m")
    p.add_argument("--first-wake", type=float, default=9)
    p.add_argument("--wake-every", type=float, default=3.5)
    p.add_argument("--read-every", type=float, default=5)
    p.add_argument("--quiet-tail", type=float, default=0, help="minutes at the end with no actions (steady state)")
    p.add_argument("--churn", action="store_true")
    p.add_argument("--churn-every", type=float, default=3)
    p.add_argument("--seed", type=int, default=48)
    p.add_argument("--min-available-gb", type=float, default=10,
                   help="below this VM MemAvailable, wait before opening a tab and pause wakes, reads and churn")
    p.add_argument("--load-limit", type=int, default=0,
                   help="open only this many tabs in the load phase (0 = all; for short check runs)")
    p.add_argument("--deadline-epoch", type=float, default=0,
                   help="absolute end of the run (unix time), e.g. before the VM's forced stop; 0 = none")
    args = p.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    if not APP_SLICE.is_dir():
        print(f"no user app.slice at {APP_SLICE}: no systemd user manager?", file=sys.stderr)
        return 3
    if not os.path.exists(f"/run/user/{UID}/bus"):
        print("no user D-Bus session bus", file=sys.stderr)
        return 3
    return Soak(args).run()


if __name__ == "__main__":
    sys.exit(main())
