#!/usr/bin/env python3
"""RAV-63 "normal day": one browser, about an hour of everyday use, on the owner's PC.

Started by normal-day.sh, once per browser, one after the other. It uses the 100-tab showcase's own
drivers, screen and way of counting (showcase.Run), so the two numbers can stand side by side. The
scenario, on a fixed clock so that a slow browser gets no extra time:

  1. start with a throwaway profile and first-install settings; prove it is cut off from the owner's session;
  2. open 30 quiet tabs, then 4 busy ones (normal-day.tsv), one every --open-every seconds;
  3. ordinary use: rounds of 5 minutes. Watch the video (1 min), scroll the feed (75 s), write in the
     text editor (1 min), read the article (105 s). The 30 quiet tabs are never touched again;
  4. window "video": the video plays on screen and nothing is touched;
  5. window "background": the video is paused, the article is on screen, nothing is touched. This is the
     everyday number: memory (with swap) and background CPU;
  6. Helium only: its Memory Saver waits 4 hours by default, so the 30 quiet tabs are put to sleep by hand
     through chrome://discards (what the saver itself does to a tab) and window "saver" measures again.

It stops itself, and cleans up, when the owner touches the PC, when available memory falls below
--min-available-gb, or at --stop-at. Its browsers talk to a filtered D-Bus (systemd only, which Ravel's tab
freezer needs), a private sound server with no speakers, and a private X display.
"""

from __future__ import annotations

import argparse
import contextlib
import csv
import fcntl
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import threading
import time
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import drivers
import probes
import screen
import showcase
from showcase import log, read

ROUND_S = 300
# Vimeo's play button shows what a press would do.
PLAY = "button[data-play-button]:has(svg[data-play-icon])"
PAUSE = "button[data-play-button]:has(svg[data-pause-icon])"
EDITOR = ".editor__inner"  # StackEdit's writing area
drivers.KEYS["ArrowUp"] = ("ArrowUp", "ArrowUp", 38, "")
UBLOCK_ID = "blockjmkbacgjkknlgpkjjiijinjdanf"  # Helium's bundled uBlock Origin
REAL_RT = Path(f"/run/user/{os.getuid()}")
TAB_SCOPE = r"ravel-tab-(?:.*-)?%d-[^-]*\.scope"  # of the Ravel with exactly this process number
HOME = Path.home()
# The owner's own places. No process of a test browser may have anything of these open.
OWNER_PATHS = [HOME / ".config/ravel", HOME / ".local/share/ravel", HOME / ".local/state/ravel", HOME / ".cache/Ladybird",
               HOME / ".local/share/Ladybird", HOME / ".config/Ladybird", HOME / ".config/net.imput.helium",
               HOME / ".cache/net.imput.helium", HOME / ".config/chios", REAL_RT, Path("/dev/snd")]  # and no real sound card


class Ravel(drivers.Ravel):
    """First-install settings. Automation is on so the harness can press keys and click in the 4 busy tabs
    (allow_agent_auth: it may act in ordinary tabs, which keep cookies; nothing here is signed in)."""

    def config_toml(self, domains: list[str]) -> str:
        dom = ", ".join(json.dumps(d) for d in sorted(set(domains)))
        extra = "" if self.blockers else "[privacy]\nblock_ads_and_trackers = false\nhide_cookie_popups = false\n"
        return ("# RAV-63 normal day (throwaway profile). Everything not named here is Ravel's default.\n"
                "[automation]\nenabled = true\nallow_agent_auth = true\n\n[automation.spaces.default]\ntrust = \"full-control\"\n"
                f"allow_agent_auth = true\nallowed_domains = [{dom}]\n{extra}")

    def cgroups(self) -> list[Path]:
        return [c for c in super().cgroups() if not c.name.startswith("ravel-tab-") or re.fullmatch(TAB_SCOPE % self.shell_pid, c.name)]

    def offers(self, tab: str, selector: str) -> bool:
        """Is there such an element on the page now? Presses nothing."""
        r = self._sock("automation.sock", {"type": "wait", "tab_id": tab, "selector": selector, "timeout_ms": 1000}, 20)
        res = r.get("result") or {}
        return res.get("status") == "ok" and (res.get("payload") or {}).get("ok") is True


