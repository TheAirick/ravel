#!/usr/bin/env python3
"""RAV-307: the same few speed and memory figures for every Ravel build, this build against the last one.

scripts/bench/build-figures.sh is the command to run; it sends this file to the cloud builder and runs

    build_figures.py speed  --new STORE --old STORE --out DIR [--runs 10]    # about 5 minutes
    build_figures.py memory --new STORE --old STORE --out DIR [--runs 5]     # about 20 minutes

there, then `build_figures.py report --dir DIR` here, which writes build-figures.json and build-figures.md.
docs/benchmarking.md ("Figures for every build") says what is measured and why.

* Speed: the builds take turns (new old, old new, ...), each turn a fresh Speedometer run and a fresh start.
* Memory: pairs of one session per build, both opened at the same moment on their own half of the processors
  (the halves swap every pair), 25 s after the pair before, all left alone together.

Ravel runs with default settings in throwaway profiles, Qt offscreen, so without a graphics card. Nothing is typed
or clicked: tabs open through Ravel's own launcher socket, and Qt's own log says when the search field has the
keyboard and when a frame was drawn. Python 3 standard library only.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import signal
import statistics
import subprocess
import sys
import tempfile
import threading
import time
import types
from functools import lru_cache
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE / "tab-showcase")]
# showcase.py also photographs browsers (screen.py, which needs numpy). Only its counting is used here.
sys.modules.setdefault("screen", types.ModuleType("screen"))
import build_figures_pages as pages  # noqa: E402
import drivers  # noqa: E402
import showcase  # noqa: E402
import speedometer  # noqa: E402

SCHEMA = "ravel-bench/build-figures/v1"
SPEED_CPUS = "4-7,12-15"  # four whole cores of the builder; everything else stays on the other four
HALVES = ("0-3,8-11", "4-7,12-15")
NEW_TABS = 7
PAIR_GAP_S = 25  # a session has all its tabs open in about 20 s
OPENED_S = 20  # "just opened": the short-lived helpers of the last pages are gone, no tab sleeps yet
QUIET_AFTER_S = 240  # tabs freeze after 2 minutes and are squeezed right after
IDLE_S = 90
UNLOAD_LIMIT_S = 19 * 60  # tabs unload after 15 minutes, a few at a time

# key, name in the table, unit, decimals, higher is better, and the smallest change that ever counts: in percent
# and in the figure's own unit (below that nobody notices, or the clock itself is too coarse).
FIGURES = (
    ("speedometer", "Page speed (Speedometer 3.1, higher is better)", "", 2, True, 2.0, 0.0),
    ("start_ms", "Start until the window shows its page and answers", "ms", 0, False, 2.0, 15.0),
    ("new_tab_ms", "New tab until you can type in it", "ms", 1, False, 2.0, 2.0),
    ("mem_opened_mb", "Memory, 20 tabs just opened", "MB", 0, False, 2.0, 15.0),
    ("mem_settled_mb", "Memory, 20 tabs settled, before unloading", "MB", 0, False, 2.0, 15.0),
    ("mem_unloaded_mb", "Memory, after background tabs unloaded", "MB", 0, False, 2.0, 15.0),
    ("idle_cpu_pct", "Processor use, 20 tabs left alone (% of one core)", "%", 2, False, 2.0, 0.05),
)
# What "about the same" can hide: the smallest loss each row shows at least nine times in ten, in percent or in the
# figure's own unit. Worked out by docs/investigations/rav-307-build-figures/can_miss.py from the runs of
# Dec 23, 2026, for 10 speed and 5 memory runs per build. Work it out again when the measuring changes.
CAN_MISS = {"speedometer": (3, "%"), "start_ms": (5, "%"), "new_tab_ms": (2.2, "ms"), "mem_opened_mb": (4, "%"),
            "mem_settled_mb": (4, "%"), "mem_unloaded_mb": (10, "%"), "idle_cpu_pct": (0.07, "points")}
NAMES = {key: name for key, name, *_ in FIGURES}
VERDICTS = ("better", "worse", "about the same")
CANT_TELL = "can't tell"
SHORT = ("page speed", "the start", "a new tab", "memory just opened", "settled memory", "memory after unloading", "processor use")
CAVEAT = ("Measured on a cloud machine that draws without a graphics card. The figures only compare these two Ravel "
          "builds with each other: never put them next to other browsers or results from a PC.")


def log(msg: str) -> None:
    print(f"[build-figures {time.strftime('%H:%M:%S')}] {msg}", flush=True)


# ---------------------------------------------------------------------------------------------- one Ravel

class CrashedError(RuntimeError):
    """The Ravel being measured crashed, or ended when nobody asked it to."""


class UnreadableError(RuntimeError):
    """Something that belongs in a figure can't be read. It must never count as nothing."""


def how_it_ended(code: int) -> str:
    if code < 0 or 128 < code <= 192:  # killed by a signal; a wrapper turns that into 128 + the signal
        n = -code if code < 0 else code - 128
        return f"crashed ({signal.Signals(n).name if n in signal.valid_signals() else f'signal {n}'})"
    return "ended by itself" if code == 0 else f"ended by itself with an error (exit code {code})"


