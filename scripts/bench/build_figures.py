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
from itertools import combinations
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
CAVEAT = ("Measured on a cloud machine that draws without a graphics card. The figures only compare these two Ravel "
          "builds with each other: never put them next to other browsers or results from a PC.")


def log(msg: str) -> None:
    print(f"[build-figures {time.strftime('%H:%M:%S')}] {msg}", flush=True)


# ---------------------------------------------------------------------------------------------- one Ravel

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
                break
            time.sleep(0.004)
        raise RuntimeError("Ravel did not come up: " + self.log_path.read_text(errors="replace")[-1500:])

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
        return {"start_ms": round((max(answered, shown) - t0) * 1000, 1), "answered_ms": round((answered - t0) * 1000, 1),
                "page_shown_ms": round((shown - t0) * 1000, 1), "new_tab_ms": statistics.median(opens), "new_tabs": opens}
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
        raise RuntimeError(f"Speedometer failed ({r.returncode}): " + (r.stderr or "")[-800:])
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
        got, why = {}, ""
        watch.take()
        for b in order(turn):
            try:
                got[b] = {**speedometer_run(stores[b], work), **start_run(site, stores[b], work / "start", f"{b}-start-{turn}")}
            except (RuntimeError, TimeoutError, OSError, subprocess.TimeoutExpired) as e:
                why = f"{b}: {e}"[:600]
                break
        why = why or ", ".join(watch.take() + got["new"].pop("disturbed_by") + got["old"].pop("disturbed_by"))
        if why:
            repeated.append({"turn": turn, "why": why})
            log(f"turn {turn} is measured again: {why}")
            if left == 0:
                raise RuntimeError(f"too many failed or disturbed turns; the last: {why}")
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
        fam = self.family()
        own = swap = 0
        files: dict[tuple, int] = {}
        for p in fam:
            for line in showcase.read(f"/proc/{p}/smaps_rollup").splitlines():
                k, _, v = line.partition(":")
                if k in ("Pss_Anon", "Pss_Shmem"):
                    own += int(v.split()[0])
                elif k == "SwapPss":
                    swap += int(v.split()[0])
            for k, kb in mapped_files(showcase.read(f"/proc/{p}/smaps")).items():
                files[k] = max(files.get(k, 0), kb)
        file_kb = sum(files.values())
        return {"mb": round((own + swap + file_kb) / 1024, 1), "swap_mb": round(swap / 1024, 1),
                "files_mb": round(file_kb / 1024, 1), "processes": len(fam)}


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
            self.error = f"{self.build} session {self.pair + 1}: {e!r}"[:800]
            self.all_open.abort()
            self.quiet_done.abort()

    def _run(self) -> None:
        d, out = self.d, self.out
        time.sleep(max(0.0, self.start_at - time.monotonic()))
        d.launch(self.cpus, scope=True)
        d.wait_answer()
        d.shell_pid = d._find_shell_pid()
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
        out["opened"] = {**count.total_mb(), "tabs": self.states()}
        self.all_open.wait()
        time.sleep(QUIET_AFTER_S - OPENED_S)
        # Nothing is asked of any Ravel in this window; all sessions share it.
        a = (time.monotonic(), count.cpu_usage())
        time.sleep(IDLE_S)
        out["idle_cpu_pct"] = count.cpu_pct(a, (time.monotonic(), count.cpu_usage()))
        self.quiet_done.wait()
        out["settled"] = {**count.total_mb(), "tabs": self.states()}
        while (st := self.states()).get("unloaded", 0) < pages.COUNT - 1 and time.monotonic() - hidden < UNLOAD_LIMIT_S:
            time.sleep(10)
        time.sleep(20)
        out["unloaded"] = {**count.total_mb(), "tabs": st, "after_s": round(time.monotonic() - hidden)}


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
        while any(s.is_alive() for s in sessions):
            time.sleep(2)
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
    rank = {v: (both.index(v) + 1 + both.index(v) + both.count(v)) / 2 for v in set(both)}
    ranks = [rank[v] for v in a + b]
    mid = len(a) * (len(both) + 1) / 2
    seen = abs(sum(ranks[: len(a)]) - mid)
    total = hits = 0
    for pick in combinations(ranks, len(a)):
        total += 1
        hits += abs(sum(pick) - mid) >= seen - 1e-9
    return hits / total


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


