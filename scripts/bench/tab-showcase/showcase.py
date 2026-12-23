#!/usr/bin/env python3
"""RAV-63 tab showcase: one browser, one run of the scenario (on the cloud builder, never a desktop).

Started by scripts/bench/tab-showcase/run.sh, once per browser, with the same site list, the same
order and the same timings. The scenario:

  1. start the browser headful in its own Xvfb, with a throwaway profile and the sleep setting under
     test (Chromium: Memory Saver "Maximum"; Firefox: tab unloading on; Ravel: defaults, or the most
     aggressive presets);
  2. open every site in the list in order, each in a new foreground tab shown for --dwell seconds
     (and photograph it for the render check), then the local probe page;
  3. use 10 tabs: scroll (the Down arrow key, 40 times), play and pause a video, type into a text field,
     through the browser's own automation; photograph each as it was left;
  4. go to the home tab and leave everything alone for --background-min minutes; the last
     --idle-min minutes of that are the idle-CPU window (nothing at all is asked of the browser then);
  5. wake the 10 used tabs one at a time: time from the switch to the first paint (read off the
     virtual screen), and check each came back where it was left (scroll, video time, typed text).

Every 30 s it records the browser's total memory (PSS, and SwapPss, over every process in its
cgroups) and CPU. Writes results.json, samples.csv, opened.csv, wakes.csv and PNGs to --out.
"""

from __future__ import annotations

import argparse
import contextlib
import csv
import json
import os
import re
import signal
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import drivers
import probes
import screen
import sites as site_list

TYPED = "Ravel showcase 63: typed text survives sleep"
PLACEHOLDER_COMM = "ravel-scopehold"
SCROLL_PRESSES = 40


def log(msg: str) -> None:
    print(f"[showcase {time.strftime('%H:%M:%S')}] {msg}", flush=True)


def read(p, default=""):
    try:
        with open(p, errors="replace") as f:
            return f.read()
    except OSError:
        return default


def meminfo() -> dict:
    out = {}
    for line in read("/proc/meminfo").splitlines():
        k, _, rest = line.partition(":")
        try:
            out[k] = int(rest.split()[0])
        except (IndexError, ValueError):
            pass
    return out


def smaps(pid: int) -> dict:
    out = {"pss": 0, "swap_pss": 0, "rss": 0, "private": 0, "lazyfree": 0}
    for line in read(f"/proc/{pid}/smaps_rollup").splitlines():
        k, _, rest = line.partition(":")
        parts = rest.split()
        if not parts or not parts[0].isdigit():
            continue
        kb = int(parts[0])
        if k == "Pss":
            out["pss"] = kb
        elif k == "SwapPss":
            out["swap_pss"] = kb
        elif k == "Rss":
            out["rss"] = kb
        elif k in ("Private_Clean", "Private_Dirty"):
            out["private"] += kb
        elif k == "LazyFree":
            out["lazyfree"] = kb
    return out


def memory_pressure() -> dict:
    """/proc/pressure/memory, the whole machine: avg10 (%) and total stall time (us) for some and full."""
    out = {}
    for line in read("/proc/pressure/memory").splitlines():
        kind, *fields = line.split()
        kv = dict(f.split("=", 1) for f in fields if "=" in f)
        out[f"psi_mem_{kind}_avg10"] = kv.get("avg10", "")
        out[f"psi_mem_{kind}_total_us"] = kv.get("total", "")
    return out


def machine_info() -> dict:
    """The machine settings that change memory results: kernel, swap and zram, swappiness, THP."""
    mi = meminfo()
    zram = {}
    for z in sorted(Path("/sys/block").glob("zram*")):
        algo = read(z / "comp_algorithm").strip()
        zram[z.name] = {"disksize_mb": int(read(z / "disksize").strip() or 0) // 1048576,
                        "algorithm": (re.search(r"\[(\w+)\]", algo) or re.match(r"(\S+)", algo) or [None, algo])[1]}
    cpu = next((ln.split(":", 1)[1].strip() for ln in read("/proc/cpuinfo").splitlines() if ln.startswith("model name")), "")
    return {"kernel": os.uname().release, "cpu": cpu, "cpus": os.cpu_count(),
            "mem_total_mb": mi.get("MemTotal", 0) // 1024, "swap_total_mb": mi.get("SwapTotal", 0) // 1024,
            "swappiness": read("/proc/sys/vm/swappiness").strip(), "zram": zram,
            "thp": read("/sys/kernel/mm/transparent_hugepage/enabled").strip(),
            "psi": bool(read("/proc/pressure/memory"))}


# A memory balloon: N GB of incompressible memory, touched every 20 s so it stays in RAM (zram can't shrink
# random data). The whole machine then behaves like one with N GB less RAM, for every browser's own
# low-memory handling alike (Firefox watches available memory, Ravel watches /proc/pressure/memory).
BALLOON_PY = """
import os, sys, time
n = int(float(sys.argv[1]) * (1 << 30)); b = bytearray(n); step = 1 << 24
for i in range(0, n, step):
    b[i:i + step] = os.urandom(min(step, n - i))
open(sys.argv[2], "w").write("ready")
pages = len(range(0, n, 4096))
while True:
    b[::4096] = os.urandom(pages)
    time.sleep(20)
"""


def cg_usage_usec(cg: Path) -> int:
    for line in read(cg / "cpu.stat").splitlines():
        if line.startswith("usage_usec"):
            return int(line.split()[1])
    return 0


def cg_procs(cg: Path) -> list[int]:
    return [int(x) for x in read(cg / "cgroup.procs").split() if x.isdigit()]


def comm(pid: int) -> str:
    return read(f"/proc/{pid}/comm").strip()


class StoppedError(BaseException):
    """The run was asked to stop (SIGTERM or SIGHUP). Not an Exception: the places that shrug off a page error
    (``except Exception``) must never shrug off this one, or the run would go on after it was told to end."""