class Ravel(drivers.Ravel):
    """A Ravel with default settings in a throwaway profile, holding the 20 test pages (each loads when first shown)."""

    def __init__(self, store: str, work: Path, name: str):
        base = {k: os.environ[k] for k in ("PATH", "LANG", "DBUS_SESSION_BUS_ADDRESS", "XDG_RUNTIME_DIR") if k in os.environ}
        shutil.rmtree(work, ignore_errors=True)
        work.mkdir(parents=True)
        super().__init__({"ravel": store}, work, {}, base, name)
        self.unit = f"ravel-figures-{name}"
        self.sid = f"{name}-{time.monotonic_ns()}"
        urls = [pages.url_of(n, self.sid) for n in range(1, pages.COUNT + 1)]
        self.prepare(urls[0], urls[1:], [])

    def config_toml(self, domains: list[str]) -> str:
        return "# RAV-307 figures: a throwaway profile with default settings.\n[lifecycle]\nenabled = true\n"

    def launch(self, cpus: str, *, scope: bool, trace: bool = False) -> float:
        """Start it; returns the moment just before. trace: Qt logs drawn frames and keyboard focus, with the time."""
        env = dict(self.env(), QT_QPA_PLATFORM="offscreen")
        if trace:
            env.update(QT_LOGGING_RULES="qt.scenegraph.time.renderloop=true;qt.quick.focus=true",
                       QT_FORCE_STDERR_LOGGING="1", QT_MESSAGE_PATTERN="@%{time boot} %{message}")
        argv = ["taskset", "-c", cpus, str(Path(self.tools["ravel"]) / "bin" / "ravel-shell")]
        with open(self.log_path, "wb") as out:
            t0 = time.monotonic()
            self.proc = (drivers.scope_launch(self.unit, argv, env, out) if scope else
                         subprocess.Popen(argv, env=env, stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.STDOUT,
                                          start_new_session=True))
        return t0

    def wait_answer(self, timeout: float = 60.0) -> float:
        """The moment its window first answers a command."""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            try:
                if self.palette_tabs():
                    return time.monotonic()
            except (OSError, ValueError):
                pass
            if not self.alive():
                self.check()
            time.sleep(0.004)
        raise RuntimeError("Ravel did not come up in time: " + self.log_path.read_text(errors="replace")[-1500:])

    def check(self, wait: float = 0.0) -> None:
        """Fail if this Ravel crashed or ended, or if one of its pages crashed (Ravel keeps a list of those).
        wait: seconds to give one that has just stopped answering, to see whether it is gone."""
        end = time.monotonic() + wait
        while self.alive() and time.monotonic() < end:
            time.sleep(0.05)
        if not self.alive():
            raise CrashedError(f"Ravel {how_it_ended(self.proc.returncode)}: " + self.log_path.read_text(errors="replace")[-1500:])
        try:
            crashes = json.loads((self.sb / "data" / "ravel" / "crash-log.json").read_text()).get("crashes")
        except FileNotFoundError:
            return
        if crashes:
            raise CrashedError(f"a page crashed in Ravel: {crashes[0].get('reason', '')}"[:400])

    def new_tab(self) -> None:
        r = self._sock("palette.sock", {"type": "palette_exec", "item_id": "action:new-tab"}, 15)
        if (r.get("result") or {}).get("status") != "ok":
            raise RuntimeError(f"new tab: {r}")

    def quit(self) -> None:
        for sig, wait in ((signal.SIGTERM, 15), (signal.SIGKILL, 5)):
            if self.alive():
                try:
                    os.killpg(self.proc.pid, sig)
                    self.proc.wait(wait)
                except (ProcessLookupError, subprocess.TimeoutExpired):
                    pass
        shutil.rmtree(self.work, ignore_errors=True)


def ready_to_type_ms(trace: str, t: float) -> float | None:
    """From t (time.monotonic, seconds) until the start page's search field had the keyboard and the next frame was drawn."""
    focused = False
    for line in trace.splitlines():
        m = re.match(r"@\s*(\d+\.\d+) (.*)", line)
        if not m or float(m.group(1)) < t - 0.001:
            continue
        if "activeFocusItem" in m.group(2) and "startPageSearchInput" in m.group(2).partition("-> ")[2]:
            focused = True
        elif focused and re.search(r"[Ff]rame rendered", m.group(2)):
            return max(0.0, (float(m.group(1)) - t) * 1000)
    return None


# ---------------------------------------------------------------------------------------------- speed