class Helium(drivers.Helium):
    """First-install settings: Memory Saver is on (Balanced) and uBlock Origin is on out of the box."""

    def start(self, home_url: str) -> None:
        prefs: dict = {"helium": {"completed_onboarding": True}}  # else its welcome page covers the first tab
        if not self.blockers:
            prefs["extensions"] = {"settings": {UBLOCK_ID: {"disable_reasons": [1]}}}
        (self.profile / "Default").mkdir(parents=True, exist_ok=True)
        (self.profile / "Default" / "Preferences").write_text(json.dumps(prefs) + "\n")
        super().start(home_url)

    def offers(self, tab: str, selector: str) -> bool:
        """Is there such an element on the page now? Presses nothing."""
        return self.eval(tab, f"!!document.querySelector({json.dumps(selector)})") is True

    def _page(self, url: str, js: str, wait: float = 3.0):
        """Open a browser page in a background tab, run js there, close it."""
        tid = self.cdp.send("Target.createTarget", {"url": url, "background": True})["targetId"]
        try:
            time.sleep(wait)
            sid = self._session(tid)
            try:
                r = self.cdp.send("Runtime.evaluate", {"expression": js, "returnByValue": True, "awaitPromise": True},
                                  session=sid, timeout=60)
                return r.get("result", {}).get("value")
            finally:
                self._detach(sid)
        finally:
            with contextlib.suppress(Exception):
                self.cdp.send("Target.closeTarget", {"targetId": tid})

    def saver_prefs(self) -> list:
        """The Memory Saver settings as they are (read, never changed)."""
        return self._page("chrome://settings/performance",
                          "new Promise(r=>chrome.settingsPrivate.getAllPrefs(p=>r(p.filter(x=>/performance_tuning/"
                          ".test(x.key)).map(x=>[x.key,x.value]))))") or []

    def extensions(self) -> list:
        """What the profile says about each extension after a run: id, name, turned off or not."""
        out = []
        for f in ("Preferences", "Secure Preferences"):
            with contextlib.suppress(OSError, ValueError):
                st = json.loads((self.profile / "Default" / f).read_text()).get("extensions", {}).get("settings", {})
                out += [{"id": k, "name": (v.get("manifest") or {}).get("name", ""),
                         "disable_reasons": v.get("disable_reasons", [])} for k, v in st.items()]
        return out

    def discard(self, urls: list[str]) -> dict:
        """Click "Proactive Discard" (what Memory Saver does) for each of these pages on chrome://discards."""
        js = r"""(async function(want){
  function all(n, sel, acc){ if(!n) return acc; if(n.shadowRoot) all(n.shadowRoot, sel, acc);
    for(const c of n.children||[]){ if(c.matches(sel)) acc.push(c); all(c, sel, acc);} return acc; }
  const done=[], missed=[];
  for(const u of want){
    const row=all(document.body,'tr',[]).find(r=>(r.innerText||'').includes(u));
    const bs=row ? all(row,'[is=action-link],button,a,.discard-link',[]) : [];
    const b=['proactive discard','discard','urgent discard'].map(w=>bs.find(x=>(x.innerText||'').replace(/[\[\]]/g,'').trim().toLowerCase()===w)).find(x=>x);
    if(b){ b.click(); done.push(u); await new Promise(r=>setTimeout(r,250)); } else missed.push([u,row?row.innerText.slice(0,300):null]);
  }
  await new Promise(r=>setTimeout(r,1500));
  return {done, missed};
})(%s)""" % json.dumps(urls)
        return self._page("chrome://discards", js) or {}


class Stop(BaseException):
    """The run must end now. Not an Exception: the places that shrug off a failed click or a slow page
    (``except Exception``) must never shrug off this one, or the run would go on while the owner uses the PC."""