class Run:
    def __init__(self, a):
        self.a = a
        self.ending = False  # cleaning up: a stop signal must not break that off
        self.out: Path = a.out
        self.out.mkdir(parents=True, exist_ok=True)
        (self.out / "shots").mkdir(exist_ok=True)
        self.t0 = time.monotonic()
        self.phase = "setup"
        self.events = open(self.out / "events.jsonl", "a", buffering=1)  # noqa: SIM115 (open for the whole run)
        self.samples_f = open(self.out / "samples.csv", "w", newline="", buffering=1)  # noqa: SIM115
        self.samples_w = csv.DictWriter(self.samples_f, [
            "run_s", "wall", "phase", "procs", "pss_mb", "swap_pss_mb", "rss_mb", "private_mb", "cpu_pct",
            "tabs", "awake", "frozen", "unloaded", "mem_available_mb", "swap_used_mb", "load1",
            "lazyfree_mb", "psi_mem_some_avg10", "psi_mem_full_avg10", "psi_mem_some_total_us",
            "psi_mem_full_total_us", "other_cpu_pct", "steal_pct", "other_top", "harness", "build"], extrasaction="ignore")
        self.samples_w.writeheader()
        self.stop = threading.Event()
        self.quiet = threading.Event()  # set during the idle window: ask the browser nothing
        self.states: dict[str, str] = {}
        self.cgroups_seen: set[str] = set()
        self.prev_cpu: tuple[float, dict] | None = None
        self.prev_load: tuple[float, float, dict] | None = None
        self.lock = threading.Lock()
        self.results: dict = {"browser": a.browser, "where": a.where, "started": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
                              "args": {k: str(v) for k, v in vars(a).items()}}
        # Which harness and which browser build made these numbers, and on what machine: in results.json,
        # run_info.json, the first line of events.jsonl, and a column of every CSV.
        # The other browsers' builds are named by browser_version (added at the end) and the pinned nixpkgs.
        is_ravel = a.browser.startswith("ravel")
        self.stamp = {"harness": a.harness_commit + ("-dirty" if a.harness_dirty else ""),
                      "build": (a.build_commit or "-") if is_ravel else "-"}
        self.results["run_info"] = {
            "harness_commit": a.harness_commit, "harness_dirty": a.harness_dirty,
            "ravel_commit": a.build_commit if is_ravel else None,
            "ravel_store_path": a.ravel if is_ravel else None, "browser": a.browser,
            "machine": machine_info(),
            "memory_guard": {"min_available_gb": a.min_available_gb, "min_swap_free_gb": a.min_swap_free_gb,
                             "max_wait_s": a.guard_max_wait, "stop": a.guard_stop},
            "reserve_gb": a.reserve_gb}
        self.write_run_info()
        self.event("run_info", **self.results["run_info"])
        self.balloon = None

    def wait_user_session(self, timeout: float = 300.0) -> None:
        """Wait until the user's systemd manager and session bus are up: Ravel checks for them once at start
        and runs without its tab freezer if they are missing (a VM that has just booted)."""
        bus = Path(os.environ.get("XDG_RUNTIME_DIR", f"/run/user/{os.getuid()}")) / "bus"
        deadline = time.monotonic() + timeout
        state = ""
        while True:
            r = subprocess.run(["systemctl", "--user", "is-system-running"], capture_output=True, text=True,
                               timeout=30, check=False)
            state = r.stdout.strip()
            # The bus only starts when something first uses it, and the service manager joins it a moment
            # later. Ravel asks once, at start, whether the manager is on the bus: as the bus's first user (a VM
            # that has just booted) it is told no and never freezes a tab. A desktop's bus has long been in use.
            on_bus = subprocess.run(["busctl", "--user", "status", "org.freedesktop.systemd1"], capture_output=True,
                                    timeout=30, check=False).returncode == 0
            if bus.exists() and on_bus and state in ("running", "degraded"):
                break
            if time.monotonic() > deadline:
                raise RuntimeError(f"no user session after {timeout:.0f} s (systemd --user: {state or 'no answer'}, "
                                   f"bus {'there' if bus.exists() else 'missing'}, manager on the bus: {on_bus})")
            time.sleep(5)
        self.results["run_info"]["user_session"] = {"systemd_user": state, "bus": str(bus)}

    def write_run_info(self) -> None:
        (self.out / "run_info.json").write_text(json.dumps(self.results["run_info"], indent=1, default=str))

    def start_balloon(self) -> None:
        """--reserve-gb: hold that much incompressible memory outside the browser's cgroups."""
        if self.a.reserve_gb <= 0:
            return
        ready = self.out / "balloon.ready"
        ready.unlink(missing_ok=True)
        logf = open(self.out / "balloon.log", "ab")  # noqa: SIM115 (handed to the child)
        self.balloon = drivers.scope_launch(f"showcase-balloon-{self.a.run_id}",
                                            [sys.executable, "-c", BALLOON_PY, str(self.a.reserve_gb), str(ready)],
                                            dict(os.environ), logf)
        logf.close()
        deadline = time.monotonic() + 600
        while not ready.exists():
            if self.balloon.poll() is not None or time.monotonic() > deadline:
                raise RuntimeError("the memory balloon did not start (see balloon.log)")
            time.sleep(2)
        log(f"memory balloon: holding {self.a.reserve_gb} GB; {meminfo().get('MemAvailable', 0) // 1024} MB left available")
        self.event("balloon_ready", reserve_gb=self.a.reserve_gb, mem_available_mb=meminfo().get("MemAvailable", 0) // 1024)

    def stop_balloon(self) -> None:
        if not self.balloon:
            return
        st = read(f"/proc/{self.balloon.pid}/status")
        kb = {k: int(v.split()[0]) for k, _, v in (ln.partition(":") for ln in st.splitlines()) if k in ("VmRSS", "VmSwap")}
        # Shows the balloon really stayed in RAM: VmSwap should be near 0.
        self.results["run_info"]["balloon_end"] = {"rss_mb": kb.get("VmRSS", 0) // 1024, "swap_mb": kb.get("VmSwap", 0) // 1024}
        drivers.stop_scope(f"showcase-balloon-{self.a.run_id}")
        with contextlib.suppress(Exception):
            self.balloon.kill()
        self.balloon = None

    def now(self) -> float:
        return round(time.monotonic() - self.t0, 1)

    def event(self, kind: str, **kw) -> None:
        self.events.write(json.dumps({"run_s": self.now(), "phase": self.phase, "event": kind, **kw}) + "\n")

    # ------------------------------------------------------------------ measuring
    def family(self) -> list[int]:
        """Every process of the browser: what is in its cgroups (its launch scope; for Ravel also the
        per-tab scopes) and all their descendants (Chromium moves itself into a scope of its own)."""
        parent: dict[int, int] = {}
        for d in os.listdir("/proc"):
            if d.isdigit():
                st = read(f"/proc/{d}/stat")
                c = st.rfind(")")
                if c > 0:
                    try:
                        parent[int(d)] = int(st[c + 2:].split()[1])
                    except (IndexError, ValueError):
                        pass
        children: dict[int, list[int]] = {}
        for pid, pp in parent.items():
            children.setdefault(pp, []).append(pid)
        seen: list[int] = []
        stack = [p for cg in self.d.cgroups() for p in cg_procs(cg)]
        if self.d.proc and self.d.proc.poll() is None:
            stack.append(self.d.proc.pid)  # the browser's main process, wherever it moved itself
        while stack:
            p = stack.pop()
            if p in seen:
                continue
            seen.append(p)
            stack.extend(children.get(p, []))
        shell = getattr(self.d, "shell_pid", 0)
        out = []
        for p in seen:
            if comm(p) == PLACEHOLDER_COMM:  # shares the shell's address space: never counted
                continue
            if shell and p != shell and drivers_shares_memory(shell, p):
                continue
            out.append(p)
        return out

    def cpu_usage(self) -> dict:
        """usage_usec of every cgroup the browser's processes are in (exited processes count too)."""
        cgs = {str(cg) for cg in self.d.cgroups()}
        for p in self.family():
            rel = read(f"/proc/{p}/cgroup").strip().split("::")[-1]
            if rel:
                cgs.add("/sys/fs/cgroup" + rel)
        self.cgroups_seen.update(cgs)
        return {cg: cg_usage_usec(Path(cg)) for cg in cgs}

    def proc_cpu(self) -> dict[int, tuple[str, int]]:
        """Each family process's name and CPU time so far (clock ticks), for the idle-CPU breakdown."""
        out = {}
        for p in self.family():
            st = read(f"/proc/{p}/stat")
            o, c = st.find("("), st.rfind(")")
            if o < 0 or c < 0:
                continue
            f = st[c + 2:].split()
            try:
                out[p] = (st[o + 1:c], int(f[11]) + int(f[12]))
            except (IndexError, ValueError):
                continue
        return out

    def cpu_pct(self, before: tuple[float, dict], after: tuple[float, dict]) -> float:
        dt = after[0] - before[0]
        if dt <= 0:
            return 0.0
        # Only cgroups seen at both ends: a cgroup first seen later may hold usage from before.
        used = sum(max(0, v - before[1][k]) for k, v in after[1].items() if k in before[1])
        return round(used / 1e6 / dt * 100.0, 3)

    def memory(self) -> dict:
        fam = self.family()
        tot = {"pss": 0, "swap_pss": 0, "rss": 0, "private": 0, "lazyfree": 0}
        for p in fam:
            m = smaps(p)
            for k in tot:
                tot[k] += m[k]
        return {"procs": len(fam), **{k: round(v / 1024, 1) for k, v in tot.items()}}

    def other_load(self) -> dict:
        """What else kept the machine busy since the last sample (another build on a shared machine): CPU of
        every process that is neither the browser nor this harness, in % of one core, the busiest three by
        name, and the CPU time the hypervisor took away. Processes that came and went between two samples
        only show in load1. Kept out of every result; it only says whether a run was disturbed."""
        tick = os.sysconf("SC_CLK_TCK")
        now, procs, parent = time.monotonic(), {}, {}
        for d in os.listdir("/proc"):
            if not d.isdigit():
                continue
            st = read(f"/proc/{d}/stat")
            o, c = st.find("("), st.rfind(")")
            f = st[c + 2:].split()
            if o < 0 or c < 0 or len(f) < 13:
                continue
            parent[int(d)] = int(f[1])
            # A kernel worker renames itself after the job at hand (kworker/0:1-events): keep the fixed part.
            name = st[o + 1:c]
            procs[int(d)] = (name.split("-")[0] if name.startswith("kworker") else name, int(f[11]) + int(f[12]))
        mine = set(self.family()) | {os.getpid()}
        for p in list(procs):
            chain, q = [], p
            while q and q not in mine and len(chain) < 64:
                chain.append(q)
                q = parent.get(q, 0)
            if q in mine:
                mine.update(chain)
        if self.balloon:
            mine.add(self.balloon.pid)
        cpu = read("/proc/stat").split("\n", 1)[0].split()
        steal = int(cpu[8]) / tick if len(cpu) > 8 else 0.0
        others = {p: v for p, v in procs.items() if p not in mine}
        prev, self.prev_load = self.prev_load, (now, steal, others)
        if not prev or now <= prev[0]:
            return {}
        dt = now - prev[0]
        used: dict[str, float] = {}
        for p, (name, t) in others.items():
            was = prev[2].get(p)
            t0 = was[1] if was and was[0] == name else 0
            if t > t0:
                used[name] = used.get(name, 0.0) + (t - t0) / tick / dt * 100
        top = sorted(used.items(), key=lambda kv: -kv[1])[:3]
        return {"other_cpu_pct": round(sum(used.values()), 1), "steal_pct": round((steal - prev[1]) / dt * 100, 1),
                "other_top": "; ".join(f"{k} {v:.1f}" for k, v in top if v >= 1)}

    def sample(self) -> dict:
        m = self.memory()
        cur = (time.monotonic(), self.cpu_usage())
        cpu = self.cpu_pct(self.prev_cpu, cur) if self.prev_cpu else ""
        self.prev_cpu = cur
        # Chromium's states cost a chrome://discards tab: up to 2.5 GB and 150% CPU for some seconds with 100
        # tabs open. So they are never read while sampling, only before and after the idle-CPU window.
        costly = isinstance(self.d, drivers.Chromium)
        if not self.quiet.is_set() and not costly:
            try:
                st = self.d.tab_states()
                if not st and getattr(self.d, "discards_rows", None) is not None:
                    self.event("tab_states_unparsed", rows=self.d.discards_rows[:6])
                with self.lock:
                    self.states = st
            except Exception as e:  # noqa: BLE001
                self.event("tab_states_failed", error=repr(e)[:300])
        with self.lock:
            st = dict(self.states)
        vals = list(st.values())
        mi = meminfo()
        row = {"run_s": self.now(), "wall": time.strftime("%Y-%m-%dT%H:%M:%S"), "phase": self.phase,
               "procs": m["procs"], "pss_mb": m["pss"], "swap_pss_mb": m["swap_pss"], "rss_mb": m["rss"],
               "private_mb": m["private"], "cpu_pct": cpu, "tabs": "" if costly else len(vals),
               "awake": "" if costly else sum(v in ("awake", "active") for v in vals),
               "frozen": "" if costly else vals.count("frozen"), "unloaded": "" if costly else vals.count("unloaded"),
               "mem_available_mb": round(mi.get("MemAvailable", 0) / 1024),
               "swap_used_mb": round((mi.get("SwapTotal", 0) - mi.get("SwapFree", 0)) / 1024),
               "load1": read("/proc/loadavg").split()[0] if read("/proc/loadavg") else "",
               "lazyfree_mb": m["lazyfree"], **memory_pressure(), **self.other_load(), **self.stamp}
        self.samples_w.writerow(row)
        return row

    def sampler(self) -> None:
        nxt = time.monotonic()
        while not self.stop.is_set():
            try:
                self.sample()
            except Exception as e:  # noqa: BLE001
                self.event("sampler_error", error=repr(e)[:300])
            nxt += self.a.interval
            self.stop.wait(max(0.0, nxt - time.monotonic()))

    # ------------------------------------------------------------------ helpers
    def content(self):
        return self.disp.frame(self.box)

    def go_home(self, wait: float = 3.0) -> bool:
        self.d.activate(self.home)
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            time.sleep(0.2)
            if screen.frac_color(self.content()) > 0.97:
                time.sleep(wait if wait > 0.5 else 0)
                return True
        return False

    def mem_short(self) -> bool:
        m = meminfo()
        return (m.get("MemAvailable", 0) < self.a.min_available_gb * 1048576
                or (self.a.min_swap_free_gb > 0 and m.get("SwapFree", 0) < self.a.min_swap_free_gb * 1048576))

    def mem_guard(self) -> bool:
        """Before each new tab: wait while the machine is short of memory (RAM or swap below the limits).
        False when it stayed short for --guard-max-wait seconds and --guard-stop is set: open no more sites."""
        waited = 0
        while self.mem_short() and waited < self.a.guard_max_wait:
            if waited == 0:
                m = meminfo()
                self.event("memory_guard_wait", mem_available_mb=m.get("MemAvailable", 0) // 1024,
                           swap_free_mb=m.get("SwapFree", 0) // 1024)
                log(f"memory guard: {m.get('MemAvailable', 0) // 1024} MB available, "
                    f"{m.get('SwapFree', 0) // 1024} MB swap free; waiting before the next tab")
            time.sleep(15)
            waited += 15
        if waited:
            self.results["memory_guard_wait_s"] = self.results.get("memory_guard_wait_s", 0) + waited
        return not (self.a.guard_stop and self.mem_short())

    def js_state(self, tab: str, u: dict):
        """The page's own view of the state (Chromium and Firefox only; Ravel has no page scripting)."""
        sel = json.dumps(u.get("field") or "textarea")
        js = ("(function(){var v=document.querySelector('video'),f=document.querySelector(" + sel + ");"
              "return {y:Math.round(window.scrollY),vt:v?v.currentTime:-1,paused:v?v.paused:null,"
              "text:f?f.value:null};})()")
        try:
            return self.d.eval(tab, js)
        except Exception as e:  # noqa: BLE001
            return {"error": repr(e)[:200]}

    # ------------------------------------------------------------------ the scenario
    def setup(self) -> None:
        a = self.a
        self.servers, self.probe, self.purls = probes.start(self.out / "beacons.jsonl", Path(a.video))
        self.sites = site_list.load(Path(a.sites))[: a.limit or None]
        self.results["sites_file"] = str(a.sites)
        self.results["sites"] = len(self.sites)
        self.disp = screen.Display(Path(a.tools_dir) / "xvfb" / "bin" / "Xvfb", a.display, self.out / "x")
        self.disp.start()
        tools = {"chromium": f"{a.tools_dir}/chromium", "firefox": f"{a.tools_dir}/firefox", "ravel": a.ravel,
                 "helium": a.helium_bin}
        base_env = {k: v for k, v in os.environ.items() if k in ("PATH", "LANG", "TZ", "DBUS_SESSION_BUS_ADDRESS",
                                                                  "XDG_RUNTIME_DIR")}
        base_env.setdefault("LANG", "C.UTF-8")
        # Every browser gets the same fonts: the fonts.conf the Ravel package sets for itself (Inter,
        # DejaVu and the system's fonts). Chromium and Firefox from Nix find none on Debian otherwise.
        fonts = self.ravel_fonts_conf()
        if fonts:
            base_env["FONTCONFIG_FILE"] = fonts
        self.results["fonts_conf"] = fonts
        base_env["HOME"] = str(self.out / "home")
        (self.out / "home").mkdir(exist_ok=True)
        self.d = drivers.make(a.browser, tools, self.out, self.disp.env(), base_env, a.run_id)
        self.used = site_list.used_tabs(self.sites, self.purls)
        if isinstance(self.d, drivers.Ravel):
            urls = [s["url"] for s in self.sites] + [self.purls["probe"]]
            doms = site_list.domains(self.sites) + ["127.0.0.1"]
            self.d.prepare(self.purls["home"], urls, doms)

    def ravel_fonts_conf(self) -> str:
        """The fonts.conf path inside Ravel's launcher. The package's bin/ravel-shell may be a wrapper around
        another wrapper (nightly builds add one for the version), so follow the chain."""
        path, seen = Path(self.a.ravel) / "bin" / "ravel-shell", set()
        while path not in seen and len(seen) < 5:
            seen.add(path)
            try:
                data = path.read_bytes()
            except OSError:
                break
            m = re.search(rb"/nix/store/[a-z0-9]{32}-fonts\.conf", data)
            if m:
                return m.group(0).decode()
            nxt = [Path(x.decode()) for x in re.findall(rb"/nix/store/[a-z0-9]{32}-[A-Za-z0-9._+-]+/bin/ravel-shell", data)]
            path = next((p for p in nxt if p not in seen), path)
        # Without it Chromium and Firefox find no font at all on Debian: not the same pages, and a crash.
        raise RuntimeError(f"no fonts.conf found in {self.a.ravel}/bin/ravel-shell: every browser must get the same fonts")

    def start_browser(self) -> None:
        self.phase = "start"
        self.d.start(self.purls["home"])
        time.sleep(5)
        if isinstance(self.d, drivers.Chromium):
            saver = self.d.set_memory_saver(2)
            self.event("memory_saver", **saver)
            log(f"chromium memory saver: {saver.get('after')}")
            self.d.order = [t["targetId"] for t in self.d.page_targets()]
        if isinstance(self.d, drivers.Ravel):
            self.home = "1"
        elif isinstance(self.d, drivers.Chromium):
            # The tab showing the home page (the target list's order is not the tab order in every build).
            homes = [t["targetId"] for t in self.d.page_targets() if t.get("url", "").startswith(self.purls["home"])]
            self.home = homes[0] if homes else self.d.order[0]
            self.d.order = [self.home] + [t for t in self.d.order if t != self.home]
        else:
            self.home = self.d.handles[0]
        self.d.activate(self.home)
        time.sleep(3)
        full = self.disp.frame()
        screen.save_png(full, self.out / "shots" / "start.png")
        self.box = screen.find_color_box(full)
        if not self.box:
            raise RuntimeError("could not find the home page (magenta) on the screen")
        self.results["content_box"] = self.box
        self.results["version"] = self.d.version()
        self.results["settings"] = self.d.settings_note()
        log(f"{self.results['version']} up; web content at {self.box}")

    def open_all(self) -> None:
        self.phase = "open"
        self.tab_of: dict[str, str] = {}
        rows = []
        targets = [(s["url"], s) for s in self.sites]
        targets.append((self.purls["probe"], {"url": self.purls["probe"], "name": "Probe page", "category": "probe"}))
        stopped = False
        for i, (url, s) in enumerate(targets, start=1):
            if stopped and s.get("category") != "probe":
                continue
            if not self.mem_guard() and s.get("category") != "probe":
                stopped = True
                self.results["opening_stopped_at"] = i
                self.event("opening_stopped_by_memory_guard", at=i)
                log(f"memory guard: still short of memory; opening no more sites (stopped before {i})")
                continue
            t0 = time.monotonic()
            err = ""
            try:
                tab = self.d.open_tab(url)
            except Exception as e:  # noqa: BLE001
                err, tab = repr(e)[:200], ""
            self.tab_of[url] = tab
            time.sleep(self.a.dwell)
            img = self.content()
            shot = self.out / "shots" / f"open-{i:03d}.png"
            screen.save_png(img, shot, max_w=480)
            title = ""
            if tab:
                try:
                    title = self.d.tab_title(tab)
                except Exception:  # noqa: BLE001
                    title = ""
            blank = screen.is_blank(img)
            rows.append({"n": i, "name": s.get("name", ""), "category": s.get("category", ""), "url": url, "tab": tab,
                         "title": title[:120], "blank": int(blank), "magenta": round(screen.frac_color(img), 3),
                         "error": err, "secs": round(time.monotonic() - t0, 1), **self.stamp})
            log(f"opened {i}/{len(targets)} {url} -> {'BLANK' if blank else 'content'} {title[:50]!r} {err}")
            if not self.d.alive():
                raise RuntimeError("the browser exited while opening tabs")
            if i == 3 and hasattr(self.d, "tab_scopes"):
                # Ravel's sleeping needs its per-process tab scopes. A Ravel that found no user session at
                # start turns its freezer off without a word (the Dec 16 aggressive run, right after the
                # VM rebooted): never measure that as if it were the setting under test.
                n = len(self.d.tab_scopes())
                self.results["run_info"]["tab_scopes_after_3_sites"] = n
                if n == 0:
                    raise RuntimeError("Ravel created no ravel-tab-process scopes after 3 sites: its tab freezer is off "
                                       "(no user D-Bus/systemd session when it started?)")
        self.check_blocking()
        with open(self.out / "opened.csv", "w", newline="") as f:
            w = csv.DictWriter(f, list(rows[0].keys()))
            w.writeheader()
            w.writerows(rows)
        self.opened = rows

    def check_blocking(self) -> None:
        """What became of the probe page's decoys: no browser in the comparison may block anything (only
        ravel-as-installed, whose blocker is on, should). Recorded, and fatal when it is not as meant."""
        got = (self.probe.last("probe") or {}).get("decoys") or {}
        self.results["run_info"]["decoys"] = got
        self.event("decoys", **got)
        log(f"content blocking check: {got}")
        blocked = [k for k, v in got.items() if v in ("blocked", "hidden")]
        want = 3 if self.a.browser == "ravel-as-installed" else 0
        if not got or len(blocked) != want:
            raise RuntimeError(f"content blocking is not as meant for {self.a.browser}: {got or 'the probe page did not report'}")

    def use_tabs(self) -> None:
        self.phase = "use"
        self.left: dict[str, dict] = {}
        for u in self.used:
            tab = self.tab_of.get(u["url"])
            if not tab:
                continue
            self.d.activate(tab)
            time.sleep(4)
            ok = {}
            for act in u["actions"]:
                if act == "scroll":
                    # The Down arrow, not Space: since Dec 20 2026 Ravel's automation hands Space to the page as a
                    # scripted key press, which never scrolls. Arrow keys still go through the engine's own input.
                    done = []
                    for _ in range(SCROLL_PRESSES):
                        done.append(self.d.key(tab, "ArrowDown"))
                        time.sleep(0.05)
                    ok[act] = all(done)
                    time.sleep(1)
                elif act == "video":
                    ok[act] = self.d.click(tab, u["play"])
                    time.sleep(10)
                    ok[act] = self.d.click(tab, u["pause"]) and ok[act]
                elif act == "type":
                    ok[act] = self.d.type_text(tab, u["field"], TYPED)
                time.sleep(0.7)
            t_done = time.time()
            time.sleep(3)
            js = self.js_state(tab, u)
            probe = self.probe.last(u["probe"], since=t_done + 1.2) if u.get("probe") else None
            if probe and "scroll" in u["actions"] and float(probe.get("y") or 0) < 100:
                # Then no tab was scrolled, and "back where it was left" would mean nothing in the whole run.
                raise RuntimeError(f"the scroll keys did not scroll the probe page (y = {probe.get('y')})")
            img = self.content()
            screen.save_png(img, self.out / "shots" / f"left-{u['key']}.png", max_w=800)
            self.left[u["key"]] = {"img": img, "js": js, "probe": probe, "action_ok": ok, "tab": tab,
                                   "left_at": time.time()}
            self.event("used", key=u["key"], url=u["url"], actions=u["actions"], ok=ok, js=js, probe=probe)
            log(f"used {u['key']}: {'+'.join(u['actions'])} ok={ok} js={js} "
                f"probe={probe and {k: probe.get(k) for k in ('y', 'vt', 'paused', 'text')}}")
        self.go_home()

    def background(self) -> None:
        self.phase = "background"
        a = self.a
        end = time.monotonic() + a.background_min * 60
        idle_start = end - a.idle_min * 60
        log(f"leaving everything alone for {a.background_min} min (idle-CPU window: the last {a.idle_min} min)")
        while time.monotonic() < idle_start:
            time.sleep(min(30, max(0.1, idle_start - time.monotonic())))
            if not self.d.alive():
                raise RuntimeError("the browser exited in the background phase")
        # A fresh state read just before the window, then nothing is asked of the browser.
        try:
            self.states = self.d.tab_states()
        except Exception as e:  # noqa: BLE001
            self.event("tab_states_failed", error=repr(e)[:300])
        time.sleep(20)  # let the chrome://discards tab (Chromium) close and settle
        self.phase = "idle"
        self.quiet.set()
        c0 = (time.monotonic(), self.cpu_usage())
        p0 = self.proc_cpu()
        mems = []
        while time.monotonic() < end:
            time.sleep(min(30, max(0.1, end - time.monotonic())))
            mems.append(self.memory())
        c1 = (time.monotonic(), self.cpu_usage())
        p1 = self.proc_cpu()
        self.quiet.clear()
        # Where the idle CPU went: by process name (processes alive at both ends) and by cgroup.
        tick = os.sysconf("SC_CLK_TCK")
        by_proc: dict[str, float] = {}
        for pid, (name, t) in p1.items():
            if pid in p0 and p0[pid][0] == name:
                by_proc[name] = by_proc.get(name, 0.0) + (t - p0[pid][1]) / tick
        by_cg = {k.split("/")[-1]: round((v - c0[1][k]) / 1e6, 3) for k, v in c1[1].items() if k in c0[1] and v > c0[1][k]}
        idle_cpu = self.cpu_pct(c0, c1)
        cpu_s = sum(max(0, v - c0[1][k]) for k, v in c1[1].items() if k in c0[1]) / 1e6
        try:
            st = self.d.tab_states()
            self.states = st
        except Exception as e:  # noqa: BLE001
            st = dict(self.states)
            self.event("tab_states_failed", error=repr(e)[:300])
        vals = list(st.values())
        if getattr(self.d, "discards_rows", None):
            self.results["chrome_discards_table"] = self.d.discards_rows  # each tab's state and why
        if not mems:
            mems = [self.memory()]
        last = mems[-1]
        self.results["final"] = {
            "pss_mb": round(sum(m["pss"] for m in mems) / max(1, len(mems)), 1),
            "pss_mb_last": last["pss"], "swap_pss_mb": last["swap_pss"], "rss_mb": last["rss"],
            "private_mb": last["private"], "procs": last["procs"], "lazyfree_mb": last["lazyfree"], **memory_pressure(),
            "idle_cpu_pct": idle_cpu, "idle_cpu_seconds": round(cpu_s, 3), "idle_window_s": round(c1[0] - c0[0], 1),
            "idle_cpu_s_by_process": dict(sorted(((k, round(v, 2)) for k, v in by_proc.items() if v > 0),
                                                 key=lambda kv: -kv[1])[:12]),
            "idle_cpu_s_by_cgroup": dict(sorted(by_cg.items(), key=lambda kv: -kv[1])[:12]),
            "tabs": len(vals), "awake": sum(v in ("awake", "active") for v in vals),
            "frozen": vals.count("frozen"), "unloaded": vals.count("unloaded"), "states": st,
            "load1": read("/proc/loadavg").split()[0]}
        log(f"after {a.background_min} min: PSS {self.results['final']['pss_mb']} MB (+{last['swap_pss']} MB swapped), "
            f"idle CPU {idle_cpu}% ({cpu_s:.2f} CPU-s over {a.idle_min} min); "
            f"{self.results['final']['awake']} awake, {self.results['final']['frozen']} frozen, "
            f"{self.results['final']['unloaded']} unloaded")
        log(f"idle CPU-s by process: {self.results['final']['idle_cpu_s_by_process']}")
        screen.save_png(self.disp.frame(), self.out / "shots" / "asleep.png")

    def wake_all(self) -> None:
        self.phase = "wake"
        rows = []
        for u in self.used:
            k = u["key"]
            left = self.left.get(k)
            if not left:
                continue
            tab = left["tab"]
            self.go_home(wait=2.0)
            state_before = self.states.get(tab, "?")
            before = self.content()
            load_before = self.probe.current_load(u["probe"]) if u.get("probe") else 0
            t_wall = time.time()
            t_send = time.monotonic()
            self.d.activate(tab)
            paint = screen.watch_paint(self.disp, self.box, before, t_send, timeout=self.a.wake_timeout)
            time.sleep(2)
            after = self.content()
            screen.save_png(after, self.out / "shots" / f"woken-{k}.png", max_w=800)
            sim = screen.similarity(after, left["img"])
            js = self.js_state(tab, u)
            row = {"key": k, "url": u["url"], "action": "+".join(u["actions"]), "state_before": state_before,
                   "action_ok": all(left["action_ok"].values()), **paint, "same_view": round(sim, 3),
                   "js_left": json.dumps(left["js"]), "js_woken": json.dumps(js), **self.stamp}
            if u.get("probe"):
                row.update(self.probe_check(u["probe"], left["probe"], load_before, t_wall))
            checks = self.kept(u, row, left["js"], js)
            for act in ("scroll", "video", "type"):
                row[f"kept_{act}"] = checks.get(act, "")
            known = [v for v in checks.values() if v is not None]
            row["kept"] = None if not known else all(known)
            rows.append(row)
            self.event("wake", **row)
            log(f"woke {k} ({state_before}): first content {paint['first_content_ms']} ms, settled {paint['settled_ms']} ms, "
                f"same view {sim:.2f}, kept={row['kept']}")
        self.go_home()
        with open(self.out / "wakes.csv", "w", newline="") as f:
            keys = []
            for r in rows:
                keys += [x for x in r if x not in keys]
            w = csv.DictWriter(f, keys)
            w.writeheader()
            w.writerows(rows)
        self.results["wakes"] = rows

    def probe_check(self, name: str, before: dict | None, load_before: int, t_wall: float) -> dict:
        out = {"probe_reloaded": None, "probe_left": json.dumps(before)}
        deadline = time.monotonic() + 30
        after = None
        while time.monotonic() < deadline:
            bs = [b for b in self.probe.after(name, t_wall) if b.get("vis") == "visible"]
            reloaded = self.probe.current_load(name) > load_before
            # After a reload give the browser's own restore 3 s to happen.
            good = [b for b in bs if not reloaded or b.get("since_load_ms", 0) >= 3000]
            if good:
                after = good[0]
                break
            time.sleep(0.25)
        out["probe_reloaded"] = self.probe.current_load(name) > load_before
        out["probe_woken"] = json.dumps(after)
        return out

    @staticmethod
    def kept(u: dict, row: dict, js_left, js_woken) -> dict:
        """Per action: did the tab come back as it was left? True, False, or None (can't tell).
        The probe page answers from its own reports (every browser the same way); real sites from
        page scripting where the browser has it (Chromium, Firefox; not Ravel)."""
        def num(x, k):
            try:
                return float(x[k])
            except (TypeError, KeyError, ValueError):
                return None
        if u.get("probe"):
            try:
                b, a = json.loads(row["probe_left"]), json.loads(row["probe_woken"])
            except (TypeError, ValueError):
                b = a = None
        else:
            ok = isinstance(js_left, dict) and isinstance(js_woken, dict) and "error" not in js_left \
                and "error" not in js_woken
            b, a = (js_left, js_woken) if ok else (None, None)
        out = {}
        for act in u["actions"]:
            if not b or not a:
                out[act] = None
            elif act == "scroll":
                yb, ya = num(b, "y"), num(a, "y")
                out[act] = None if yb is None or ya is None or yb <= 0 else abs(ya - yb) <= 8
            elif act == "video":
                vb, va = num(b, "vt"), num(a, "vt")
                out[act] = None if vb is None or va is None or vb <= 1 else abs(va - vb) <= 2.0
            elif act == "type":
                out[act] = None if not b.get("text") else a.get("text") == b.get("text")
        return out

    def on_term(self, signum, _frame) -> None:
        # systemctl stop (run.sh on Ctrl-C, a deadline): end the run through its normal cleanup,
        # which also stops the browser's own scopes.
        if not self.ending:
            self.ending = True
            raise StoppedError(f"stopped by signal {signum}")

    def run(self) -> int:
        self.setup()
        try:
            self.wait_user_session()
            self.start_balloon()
            self.start_browser()
            self.results["run_info"]["browser_version"] = self.results.get("version", "")
            self.write_run_info()
            th = threading.Thread(target=self.sampler, daemon=True)
            th.start()
            self.open_all()
            self.use_tabs()
            self.background()
            self.wake_all()
            self.phase = "done"
            self.sample()
            self.results["ended"] = time.strftime("%Y-%m-%dT%H:%M:%S%z")
            self.results["cgroups_counted"] = sorted(c.split("app.slice/")[-1] for c in self.cgroups_seen)
            self.results["ok"] = True
            self.ending = True
        except (Exception, StoppedError) as e:  # noqa: BLE001
            self.ending = True
            self.results["ok"] = False
            self.results["error"] = repr(e)
            log(f"run failed: {e!r}")
            with contextlib.suppress(Exception):
                screen.save_png(self.disp.frame(), self.out / "shots" / "failed.png")
        finally:
            self.ending = True
            self.stop.set()
            with contextlib.suppress(Exception):
                self.stop_balloon()
            self.results["run_info"]["browser_version"] = self.results.get("version", "")
            with contextlib.suppress(Exception):
                self.write_run_info()
            (self.out / "results.json").write_text(json.dumps(self.results, indent=1, default=str))
            fam: list[int] = []
            with contextlib.suppress(Exception):
                fam = self.family()
            with contextlib.suppress(Exception):
                self.d.stop()
            # Browsers that moved themselves into a scope of their own (Chromium, a Flatpak) may outlive
            # the launch scope: end what is left of this run's own process family, nothing else.
            time.sleep(2)
            left = [p for p in fam if os.path.exists(f"/proc/{p}")]
            for sig in (signal.SIGTERM, signal.SIGKILL):
                for p in left:
                    with contextlib.suppress(OSError):
                        os.kill(p, sig)
                if left:
                    time.sleep(3)
                left = [p for p in left if os.path.exists(f"/proc/{p}")]
            self.disp.stop()
            for s in self.servers:
                s.shutdown()
        return 0 if self.results.get("ok") else 1


_KCMP = {"x86_64": 312, "aarch64": 272}.get(os.uname().machine)
_libc = None


def drivers_shares_memory(a: int, b: int) -> bool:
    global _libc
    if _KCMP is None:
        return False
    if _libc is None:
        import ctypes
        _libc = ctypes.CDLL(None, use_errno=True)
    return _libc.syscall(_KCMP, a, b, 1, 0, 0) == 0


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--browser", required=True, choices=["ravel", "ravel-aggressive", "ravel-as-installed", "chromium", "firefox", "helium"])
    p.add_argument("--helium-bin", default="", help="Helium's executable (--browser helium)")
    p.add_argument("--zen-app", default="", help=argparse.SUPPRESS)  # accepted and ignored (Zen was left out)
    p.add_argument("--tools-dir", required=True, help="directory with chromium, firefox, xvfb links")
    p.add_argument("--ravel", default="", help="the .#ravel store path (also the fonts every browser gets)")
    p.add_argument("--sites", required=True)
    p.add_argument("--video", required=True)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--display", type=int, default=63)
    p.add_argument("--run-id", default=time.strftime("%H%M%S"))
    p.add_argument("--limit", type=int, default=0, help="open only the first N sites (a quick check)")
    p.add_argument("--dwell", type=float, default=8.0, help="seconds each new tab is shown")
    p.add_argument("--background-min", type=float, default=130.0)
    p.add_argument("--idle-min", type=float, default=5.0)
    p.add_argument("--interval", type=float, default=30.0)
    p.add_argument("--wake-timeout", type=float, default=30.0)
    # The memory guard is an emergency floor for the shared machine, not a limit on the test: at 8 GB (the
    # first cloud run) it kept the machine out of memory pressure, so neither Ravel's pressure unloading
    # (lifecycle.psi_discard) nor Firefox's unload-on-low-memory ever had a reason to act.
    p.add_argument("--min-available-gb", type=float, default=1.0,
                   help="emergency floor: no new tab while less than this much memory is available (default 1)")
    p.add_argument("--min-swap-free-gb", type=float, default=0.0, help="also wait while free swap is below this")
    p.add_argument("--guard-max-wait", type=float, default=1800.0, help="seconds the memory guard waits per tab")
    p.add_argument("--guard-stop", action="store_true",
                   help="when the guard waited its maximum and memory is still short, open no more sites")
    p.add_argument("--where", default="cloud", help="label for the machine, kept in results.json")
    p.add_argument("--harness-commit", default="unknown", help="git commit of this harness (run.sh fills it in)")
    p.add_argument("--harness-dirty", action="store_true", help="the harness had uncommitted changes")
    p.add_argument("--build-commit", default="", help="git commit Ravel's build was made from")
    p.add_argument("--reserve-gb", type=float, default=0.0,
                   help="hold this much memory in a balloon so the machine acts as one with that much less RAM")
    a = p.parse_args()
    if a.harness_commit == "unknown":
        # Started by hand or by local.sh, from a git checkout: ask git (run.sh passes it, as the VM has no checkout).
        here = str(Path(__file__).resolve().parent)
        try:
            a.harness_commit = subprocess.run(["git", "-C", here, "rev-parse", "--short=12", "HEAD"], capture_output=True,
                                              text=True, timeout=10, check=True).stdout.strip() or "unknown"
            a.harness_dirty = a.harness_dirty or bool(subprocess.run(
                ["git", "-C", here, "status", "--porcelain", "--", "."], capture_output=True, text=True, timeout=10).stdout.strip())
        except (OSError, subprocess.SubprocessError):
            pass

    if not a.ravel:
        p.error("--ravel is required (Ravel's build, and the fonts every browser gets)")
    if a.idle_min >= a.background_min:
        p.error("--idle-min must be shorter than --background-min")
    run = Run(a)
    signal.signal(signal.SIGTERM, run.on_term)
    signal.signal(signal.SIGHUP, run.on_term)
    return run.run()


if __name__ == "__main__":
    sys.exit(main())