def start_run(site: pages.Site, store: str, work: Path, name: str) -> dict:
    d = Ravel(store, work, name)
    try:
        t0 = d.launch(SPEED_CPUS, scope=False, trace=True)
        answered = d.wait_answer()
        shown, _ = site.wait_ready(d.sid, 1, 60)
        time.sleep(1.5)
        opens = []
        for _ in range(NEW_TABS):
            d.activate("1")
            time.sleep(0.35)
            t = time.monotonic()
            d.new_tab()
            time.sleep(0.35)
            ms = ready_to_type_ms(d.log_path.read_text(errors="replace"), t)
            if ms is None:
                raise RuntimeError("a new tab never became ready to type in")
            opens.append(round(ms, 1))
        d.check()
        return {"start_ms": round((max(answered, shown) - t0) * 1000, 1), "answered_ms": round((answered - t0) * 1000, 1),
                "page_shown_ms": round((shown - t0) * 1000, 1), "new_tab_ms": statistics.median(opens), "new_tabs": opens}
    except (RuntimeError, OSError) as e:
        if d.proc and not isinstance(e, CrashedError):
            d.check(wait=3)  # it stopped answering: because it crashed?
        raise
    finally:
        d.quit()


def speedometer_run(store: str, work: Path) -> dict:
    out = work / "speedometer.json"
    out.unlink(missing_ok=True)
    r = subprocess.run([sys.executable, str(HERE / "speedometer.py"), "run", "--browser", "ravel", "--ravel-bin",
                        f"{store}/bin/ravel-shell", "--iterations", "1", "--warmup", "0", "--skip-gate", "--no-fetch",
                        "--display", "offscreen", "--cpus", SPEED_CPUS, "--timeout", "120", "--out", str(out)],
                       capture_output=True, text=True, timeout=240, check=False)
    doc = json.loads(out.read_text()) if out.exists() else {}
    if r.returncode != 0 or not doc.get("runs"):
        said = r.stderr or ""
        gone = re.search(r"browser exited early \(code (-?\d+)\)", said)
        if gone:
            raise CrashedError(f"Ravel {how_it_ended(int(gone.group(1)))} during Speedometer: " + said[-800:])
        raise RuntimeError(f"Speedometer failed ({r.returncode}): " + said[-800:])
    run = doc["runs"][0]
    return {"speedometer": round(run["score"], 3), "ravel": doc["ravel"], "disturbed_by": run.get("disturbed_by", [])}


class Watch:
    """Notes builds that run on the shared machine meanwhile (other projects' builds don't wait for Ravel's lock)."""

    def __init__(self) -> None:
        self.seen: set[str] = set()
        self.stop = threading.Event()
        threading.Thread(target=self._run, daemon=True).start()

    @staticmethod
    def now() -> list[str]:
        return speedometer.busy_processes([], speedometer.own_process_tree() | speedometer.own_descendants())

    def _run(self) -> None:
        before: set[str] = set()
        while not self.stop.wait(1.0):
            # Twice in a row: one of our own processes can look like a stranger in the moment it starts.
            now = set(self.now())
            self.seen.update(x.split(" ", 1)[1] for x in now & before)
            before = now

    def take(self) -> list[str]:
        got, self.seen = sorted(self.seen), set()
        return got


def order(turn: int) -> tuple[str, str]:
    """new old, old new, new old, ... so neither build always goes first."""
    return ("new", "old") if turn % 2 == 0 else ("old", "new")


def cmd_speed(a, stores: dict[str, str]) -> dict:
    others = set(range(os.cpu_count() or 1)) - set(speedometer.parse_cpus(SPEED_CPUS))
    os.sched_setaffinity(0, others)
    site, watch, work = pages.Site(), Watch(), a.work
    runs: dict[str, list[dict]] = {"new": [], "old": []}
    repeated: list[dict] = []
    turn, left = 0, 6  # up to 6 turns are measured again
    while turn <= a.runs:  # turn 0 fills the disk cache for both builds and is not counted
        got, why, failed = {}, "", {"build": "", "crashed": False}
        watch.take()
        for b in order(turn):
            try:
                got[b] = {**speedometer_run(stores[b], work), **start_run(site, stores[b], work / "start", f"{b}-start-{turn}")}
            except (RuntimeError, TimeoutError, OSError, subprocess.TimeoutExpired) as e:
                why = f"the {b} build: {e}"[:600]
                failed = {"build": b, "crashed": isinstance(e, CrashedError)}
                break
        why = why or ", ".join(watch.take() + got["new"].pop("disturbed_by") + got["old"].pop("disturbed_by"))
        if why:
            repeated.append({"turn": turn, **failed, "why": why})
            log(f"turn {turn} is measured again: {why}")
            if left == 0:
                raise RuntimeError(f"too many turns had to be measured again. {' '.join(what_went_wrong(repeated))} The last: {why}")
            left -= 1
            while watch.now():
                time.sleep(5)
            continue
        if turn:
            for b in got:
                runs[b].append(got[b])
        log(f"turn {turn}/{a.runs}{'' if turn else ' (warm-up, not counted)'}: " + "; ".join(
            f"{b} {got[b]['speedometer']:.2f}, start {got[b]['start_ms']:.0f} ms, new tab {got[b]['new_tab_ms']} ms" for b in order(turn)))
        turn += 1
    site.close()
    return {"runs": runs, "repeated": repeated}