def report(doc: dict) -> tuple[dict, str]:
    new, old = values(doc, "new"), values(doc, "old")
    rows = {k: judge(new[k], old[k], up, pct, small) for k, _, _, _, up, pct, small in FIGURES}

    def cell(s: dict, unit: str, digits: int) -> str:
        u = f" {unit}" if unit and unit != "%" else unit
        return f"{s['median']:.{digits}f}{u} ({s['low']:.{digits}f} to {s['high']:.{digits}f})"

    lines = [f"This build: Ravel {build_name(doc, 'new')}", "", f"Last build: Ravel {build_name(doc, 'old')}", "",
             "| Figure | This build | Last build | Change | Verdict |", "| --- | --- | --- | --- | --- |"]
    for key, name, unit, digits, *_ in FIGURES:
        r = rows[key]
        change = "-" if r["difference_pct"] is None else f"{r['difference_pct']:+.1f}%"
        lines.append(f"| {name} | {cell(r['new'], unit, digits)} | {cell(r['old'], unit, digits)} | {change} | {r['verdict']} |")
    mem = doc["memory"]["runs"]
    asleep = {b: tabs_text(mem[b], "settled", "frozen") for b in mem}
    early = {b: tabs_text(mem[b], "settled", "unloaded") for b in mem}
    late = {b: tabs_text(mem[b], "unloaded", "unloaded") for b in mem}
    lines += ["", "Each figure is the middle one of "
              f"{len(new['speedometer'])} runs for speed and {len(new['mem_opened_mb'])} for memory and processor use, with the lowest and highest. "
              "Both builds took turns on the same machine. \"Better\" and \"worse\" need a change clearly larger than the "
              "difference between runs; anything less is \"about the same\".", "",
              "Memory counts every Ravel process and swap, at full size. Unloading decides it: Ravel unloads background tabs after 15 minutes, "
              "and an unloaded tab loads again when you go back to it. "
              f"Settled: {asleep['new']} of 20 tabs frozen and {early['new']} unloaded in this build, {asleep['old']} and {early['old']} in the last. "
              f"At the end: {late['new']} unloaded in this build, {late['old']} in the last.", "", CAVEAT]
    notes = []
    if doc["speed"]["repeated"]:
        n = len(doc["speed"]["repeated"])
        notes.append(f"{n} speed turn{' was' if n == 1 else 's were'} disturbed or failed, and measured again (reasons in the JSON file).")
    if doc["memory"]["other_builds_meanwhile"]:
        notes.append("Another project was building on the machine during the memory part.")
    if notes:
        lines += ["", " ".join(notes)]
    out = {"schema": SCHEMA, "caveat": CAVEAT, "builds": {b: {"name": build_name(doc, b), "store_path": doc["speed"]["stores"][b],
                                                              **doc["speed"]["runs"][b][0]["ravel"]} for b in ("new", "old")},
           "figures": {k: {"name": n, "unit": u, "higher_is_better": up, **rows[k]} for k, n, u, _, up, _, _ in FIGURES},
           **{k: v for k, v in doc.items() if k not in ("speed", "memory")}, "speed": doc["speed"], "memory": doc["memory"]}
    return out, "\n".join(lines) + "\n"


def cmd_report(a) -> int:
    doc = {k: json.loads((a.dir / f"{k}.json").read_text()) for k in ("speed", "memory")}
    out, md = report(doc)
    (a.dir / "build-figures.json").write_text(json.dumps(out, indent=1) + "\n")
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
    a = ap.parse_args()
    if a.cmd == "report":
        return cmd_report(a)
    if a.runs < 5:
        ap.error("--runs: at least 5, or no verdict means anything")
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