class Day(showcase.Run):
    def __init__(self, a):
        super().__init__(a)
        self.helpers: list[subprocess.Popen] = []
        self.stop_reason = ""
        self.ending = False  # cleaning up: a second stop signal must not break that off
        self.results["scenario"] = {k: getattr(a, k) for k in ("open_every", "rounds", "video_min", "settle_min",
                                                               "background_min", "saver_min", "blockers", "test")}

    # ---------------------------------------------------------------- cut off from the owner's session
    def helper(self, argv: list, env: dict | None = None, **kw) -> subprocess.Popen:
        with open(self.out / "helpers.log", "ab") as f:
            p = subprocess.Popen([str(x) for x in argv], env=env, stdin=subprocess.DEVNULL, stdout=kw.pop("stdout", f),
                                 stderr=f, start_new_session=True, **kw)
        self.helpers.append(p)
        return p

    def private_env(self) -> dict:
        """The whole environment a test browser gets. Nothing of the owner's session is passed on."""
        t, sb = Path(self.a.tools_dir), self.out / "private"
        for d in ("home", "config", "data", "state", "cache", "run", "t"):  # "t": Helium's socket path there has 107 characters at most
            (sb / d).mkdir(parents=True, exist_ok=True)
        os.chmod(sb / "run", 0o700)
        bus = sb / "bus"
        self.helper([t / "xdg-dbus-proxy/bin/xdg-dbus-proxy", f"unix:path={REAL_RT}/bus", bus, "--filter",
                     "--talk=org.freedesktop.systemd1"])
        pulse = sb / "pulse.sock"
        self.helper([t / "pulseaudio/bin/pulseaudio", "-n", "--daemonize=no", "--exit-idle-time=-1", "--use-pid-file=no",
                     "--disable-shm=yes", "-L", "module-null-sink sink_name=quiet",
                     "-L", f"module-native-protocol-unix auth-anonymous=1 socket={pulse}"],
                    env={"PATH": os.environ.get("PATH", ""), "HOME": str(sb / "home"), "XDG_RUNTIME_DIR": str(sb / "run"),
                         "DBUS_SESSION_BUS_ADDRESS": "disabled:", "LANG": "C.UTF-8"})
        deadline = time.monotonic() + 15
        while not (bus.exists() and pulse.exists()):
            if time.monotonic() > deadline or any(p.poll() is not None for p in self.helpers):
                raise RuntimeError("the private D-Bus filter or sound server did not start (helpers.log)")
            time.sleep(0.1)
        alsa = sb / "asound.conf"
        self.pulse = f"unix:{pulse}"
        # Helium's package speaks ALSA only. This hands its sound to the same private server, which takes it in
        # real time; ALSA's own "null" device takes it at once, and then videos race along at 20 times their speed.
        plug = t / "alsa-plugins/lib/alsa-lib/libasound_module"
        alsa.write_text("".join(f'{k}_type.pulse {{ lib "{plug}_{k}_pulse.so" }}\n{k}.!default {{ type pulse server "{self.pulse}" }}\n'
                                for k in ("pcm", "ctl")))
        return {"PATH": os.environ.get("PATH", ""), "LANG": "C.UTF-8", "TZ": os.environ.get("TZ", ":/etc/localtime"),
                "HOME": str(sb / "home"), "XDG_CONFIG_HOME": str(sb / "config"), "XDG_DATA_HOME": str(sb / "data"),
                "XDG_STATE_HOME": str(sb / "state"), "XDG_CACHE_HOME": str(sb / "cache"),
                "XDG_RUNTIME_DIR": str(sb / "run"), "TMPDIR": str(sb / "t"),
                "DBUS_SESSION_BUS_ADDRESS": f"unix:path={bus}", "DBUS_SYSTEM_BUS_ADDRESS": "unix:path=/nonexistent",
                "PULSE_SERVER": self.pulse, "PIPEWIRE_REMOTE": "/nonexistent", "ALSA_CONFIG_PATH": str(alsa)}

    def own_scope(self, name: str) -> bool:
        """This run's launch scope, its Ravel's tab scopes, or the scope its Chromium moved itself into. The
        owner's browsers have scopes with the same names but other process numbers."""
        shell = getattr(self.d, "shell_pid", 0)
        return name == f"{self.d.unit}.scope" or bool(shell and re.fullmatch(TAB_SCOPE % shell, name)) \
            or bool(self.d.proc and re.fullmatch(rf"app-.*-{self.d.proc.pid}\.scope", name))

    def write_cgroups(self) -> None:
        """For normal-day.sh, which stops what a killed run left behind: this run's own scopes and no others."""
        names = {f"{self.d.unit}.scope"} | {n for n in (c.split("/")[-1] for c in list(self.cgroups_seen)) if self.own_scope(n)}
        tmp = self.out / "cgroups.txt.new"  # whole or not at all, also when killed right here
        tmp.write_text("\n".join(sorted(names)) + "\n")
        tmp.replace(self.out / "cgroups.txt")

    def note_moved_scope(self) -> None:
        """Helium moves itself out of its launch scope as it starts. Put the new scope on the list at once: the
        readings that find it otherwise begin only when the browser is up."""
        until = time.monotonic() + 30
        while not self.stop.wait(0.2) and time.monotonic() < until:
            scope = read(f"/proc/{self.d.proc.pid}/cgroup").strip().split("::")[-1] if self.d.proc else ""
            if scope.split("/")[-1].startswith("app-") and self.own_scope(scope.split("/")[-1]):
                self.cgroups_seen.add("/sys/fs/cgroup" + scope)
                return self.write_cgroups()
        return None

    def check_isolation(self, when: str) -> None:
        """Prove it from the outside, from /proc: every process of the test browser sits in this run's own
        cgroups, has nothing of the owner's open, and is connected to no socket of the owner's session."""
        bad, fam = [], self.family()
        own = {str(cg) for cg in self.d.cgroups()}
        envs: dict[str, set] = {}
        inodes: set[str] = set()
        cgs = set()
        graphics: set[str] = set()  # the card's device files and drivers in use: is it the card or the CPU that draws?
        unread = 0
        for p in fam:
            rel = read(f"/proc/{p}/cgroup").strip().split("::")[-1]
            cgs.add(rel.split("/")[-1])
            if "/sys/fs/cgroup" + rel not in own and not self.own_scope(rel.split("/")[-1]):
                bad.append(f"pid {p} ({showcase.comm(p)}) is in {rel}")
            for kv in read(f"/proc/{p}/environ").split("\0"):
                k, _, v = kv.partition("=")
                if k in ("HOME", "DISPLAY", "WAYLAND_DISPLAY", "HYPRLAND_INSTANCE_SIGNATURE", "PULSE_SERVER",
                         "DBUS_SESSION_BUS_ADDRESS") or k.startswith("XDG_"):
                    envs.setdefault(k, set()).add(v)
            paths = []
            try:
                for fd in os.listdir(f"/proc/{p}/fd"):
                    with contextlib.suppress(OSError):
                        paths.append(os.readlink(f"/proc/{p}/fd/{fd}"))
            except OSError:
                unread += 1
            for t in paths:
                if m := re.match(r"socket:\[(\d+)\]", t):
                    inodes.add(m.group(1))
                if any(t == str(o) or t.startswith(f"{o}/") for o in OWNER_PATHS):
                    bad.append(f"pid {p} ({showcase.comm(p)}) has {t} open")
                if t.startswith(("/dev/dri/", "/dev/nvidia")):
                    graphics.add(f"{showcase.comm(p)}: {t}")
            for lib in set(re.findall(r"/\S*/(lib(?:vulkan_|nvidia-|GLX_|EGL_|gallium|LLVM)[^/\s]*)", read(f"/proc/{p}/maps"))):
                graphics.add(f"{showcase.comm(p)}: {lib}")
        # Unix sockets: which listening socket each connection of ours leads to (ss: local inode, peer inode).
        peers = set()
        ss = subprocess.run(["ss", "-xaH"], capture_output=True, text=True, check=False).stdout
        by_inode = {}
        for ln in ss.splitlines():
            f = ln.split()
            if len(f) >= 8:
                by_inode[f[5]] = (f[4], f[7])
        for i in inodes:
            if i in by_inode:
                peer = by_inode.get(by_inode[i][1], ("?", ""))[0]
                if peer not in ("*", "?"):
                    peers.add(peer)
        for s in peers:
            if s.startswith(f"{REAL_RT}/") or re.match(r"@?/tmp/\.X11-unix/X", s) and not s.endswith(f"X{self.a.display}"):
                bad.append(f"connected to {s}")
        for k, vs in envs.items():
            for v in vs:
                if k == "DISPLAY" and v != self.disp.name or k in ("WAYLAND_DISPLAY", "HYPRLAND_INSTANCE_SIGNATURE") and v \
                        or k != "DISPLAY" and k in ("HOME", "PULSE_SERVER", "DBUS_SESSION_BUS_ADDRESS", "XDG_CONFIG_HOME",
                                                    "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR") \
                        and str(self.out) not in v:
                    bad.append(f"environment {k}={v}")
        rec = {"when": when, "processes": len(fam), "unreadable": unread, "cgroups": sorted(cgs),
               "environment": {k: sorted(v) for k, v in sorted(envs.items())}, "socket_peers": sorted(peers), "graphics": sorted(graphics),
               "problems": bad}
        self.results.setdefault("isolation", []).append(rec)
        self.event("isolation", **rec)
        if bad or not fam or unread == len(fam):
            raise RuntimeError(f"not cut off from the owner's session ({when}): {bad[:5] or 'nothing could be read'}")
        log(f"cut off from the owner's session ({when}): {len(fam)} processes, {len(cgs)} own cgroups, no problem")

    # ---------------------------------------------------------------- stopping early
    def on_signal(self, signum, _frame) -> None:
        self.stop_reason = self.stop_reason or f"stopped by signal {signum}"
        if not self.ending:
            raise Stop(self.stop_reason)

    def check_stop(self) -> None:
        """Second line of defence, should the exception from the signal get lost: the scenario asks here at every step."""
        if self.stop_reason and not self.ending:
            raise Stop(self.stop_reason)

    def halt(self, why: str) -> None:
        """Called by the watchers' threads: end the run. Asks again every 5 s until the run is ending."""
        if self.stop_reason:
            return
        self.stop_reason = why
        log(f"stopping: {why}")
        self.event("stopping", why=why)
        while not self.ending and not self.stop.is_set():
            os.kill(os.getpid(), signal.SIGTERM)
            self.stop.wait(5)

    def watch_owner(self) -> None:
        """swayidle (no window; it only listens) says when the keyboard or mouse is used."""
        env = dict(os.environ, XDG_RUNTIME_DIR=str(REAL_RT))
        p = self.helper([Path(self.a.tools_dir) / "swayidle/bin/swayidle", "-w", "-C", "/dev/null", "timeout", "5", "echo idle",
                         "resume", "echo active"], env=env, stdout=subprocess.PIPE)
        fcntl.fcntl(p.stdout, fcntl.F_SETFL, fcntl.fcntl(p.stdout, fcntl.F_GETFL) | os.O_NONBLOCK)
        idle, since, bumps = False, time.monotonic(), []
        while not self.stop.is_set():
            self.stop.wait(0.5)
            for w in (p.stdout.read() or b"").decode().split():
                idle, since = w == "idle", time.monotonic()
                if not idle:
                    bumps = [t for t in bumps if since - t < 60] + [since]
                    self.event("owner_input", count_last_minute=len(bumps))
            if p.poll() is not None:
                return self.halt("the watcher for the owner's keyboard and mouse ended")
            # One knock on the desk is over in 5 s. Anything longer, or a second one within a minute, is a person.
            if not idle and time.monotonic() - since > 8 or len(bumps) >= 2:
                return self.halt("the owner is using the PC")
        return None

    def watch_machine(self) -> None:
        """Every 2 s: the memory floor and the time limit. Every 10 s: how busy the rest of the PC is."""
        tick = os.sysconf("SC_CLK_TCK")
        f = open(self.out / "machine.csv", "w", newline="", buffering=1)  # noqa: SIM115
        w = csv.writer(f)
        w.writerow(["run_s", "phase", "mem_available_mb", "swap_free_mb", "load1", "own_cpu_pct", "other_cpu_pct"])
        prev = None
        n = 0
        while not self.stop.is_set():
            mi = showcase.meminfo()
            avail = mi.get("MemAvailable", 0) / 1048576
            if avail < self.a.min_available_gb:
                return self.halt(f"available memory fell to {avail:.1f} GB (floor {self.a.min_available_gb} GB)")
            if self.a.stop_at and time.time() >= self.a.stop_at:
                return self.halt("the time limit was reached")
            if n % 5 == 0:
                c = [int(x) for x in read("/proc/stat").split("\n", 1)[0].split()[1:9]]
                cur = (time.monotonic(), (sum(c) - c[3] - c[4]) / tick, self.cpu_usage())
                if prev:
                    own = self.cpu_pct((prev[0], prev[2]), (cur[0], cur[2]))
                    allp = (cur[1] - prev[1]) / (cur[0] - prev[0]) * 100
                    w.writerow([self.now(), self.phase, round(avail * 1024), mi.get("SwapFree", 0) // 1024,
                                read("/proc/loadavg").split()[0], own, round(max(0.0, allp - own), 1)])
                prev = cur
                self.write_cgroups()
            n += 1
            self.stop.wait(2)
        return None

    # ---------------------------------------------------------------- measuring
    def alone(self) -> dict:
        """PSS splits a page among every process that maps it, the owner's own Ravel or Helium too, so a test
        browser looks lighter while the owner's runs from the same package. Here each file page that this
        browser has in memory counts once and in full, whoever else maps it."""
        parts = {"anon": 0, "file": 0, "shmem": 0, "swap": 0}
        files: dict[tuple, np.ndarray] = {}
        page = os.sysconf("SC_PAGE_SIZE")
        for p in self.family():
            for ln in read(f"/proc/{p}/smaps_rollup").splitlines():
                k, _, v = ln.partition(":")
                key = {"Pss_Anon": "anon", "Pss_File": "file", "Pss_Shmem": "shmem", "SwapPss": "swap"}.get(k)
                if key:
                    parts[key] += int(v.split()[0])
            try:
                pm = os.open(f"/proc/{p}/pagemap", os.O_RDONLY)
            except OSError:
                continue
            for ln in read(f"/proc/{p}/maps").splitlines():
                f = ln.split(None, 5)
                if len(f) < 6 or f[4] == "0" or re.match(r"/memfd:|/dev/|/SYSV|\[", f[5]):
                    continue
                lo, hi = (int(x, 16) for x in f[0].split("-"))
                with contextlib.suppress(OSError):
                    raw = np.frombuffer(os.pread(pm, (hi - lo) // page * 8, lo // page * 8), dtype=np.uint64)
                    here = ((raw >> np.uint64(63)) & (raw >> np.uint64(61)) & np.uint64(1)).astype(bool)
                    first = int(f[2], 16) // page
                    have = files.get((f[3], f[4]), np.zeros(0, dtype=bool))
                    if len(have) < first + len(here):
                        have = np.concatenate([have, np.zeros(first + len(here) - len(have), dtype=bool)])
                    have[first:first + len(here)] |= here
                    files[(f[3], f[4])] = have
            os.close(pm)
        whole = sum(int(v.sum()) for v in files.values()) * page // 1024
        out = {f"{k}_mb": round(v / 1024, 1) for k, v in parts.items()}
        out["file_once_mb"] = round(whole / 1024, 1)
        out["pss_plus_swap_mb"] = round(sum(parts.values()) / 1024, 1)
        out["alone_mb"] = round((parts["anon"] + parts["shmem"] + parts["swap"] + max(whole, parts["file"])) / 1024, 1)
        return out

    def states_now(self) -> dict:
        try:
            self.states = self.d.tab_states()
        except Exception as e:  # noqa: BLE001
            self.event("tab_states_failed", error=repr(e)[:300])
        quiet = [self.states.get(self.tab_of.get(s["url"], ""), "?") for s in self.sites if s["role"] == "quiet"]
        return {"quiet": {k: quiet.count(k) for k in sorted(set(quiet))},
                "busy": {s["role"]: self.states.get(self.tab_of.get(s["url"], ""), "?") for s in self.sites if s["role"] != "quiet"}}

    def window(self, name: str, minutes: float) -> None:
        """Hands off: nothing is asked of the browser. CPU from its cgroups, memory every 30 s."""
        before = self.states_now()
        time.sleep(min(20, minutes * 20))  # let the page that lists tab states close again (Helium)
        self.phase = name
        self.quiet.set()
        start = time.monotonic()
        end = start + minutes * 60
        mem_interval = 30.0
        next_mem = start + mem_interval
        img0, c0, p0, mems, moved = self.content(), (start, self.cpu_usage()), self.proc_cpu(), [], 0
        while time.monotonic() < end:
            self.check_stop()
            now = time.monotonic()
            time.sleep(min(15.0, max(0.1, end - now)))
            now = time.monotonic()
            img = self.content()
            moved += screen._changed(img, img0) > 0.01
            img0 = img
            if now >= next_mem or now >= end:
                mems.append(self.memory())
                while next_mem <= now:
                    next_mem += mem_interval
        if not mems:
            mems.append(self.memory())
        c1, p1 = (time.monotonic(), self.cpu_usage()), self.proc_cpu()
        self.quiet.clear()
        self.phase = f"after-{name}"
        tick = os.sysconf("SC_CLK_TCK")
        by: dict[str, float] = {}
        for pid, (nm, t) in p1.items():
            if pid in p0 and p0[pid][0] == nm:
                by[nm] = by.get(nm, 0.0) + (t - p0[pid][1]) / tick
        tot = [m["pss"] + m["swap_pss"] for m in mems]
        res = {"minutes": round((c1[0] - c0[0]) / 60, 2), "cpu_pct": self.cpu_pct(c0, c1),
               "memory_mb": round(sum(tot) / len(tot), 1), "memory_mb_min": min(tot), "memory_mb_max": max(tot),
               "pss_mb": round(sum(m["pss"] for m in mems) / len(mems), 1),
               "swap_pss_mb": round(sum(m["swap_pss"] for m in mems) / len(mems), 1), "procs": mems[-1]["procs"],
               "cpu_s_by_process": dict(sorted(((k, round(v, 2)) for k, v in by.items() if v > 0), key=lambda kv: -kv[1])[:12]),
               "screen_changed_looks": int(moved), "sound": self.sound(), "tabs": before, "counted_once": self.alone(),
               "psi": showcase.memory_pressure()}
        self.results.setdefault("windows", {})[name] = res
        self.event("window", name=name, **res)
        screen.save_png(self.disp.frame(), self.out / "shots" / f"window-{name}.png")
        log(f"window {name}: {res['memory_mb']} MB ({res['pss_mb']} + {res['swap_pss_mb']} swapped; counted once "
            f"{res['counted_once']['alone_mb']}), CPU {res['cpu_pct']}% of a core, tabs {before}")

    def sound(self) -> list:
        """The streams that play into the private, speakerless sound server."""
        r = subprocess.run([f"{self.a.tools_dir}/pulseaudio/bin/pactl", "-f", "json", "list", "sink-inputs"],
                           env={"PULSE_SERVER": self.pulse, "HOME": str(self.out), "LANG": "C.UTF-8"}, capture_output=True,
                           text=True, timeout=10, check=False)
        try:
            return [{"corked": s.get("corked"), "mute": s.get("mute"),
                     "app": s.get("properties", {}).get("application.name", "")} for s in json.loads(r.stdout or "[]")]
        except ValueError:
            return []

    # ---------------------------------------------------------------- the scenario
    def setup(self) -> None:
        a = self.a
        self.sites = []
        for ln in Path(a.sites).read_text().splitlines():
            if ln.strip() and not ln.startswith("#"):
                role, name, url = ln.split("\t")
                self.sites.append({"role": role, "category": role, "name": name, "url": url})
        if a.quiet_tabs:
            q = [s for s in self.sites if s["role"] == "quiet"][:a.quiet_tabs]
            self.sites = q + [s for s in self.sites if s["role"] != "quiet"]
        self.busy = {s["role"]: s for s in self.sites if s["role"] != "quiet"}
        self.results["pages"] = self.sites
        self.servers, self.probe, self.purls = probes.start(self.out / "beacons.jsonl", self.out / "none", port=8764)
        self.disp = screen.Display(Path(a.tools_dir) / "xvfb/bin/Xvfb", a.display, self.out / "x")
        self.disp.start()
        env = self.private_env()
        self.results["fonts_conf"] = fonts = self.ravel_fonts_conf()
        if fonts:
            env["FONTCONFIG_FILE"] = fonts
        cls = Ravel if a.browser == "ravel" else Helium
        self.d = cls({"ravel": a.ravel, "helium": a.helium_bin}, self.out, self.disp.env(), env, a.run_id)
        self.d.blockers = a.blockers == "shipped"
        if a.browser == "ravel":
            hosts = [s["url"].split("/")[2] for s in self.busy.values()]
            self.d.prepare(self.purls["home"], [s["url"] for s in self.sites], [re.sub(r"^www\.", "", h) for h in hosts])

    def start_browser(self) -> None:
        self.phase = "start"
        self.write_cgroups()  # before there is anything to leave behind
        if self.a.browser == "helium":
            threading.Thread(target=self.note_moved_scope, daemon=True).start()
        self.d.start(self.purls["home"])
        time.sleep(5)
        if self.a.browser == "ravel":
            self.home = "1"
        else:
            homes = [t["targetId"] for t in self.d.page_targets() if t.get("url", "").startswith(self.purls["home"])]
            self.results["tabs_at_start"] = [t.get("url", "")[:120] for t in self.d.page_targets()]
            self.home = homes[0]
            self.d.order = [self.home]
            self.results["memory_saver"] = self.d.saver_prefs()
        self.d.activate(self.home)
        time.sleep(3)
        full = self.disp.frame()
        screen.save_png(full, self.out / "shots" / "start.png")
        self.box = screen.find_color_box(full)
        if not self.box:
            raise RuntimeError("could not find the home page (magenta) on the screen")
        self.results["content_box"] = self.box
        self.results["version"] = self.results["run_info"]["browser_version"] = self.d.version()
        self.results["settings"] = self.d.settings_note() if self.a.browser == "ravel" else json.dumps(self.results["memory_saver"])
        self.write_run_info()
        log(f"{self.results['version']} up; web content at {self.box}")

    def at(self, t: float) -> None:
        """Wait for a point on the scenario's clock; note when the browser is behind it."""
        self.check_stop()
        late = time.monotonic() - t
        if late > 2:
            self.event("behind_schedule", seconds=round(late, 1))
        time.sleep(max(0.0, -late))
        if not self.d.alive():
            raise RuntimeError("the browser exited")

    def open_all(self) -> None:
        self.phase = "open"
        self.tab_of, rows, t0 = {}, [], time.monotonic()
        for i, s in enumerate(self.sites):
            self.at(t0 + i * self.a.open_every)
            err = ""
            try:
                self.tab_of[s["url"]] = self.d.open_tab(s["url"])
            except Exception as e:  # noqa: BLE001
                err = repr(e)[:200]
            time.sleep(max(1.0, t0 + (i + 1) * self.a.open_every - 1.5 - time.monotonic()))
            img = self.content()
            screen.save_png(img, self.out / "shots" / f"open-{i + 1:02d}.png", max_w=480)
            title = ""
            with contextlib.suppress(Exception):
                title = self.d.tab_title(self.tab_of[s["url"]])
            rows.append({"n": i + 1, **{k: s[k] for k in ("role", "name", "url")}, "title": title[:120],
                         "blank": int(screen.is_blank(img)), "error": err, **self.stamp})
            log(f"opened {i + 1}/{len(self.sites)} {s['url']} -> {'BLANK' if rows[-1]['blank'] else 'content'} {title[:50]!r} {err}")
            if i == 2 and self.a.browser == "ravel" and not self.d.tab_scopes():
                raise RuntimeError("Ravel made no tab scopes: its tab freezer is off, so this would not be its normal self")
        with open(self.out / "opened.csv", "w", newline="") as f:
            w = csv.DictWriter(f, list(rows[0]))
            w.writeheader()
            w.writerows(rows)

    def moving(self) -> bool:
        """Is the picture changing (a playing video)? Looked at twice a second for 3 s."""
        a, hits = self.content(), 0
        for _ in range(6):
            time.sleep(0.5)
            b = self.content()
            hits += screen._changed(a, b) > 0.004
            a = b
        return hits >= 4

    def offers(self, selector: str) -> bool:
        with contextlib.suppress(Exception):
            return self.d.offers(self.tab_of[self.busy["video"]["url"]], selector)
        return False

    def play(self, want: bool) -> bool:
        """Press the player's play or pause button until the button offers the opposite and the picture agrees. The
        picture alone proves nothing: a still scene looks paused. The selectors only match a player in the other
        state, so a press can never undo the one before it. A playing film may show a still scene for a while: if the
        button has offered Pause three looks in a row, that counts as playing, and picture_moves says it was still."""
        tab = self.tab_of[self.busy["video"]["url"]]
        t0, presses, ok, button, moving, agreed = time.monotonic(), 0, False, False, False, 0
        while not ok and time.monotonic() - t0 < 25:
            self.check_stop()
            if want:  # a page may only start sound after a real key or click, and Ravel's automation clicks don't count
                with contextlib.suppress(Exception):
                    self.d.key(tab, "ArrowUp")
            with contextlib.suppress(Exception):
                presses += bool(self.d.click(tab, PLAY if want else PAUSE))
            time.sleep(1)
            moving = self.moving()
            button = self.offers(PAUSE if want else PLAY)
            agreed = agreed + 1 if button else 0
            ok = button and (moving == want or want and agreed >= 3)
        self.event("video", want="play" if want else "pause", ok=ok, presses=presses, button_agrees=button,
                   picture_moves=moving, sound=self.sound(), seconds=round(time.monotonic() - t0, 1))
        if not ok:
            log(f"video: could not {'play' if want else 'pause'} it (button agrees: {button}, picture moves: {moving})")
        return ok

    def act(self, what: str, *args) -> None:
        self.acts[0] += 1
        try:
            ok = getattr(self.d, what)(*args)
        except Exception as e:  # noqa: BLE001
            ok = False
            self.event("action_failed", what=what, args=[str(x) for x in args], error=repr(e)[:200])
        self.acts[1] += not ok

    def use(self) -> None:
        """The 5-minute round, --rounds times."""
        self.phase = "use"
        self.acts = [0, 0]
        self.video_ok = []
        t0 = time.monotonic()
        k = self.a.round_s / ROUND_S  # 1, except in a short test
        for r in range(self.a.rounds):
            t = t0 + r * self.a.round_s
            self.at(t)
            self.d.activate(self.tab_of[self.busy["video"]["url"]])
            time.sleep(1)
            ok = self.play(True)
            self.at(t + 50 * k)
            if r == 0:
                screen.save_png(self.disp.frame(), self.out / "shots" / "use-video.png")
            still_on = self.offers(PAUSE)
            paused = self.play(False)  # always, or the film could run on in a hidden tab
            self.video_ok.append(bool(ok and still_on and paused))
            for role, start, end, every in (("feed", 60, 135, 7), ("app", 135, 195, 6), ("article", 195, 300, 10)):
                self.at(t + start * k)
                tab = self.tab_of[self.busy[role]["url"]]
                self.d.activate(tab)
                n = 0
                while t + (start + (n + 1) * every) * k < t + (end - 4) * k:
                    n += 1
                    self.at(t + (start + n * every) * k)
                    if role == "app":
                        self.act("type_text", tab, EDITOR, f"Round {r + 1}, note {n}. ")
                    else:
                        for _ in range(10):
                            self.act("key", tab, "ArrowDown")
                if r in (0, self.a.rounds - 1):
                    screen.save_png(self.disp.frame(), self.out / "shots" / f"use-{role}-{'first' if r == 0 else 'last'}.png")
            log(f"round {r + 1}/{self.a.rounds}: video {'played' if self.video_ok[-1] else 'DID NOT PLAY OR PAUSE'}, "
                f"{self.acts[0]} actions so far, {self.acts[1]} failed; {self.states_now() if self.a.browser == 'ravel' else ''}")
        self.at(t0 + self.a.rounds * self.a.round_s)
        self.results["use"] = {"actions": self.acts[0], "actions_failed": self.acts[1], "video_rounds_ok": self.video_ok}

    def measure(self) -> None:
        a = self.a
        self.phase = "settle"
        self.d.activate(self.tab_of[self.busy["video"]["url"]])
        time.sleep(3)
        self.results["video_playing_in_window"] = self.play(True)
        self.window("video", a.video_min)
        self.results["video_playing_after_window"] = self.offers(PAUSE)
        self.results["video_paused_for_background"] = self.play(False)
        self.phase = "settle"
        self.d.activate(self.tab_of[self.busy["article"]["url"]])
        time.sleep(a.settle_min * 60)
        self.window("background", a.background_min)
        if a.browser == "helium" and a.saver_min > 0:
            self.phase = "settle"
            self.d.remember_urls()
            urls = [self.d.known_url.get(self.tab_of.get(s["url"], ""), s["url"]) for s in self.sites if s["role"] == "quiet"]
            self.results["saver_by_hand"] = r = self.d.discard(urls + [self.purls["home"]])
            log(f"put to sleep by hand: {len(r.get('done', []))} of {len(urls) + 1}; missed {r.get('missed')}")
            time.sleep(min(60, a.settle_min * 60))
            self.window("saver", a.saver_min)

    def run(self) -> int:
        ths = [threading.Thread(target=f, daemon=True) for f in
               ([self.sampler, self.watch_machine] + ([] if self.a.ignore_owner else [self.watch_owner]))]
        try:
            self.setup()
            self.wait_user_session()
            self.start_browser()
            self.check_isolation("start")
            for t in ths:
                t.start()
            self.open_all()
            self.use()
            self.check_isolation("after use")
            self.measure()
            self.check_isolation("end")
            self.results["ok"] = True
        except BaseException as e:  # noqa: BLE001
            self.ending = True
            self.results["ok"] = False
            self.results["error"] = self.stop_reason or repr(e)
            log(f"run ended early: {self.results['error']}")
            with contextlib.suppress(Exception):
                screen.save_png(self.disp.frame(), self.out / "shots" / "failed.png")
        finally:
            self.ending = True
            self.stop.set()
            self.results["ended"] = time.strftime("%Y-%m-%dT%H:%M:%S%z")
            self.results["duration_min"] = round(self.now() / 60, 1)
            self.results["cgroups_counted"] = sorted(c.split("app.slice/")[-1] for c in self.cgroups_seen)
            self.finish()
        return 0 if self.results["ok"] else 1

    def finish(self) -> None:
        """End this run's own processes, by the list it kept, and nothing else."""
        fam: list[int] = []
        with contextlib.suppress(Exception):
            fam = self.family()
        with contextlib.suppress(Exception):
            self.d.stop()
        time.sleep(2)
        for sig in (signal.SIGTERM, signal.SIGKILL):
            left = [p for p in fam if os.path.exists(f"/proc/{p}")]
            for p in left:
                with contextlib.suppress(OSError):
                    os.kill(p, sig)
            if left:
                time.sleep(3)
        self.results["left_running"] = [p for p in fam if os.path.exists(f"/proc/{p}")]
        if self.a.browser == "helium":
            with contextlib.suppress(Exception):
                self.results["extensions"] = self.d.extensions()
        for p in self.helpers:
            with contextlib.suppress(Exception):
                p.terminate()
                p.wait(timeout=5)
        with contextlib.suppress(Exception):
            self.disp.stop()
        for s in getattr(self, "servers", []):
            s.shutdown()
        (self.out / "results.json").write_text(json.dumps(self.results, indent=1, default=str))
        if not self.a.keep_profile:  # visited sites' cookies and caches
            for d in ("private", "ravel-sandbox", "helium-profile", "x"):
                shutil.rmtree(self.out / d, ignore_errors=True)


def scenario_minutes(a, browser: str) -> float:
    """How long one browser takes on the scenario's clock, with starting and stopping."""
    n = 34 if not a.quiet_tabs else a.quiet_tabs + 4
    m = 1.5 + n * a.open_every / 60 + a.rounds * a.round_s / 60 + 0.8 + a.video_min + a.settle_min + 0.8 + a.background_min + 0.7
    return m + (min(1, a.settle_min) + 0.8 + a.saver_min if browser == "helium" else 0)


BUILDS = re.compile(r"^(rustc|cargo|cc1|cc1plus|clang.*|ninja|ld|ld\..*|mold|cmake|ctest|nix-build|gcc|g\+\+|swiftc)$")


def busy_reasons(a, owner_idle: bool) -> list[str]:
    """Why the PC is not quiet enough to start (looks at names and totals only)."""
    why = []
    mi = showcase.meminfo()
    if (g := mi.get("MemAvailable", 0) / 1048576) < a.start_available_gb:
        why.append(f"{g:.1f} GB memory available, {a.start_available_gb} needed")
    if (g := mi.get("SwapFree", 0) / 1048576) < a.start_swap_free_gb:
        why.append(f"{g:.1f} GB swap free, {a.start_swap_free_gb} needed")
    if (ld := float(read("/proc/loadavg").split()[0])) > a.start_max_load:
        why.append(f"load {ld}, at most {a.start_max_load}")
    names = {n for n in (showcase.comm(int(d)) for d in os.listdir("/proc") if d.isdigit()) if BUILDS.match(n)}
    if names:
        why.append(f"a build is running ({', '.join(sorted(names))})")
    for d in os.listdir("/proc"):
        if d.isdigit() and int(d) != os.getpid():
            cl = read(f"/proc/{d}/cmdline").split("\0")
            if any(re.search(r"scripts/bench/(speedometer|x_bench|rav69_scroll_bench)\.(py|sh)$|/showcase\.py$", c) for c in cl[:4]):
                why.append("another benchmark is running")
                break
    lock = REAL_RT / f"ravel-bench-{os.getuid()}.lock"
    if lock.exists():
        with open(lock) as f:
            try:
                fcntl.flock(f, fcntl.LOCK_SH | fcntl.LOCK_NB)
            except OSError:
                why.append("a speed test holds the benchmark lock")
    if not owner_idle:
        why.append(f"the owner used the PC in the last {a.owner_idle_min:g} min")
    return why


def gate(a) -> int:
    """Wait until the PC has been quiet for a minute. 0 = quiet, 75 = not quiet by --start-by."""
    p = subprocess.Popen([f"{a.tools_dir}/swayidle/bin/swayidle", "-w", "-C", "/dev/null", "timeout", str(int(a.owner_idle_min * 60)),
                          "echo idle", "resume", "echo active"], stdout=subprocess.PIPE, stdin=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_RUNTIME_DIR=str(REAL_RT)))
    fcntl.fcntl(p.stdout, fcntl.F_SETFL, os.O_NONBLOCK)
    idle, good, said = False, 0, ""
    try:
        while time.time() < a.start_by:
            for w in (p.stdout.read() or b"").decode().split():
                idle = w == "idle"
            if p.poll() is not None:
                log("the watcher for the owner's keyboard and mouse did not start; not running without it")
                return 70
            why = busy_reasons(a, idle)
            good = 0 if why else good + 1
            if good >= 4:
                log("the PC is quiet")
                return 0
            if (s := "; ".join(re.sub(r"[\d.]+ ", "", w) for w in why)) != said and why:
                log("waiting: " + "; ".join(why))
                said = s
            time.sleep(15)
        log("the PC did not get quiet in time; nothing was started")
        return 75
    finally:
        p.terminate()


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--browser", choices=["ravel", "helium"], default="ravel")
    p.add_argument("--gate", action="store_true", help="only wait for a quiet PC")
    p.add_argument("--minutes", action="store_true", help="only print how many minutes this browser takes")
    p.add_argument("--ravel", default="")
    p.add_argument("--helium-bin", default="")
    p.add_argument("--build-commit", default="")
    p.add_argument("--tools-dir", default="")
    p.add_argument("--sites", default=str(Path(__file__).with_name("normal-day.tsv")))
    p.add_argument("--out", type=Path, default=Path("."))
    p.add_argument("--display", type=int, default=170)
    p.add_argument("--run-id", default=time.strftime("%H%M%S"))
    p.add_argument("--quiet-tabs", type=int, default=0, help="only the first N quiet tabs (a test)")
    p.add_argument("--open-every", type=float, default=10.0, help="seconds between new tabs")
    p.add_argument("--rounds", type=int, default=8)
    p.add_argument("--round-s", type=float, default=ROUND_S)
    p.add_argument("--video-min", type=float, default=3.0)
    p.add_argument("--settle-min", type=float, default=3.0)
    p.add_argument("--background-min", type=float, default=5.0)
    p.add_argument("--saver-min", type=float, default=3.0)
    p.add_argument("--interval", type=float, default=30.0)
    p.add_argument("--blockers", choices=["shipped", "off"], default="shipped",
                   help="the ad blocker each browser comes with: on as shipped, or off in both")
    p.add_argument("--min-available-gb", type=float, default=8.0, help="stop at once below this much available memory")
    p.add_argument("--stop-at", type=float, default=0.0, help="stop at this time (seconds since 1970)")
    p.add_argument("--ignore-owner", action="store_true", help="a daytime test: keep going while the owner works")
    p.add_argument("--test", action="store_true", help="label the results as a test")
    p.add_argument("--keep-profile", action="store_true")
    p.add_argument("--start-by", type=float, default=0.0)
    p.add_argument("--start-available-gb", type=float, default=14.0)
    p.add_argument("--start-swap-free-gb", type=float, default=2.0)
    p.add_argument("--start-max-load", type=float, default=3.0)
    p.add_argument("--owner-idle-min", type=float, default=5.0)
    a = p.parse_args()
    if a.minutes:
        print(f"{scenario_minutes(a, a.browser):.1f}")
        return 0
    if a.gate:
        return gate(a)
    # What showcase.Run expects besides these.
    a.where, a.reserve_gb, a.min_swap_free_gb, a.guard_max_wait, a.guard_stop = "the owner's PC", 0.0, 0.0, 0.0, True
    here = str(Path(__file__).resolve().parent)
    git = lambda *c: subprocess.run(["git", "-C", here, *c], capture_output=True, text=True, check=False).stdout.strip()  # noqa: E731
    a.harness_commit, a.harness_dirty = git("rev-parse", "--short=12", "HEAD") or "unknown", bool(git("status", "--porcelain", "--", "."))

    day = Day(a)
    signal.signal(signal.SIGTERM, day.on_signal)
    signal.signal(signal.SIGHUP, day.on_signal)
    return day.run()


if __name__ == "__main__":
    sys.exit(main())