def what_went_wrong(repeated: list[dict], again: bool = False) -> list[str]:
    """In plain words, why speed turns were measured again: each build's own failures apart from disturbances.
    again: also say that they were."""
    def turns(n: int) -> str:
        return f"{n} speed turn{'' if n == 1 else 's'}"

    def end(n: int) -> str:
        return ("; that turn was measured again." if n == 1 else "; those turns were measured again.") if again else "."

    out, own = [], 0
    for b, name in (("new", "This build"), ("old", "The last build")):
        # (Results from before the failed build was noted by itself have it at the start of the reason.)
        mine = [x for x in repeated if x.get("build", x["why"].split(":")[0]) == b]
        crashed = sum(x.get("crashed", False) for x in mine)
        did = [f"crashed in {turns(crashed)}"] * bool(crashed) + [f"failed in {turns(len(mine) - crashed)}"] * (len(mine) > crashed)
        if did:
            out.append(f"{name} {' and '.join(did)}{end(len(mine))}")
        own += len(mine)
    if len(repeated) > own:
        n = len(repeated) - own
        out.append(f"{turns(n)} {'was' if n == 1 else 'were'} disturbed by something else on the machine{end(n)}")
    return out


# ---------------------------------------------------------------------------------------------- memory

class Counter(showcase.Run):
    """The tab showcase's way to count every process of a browser, without the rest of its scenario."""

    def __init__(self, d: Ravel):  # noqa: super().__init__ would start a showcase run
        self.d = d
        self.cgroups_seen: set[str] = set()

    def total_mb(self) -> dict:
        """Memory of every Ravel process: what is its own, what is shared between them (counted once), and swap.

        This is the showcase's PSS + SwapPss, with one difference: ten Ravels are open here, and PSS would split
        the program files between all of them. Files are counted as if this were the only Ravel."""
        own = swap = counted = 0
        files: dict[tuple, int] = {}
        for p in self.family():
            rollup, smaps = proc_text(p, "smaps_rollup"), proc_text(p, "smaps")
            if rollup is None or smaps is None:
                continue  # it ended just now
            kb = {k: int(v.split()[0]) for k, _, v in (line.partition(":") for line in rollup.splitlines()) if v.endswith(" kB")}
            try:
                own += kb["Pss_Anon"] + kb["Pss_Shmem"]
                swap += kb["SwapPss"]
            except KeyError as e:
                raise UnreadableError(f"the memory of process {p} ({showcase.comm(p)}) has no {e} here") from e
            counted += 1
            for k, size in mapped_files(smaps).items():
                files[k] = max(files.get(k, 0), size)
        file_kb = sum(files.values())
        return {"mb": round((own + swap + file_kb) / 1024, 1), "swap_mb": round(swap / 1024, 1),
                "files_mb": round(file_kb / 1024, 1), "processes": counted}


def proc_text(pid: int, name: str) -> str | None:
    """/proc/<pid>/<name>, or None if that process has ended. A live process that can't be read is an error."""
    why: object = "it is empty"
    for _ in range(50):  # one that is just ending has no memory any more, but isn't gone yet
        try:
            text = Path(f"/proc/{pid}/{name}").read_text(errors="replace")
            if text:
                return text
        except OSError as e:
            why = e
        state = showcase.read(f"/proc/{pid}/stat").rpartition(")")[2].split()
        if not state or state[0] in "ZX":
            return None
        time.sleep(0.02)
    raise UnreadableError(f"can't read the memory of process {pid} ({showcase.comm(pid)}): {why}")


def mapped_files(smaps: str) -> dict[tuple, int]:
    """File-backed memory in one process, in kB per mapped piece of a file (device, inode, offset)."""
    out: dict[tuple, int] = {}
    key = None
    rss = anon = 0
    for line in smaps.splitlines() + ["0-0 r--p 0 00:00 0"]:
        m = re.match(r"[0-9a-f]+-[0-9a-f]+ \S+ ([0-9a-f]+) (\S+) (\d+)\s*(.*)", line)
        if m:
            if key:
                out[key] = out.get(key, 0) + max(0, rss - anon)
            name = m.group(4)
            on_disk = m.group(3) != "0" and not name.startswith(("/memfd:", "/dev/", "/SYSV"))
            key, rss, anon = ((m.group(2), m.group(3), m.group(1)) if on_disk else None), 0, 0
        elif line.startswith("Rss:"):
            rss = int(line.split()[1])
        elif line.startswith("Anonymous:"):
            anon = int(line.split()[1])
    return out


class Session(threading.Thread):
    """One Ravel: opens the 20 pages, then is measured when all sessions reach the same point."""

    def __init__(self, site: pages.Site, store: str, build: str, pair: int, cpus: str, work: Path, start_at: float,
                 all_open: threading.Barrier, quiet_done: threading.Barrier):
        super().__init__(daemon=True)
        self.site, self.build, self.pair, self.cpus, self.start_at = site, build, pair, cpus, start_at
        self.all_open, self.quiet_done = all_open, quiet_done
        self.d = Ravel(store, work / f"{build}{pair}", f"{build}-{pair}")
        self.out: dict = {}
        self.error = ""

    def states(self) -> dict[str, int]:
        s = list(self.d.tab_states().values())
        return {k: s.count(k) for k in sorted(set(s))}

    def run(self) -> None:
        try:
            self._run()
        except BaseException as e:  # noqa: BLE001 (reported by the main thread)
            if self.d.proc and not isinstance(e, (CrashedError, threading.BrokenBarrierError)):
                try:
                    self.d.check(wait=3)  # it stopped answering: because it crashed?
                except Exception as crash:  # noqa: BLE001
                    e = crash
            self.error = f"the {self.build} build, session {self.pair + 1}: {e!r}"[:800]
            self.all_open.abort()
            self.quiet_done.abort()

    def sample(self, count: Counter) -> dict:
        """Memory now, and the state of the tabs. Only of a Ravel that is still whole afterwards: one that is gone
        uses no memory at all, and one that lost a page uses less."""
        mem = count.total_mb()
        tabs = self.states()
        self.d.check()
        if sum(tabs.values()) != pages.COUNT:
            raise RuntimeError(f"Ravel has {sum(tabs.values())} tabs instead of {pages.COUNT}")
        if mem["mb"] <= 0:
            raise UnreadableError("Ravel is running, but none of its memory was found")
        return {**mem, "tabs": tabs}

    def _run(self) -> None:
        d, out = self.d, self.out
        time.sleep(max(0.0, self.start_at - time.monotonic()))
        d.launch(self.cpus, scope=True)
        d.wait_answer()
        d.shell_pid = d._find_shell_pid()
        if not d.shell_pid:  # without it, the tabs' own processes would not be found
            raise UnreadableError("Ravel's main process was not found")
        count = Counter(d)
        t = time.monotonic()
        for n in range(1, pages.COUNT + 1):
            if n > 1:
                d.activate(str(n))
            _, said = self.site.wait_ready(d.sid, n, 60)
            pics = json.loads(said)
            if pics["pics"] != pics["of"]:
                raise RuntimeError(f"test page {n} showed {pics['pics']} of its {pics['of']} pictures")
            time.sleep(0.5)
        d.activate("1")  # a quiet page stays in front
        hidden = time.monotonic()
        out["opening_s"] = round(hidden - t, 1)
        time.sleep(OPENED_S)
        out["opened"] = self.sample(count)
        self.all_open.wait()
        time.sleep(QUIET_AFTER_S - OPENED_S)
        # Nothing is asked of any Ravel in this window; all sessions share it.
        a = (time.monotonic(), count.cpu_usage())
        time.sleep(IDLE_S)
        b = (time.monotonic(), count.cpu_usage())
        if not all(x[1].get(str(drivers.scope_path(d.unit))) for x in (a, b)):
            raise UnreadableError("Ravel's processor use can't be read")
        out["idle_cpu_pct"] = count.cpu_pct(a, b)
        self.quiet_done.wait()
        out["settled"] = self.sample(count)
        while self.states().get("unloaded", 0) < pages.COUNT - 1 and time.monotonic() - hidden < UNLOAD_LIMIT_S:
            time.sleep(10)
        time.sleep(20)
        out["unloaded"] = {**self.sample(count), "after_s": round(time.monotonic() - hidden)}


def allow_swap(yes: bool) -> None:
    """Whether apps of this user may be swapped out (until the user logs out; nothing is written to disk).

    Ravel squeezes sleeping tabs into swap. Ten Ravels at once would fill this machine's swap, and Ravel then
    unloads tabs early, so the heavier build would look like the lighter one. Swap counts at full size here, so
    leaving that memory where it is hardly changes the total (measured: nightly 13 the same, nightly 12 3% less)."""
    subprocess.run(["systemctl", "--user", "set-property", "--runtime", "app.slice",
                    "MemorySwapMax=" + ("infinity" if yes else "0")], check=True)


def cmd_memory(a, stores: dict[str, str]) -> dict:
    site, watch = pages.Site(), Watch()
    all_open, quiet_done = threading.Barrier(2 * a.runs), threading.Barrier(2 * a.runs)
    begin = time.monotonic() + 1
    sessions = [Session(site, stores[b], b, k, HALVES[(k + (b == "old")) % 2], a.work, begin + k * PAIR_GAP_S, all_open, quiet_done)
                for k in range(a.runs) for b in order(k)]
    try:
        allow_swap(False)
        for s in sessions:
            s.start()
        running = True
        while running:
            time.sleep(2)
            running = any(s.is_alive() for s in sessions)  # before looking at the errors, so that the last one counts
            errors = [s.error for s in sessions if s.error and "BrokenBarrierError" not in s.error]
            if errors:
                raise RuntimeError("; ".join(errors))
    finally:
        for s in sessions:
            drivers.stop_scope(s.d.unit)
            shutil.rmtree(s.d.work, ignore_errors=True)
        allow_swap(True)
        site.close()
    runs = {b: [s.out for s in sessions if s.build == b] for b in ("new", "old")}
    for s in sessions:
        o = s.out
        log(f"{s.build} {s.pair + 1}: opened {o['opened']['mb']} MB, settled {o['settled']['mb']} MB {o['settled']['tabs']}, "
            f"idle {o['idle_cpu_pct']}%, after unloading {o['unloaded']['mb']} MB {o['unloaded']['tabs']} at {o['unloaded']['after_s']} s")
    return {"runs": runs, "other_builds_meanwhile": watch.take()}


# ---------------------------------------------------------------------------------------------- verdicts and report

def rank_p(a: list[float], b: list[float]) -> float:
    """Exact two-sided rank test: how likely two sets from the same source are ordered at least this one-sidedly."""
    both = sorted(a + b)
    twice = {v: 2 * both.index(v) + both.count(v) + 1 for v in both}  # twice the rank, so that ties stay whole numbers
    ways = rank_sums(tuple(twice[v] for v in both), len(a))
    mid = len(a) * (len(both) + 1)
    seen = abs(sum(twice[v] for v in a) - mid)
    return sum(n for total, n in ways.items() if abs(total - mid) >= seen) / sum(ways.values())


@lru_cache(maxsize=None)
def rank_sums(ranks: tuple[int, ...], k: int) -> dict[int, int]:
    """How many ways there are to pick k of these ranks, by their sum."""
    ways: list[dict[int, int]] = [{0: 1}] + [{} for _ in range(k)]
    for rank in ranks:
        for j in range(k, 0, -1):
            for total, n in ways[j - 1].items():
                ways[j][total + rank] = ways[j].get(total + rank, 0) + n
    return ways[k]


def scatter(v: list[float]) -> float:
    """How far a typical run is from the middle one. One odd run hardly moves it, so it can't hide a loss."""
    m = statistics.median(v)
    return statistics.median(abs(x - m) for x in v)


def judge(new: list[float], old: list[float], higher_better: bool, min_pct: float, min_abs: float) -> dict:
    """better or worse only if all three hold: the change is at least the smallest that counts for this figure, at
    least three times the scatter of the less steady build, and the runs line up that way by luck less than once in 100."""
    mn, mo = statistics.median(new), statistics.median(old)
    needed = max(abs(mo) * min_pct / 100, min_abs, 3 * max(scatter(new), scatter(old)))
    p = rank_p(new, old)
    verdict = "about the same"
    if abs(mn - mo) >= needed and p < 0.01:
        verdict = "better" if (mn > mo) == higher_better else "worse"
    return {"verdict": verdict, "difference": round(mn - mo, 3), "difference_pct": round((mn - mo) / mo * 100, 1) if mo else None,
            "smallest_change_that_counts": round(needed, 3), "p": round(p, 5),
            "new": summary(new), "old": summary(old)}


def summary(v: list[float]) -> dict:
    return {"median": round(statistics.median(v), 3), "low": min(v), "high": max(v), "scatter": round(scatter(v), 3),
            "runs": len(v), "values": v}


def values(doc: dict, build: str) -> dict[str, list[float]]:
    s, m = doc["speed"]["runs"][build], doc["memory"]["runs"][build]
    return {"speedometer": [r["speedometer"] for r in s], "start_ms": [r["start_ms"] for r in s],
            "new_tab_ms": [r["new_tab_ms"] for r in s],
            "mem_opened_mb": [r["opened"]["mb"] for r in m], "mem_settled_mb": [r["settled"]["mb"] for r in m],
            "mem_unloaded_mb": [r["unloaded"]["mb"] for r in m], "idle_cpu_pct": [r["idle_cpu_pct"] for r in m]}


def tabs_text(runs: list[dict], when: str, state: str) -> str:
    n = sorted({r[when]["tabs"].get(state, 0) for r in runs})
    return str(n[0]) if len(n) == 1 else f"{n[0]} to {n[-1]}"


def build_name(doc: dict, build: str) -> str:
    r = doc["speed"]["runs"][build][0]["ravel"]
    lady = re.search(r"\d{4}-\d{2}-\d{2}$", r["ladybird_version"])
    name = r["version"] if r["commit"] == "unknown" else f"{r['version']} ({r['commit']})"
    return f"{name}, Ladybird of {lady.group(0) if lady else 'unknown date'}"


def same_builds(doc: dict, commits: dict[str, str]) -> None:
    """Refuse results whose two parts, or whose program, are not of the two builds this table is about."""
    if doc["speed"]["stores"] != doc["memory"]["stores"]:
        raise SystemExit(f"the speed and memory parts are of different builds: {doc['speed']['stores']}, {doc['memory']['stores']}")
    for b in ("new", "old"):
        said = {(r["ravel"]["version"], r["ravel"]["commit"], r["ravel"]["ladybird_version"]) for r in doc["speed"]["runs"][b]}
        if len(said) != 1:
            raise SystemExit(f"the runs of the {b} build are not all of the same Ravel: {sorted(said)}")
        commit = said.pop()[1]
        if b in commits and commit != "unknown" and not commits[b].startswith(commit):
            raise SystemExit(f"the {b} build should be {commits[b]}, but the Ravel that was measured says it is {commit}")


def can_miss(key: str, old_median: float) -> str:
    size, unit = CAN_MISS[key]
    return f"{size}%" if unit == "%" else f"{size} {unit} ({size / old_median * 100:.0f}%)" if old_median else f"{size} {unit}"


def warnings(doc: dict, rows: dict[str, dict], cut_off: int) -> list[str]:
    """Everything a reader must know before trusting these figures, as finished sentences. The one source for the table
    and for the website's entry. A row without a verdict must be named here, with the reason."""
    mem = doc["memory"]["runs"]
    said = {(when, state): {b: tabs_text(mem[b], when, state) for b in mem}
            for when, state in (("settled", "unloaded"), ("settled", "frozen"), ("unloaded", "unloaded"))}
    out = what_went_wrong(doc["speed"]["repeated"], again=True)
    if cut_off:
        out.append("The cloud machine went away during the measurement; the part that was cut off was measured again from its beginning.")
    if doc["memory"]["other_builds_meanwhile"]:
        out.append("Another project was building on the machine during the memory part.")
    early, frozen, late = said.values()
    if rows["mem_settled_mb"]["verdict"] == CANT_TELL:
        out.append(f"\"{NAMES['mem_settled_mb']}\" can't be compared: before that moment, {early['new']} tabs had already unloaded in "
                   f"this build and {early['old']} in the last.")
    elif frozen["new"] != frozen["old"]:
        out.append(f"The builds didn't have the same number of tabs asleep when settled: {frozen['new']} of 20 were frozen in this build and "
                   f"{frozen['old']} in the last.")
    if late["new"] != late["old"]:
        out.append(f"The builds didn't unload the same number of tabs: {late['new']} of 20 in this build and {late['old']} in the last.")
    for key, name, unit, digits, *_ in FIGURES:
        (size, by), needed = CAN_MISS[key], rows[key]["smallest_change_that_counts"]
        if rows[key]["verdict"] != CANT_TELL and needed > (size * rows[key]["old"]["median"] / 100 if by == "%" else size):
            out.append(f"\"{name}\" differed more than usual from run to run: a loss smaller than {needed:.{digits}f}"
                       f"{' points' if unit == '%' else f' {unit}'.rstrip()} can't show at all.")
    return out


def report(doc: dict, commits: dict[str, str] | None = None, cut_off: int = 0) -> tuple[dict, str]:
    same_builds(doc, commits or {})
    new, old = values(doc, "new"), values(doc, "old")
    rows = {k: judge(new[k], old[k], up, pct, small) for k, _, _, _, up, pct, small in FIGURES}
    mem = doc["memory"]["runs"]
    asleep = {b: tabs_text(mem[b], "settled", "frozen") for b in mem}
    early = {b: tabs_text(mem[b], "settled", "unloaded") for b in mem}
    late = {b: tabs_text(mem[b], "unloaded", "unloaded") for b in mem}
    if early != {"new": "0", "old": "0"}:
        rows["mem_settled_mb"]["verdict"] = CANT_TELL
    warned = warnings(doc, rows, cut_off)

    def cell(s: dict, unit: str, digits: int) -> str:
        u = f" {unit}" if unit and unit != "%" else unit
        return f"{s['median']:.{digits}f}{u} ({s['low']:.{digits}f} to {s['high']:.{digits}f})"

    lines = [f"This build: Ravel {build_name(doc, 'new')}", "", f"Last build: Ravel {build_name(doc, 'old')}", "",
             "| Figure | This build | Last build | Change | Verdict | Can miss a loss under |", "| --- | --- | --- | --- | --- | --- |"]
    for key, name, unit, digits, *_ in FIGURES:
        r = rows[key]
        change = "-" if r["difference_pct"] is None else f"{r['difference_pct']:+.1f}%"
        r["can_miss_a_loss_under"] = can_miss(key, r["old"]["median"])
        lines.append(f"| {name} | {cell(r['new'], unit, digits)} | {cell(r['old'], unit, digits)} | {change} | {r['verdict']} | "
                     f"{r['can_miss_a_loss_under']} |")
    if warned:
        lines += ["", "**Warnings**", "", *(f"- {w}" for w in warned)]
    lines += ["", "**What \"about the same\" can hide.** It doesn't mean that nothing changed. The last column is the smallest loss a row shows "
              "at least nine times in ten; a smaller one can go unnoticed. Memory after unloading is the least certain: a real 5% loss "
              "there is missed about two times in three. A small loss in every build adds up without ever showing."]
    lines += ["", f"Each figure is the middle value of {len(new['speedometer'])} runs for speed and {len(new['mem_opened_mb'])} for memory and "
              "processor use, with the lowest and highest in brackets. The builds took turns for speed and ran side by side for memory. "
              "\"Better\" and \"worse\" need a change of at least 2% that is also clearly larger than the usual difference between runs. "
              "Some rows need more: 2 ms for a new tab, 15 MB after unloading and 0.05 points for processor use.", "",
              "Memory counts every Ravel process and swap, at full size. Unloading decides it: Ravel unloads background tabs after 15 minutes, "
              "and an unloaded tab loads again when you go back to it. "
              f"Settled: {asleep['new']} of 20 tabs frozen and {early['new']} unloaded in this build, {asleep['old']} and {early['old']} in the last. "
              f"At the end: {late['new']} unloaded in this build, {late['old']} in the last.", "", CAVEAT]
    out = {"schema": SCHEMA, "caveat": CAVEAT, "warnings": warned, "builds": {b: {"name": build_name(doc, b), "store_path": doc["speed"]["stores"][b],
                                                              **doc["speed"]["runs"][b][0]["ravel"]} for b in ("new", "old")},
           "figures": {k: {"name": n, "unit": u, "higher_is_better": up, **rows[k]} for k, n, u, _, up, _, _ in FIGURES},
           "speed": doc["speed"], "memory": doc["memory"]}
    return out, "\n".join(lines) + "\n"


def website_entry(out: dict) -> dict:
    """The same figures, verdicts and warnings as an entry for release-notes/speed.json of the website."""
    rows = []
    for key, name, unit, digits, up, *_ in FIGURES:
        f, u = out["figures"][key], {"": " points", "%": "%"}.get(unit, f" {unit}")
        if f["verdict"] not in VERDICTS:
            if not any(name in w for w in out["warnings"]):
                raise SystemExit(f"\"{name}\" has no verdict, and no warning says why")
            continue
        before, after = ({"value": f"{s['median']:.{digits}f}{u}", "spread": f"{s['high'] - s['low']:.{digits}f}{u}", "runs": s["runs"]}
                         for s in (f["old"], f["new"]))
        rows.append({"what": name, "better": "higher" if up else "lower", "verdict": f["verdict"], "before": before, "after": after})
    hides = ", ".join(f"{f['can_miss_a_loss_under']} for {short}" for short, f in zip(SHORT, out["figures"].values()))
    return {out["builds"]["new"]["version"]: {
        "against": out["builds"]["old"]["version"],
        "done": "Both builds on the same machine: Speedometer 3.1, starting with 20 tabs, opening new tabs, and the memory of the same 20 test pages.",
        "note": "About the same doesn't mean that nothing changed. A loss smaller than this can go unnoticed: " + hides
                + ". A real 5% loss of memory after unloading is missed about two times in three. " + CAVEAT,
        "source": f"Ravel repository, scripts/bench/build-figures.sh, {out['builds']['new']['commit']} against {out['builds']['old']['commit']}.",
        "warnings": out["warnings"],
        "rows": rows}}


def cmd_report(a) -> int:
    doc = {k: json.loads((a.dir / f"{k}.json").read_text()) for k in ("speed", "memory")}
    out, md = report(doc, {b: c for b, c in (("new", a.new), ("old", a.old)) if c}, a.cut_off)
    (a.dir / "build-figures.json").write_text(json.dumps(out, indent=1) + "\n")
    (a.dir / "website.json").write_text(json.dumps(website_entry(out), indent=2, ensure_ascii=False) + "\n")
    (a.dir / "build-figures.md").write_text(md)
    print(md)
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name, runs in (("speed", 10), ("memory", 5)):
        p = sub.add_parser(name)
        p.add_argument("--new", required=True)
        p.add_argument("--old", required=True)
        p.add_argument("--out", type=Path, required=True)
        p.add_argument("--runs", type=int, default=runs)
    p = sub.add_parser("report")
    p.add_argument("--dir", type=Path, required=True)
    p.add_argument("--new", default="", help="the commit that should have been measured; refused if it wasn't")
    p.add_argument("--old", default="")
    p.add_argument("--cut-off", type=int, default=0, help="how often the machine went away meanwhile")
    a = ap.parse_args()
    if a.cmd == "report":
        return cmd_report(a)
    least = 10 if a.cmd == "speed" else 5
    if a.runs < least:
        ap.error(f"--runs: at least {least}, or the table can miss more than it says")
    stores = {"new": a.new.rstrip("/"), "old": a.old.rstrip("/")}
    a.work = Path(tempfile.mkdtemp(prefix="ravel-figures-"))
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
    t = time.monotonic()
    try:
        # Ravel's tab freezer needs the user's service manager, which a machine that has just booted brings up late.
        showcase.Run.wait_user_session(types.SimpleNamespace(results={"run_info": {}}))
        doc = {"stores": stores, "machine": showcase.machine_info(), "started": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
               **(cmd_speed if a.cmd == "speed" else cmd_memory)(a, stores)}
        doc["minutes"] = round((time.monotonic() - t) / 60, 1)
    finally:
        shutil.rmtree(a.work, ignore_errors=True)
    a.out.mkdir(parents=True, exist_ok=True)
    (a.out / f"{a.cmd}.json").write_text(json.dumps(doc, indent=1) + "\n")
    log(f"{a.cmd} done in {doc['minutes']} min")
    return 0


if __name__ == "__main__":
    sys.exit(main())
