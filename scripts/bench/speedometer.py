#!/usr/bin/env python3
"""Ravel Speedometer 3.1 benchmark harness (RAV-52).

Runs the official Speedometer 3.1 release, served from a local static server on 127.0.0.1,
inside a fresh browser with a throwaway profile, on fixed CPUs, behind an idle gate, and
writes a results JSON with the environment, every run and the summary statistics.

    speedometer.py fetch                      # get the pinned Speedometer + headless weston
    speedometer.py gate                       # is the machine quiet enough right now?
    speedometer.py run --browser ravel        # 10 fresh-browser runs, results JSON
    speedometer.py compare A.json B.json      # plain table: difference and significance

Standard library only. See docs/benchmarking.md for what "controlled" means here.
"""

from __future__ import annotations

import argparse
import datetime as dt
import errno
import fcntl
import http.server
import json
import math
import os
import platform
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
from pathlib import Path

SCHEMA = "ravel-bench/speedometer/v1"

# Speedometer has no git tags; the official 3.1 release is the tip of `release/3.1`
# (the same code browserbench.org/Speedometer3.1 serves).
SPEEDOMETER_REPO = "https://github.com/WebKit/Speedometer"
SPEEDOMETER_BRANCH = "release/3.1"
SPEEDOMETER_COMMIT = "1386415be8fef2f6b6bbdbe1828872471c5d802a"

REPO_ROOT = Path(__file__).resolve().parents[2]
HOME = Path.home()
CACHE_DIR = Path(os.environ.get("XDG_CACHE_HOME") or HOME / ".cache") / "ravel" / "bench"
SPEEDOMETER_DIR = CACHE_DIR / "speedometer-3.1"
WESTON_LINK = CACHE_DIR / "weston"
LADYBIRD_GC_ROOT = Path(os.environ.get("XDG_CACHE_HOME") or HOME / ".cache") / "ravel" / "gc-roots" / "ladybird-engine"
RESULTS_DIR = Path(os.environ.get("XDG_DATA_HOME") or HOME / ".local" / "share") / "ravel" / "bench"
RUNTIME_DIR = Path(os.environ.get("XDG_RUNTIME_DIR") or tempfile.gettempdir())
LOCK_PATH = RUNTIME_DIR / f"ravel-bench-{os.getuid()}.lock"

DEFAULT_CPUS = "4-7,12-15"
DEFAULT_WINDOW = "1280x800"
DEFAULT_MAX_LOAD = 2.0
DEFAULT_MAX_CORE_BUSY = 25.0
WAYLAND_SOCKET = "ravel-bench"

# Process names (/proc/<pid>/comm) that mean "a build is running". Compilers and linkers
# also catch builds running inside the nix-daemon sandbox. nix-daemon itself always runs.
BUSY_COMM_RE = re.compile(
    r"^(nix|nix-build|nix-shell|nix-store|nix-instantiate|nixos-rebuild|cargo|rustc|cmake|ninja|"
    r"make|gmake|cc1|cc1plus|cc1obj|ld|ld\.lld|ld\.gold|ld\.bfd|mold|clang|clang\+\+|gcc|g\+\+)$"
)
# Other benchmark harnesses: a program or script (one of the first three argv entries) with
# one of these names. Matching only argv entries, not whole command strings, keeps a shell
# that merely mentions a benchmark from counting as one.
OTHER_BENCH_RE = re.compile(r"^(speedometer|jetstream|motionmark|browserbench)[\w.-]*$", re.I)

BROWSERS = ("ravel", "ladybird", "helium", "firefox", "chromium")
# Chromium-based browsers: same launch flags, a throwaway --user-data-dir each run.
CHROMIUM_KINDS = ("helium", "chromium")
# Helium bundles uBlock Origin as a component extension under this id.
HELIUM_UBLOCK_ID = "blockjmkbacgjkknlgpkjjiijinjdanf"
# Chromium's DISABLE_USER_ACTION: "turned off by the user", as if switched off in chrome://extensions.
DISABLE_USER_ACTION = 1


# --------------------------------------------------------------------------------------
# Small helpers
# --------------------------------------------------------------------------------------


def log(msg: str) -> None:
    stamp = dt.datetime.now().strftime("%H:%M:%S")
    print(f"[bench {stamp}] {msg}", file=sys.stderr, flush=True)


def run_text(cmd: list[str], cwd: Path | None = None, timeout: float = 60, env: dict | None = None) -> str | None:
    try:
        out = subprocess.run(
            cmd, cwd=cwd, capture_output=True, text=True, timeout=timeout,
            env={**os.environ, **env} if env else None,
        )
    except (OSError, subprocess.TimeoutExpired):
        return None
    if out.returncode != 0:
        return None
    return out.stdout.strip()


def parse_cpus(spec: str) -> list[int]:
    cpus: set[int] = set()
    for part in spec.split(","):
        part = part.strip()
        if not part:
            continue
        if "-" in part:
            lo, hi = part.split("-", 1)
            cpus.update(range(int(lo), int(hi) + 1))
        else:
            cpus.add(int(part))
    if not cpus:
        raise ValueError(f"empty CPU list: {spec!r}")
    online = os.cpu_count() or 1
    bad = [c for c in cpus if c >= online]
    if bad:
        raise ValueError(f"CPUs {bad} do not exist (this machine has {online})")
    return sorted(cpus)


def parse_window(spec: str) -> tuple[int, int]:
    m = re.fullmatch(r"(\d+)x(\d+)", spec)
    if not m:
        raise ValueError(f"window size must look like 1280x800, got {spec!r}")
    return int(m.group(1)), int(m.group(2))


def read_file(path: str | Path) -> str | None:
    try:
        return Path(path).read_text().strip()
    except OSError:
        return None


# --------------------------------------------------------------------------------------
# Statistics (Student t, Welch's test) without numpy/scipy
# --------------------------------------------------------------------------------------


def _betacf(a: float, b: float, x: float) -> float:
    qab, qap, qam = a + b, a + 1.0, a - 1.0
    c, d = 1.0, 1.0 - qab * x / qap
    d = 1.0 / (d if abs(d) > 1e-300 else 1e-300)
    h = d
    for m in range(1, 300):
        m2 = 2 * m
        aa = m * (b - m) * x / ((qam + m2) * (a + m2))
        d = 1.0 + aa * d
        d = 1.0 / (d if abs(d) > 1e-300 else 1e-300)
        c = 1.0 + aa / c if abs(c) > 1e-300 else 1e300
        h *= d * c
        aa = -(a + m) * (qab + m) * x / ((a + m2) * (qap + m2))
        d = 1.0 + aa * d
        d = 1.0 / (d if abs(d) > 1e-300 else 1e-300)
        c = 1.0 + aa / c if abs(c) > 1e-300 else 1e300
        delta = d * c
        h *= delta
        if abs(delta - 1.0) < 1e-12:
            break
    return h


def betai(a: float, b: float, x: float) -> float:
    """Regularized incomplete beta function I_x(a, b)."""
    if x <= 0.0:
        return 0.0
    if x >= 1.0:
        return 1.0
    lbeta = math.lgamma(a + b) - math.lgamma(a) - math.lgamma(b) + a * math.log(x) + b * math.log(1.0 - x)
    front = math.exp(lbeta)
    if x < (a + 1.0) / (a + b + 2.0):
        return front * _betacf(a, b, x) / a
    return 1.0 - front * _betacf(b, a, 1.0 - x) / b


def t_two_sided_p(t: float, df: float) -> float:
    if df <= 0 or math.isnan(t):
        return float("nan")
    return betai(df / 2.0, 0.5, df / (df + t * t))


def t_critical(df: float, alpha: float = 0.05) -> float:
    """Two-sided critical value of Student's t (bisection on the CDF)."""
    if df <= 0:
        return float("nan")
    lo, hi = 0.0, 1000.0
    for _ in range(200):
        mid = (lo + hi) / 2.0
        if t_two_sided_p(mid, df) > alpha:
            lo = mid
        else:
            hi = mid
    return (lo + hi) / 2.0


def describe(values: list[float]) -> dict:
    n = len(values)
    if n == 0:
        return {"n": 0}
    mean = sum(values) / n
    out = {"n": n, "mean": mean, "min": min(values), "max": max(values)}
    if n >= 2:
        var = sum((v - mean) ** 2 for v in values) / (n - 1)
        sd = math.sqrt(var)
        half = t_critical(n - 1) * sd / math.sqrt(n)
        out.update(
            stddev=sd,
            ci95_half=half,
            ci95_low=mean - half,
            ci95_high=mean + half,
            ci95_percent=(100.0 * half / mean) if mean else float("nan"),
        )
    return out


def welch(a: list[float], b: list[float]) -> tuple[float, float]:
    """Welch's unequal-variance t-test. Returns (t, two-sided p)."""
    na, nb = len(a), len(b)
    if na < 2 or nb < 2:
        return float("nan"), float("nan")
    ma, mb = sum(a) / na, sum(b) / nb
    va = sum((x - ma) ** 2 for x in a) / (na - 1)
    vb = sum((x - mb) ** 2 for x in b) / (nb - 1)
    se2 = va / na + vb / nb
    if se2 == 0:
        return (0.0, 1.0) if ma == mb else (float("inf"), 0.0)
    t = (mb - ma) / math.sqrt(se2)
    df = se2 * se2 / ((va / na) ** 2 / (na - 1) + (vb / nb) ** 2 / (nb - 1))
    return t, t_two_sided_p(t, df)


# --------------------------------------------------------------------------------------
# Fetching and pin checks
# --------------------------------------------------------------------------------------


def speedometer_check() -> tuple[bool, str]:
    """True when the cached Speedometer is exactly the pinned commit with no local changes."""
    if not (SPEEDOMETER_DIR / ".git").exists():
        return False, f"Speedometer is not fetched yet ({SPEEDOMETER_DIR}); run: speedometer.py fetch"
    head = run_text(["git", "-C", str(SPEEDOMETER_DIR), "rev-parse", "HEAD"])
    if head != SPEEDOMETER_COMMIT:
        return False, f"Speedometer cache is at {head}, expected pinned {SPEEDOMETER_COMMIT}; run: speedometer.py fetch"
    dirty = run_text(["git", "-C", str(SPEEDOMETER_DIR), "status", "--porcelain", "--untracked-files=no"])
    if dirty is None or dirty:
        return False, f"Speedometer cache has local changes ({SPEEDOMETER_DIR}); run: speedometer.py fetch --force"
    return True, head


def fetch_speedometer(force: bool = False) -> None:
    ok, msg = speedometer_check()
    if ok and not force:
        log(f"Speedometer 3.1 already at pinned commit {SPEEDOMETER_COMMIT[:12]}")
        return
    CACHE_DIR.mkdir(parents=True, exist_ok=True)
    if not (SPEEDOMETER_DIR / ".git").exists():
        if SPEEDOMETER_DIR.exists():
            raise SystemExit(f"{SPEEDOMETER_DIR} exists but is not a git checkout; move it away first")
        subprocess.run(["git", "init", "-q", str(SPEEDOMETER_DIR)], check=True)
        subprocess.run(["git", "-C", str(SPEEDOMETER_DIR), "remote", "add", "origin", SPEEDOMETER_REPO], check=True)
    log(f"fetching {SPEEDOMETER_REPO} {SPEEDOMETER_BRANCH} @ {SPEEDOMETER_COMMIT[:12]}")
    subprocess.run(
        ["git", "-C", str(SPEEDOMETER_DIR), "fetch", "-q", "--depth", "1", "origin", SPEEDOMETER_COMMIT], check=True
    )
    subprocess.run(["git", "-C", str(SPEEDOMETER_DIR), "checkout", "-q", "--force", SPEEDOMETER_COMMIT], check=True)
    ok, msg = speedometer_check()
    if not ok:
        raise SystemExit(msg)
    log(f"Speedometer 3.1 ready in {SPEEDOMETER_DIR}")


def find_weston(explicit: str | None) -> Path | None:
    if explicit:
        return Path(explicit)
    if (WESTON_LINK / "bin" / "weston").exists():
        return WESTON_LINK / "bin" / "weston"
    found = shutil.which("weston")
    return Path(found) if found else None


def fetch_weston() -> Path:
    """Download weston from the binary cache (same nixpkgs as the Ravel flake), never build."""
    existing = find_weston(None)
    if existing:
        return existing
    CACHE_DIR.mkdir(parents=True, exist_ok=True)
    log("fetching weston (headless compositor) from the Nix binary cache")
    subprocess.run(
        [
            "nix", "build", "--inputs-from", str(REPO_ROOT), "nixpkgs#weston",
            "--max-jobs", "0", "--out-link", str(WESTON_LINK),
        ],
        check=True,
    )
    return WESTON_LINK / "bin" / "weston"


# --------------------------------------------------------------------------------------
# Idle gate
# --------------------------------------------------------------------------------------


def busy_processes(extra: list[re.Pattern], ignore_pids: set[int]) -> list[str]:
    found = []
    for entry in os.scandir("/proc"):
        if not entry.name.isdigit():
            continue
        pid = int(entry.name)
        if pid in ignore_pids:
            continue
        comm = read_file(f"/proc/{pid}/comm")
        if comm is None:
            continue
        argv: list[str] = []
        try:
            argv = Path(f"/proc/{pid}/cmdline").read_bytes().decode(errors="replace").split("\0")
        except OSError:
            pass
        cmdline = " ".join(argv).strip()
        bench = next(
            (j for j, a in enumerate(argv[:3]) if OTHER_BENCH_RE.match(os.path.basename(a))), None
        )
        # Our own `gate`, `compare` and `fetch` subcommands are not benchmarks.
        if bench is not None and len(argv) > bench + 1 and argv[bench + 1] in ("gate", "compare", "fetch", "--help", "-h"):
            bench = None
        if BUSY_COMM_RE.match(comm):
            found.append(f"{pid} {comm} (build)")
        elif bench is not None:
            found.append(f"{pid} {comm} (benchmark: {cmdline[:80]})")
        else:
            for pat in extra:
                if pat.search(comm) or pat.search(cmdline):
                    found.append(f"{pid} {comm} (matches {pat.pattern!r})")
                    break
    return found


def own_process_tree() -> set[int]:
    """Our pid and our ancestors (a shell running us is not "another benchmark")."""
    pids = {os.getpid()}
    pid = os.getpid()
    for _ in range(64):
        stat = read_file(f"/proc/{pid}/stat")
        if not stat:
            break
        ppid = int(stat.rsplit(")", 1)[1].split()[1])
        if ppid <= 1:
            break
        pids.add(ppid)
        pid = ppid
    return pids


def own_descendants() -> set[int]:
    """Every process started (directly or not) by this harness: its runs, not "other" work."""
    children: dict[int, list[int]] = {}
    for entry in os.scandir("/proc"):
        if not entry.name.isdigit():
            continue
        stat = read_file(f"/proc/{entry.name}/stat")
        if not stat:
            continue
        try:
            ppid = int(stat.rsplit(")", 1)[1].split()[1])
        except (IndexError, ValueError):
            continue
        children.setdefault(ppid, []).append(int(entry.name))
    out: set[int] = set()
    todo = [os.getpid()]
    while todo:
        for child in children.get(todo.pop(), []):
            if child not in out:
                out.add(child)
                todo.append(child)
    return out


def cpu_times() -> dict[int, tuple[int, int]]:
    out = {}
    for line in Path("/proc/stat").read_text().splitlines():
        m = re.match(r"cpu(\d+)\s+(.*)", line)
        if not m:
            continue
        vals = [int(v) for v in m.group(2).split()]
        idle = vals[3] + (vals[4] if len(vals) > 4 else 0)
        out[int(m.group(1))] = (idle, sum(vals[:8]))
    return out


def core_busy(cpus: list[int], seconds: float = 2.0) -> dict[int, float]:
    a = cpu_times()
    time.sleep(seconds)
    b = cpu_times()
    out = {}
    for c in cpus:
        if c in a and c in b:
            didle, dtotal = b[c][0] - a[c][0], b[c][1] - a[c][1]
            out[c] = 100.0 * (1.0 - didle / dtotal) if dtotal > 0 else 0.0
    return out


def other_bench_lock_held() -> bool:
    try:
        fd = os.open(LOCK_PATH, os.O_RDWR | os.O_CREAT, 0o600)
    except OSError:
        return False
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        fcntl.flock(fd, fcntl.LOCK_UN)
        return False
    except OSError:
        return True
    finally:
        os.close(fd)


def gate_check(
    args, cpus: list[int], *, check_load: bool = True, check_cores: bool = True, holding_lock: bool = False
) -> tuple[bool, list[str], dict]:
    reasons: list[str] = []
    info: dict = {}
    load = os.getloadavg()
    info["loadavg"] = [round(x, 2) for x in load]
    if check_load and load[0] >= args.max_load:
        reasons.append(f"1-minute load {load[0]:.2f} is not under {args.max_load}")
    extra = [re.compile(p) for p in args.busy_pattern]
    busy = busy_processes(extra, own_process_tree())
    info["busy_processes"] = busy
    if busy:
        reasons.append("busy: " + "; ".join(busy[:6]) + (" ..." if len(busy) > 6 else ""))
    if not holding_lock and other_bench_lock_held():
        reasons.append(f"another benchmark holds {LOCK_PATH}")
    if check_cores:
        busy_pct = core_busy(cpus)
        info["core_busy_percent"] = {str(k): round(v, 1) for k, v in busy_pct.items()}
        hot = {c: v for c, v in busy_pct.items() if v >= args.max_core_busy}
        if hot:
            reasons.append(
                "benchmark CPUs already busy: "
                + ", ".join(f"cpu{c} {v:.0f}%" for c, v in sorted(hot.items()))
                + f" (limit {args.max_core_busy:.0f}%)"
            )
    return not reasons, reasons, info


def wait_for_gate(
    args, cpus, *, check_load=True, check_cores=True, holding_lock=False, what="start"
) -> tuple[bool, list[str], dict, float]:
    started = time.monotonic()
    last_msg = ""
    while True:
        ok, reasons, info = gate_check(
            args, cpus, check_load=check_load, check_cores=check_cores, holding_lock=holding_lock
        )
        waited = time.monotonic() - started
        if ok:
            return True, [], info, waited
        if waited >= args.wait_idle:
            return False, reasons, info, waited
        msg = "; ".join(reasons)
        if msg != last_msg:
            log(f"waiting to {what} (up to {args.wait_idle:.0f}s): {msg}")
            last_msg = msg
        time.sleep(min(args.gate_poll, max(1.0, args.wait_idle - waited)))


# --------------------------------------------------------------------------------------
# Environment record
# --------------------------------------------------------------------------------------


def git(*a: str) -> str | None:
    return run_text(["git", "-C", str(REPO_ROOT), *a])


def nix_eval(attr: str) -> str | None:
    return run_text(["nix", "eval", "--raw", f"{REPO_ROOT}#{attr}"], timeout=180)


def environment_record(args, cpus: list[int]) -> dict:
    cpuinfo = read_file("/proc/cpuinfo") or ""
    model = next((l.split(":", 1)[1].strip() for l in cpuinfo.splitlines() if l.startswith("model name")), None)
    governors = sorted({read_file(f"/sys/devices/system/cpu/cpu{c}/cpufreq/scaling_governor") or "?" for c in cpus})
    epp = sorted(
        {read_file(f"/sys/devices/system/cpu/cpu{c}/cpufreq/energy_performance_preference") or "?" for c in cpus}
    )
    meminfo = read_file("/proc/meminfo") or ""
    mem = {}
    for key in ("MemTotal", "MemAvailable"):
        m = re.search(rf"^{key}:\s+(\d+)", meminfo, re.M)
        if m:
            mem[key] = round(int(m.group(1)) / 1024 / 1024, 1)
    controllers = read_file(
        f"/sys/fs/cgroup/user.slice/user-{os.getuid()}.slice/user@{os.getuid()}.service/cgroup.subtree_control"
    ) or ""
    return {
        "cpu_model": model,
        "logical_cpus": os.cpu_count(),
        "governor": governors,
        "energy_performance_preference": epp,
        "boost": read_file("/sys/devices/system/cpu/cpufreq/boost"),
        "amd_pstate": read_file("/sys/devices/system/cpu/amd_pstate/status"),
        "kernel": platform.release(),
        "kernel_version": platform.version(),
        "memory_gb": mem,
        "cgroup_cpuset_delegated": "cpuset" in controllers.split(),
        "python": platform.python_version(),
    }


def repo_record() -> dict:
    head = git("rev-parse", "HEAD")
    dirty_src = git("status", "--porcelain", "--", "shell", "crates", "flake.nix", "flake.lock", "pins")
    pin = {}
    try:
        pin = json.loads((REPO_ROOT / "pins" / "ladybird.json").read_text())
    except (OSError, ValueError):
        pass
    return {
        "commit": head,
        "short": head[:7] if head else None,
        "branch": git("rev-parse", "--abbrev-ref", "HEAD"),
        "source_dirty": bool(dirty_src),
        "ladybird_pin_rev": pin.get("rev"),
        "ladybird_pin_version": pin.get("version"),
    }


# --------------------------------------------------------------------------------------
# Which Ravel was measured (RAV-308): asked of the program itself, never taken from the checkout.
# What can't be read is "unknown".
# --------------------------------------------------------------------------------------

UNKNOWN = "unknown"


def parse_ravel_version(text: str | None) -> dict:
    """`ravel-shell --version`: "Ravel 0.1.0-nightly.12 (13af707, 2026-12-22)", or "Ravel 0.1.0" when unstamped."""
    m = re.search(r"^Ravel (\S+)(?: \(([^)]*)\))?\s*$", text or "", re.M)
    if not m:
        return {"version": UNKNOWN, "commit": UNKNOWN}
    stamps = [x.strip() for x in (m.group(2) or "").split(",")]
    commit = next((x for x in stamps if re.fullmatch(r"[0-9a-f]{7,40}(-dirty)?", x)), UNKNOWN)
    return {"version": m.group(1), "commit": commit}


def program_version(exe: Path) -> dict:
    """What a ravel-shell says it is, asked in a throwaway HOME."""
    with tempfile.TemporaryDirectory(prefix="ravel-bench-version-") as tmp:
        env = {k: os.environ[k] for k in ("PATH", "LANG") if k in os.environ}
        env.update({v: tmp for v in ("HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME",
                                     "XDG_RUNTIME_DIR")}, QT_QPA_PLATFORM="offscreen")
        try:
            out = subprocess.run([str(exe), "--version"], capture_output=True, text=True, timeout=30, env=env,
                                 stdin=subprocess.DEVNULL, check=False)
        except (OSError, subprocess.TimeoutExpired):
            return parse_ravel_version(None)
        return parse_ravel_version(out.stdout if out.returncode == 0 else None)


def ladybird_from_maps(maps: str | None) -> dict:
    """The Ladybird a running program has loaded, from its /proc/<pid>/maps."""
    m = re.search(r"\s(/\S*/liblagom-webview\.so[.\d]*)(?: \(deleted\))?$", maps or "", re.M)
    if not m:
        return {"library": UNKNOWN, "version": UNKNOWN}
    named = re.search(r"-(\d+-unstable-\d{4}-\d{2}-\d{2})/", m.group(1))
    return {"library": m.group(1), "version": named.group(1) if named else UNKNOWN}


def ravel_record(browser: dict, runs: list[dict]) -> dict:
    """The measured Ravel for the results file: its own version stamp, and the Ladybird its runs really loaded."""
    seen = {json.dumps(r["ladybird"], sort_keys=True) for r in runs if r.get("ladybird")}
    ladybird = json.loads(seen.pop()) if len(seen) == 1 else ladybird_from_maps(None)
    return {
        "version": browser.get("version") or UNKNOWN,
        "commit": browser.get("commit") or UNKNOWN,
        "ladybird_version": ladybird["version"],
        "ladybird_library": ladybird["library"],
    }


# --------------------------------------------------------------------------------------
# Browsers
# --------------------------------------------------------------------------------------


def resolve_browser(args, b: str) -> dict:
    """Find the binary to benchmark. Never installs anything."""
    info: dict = {"name": b}
    if b == "ravel":
        if args.ravel_bin:
            exe = Path(args.ravel_bin)
            if not exe.exists():
                raise SystemExit(f"--ravel-bin {exe} does not exist")
            info["store_path"] = next((str(p) for p in exe.resolve().parents if p.parent == Path("/nix/store")), None)
        else:
            out = nix_eval("ravel.outPath")
            if not out:
                raise SystemExit("could not evaluate .#ravel; pass --ravel-bin")
            exe = Path(out) / "bin" / "ravel-shell"
            info["store_path"] = out
            if not exe.exists():
                raise SystemExit(
                    f"the release build for this checkout ({out}) is not in the local Nix store.\n"
                    "Build it first (release build, no tests): nix build .#ravel\n"
                    "(or build it on a remote builder and nix copy it here)\n"
                    "or pass --ravel-bin PATH"
                )
            info["store_matches_checkout"] = True
        info.update(program_version(exe))
    elif b == "ladybird":
        pinned = nix_eval("ravel.engine.outPath")
        info["pinned_engine_store_path"] = pinned
        if args.ladybird_bin:
            exe = Path(args.ladybird_bin)
            if not exe.exists():
                raise SystemExit(f"Ladybird not found at {exe}")
            info["launcher"] = "as given (--ladybird-bin)"
        else:
            engine = LADYBIRD_GC_ROOT.resolve()
            if not (engine / "bin" / "ladybird").exists():
                raise SystemExit(f"Ladybird engine not found at {LADYBIRD_GC_ROOT}; build .#ladybird-engine or pass --ladybird-bin")
            info["store_path"] = str(engine)
            info["matches_ravel_engine_pin"] = bool(pinned) and str(engine) == pinned
            if pinned and str(engine) != pinned:
                log(f"WARNING: {LADYBIRD_GC_ROOT} is {engine}, but this checkout pins {pinned}")
            exe, launch_env, unwrapped = ladybird_prefix_shim(engine)
            info["unwrapped_store_path"] = str(unwrapped)
            info["launch_env"] = launch_env
            info["launcher"] = (
                "prefix shim: byte-identical copies of upstream's ladybird UI and ladybird-hub ELFs in a cached "
                "prefix whose other helpers point at the pinned engine's wrapped helpers (which add FFmpeg to the "
                "library path); see docs/benchmarking.md"
            )
        info["version"] = run_text([str(exe), "--version"], timeout=30, env=info.get("launch_env"))
    elif b == "firefox":
        found = args.firefox_bin or shutil.which("firefox")
        if not found:
            raise SystemExit("Firefox is not installed; this harness never installs browsers")
        exe = Path(found)
    elif b == "chromium":
        found = args.chromium_bin or next(
            (shutil.which(n) for n in ("chromium", "chromium-browser", "google-chrome-stable", "google-chrome") if shutil.which(n)),
            None,
        )
        if not found:
            raise SystemExit("Chromium/Chrome is not installed; this harness never installs browsers")
        exe = Path(found)
    elif b == "helium":
        found = args.helium_bin or shutil.which("helium")
        if not found:
            raise SystemExit("Helium is not installed; this harness never installs browsers (or pass --helium-bin)")
        exe = Path(found)
        real = exe.resolve()
        store = next((str(p) for p in [real, *real.parents] if p.parent == Path("/nix/store")), None)
        info["store_path"] = store
    else:
        raise SystemExit(f"unknown browser {b}")
    info["binary"] = str(exe)
    if b in ("firefox", "chromium", "helium"):
        info["version"] = run_text([str(exe), "--version"], timeout=30)
    return info


def wrapper_flags(binary: Path) -> tuple[str | None, list[str]]:
    """Read the target and flags that Nix's makeCWrapper embeds in a binary wrapper."""
    data = binary.read_bytes()
    m = re.search(rb"makeCWrapper ('[^']*')((?:[ \\\n]+(?:--[a-z0-9-]+|'[^']*'))*)", data)
    if not m:
        return None, []
    import shlex

    target = shlex.split(m.group(1).decode())[0]
    flags = shlex.split(m.group(2).decode().replace("\\\n", " "))
    return target, flags


def apply_wrapper_flags(flags: list[str], env: dict[str, str]) -> None:
    i = 0
    while i < len(flags):
        f = flags[i]
        if f in ("--prefix", "--suffix"):
            var, sep, val = flags[i + 1 : i + 4]
            old = env.get(var)
            env[var] = val if not old else (val + sep + old if f == "--prefix" else old + sep + val)
            i += 4
        elif f == "--set":
            env[flags[i + 1]] = flags[i + 2]
            i += 3
        elif f == "--set-default":
            env.setdefault(flags[i + 1], flags[i + 2])
            i += 3
        elif f == "--unset":
            env.pop(flags[i + 1], None)
            i += 2
        elif f in ("--argv0", "--chdir", "--add-flags", "--append-flags", "--run"):
            i += 2
        else:
            i += 1


def ladybird_prefix_shim(engine: Path) -> tuple[Path, dict[str, str], Path]:
    """Make the pinned upstream Ladybird runnable as a standalone browser.

    Upstream starts ladybird-hub and its helpers from the directory of the running executable
    (/proc/self/exe) and strips LD_LIBRARY_PATH from helper environments. In the flake's
    `ladybird-engine`, bin/ladybird therefore starts the *unwrapped* helpers, which cannot find
    FFmpeg (they dlopen libavcodec at runtime) and WebContent crash-loops. Ravel avoids this by
    pointing LADYBIRD_LIBEXEC_DIR at the wrapped helpers. For plain Ladybird we build a prefix
    with byte-identical copies of the UI and hub executables whose sibling helpers are the
    engine's wrapped ones. No upstream code is changed.
    """
    target, outer_flags = wrapper_flags(engine / "bin" / "ladybird")
    if not target:
        raise SystemExit(f"{engine}/bin/ladybird is not a Nix binary wrapper; pass --ladybird-bin")
    unwrapped = Path(target).parents[1]
    ui_target, ui_flags = wrapper_flags(unwrapped / "bin" / "ladybird")
    hub_target, _ = wrapper_flags(unwrapped / "libexec" / "ladybird-hub")
    ui_elf = Path(ui_target) if ui_target else unwrapped / "bin" / "ladybird"
    hub_elf = Path(hub_target) if hub_target else unwrapped / "libexec" / "ladybird-hub"
    shim = CACHE_DIR / "ladybird-shim" / engine.name
    ready = shim / ".ready"
    if not ready.exists():
        tmp = Path(tempfile.mkdtemp(prefix="ladybird-shim-", dir=CACHE_DIR))
        os.chmod(tmp, 0o755)
        (tmp / "bin").mkdir()
        (tmp / "libexec").mkdir()
        os.symlink(unwrapped / "lib", tmp / "lib")
        os.symlink(unwrapped / "share", tmp / "share")
        shutil.copyfile(ui_elf, tmp / "bin" / "ladybird")
        shutil.copyfile(hub_elf, tmp / "libexec" / "ladybird-hub")
        os.chmod(tmp / "bin" / "ladybird", 0o555)
        os.chmod(tmp / "libexec" / "ladybird-hub", 0o555)
        for helper in sorted((engine / "libexec").iterdir()):
            if helper.name != "ladybird-hub" and not helper.name.startswith("."):
                os.symlink(helper, tmp / "libexec" / helper.name)
        (tmp / ".ready").write_text(json.dumps({"engine": str(engine), "unwrapped": str(unwrapped)}) + "\n")
        shim.parent.mkdir(parents=True, exist_ok=True)
        if shim.exists():
            shutil.rmtree(shim)
        os.rename(tmp, shim)
    env: dict[str, str] = {}
    apply_wrapper_flags(ui_flags, env)
    apply_wrapper_flags(outer_flags, env)
    return shim / "bin" / "ladybird", env, unwrapped


def browser_command(kind: str, exe: str, url: str, sandbox: Path, display: str, window: tuple[int, int]) -> tuple[list[str], dict]:
    env: dict[str, str] = {}
    w, h = window
    if kind == "ravel":
        env["RAVEL_NO_SESSION"] = "1"
        return [exe, url], env
    if kind == "ladybird":
        # A throwaway profile inside the sandbox, seeded only with "first run complete": otherwise
        # upstream opens about:welcome in front and Speedometer runs in a background tab, where
        # requestAnimationFrame is paused and timers are throttled. Ravel has no welcome tab.
        prof = sandbox / "ladybird-profile"
        (prof / "config").mkdir(parents=True, exist_ok=True)
        (prof / "config" / "Settings.json").write_text(json.dumps({"firstRunComplete": True}) + "\n")
        return [exe, "--profile-path", str(prof), url], env
    if kind == "firefox":
        prof = sandbox / "firefox-profile"
        prof.mkdir(parents=True, exist_ok=True)
        (prof / "user.js").write_text(
            "\n".join(
                f'user_pref("{k}", {json.dumps(v)});'
                for k, v in {
                    "browser.shell.checkDefaultBrowser": False,
                    "browser.startup.homepage_override.mstone": "ignore",
                    "browser.aboutwelcome.enabled": False,
                    "datareporting.policy.dataSubmissionEnabled": False,
                    "toolkit.telemetry.reportingpolicy.firstRun": False,
                    "app.update.disabledForTesting": True,
                    "browser.sessionstore.resume_from_crash": False,
                }.items()
            )
            + "\n"
        )
        env["MOZ_ENABLE_WAYLAND"] = "1"
        cmd = [exe, "--no-remote", "--new-instance", "--profile", str(prof)]
        if display == "offscreen":
            cmd += ["--headless", f"--window-size={w},{h}"]
        return cmd + [url], env
    if kind in CHROMIUM_KINDS:
        prof = sandbox / f"{kind}-profile"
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
        ]
        if kind == "helium":
            # Helium shows its own onboarding page on first start (--no-first-run doesn't cover it)
            # and bundles uBlock Origin as a component extension, which --disable-extensions and
            # --disable-component-extensions-with-background-pages don't stop. Seed the throwaway
            # profile with "onboarding done" and uBlock "turned off by the user", so the page runs
            # with no extension, like in the other browsers. run_extensions() checks the outcome.
            (prof / "Default").mkdir(parents=True, exist_ok=True)
            (prof / "Default" / "Preferences").write_text(
                json.dumps(
                    {
                        "helium": {"completed_onboarding": True},
                        "extensions": {"settings": {HELIUM_UBLOCK_ID: {"disable_reasons": [DISABLE_USER_ACTION]}}},
                    }
                )
                + "\n"
            )
            cmd += ["--disable-extensions"]
        cmd += ["--headless=new"] if display == "offscreen" else ["--ozone-platform=wayland"]
        return cmd + [url], env
    raise ValueError(kind)


# --------------------------------------------------------------------------------------
# Inner runner: one fresh browser, one Speedometer page load. Runs inside the CPU-pinned
# systemd scope and a private network namespace where only 127.0.0.1 exists.
# --------------------------------------------------------------------------------------

REPORTER_JS = """
<script type="module">
// Injected by Ravel's benchmark harness (scripts/bench/speedometer.py), not part of Speedometer.
// It only forwards the finished results to the local harness server; it does nothing while
// the benchmark runs.
const post = (kind, payload) => fetch("/__ravel_bench/" + kind, {
    method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(payload) });
const client = globalThis.benchmarkClient;
const page = () => ({ innerWidth, innerHeight, devicePixelRatio, userAgent: navigator.userAgent, search: location.search,
    visibilityState: document.visibilityState, hasFocus: document.hasFocus() });
if (!client) {
    post("error", { message: "benchmarkClient missing", page: page() });
} else {
    const finish = client.didFinishLastIteration.bind(client);
    client.didFinishLastIteration = (metrics) => {
        try { finish(metrics); } finally { post("result", { metrics, page: page() }); }
    };
    const fail = client.handleError.bind(client);
    client.handleError = (error) => {
        try { fail(error); } finally { post("error", { message: String((error && error.stack) || error), page: page() }); }
    };
}
addEventListener("error", (e) => post("error", { message: String(e.message) + " @ " + e.filename + ":" + e.lineno, page: page() }));
</script>
"""

# Served at /__ravel_bench/gpu-probe for Chromium-based browsers, in a separate throwaway
# profile before the timed run: which GPU (or software renderer) WebGL gets in this display.
GPU_PROBE_HTML = """<!doctype html><meta charset="utf-8"><title>gpu probe</title><script>
let info = {};
try {
    const gl = document.createElement("canvas").getContext("webgl");
    const ext = gl && gl.getExtension("WEBGL_debug_renderer_info");
    info = gl ? { vendor: gl.getParameter(ext ? ext.UNMASKED_VENDOR_WEBGL : gl.VENDOR),
                  renderer: gl.getParameter(ext ? ext.UNMASKED_RENDERER_WEBGL : gl.RENDERER) }
              : { error: "no WebGL context" };
} catch (e) { info = { error: String(e) }; }
fetch("/__ravel_bench/probe", { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(info) });
</script>
"""

MIME_TYPES = {
    ".mjs": "text/javascript",
    ".js": "text/javascript",
    ".json": "application/json",
    ".css": "text/css",
    ".svg": "image/svg+xml",
    ".wasm": "application/wasm",
    ".html": "text/html",
}


class BenchServer(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, root: Path):
        self.root = root
        self.result: dict | None = None
        self.error: str | None = None
        self.done = threading.Event()
        self.requests = 0
        self.not_found: list[str] = []
        self.first_request_at: float | None = None
        self.recent: list[str] = []
        self.probe: dict | None = None
        self.probe_done = threading.Event()
        super().__init__(("127.0.0.1", 0), BenchHandler)


class BenchHandler(http.server.SimpleHTTPRequestHandler):
    server: BenchServer
    extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map, **MIME_TYPES}

    def __init__(self, *a, **kw):
        super().__init__(*a, directory=str(kw.pop("directory", None) or a[2].root), **kw)

    def log_message(self, format, *args):  # noqa: A002 - quiet server
        pass

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def do_GET(self):  # noqa: N802
        srv = self.server
        if self.path == "/__ravel_bench/gpu-probe":
            body = GPU_PROBE_HTML.encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        srv.requests += 1
        if srv.first_request_at is None:
            srv.first_request_at = time.monotonic()
        path = self.path.split("?", 1)[0]
        srv.recent = (srv.recent + [f"{time.monotonic() - srv.first_request_at:7.2f}s {path}"])[-12:]
        if path in ("/", "/index.html"):
            html = (srv.root / "index.html").read_text()
            html = html.replace("</body>", REPORTER_JS + "</body>", 1) if "</body>" in html else html + REPORTER_JS
            body = html.encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if not (srv.root / path.lstrip("/")).exists():
            srv.not_found.append(path)
        super().do_GET()

    def do_POST(self):  # noqa: N802
        srv = self.server
        length = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(length) if length else b""
        self.send_response(204)
        self.end_headers()
        kind = self.path.rsplit("/", 1)[-1]
        try:
            payload = json.loads(raw or b"{}")
        except ValueError:
            payload = {"message": "unparseable payload"}
        if kind == "probe":
            srv.probe = payload
            srv.probe_done.set()
        elif kind == "result" and srv.result is None:
            srv.result = payload
            srv.done.set()
        elif kind == "error" and srv.error is None:
            srv.error = payload.get("message", "unknown error")
            srv.error_page = payload.get("page")
            srv.done.set()


def loopback_up() -> None:
    """Bring `lo` up in our fresh network namespace (we are root in our user namespace)."""
    SIOCGIFFLAGS, SIOCSIFFLAGS, IFF_UP = 0x8913, 0x8914, 0x1
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        ifr = fcntl.ioctl(s, SIOCGIFFLAGS, struct.pack("16sH14s", b"lo", 0, b""))
        flags = struct.unpack("16sH14s", ifr)[1]
        fcntl.ioctl(s, SIOCSIFFLAGS, struct.pack("16sH14s", b"lo", flags | IFF_UP, b""))
    finally:
        s.close()


def install_interrupt_handlers() -> None:
    """Turn SIGINT, SIGTERM and SIGHUP into one KeyboardInterrupt, so `finally` blocks clean up.

    Later signals are ignored, so a second Ctrl-C can't cut the cleanup short.
    """

    def ignore_more(signum, frame):  # noqa: ARG001
        pass

    def on_signal(signum, frame):  # noqa: ARG001
        for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
            signal.signal(sig, ignore_more)
        raise KeyboardInterrupt(f"signal {signum}")

    for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, on_signal)


def kill_groups(procs: list[subprocess.Popen | None], grace: float = 5.0) -> None:
    """SIGTERM every process group at once, wait for the leaders, then SIGKILL what is left.

    Each browser and compositor runs in its own session (its own process group), so it never
    gets the terminal's Ctrl-C; this is what stops them. Groups are signalled even when their
    leader has already exited, so helpers it left behind in the group go too.
    """
    procs = [p for p in procs if p is not None]
    for p in procs:
        try:
            os.killpg(p.pid, signal.SIGTERM)
        except OSError:
            pass
    deadline = time.monotonic() + grace
    for p in procs:
        try:
            p.wait(timeout=max(0.1, deadline - time.monotonic()))
        except subprocess.TimeoutExpired:
            pass
    for p in procs:
        try:
            os.killpg(p.pid, signal.SIGKILL)
        except OSError:
            pass
        try:
            p.wait(timeout=5)
        except subprocess.TimeoutExpired:
            pass


def kill_group(proc: subprocess.Popen | None, grace: float = 5.0) -> None:
    kill_groups([proc], grace)


def tail(path: Path, lines: int = 40) -> str:
    try:
        return "\n".join(path.read_text(errors="replace").splitlines()[-lines:])
    except OSError:
        return ""


def probe_ravel_graphics(drop: list[str], spec: dict, env: dict) -> dict:
    """Ask Ravel which presentation path it would use in this display (outside the timed run)."""
    try:
        res = subprocess.run(
            drop + [spec["binary"], "--print-graphics-info"], env={**env, "RAVEL_NO_SESSION": "1"},
            capture_output=True, text=True, timeout=60, stdin=subprocess.DEVNULL,
        )
        text = res.stdout + res.stderr
    except (OSError, subprocess.TimeoutExpired) as exc:
        return {"error": str(exc)}
    info = {}
    for key, label in (
        ("presentation", "Expected presentationMode"),
        ("qt_platform", "Qt platform"),
        ("gl_renderer", "GL renderer"),
        ("wayland_dmabuf", "Wayland dma-buf surface"),
    ):
        m = re.search(rf"^{re.escape(label)}: (.*)$", text, re.M)
        if m:
            info[key] = m.group(1).strip()
    return info


def probe_chromium_graphics(drop: list[str], spec: dict, env: dict, server: BenchServer, port: int, sandbox: Path) -> dict:
    """Ask a Chromium-based browser which WebGL renderer it gets here (own profile, untimed)."""
    probe_dir = sandbox / "gpu-probe"
    probe_dir.mkdir()
    cmd, extra_env = browser_command(
        spec["browser"], spec["binary"], f"http://127.0.0.1:{port}/__ravel_bench/gpu-probe", probe_dir,
        spec["display"], tuple(spec["window"]),
    )
    proc = None
    try:
        with open(probe_dir / "browser.log", "wb") as logf:
            proc = subprocess.Popen(
                drop + cmd, env={**env, **extra_env}, stdin=subprocess.DEVNULL, stdout=logf,
                stderr=subprocess.STDOUT, start_new_session=True, cwd=sandbox / "home",
            )
            if not server.probe_done.wait(45):
                return {"error": "no answer from the GPU probe page within 45 s"}
    except OSError as exc:
        return {"error": str(exc)}
    finally:
        kill_group(proc)
        shutil.rmtree(probe_dir, ignore_errors=True)
    info = dict(server.probe or {})
    renderer = str(info.get("renderer") or "")
    if renderer:
        software = re.search(r"SwiftShader|llvmpipe|softpipe|Software", renderer, re.I)
        info["presentation"] = "software (CPU) rendering" if software else "GPU (ANGLE/EGL)"
    return info


def run_extensions(kind: str, sandbox: Path) -> list[dict] | None:
    """The extensions a Chromium-based browser registered in the run's profile, and whether they ran."""
    prof = sandbox / f"{kind}-profile" / "Default"
    try:
        prefs = json.loads((prof / "Preferences").read_text())
    except (OSError, ValueError):
        return None
    out = []
    for ext_id, st in sorted(((prefs.get("extensions") or {}).get("settings") or {}).items()):
        out.append(
            {
                "id": ext_id,
                "name": (st.get("manifest") or {}).get("name"),
                "location": {5: "component", 10: "external component"}.get(st.get("location"), st.get("location")),
                "enabled": not st.get("disable_reasons"),
                # An extension that ran leaves storage behind; a disabled one doesn't.
                "left_storage": (prof / "Local Extension Settings" / ext_id).exists(),
            }
        )
    return out


def inner_main(spec_path: str) -> int:
    spec = json.loads(Path(spec_path).read_text())
    sandbox = Path(spec["sandbox"])
    result_path = Path(spec["result_path"])
    out: dict = {"ok": False}
    weston = browser = None
    install_interrupt_handlers()
    try:
        # This runner (the static server, the result collection) stays off the benchmark CPUs;
        # only the compositor and the browser are pinned to them, with taskset.
        bench = set(parse_cpus(spec["cpus"]))
        others = set(range(os.cpu_count() or 1)) - bench
        if others:
            os.sched_setaffinity(0, others)
        out["harness_cpus"] = ",".join(str(c) for c in sorted(os.sched_getaffinity(0)))
        if spec["netns"]:
            loopback_up()
        # Children drop back to the real uid/gid inside a nested user namespace, so browsers
        # never run as (namespaced) root; the network namespace stays loopback-only.
        drop = ["taskset", "-c", spec["cpus"]] + (
            ["unshare", "--user", f"--map-user={spec['uid']}", f"--map-group={spec['gid']}", "--"]
            if spec["netns"]
            else []
        )
        server = BenchServer(Path(spec["speedometer_dir"]))
        threading.Thread(target=server.serve_forever, daemon=True).start()
        port = server.server_address[1]
        query = f"startAutomatically&iterationCount={spec['inner_iterations']}"
        if spec.get("suites"):
            query += "&suites=" + urllib.parse.quote(spec["suites"], safe=",")
        url = f"http://127.0.0.1:{port}/index.html?{query}"
        out["url"] = url

        run_dir = sandbox / "run"
        env = {k: v for k, v in os.environ.items() if k in spec["env_passthrough"]}
        env.update(
            HOME=str(sandbox / "home"),
            XDG_CONFIG_HOME=str(sandbox / "config"),
            XDG_DATA_HOME=str(sandbox / "data"),
            XDG_STATE_HOME=str(sandbox / "state"),
            XDG_CACHE_HOME=str(sandbox / "cache"),
            XDG_RUNTIME_DIR=str(run_dir),
            TMPDIR=str(sandbox / "tmp"),
        )
        display = spec["display"]
        w, h = spec["window"]
        if display.startswith("weston"):
            renderer = "pixman" if display == "weston-pixman" else "gl"
            weston_log = sandbox / "weston.log"
            weston = subprocess.Popen(
                drop
                + [
                    spec["weston"], "--backend=headless", f"--renderer={renderer}", f"--width={w}", f"--height={h}",
                    "--shell=kiosk", f"--socket={WAYLAND_SOCKET}", "--idle-time=0", f"--log={weston_log}",
                ],
                env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT,
                start_new_session=True,
            )
            deadline = time.monotonic() + 20
            while not (run_dir / WAYLAND_SOCKET).exists():
                if weston.poll() is not None or time.monotonic() > deadline:
                    raise RuntimeError("weston did not start:\n" + tail(weston_log))
                time.sleep(0.1)
            time.sleep(0.5)
            log_text = weston_log.read_text(errors="replace") if weston_log.exists() else ""
            m = re.search(r"GL renderer: (.*)", log_text)
            out["compositor"] = {
                "name": "weston",
                "backend": "headless",
                "renderer": renderer,
                "gl_renderer": m.group(1).strip() if m else None,
                "output": f"{w}x{h}",
            }
            env.update(WAYLAND_DISPLAY=WAYLAND_SOCKET, QT_QPA_PLATFORM="wayland", XDG_SESSION_TYPE="wayland")
        else:
            env.update(QT_QPA_PLATFORM="offscreen")
            out["compositor"] = {"name": "qt-offscreen"}

        if spec["browser"] == "ravel" and spec.get("probe_graphics"):
            out["graphics"] = probe_ravel_graphics(drop, spec, env)
        if spec["browser"] in CHROMIUM_KINDS and spec.get("probe_graphics") and display.startswith("weston"):
            out["graphics"] = probe_chromium_graphics(drop, spec, env, server, port, sandbox)
        cmd, extra_env = browser_command(spec["browser"], spec["binary"], url, sandbox, display, (w, h))
        for var, val in spec.get("launch_env", {}).items():
            # Wrapper prefixes go in front of what the sandbox already has (e.g. XDG_DATA_DIRS).
            env[var] = val + (":" + env[var] if env.get(var) and var.endswith(("PATH", "DIRS")) else "")
        env.update(extra_env)
        browser_log = sandbox / "browser.log"
        with open(browser_log, "wb") as logf:
            t0 = time.monotonic()
            browser = subprocess.Popen(
                drop + cmd, env=env, stdin=subprocess.DEVNULL, stdout=logf, stderr=subprocess.STDOUT,
                start_new_session=True, cwd=sandbox / "home",
            )
            deadline = t0 + spec["timeout"]
            while not server.done.wait(1.0):
                if browser.poll() is not None:
                    raise RuntimeError(f"browser exited early (code {browser.returncode}):\n" + tail(browser_log))
                if time.monotonic() > deadline:
                    raise RuntimeError(
                        f"timed out after {spec['timeout']}s (served {server.requests} requests; last: "
                        + ", ".join(server.recent[-6:]) + ")\n" + tail(browser_log)
                    )
            t1 = time.monotonic()
        if spec["browser"] == "ravel":
            out["ladybird"] = ladybird_from_maps(read_file(f"/proc/{browser.pid}/maps"))
        out["wall_seconds"] = round(t1 - t0, 2)
        if spec["browser"] == "ladybird":
            log_text = browser_log.read_text(errors="replace") if browser_log.exists() else ""
            out["graphics"] = {
                "presentation": "shareable bitmaps (CPU copy; GPU backing store unavailable)"
                if "falling back to shareable bitmaps" in log_text
                else "GPU backing store (inferred: no shareable-bitmap fallback in the log)"
            }
        out["page_load_seconds"] = round(server.first_request_at - t0, 2) if server.first_request_at else None
        out["requests"] = server.requests
        out["not_found"] = server.not_found[:20]
        if server.error:
            out["error"] = server.error
            out["page"] = getattr(server, "error_page", None)
            out["browser_log_tail"] = tail(browser_log)
        else:
            res = server.result or {}
            out["page"] = res.get("page")
            metrics = res.get("metrics") or {}
            out["metrics"] = {
                name: {"mean": m.get("mean"), "unit": m.get("unit"), "values": m.get("values")}
                for name, m in metrics.items()
                if isinstance(m, dict)
            }
            score = metrics.get("Score", {}).get("mean")
            # Speedometer's own rule for a valid result: a finite score above zero.
            if not isinstance(score, (int, float)) or not math.isfinite(score) or score <= 0:
                out["error"] = f"results had no valid Score (got {score!r})"
            else:
                out["score"] = score
                out["ok"] = True
        server.shutdown()
    except KeyboardInterrupt:
        out["ok"] = False
        out["error"] = "interrupted"
    except Exception as exc:  # noqa: BLE001 - report every failure in the result file
        out["error"] = str(exc)
    finally:
        kill_groups([browser, weston])
        if spec["browser"] in CHROMIUM_KINDS:
            # Read after the browser has shut down and written its Preferences.
            out["extensions"] = run_extensions(spec["browser"], sandbox)
            if spec["browser"] == "helium" and any(
                e["id"] == HELIUM_UBLOCK_ID and (e["enabled"] or e["left_storage"]) for e in out["extensions"] or []
            ):
                out["ok"] = False
                out["error"] = "Helium's bundled uBlock Origin ran during the benchmark; result discarded"
        result_path.write_text(json.dumps(out))
    return 0


# --------------------------------------------------------------------------------------
# Outer runner
# --------------------------------------------------------------------------------------


def iteration_command(args, spec_path: Path, unit: str, use_scope: bool) -> list[str]:
    # The scope holds every process of one run, so stopping it reaps them all, whatever session
    # or process group they ended up in. CPU pinning is done by the runner with taskset: the
    # runner itself stays on the other CPUs (inherited from this process).
    cmd: list[str] = []
    if use_scope:
        cmd += ["systemd-run", "--user", "--scope", "--quiet", "--collect", f"--unit={unit}", "--"]
    if args.netns:
        cmd += ["unshare", "--user", "--map-root-user", "--net", "--"]
    cmd += [sys.executable, "-I", str(Path(__file__).resolve()), "_inner", str(spec_path)]
    return cmd


def stop_scope(unit: str) -> None:
    subprocess.run(["systemctl", "--user", "stop", f"{unit}.scope"], capture_output=True, timeout=60)


def run_one(
    args, browser: dict, cpus_spec: str, window, index: int, tag: str, use_scope: bool,
    *, warmup: bool = False, probe: bool = False,
) -> dict:
    kind = browser["name"]
    sandbox = Path(tempfile.mkdtemp(prefix=f"ravel-bench-{kind}-", dir=args.sandbox_root))
    for sub in ("home", "config", "data", "state", "cache", "tmp", "run"):
        (sandbox / sub).mkdir()
    os.chmod(sandbox / "run", 0o700)
    spec = {
        "browser": kind,
        "binary": browser["binary"],
        "launch_env": browser.get("launch_env") or {},
        "probe_graphics": probe,
        "cpus": cpus_spec,
        "sandbox": str(sandbox),
        "result_path": str(sandbox / "result.json"),
        "speedometer_dir": str(SPEEDOMETER_DIR),
        "inner_iterations": args.inner_iterations,
        "suites": args.suites,
        "display": args.display,
        "window": list(window),
        "weston": str(args.weston_path) if args.weston_path else None,
        "timeout": args.timeout,
        "netns": args.netns,
        "uid": os.getuid(),
        "gid": os.getgid(),
        "env_passthrough": ["PATH", "LANG", "LC_ALL", "LC_CTYPE", "TZ", "XDG_DATA_DIRS", "LIBVA_DRIVERS_PATH"],
    }
    spec_path = sandbox / "spec.json"
    spec_path.write_text(json.dumps(spec))
    unit = f"ravel-bench-{tag}-{kind}-{'w' if warmup else ''}{index}"
    cmd = iteration_command(args, spec_path, unit, use_scope)
    load_before = [round(x, 2) for x in os.getloadavg()]
    # Watch the rest of the machine while the browser runs (this process is pinned to the
    # other CPUs, so watching does not touch the benchmark cores).
    stop = threading.Event()
    seen: dict[str, None] = {}
    peak_load = [0.0]

    def monitor() -> None:
        extra = [re.compile(p) for p in args.busy_pattern]
        ancestors = own_process_tree()
        while True:
            peak_load[0] = max(peak_load[0], os.getloadavg()[0])
            for entry in busy_processes(extra, ancestors | own_descendants()):
                seen.setdefault(entry.split(" ", 1)[1], None)
            if stop.wait(2.0):
                break

    watcher = threading.Thread(target=monitor, daemon=True)
    watcher.start()
    proc = None
    rc: int | str = "not started"
    try:
        proc = subprocess.Popen(cmd, stdin=subprocess.DEVNULL)
        rc = proc.wait(timeout=args.timeout + 90)
    except subprocess.TimeoutExpired:
        rc = "timeout"
    except KeyboardInterrupt:
        # Ctrl-C, SIGTERM or SIGHUP: let the runner stop the browser and compositor itself,
        # then reap whatever is left in the scope and delete the sandbox.
        log(f"interrupted: stopping run {index} ({kind}) and cleaning up")
        stop.set()
        cleanup_run(proc, unit, use_scope)
        if not args.keep_sandbox:
            shutil.rmtree(sandbox, ignore_errors=True)
        raise
    cleanup_run(proc, unit, use_scope)
    try:
        result = json.loads((sandbox / "result.json").read_text())
    except (OSError, ValueError):
        result = {"ok": False, "error": f"runner produced no result (exit {rc})"}
    stop.set()
    watcher.join(timeout=10)
    result["index"] = index
    if warmup:
        result["warmup"] = True
    result["load_before"] = load_before
    result["peak_load_during"] = round(peak_load[0], 2)
    if seen:
        result["disturbed_by"] = list(seen)[:20]
    result["load_after"] = [round(x, 2) for x in os.getloadavg()]
    if args.keep_sandbox or not result.get("ok"):
        result["sandbox"] = str(sandbox)
    if not args.keep_sandbox and result.get("ok"):
        shutil.rmtree(sandbox, ignore_errors=True)
    return result


def cleanup_run(proc: subprocess.Popen | None, unit: str, use_scope: bool) -> None:
    """Stop one run completely: the runner, then everything still in its scope."""
    if proc is not None and proc.poll() is None:
        try:
            proc.send_signal(signal.SIGTERM)
            proc.wait(timeout=15)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
        except OSError:
            pass
    if use_scope:
        # Backstop after every run, not only on errors: anything that left the browser's process
        # group (or a compositor that didn't exit) is still in the scope, and this kills it.
        stop_scope(unit)


def summarize(runs: list[dict]) -> dict:
    ok = [r for r in runs if r.get("ok")]
    summary = {"score": describe([r["score"] for r in ok])}
    names: dict[str, str] = {}
    for r in ok:
        for name, m in r.get("metrics", {}).items():
            names.setdefault(name, m.get("unit") or "ms")
    subtests = {}
    for name, unit in names.items():
        vals = [r["metrics"][name]["mean"] for r in ok if name in r.get("metrics", {}) and r["metrics"][name].get("mean") is not None]
        subtests[name] = {"unit": unit, **describe(vals)}
    summary["subtests"] = subtests
    return summary


def fmt_stat(s: dict, digits: int = 2) -> str:
    if not s or not s.get("n"):
        return "-"
    if "ci95_half" in s:
        return f"{s['mean']:.{digits}f} ± {s['ci95_half']:.{digits}f}"
    return f"{s['mean']:.{digits}f}"


def is_suite_metric(name: str) -> bool:
    return "/" not in name and name not in ("Score", "Geomean") and not name.startswith("Iteration-")


def print_summary(doc: dict) -> None:
    s = doc["summary"]["score"]
    b = doc["browser"]
    print()
    print(f"Speedometer 3.1 — {b['name']} — {s.get('n', 0)} run(s), {len(doc['failures'])} failed")
    if s.get("n"):
        line = f"  Score: {s['mean']:.2f}"
        if "stddev" in s:
            line += (
                f"  (sd {s['stddev']:.2f}, 95% CI {s['ci95_low']:.2f} – {s['ci95_high']:.2f},"
                f" ±{s['ci95_percent']:.1f}%)"
            )
        print(line)
        print("  Per suite (ms, lower is better):")
        for name, st in sorted(doc["summary"]["subtests"].items()):
            if is_suite_metric(name):
                print(f"    {name:<44} {fmt_stat(st)}")
    print(f"  Results: {doc.get('path')}")


def cmd_run(args) -> int:
    cpus = parse_cpus(args.cpus)
    cpus_spec = ",".join(str(c) for c in cpus)
    window = parse_window(args.window)
    kinds = [b.strip() for b in args.browser.split(",") if b.strip()]
    bad = [b for b in kinds if b not in BROWSERS]
    if not kinds or bad or len(set(kinds)) != len(kinds):
        raise SystemExit(f"--browser takes one or more of {', '.join(BROWSERS)} (comma-separated, no repeats)")
    if args.iterations < 1:
        raise SystemExit("--iterations must be at least 1")
    if args.warmup < 0:
        raise SystemExit("--warmup can't be negative")
    if args.out and len(kinds) > 1 and not Path(args.out).is_dir():
        raise SystemExit("with several browsers, --out must be an existing directory")

    if args.fetch:
        fetch_speedometer()
    ok, msg = speedometer_check()
    if not ok:
        raise SystemExit(msg)
    if args.display.startswith("weston"):
        args.weston_path = find_weston(args.weston) or (fetch_weston() if args.fetch else None)
        if not args.weston_path:
            raise SystemExit("weston not found; run: speedometer.py fetch  (or use --display offscreen)")
    else:
        args.weston_path = None
    if args.netns and run_text(["unshare", "--user", "--map-root-user", "--net", "--", "true"]) is None:
        raise SystemExit("cannot create a user+network namespace here; pass --no-netns to run without network isolation")
    use_scope = shutil.which("systemd-run") is not None and subprocess.run(
        ["systemd-run", "--user", "--scope", "--quiet", "--collect", "--", "true"], capture_output=True
    ).returncode == 0
    if not use_scope:
        log("note: no systemd user manager; pinning CPUs with taskset only")
    browsers = {k: resolve_browser(args, k) for k in kinds}
    repo = repo_record()
    # Keep the harness itself (server polling, idle monitor) off the benchmark CPUs.
    others = set(range(os.cpu_count() or 1)) - set(cpus)
    if others:
        os.sched_setaffinity(0, others)

    # One benchmark at a time on this machine.
    LOCK_PATH.parent.mkdir(parents=True, exist_ok=True)
    lock_fd = os.open(LOCK_PATH, os.O_RDWR | os.O_CREAT, 0o600)
    started_wait = time.monotonic()
    while True:
        try:
            fcntl.flock(lock_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            break
        except OSError as e:
            if e.errno not in (errno.EAGAIN, errno.EACCES):
                raise
            if time.monotonic() - started_wait >= args.wait_idle:
                log(f"refusing to start: another benchmark holds {LOCK_PATH}")
                return 75
            time.sleep(args.gate_poll)

    if args.skip_gate:
        log("WARNING: --skip-gate: the idle gate is OFF; results are not controlled")
        gate_ok, reasons, gate_info, waited = True, [], {"loadavg": [round(x, 2) for x in os.getloadavg()]}, 0.0
    else:
        remaining = max(0.0, args.wait_idle - (time.monotonic() - started_wait))
        saved = args.wait_idle
        args.wait_idle = remaining
        gate_ok, reasons, gate_info, waited = wait_for_gate(args, cpus, holding_lock=True)
        args.wait_idle = saved
        if not gate_ok:
            log("refusing to start, the machine is not idle: " + "; ".join(reasons))
            log("thresholds: --max-load, --max-core-busy, --busy-pattern; wait longer with --wait-idle SECONDS")
            return 75
        log(f"idle gate passed (load {gate_info['loadavg'][0]}, waited {waited:.0f}s)")

    started = dt.datetime.now().astimezone()
    tag = started.strftime("%Y%m%d%H%M%S")
    env_rec = environment_record(args, cpus)
    env_rec["load_before"] = gate_info.get("loadavg")
    env_rec["core_busy_percent_before"] = gate_info.get("core_busy_percent")
    env_rec["gate_waited_seconds"] = round(waited, 1)
    env_rec["gate_skipped"] = bool(args.skip_gate)

    runs: dict[str, list[dict]] = {k: [] for k in kinds}
    warmups: dict[str, list[dict]] = {k: [] for k in kinds}
    failures: dict[str, list[dict]] = {k: [] for k in kinds}
    stopped = False
    # Rotate the order every round (A B C, B C A, C A B, ...), so each browser takes each
    # position equally often and slow drift hits all of them alike. Warm-up rounds come first,
    # are discarded from the statistics, and also carry the one-off graphics probes, so no
    # timed run shares a sandbox with a probe.
    schedule = [(True, w, kinds[(w - 1) % len(kinds):] + kinds[:(w - 1) % len(kinds)]) for w in range(1, args.warmup + 1)]
    schedule += [(False, i, kinds[(i - 1) % len(kinds):] + kinds[:(i - 1) % len(kinds)]) for i in range(1, args.iterations + 1)]
    probed: set[str] = set()
    core_busy_before = gate_info.get("core_busy_percent")
    first = True
    for warm, i, order in schedule:
        what = f"warm-up {i}/{args.warmup}" if warm else f"run {i}/{args.iterations}"
        for kind in order:
            if not first:
                time.sleep(args.cooldown)
                if not args.skip_gate:
                    # Our own previous run raised the load average, so between runs the load
                    # average isn't checked; the benchmark CPUs being idle, no builds and no
                    # other benchmark are.
                    saved = args.wait_idle
                    args.wait_idle = args.between_wait
                    ok_between, why, between_info, _ = wait_for_gate(
                        args, cpus, check_load=False, check_cores=True, holding_lock=True, what=f"{what} ({kind})"
                    )
                    args.wait_idle = saved
                    core_busy_before = between_info.get("core_busy_percent")
                    if not ok_between:
                        log("stopping: the machine stayed busy between runs: " + "; ".join(why))
                        failures[kind].append({"index": i, "warmup": warm, "error": "gate failed between runs: " + "; ".join(why)})
                        stopped = True
                        break
            first = False
            log(f"{what}: {kind} on CPUs {cpus_spec}, {args.display} {args.window}")
            probe = kind not in probed
            probed.add(kind)
            res = run_one(args, browsers[kind], cpus_spec, window, i, tag, use_scope, warmup=warm, probe=probe)
            res["core_busy_before"] = core_busy_before
            if res.get("ok"):
                log(
                    f"{what}: {kind} score {res['score']:.2f} ({res['wall_seconds']}s)"
                    + (" [warm-up, not counted]" if warm else "")
                    + (f" DISTURBED by {', '.join(res['disturbed_by'][:3])}" if res.get("disturbed_by") else "")
                )
                (warmups if warm else runs)[kind].append(res)
            else:
                log(f"{what} {kind} FAILED: {str(res.get('error'))[:2000]}")
                failures[kind].append(res)
                if args.stop_on_failure:
                    stopped = True
                    break
        if stopped:
            break

    finished = dt.datetime.now().astimezone()
    env_rec["load_after"] = [round(x, 2) for x in os.getloadavg()]
    paths = []
    for kind in kinds:
        kind_runs = runs[kind]
        first_ok = next(iter(kind_runs), {})
        doc = {
            "schema": SCHEMA,
            "benchmark": {
                "name": "Speedometer",
                "version": "3.1",
                "repo": SPEEDOMETER_REPO,
                "branch": SPEEDOMETER_BRANCH,
                "commit": SPEEDOMETER_COMMIT,
                "served_from": "local static server on 127.0.0.1 (harness), results reporter injected into index.html",
                "inner_iterations": args.inner_iterations,
                "suites": args.suites or "all",
            },
            "browser": {**browsers[kind], "user_agent": (first_ok.get("page") or {}).get("userAgent")},
            # What was measured (Ravel only), and separately the checkout this harness ran from.
            "ravel": ravel_record(browsers[kind], warmups[kind] + kind_runs) if kind == "ravel" else None,
            "checkout": repo,
            "settings": {
                "iterations": args.iterations,
                "warmup": args.warmup,
                "interleaved_with": [k for k in kinds if k != kind],
                "order": "rotated each round (A B C, B C A, C A B, ...)",
                "cpus": cpus_spec,
                "cpu_pinning": "taskset (sched_setaffinity) on compositor and browser; harness and static server on the other CPUs"
                + ("; each run in its own systemd user scope (for cleanup)" if use_scope else ""),
                "display": args.display,
                "compositor": first_ok.get("compositor"),
                "graphics": next((r.get("graphics") for r in warmups[kind] + kind_runs if r.get("graphics")), None),
                "window": args.window,
                "viewport": {
                    k: (first_ok.get("page") or {}).get(k) for k in ("innerWidth", "innerHeight", "devicePixelRatio")
                },
                "network": "private network namespace, loopback only" if args.netns else "host network (no isolation)",
                "fresh_browser_per_run": True,
                "profile": "throwaway HOME/XDG dirs per run" + (", RAVEL_NO_SESSION=1" if kind == "ravel" else ""),
                "max_load": args.max_load,
                "max_core_busy_percent": args.max_core_busy,
                "busy_patterns": args.busy_pattern,
                "cooldown_seconds": args.cooldown,
                "timeout_seconds": args.timeout,
            },
            "environment": env_rec,
            "started_at": started.isoformat(timespec="seconds"),
            "finished_at": finished.isoformat(timespec="seconds"),
            "runs": kind_runs,
            "warmup_runs": warmups[kind],
            "stopped_early": stopped,
            "failures": failures[kind],
            "summary": summarize(kind_runs),
            "command": [Path(sys.argv[0]).name, *sys.argv[1:]],
        }
        build = doc["ravel"]["commit"] if doc["ravel"] else repo["short"] or "nogit"
        name = f"{started.strftime('%Y%m%d-%H%M%S')}-{kind}-{build}.json"
        if args.out:
            out_path = Path(args.out)
            if out_path.is_dir():
                out_path = out_path / name
        else:
            RESULTS_DIR.mkdir(parents=True, exist_ok=True)
            out_path = RESULTS_DIR / name
        out_path.parent.mkdir(parents=True, exist_ok=True)
        doc["path"] = str(out_path)
        out_path.write_text(json.dumps(doc, indent=1) + "\n")
        paths.append(str(out_path))
        print_summary(doc)
    os.close(lock_fd)
    if len(paths) > 1:
        print()
        cmd_compare(argparse.Namespace(files=paths, all=False))
    if stopped:
        log("the benchmark stopped early; the results files hold only the runs that finished")
        return 1
    return 0 if all(runs[k] for k in kinds) else 1


# --------------------------------------------------------------------------------------
# compare / gate / fetch commands
# --------------------------------------------------------------------------------------


def browser_label(doc: dict) -> str:
    """Ravel by what the program says it is; the other browsers by their own build."""
    b = doc.get("browser", {})
    name = b.get("name", "?")
    if name == "ravel":
        r = doc.get("ravel") or {}
        if "checkout" not in doc:
            # Files from before RAV-308 hold the checkout's commit, which is the program's only when the
            # harness picked the checkout's own build.
            return f"ravel@{r.get('short') or '?'}" if b.get("store_matches_checkout") else f"ravel@{UNKNOWN}"
        known = [x for x in (r.get("version"), r.get("commit")) if x and x != UNKNOWN]
        return "ravel@" + (" ".join(known) or UNKNOWN)
    store = b.get("store_path")
    if store:
        return Path(store).name.split("-", 1)[-1]
    return f"{name} {b.get('version') or ''}".strip()


def label_of(doc: dict, path: str) -> str:
    return f"{browser_label(doc)} {doc.get('started_at', '')[:16]} ({Path(path).name})"


def holm(pvalues: list[float]) -> list[float]:
    """Holm-Bonferroni adjusted p-values (NaN entries are left out of the family)."""
    ranked = sorted((p, i) for i, p in enumerate(pvalues) if not math.isnan(p))
    m = len(ranked)
    out = [float("nan")] * len(pvalues)
    running = 0.0
    for rank, (p, i) in enumerate(ranked):
        running = max(running, min(1.0, (m - rank) * p))
        out[i] = running
    return out


def fmt_p(p: float) -> str:
    if math.isnan(p):
        return "-"
    return f"{p:.3f}" if p >= 0.001 else "<0.001"


def load_results(path: str) -> dict:
    try:
        doc = json.loads(Path(path).read_text())
    except OSError as exc:
        raise SystemExit(f"{path}: can't read it ({exc.strerror or exc})")
    except ValueError as exc:
        raise SystemExit(f"{path}: not a JSON results file ({exc})")
    if not isinstance(doc, dict) or doc.get("schema") != SCHEMA:
        raise SystemExit(f"{path}: not a {SCHEMA} results file")
    return doc


def cmd_compare(args) -> int:
    docs = [(p, load_results(p)) for p in args.files]
    base_path, base = docs[0]
    print("Files:")
    for i, (p, d) in enumerate(docs):
        n = d["summary"]["score"].get("n", 0)
        print(
            f"  [{chr(65 + i)}] {label_of(d, p)}  — {n} run{'s' if n != 1 else ''}, "
            f"display {d['settings']['display']}, CPUs {d['settings']['cpus']}"
        )
    warn = []
    for p, d in docs:
        name = Path(p).name
        if d["settings"] is not base["settings"]:
            for key in ("display", "window", "cpus"):
                if d["settings"].get(key) != base["settings"].get(key):
                    warn.append(f"{name}: {key} differs ({d['settings'].get(key)} vs {base['settings'].get(key)})")
            if d["environment"].get("cpu_model") != base["environment"].get("cpu_model"):
                warn.append(f"{name}: different CPU — not a same-machine comparison")
        if d["environment"].get("gate_skipped"):
            warn.append(f"{name}: taken with --skip-gate (not controlled)")
        if d.get("failures"):
            warn.append(f"{name}: {len(d['failures'])} failed run(s)")
        if d.get("stopped_early"):
            warn.append(f"{name}: the benchmark stopped early")
        disturbed = [r.get("index") for r in d.get("runs", []) if r.get("disturbed_by")]
        if disturbed:
            warn.append(f"{name}: run(s) {', '.join(map(str, disturbed))} overlapped a build or another benchmark")
    seen_builds: dict[str, set] = {}
    for p, d in docs:
        b = d.get("browser", {})
        if b.get("name") != "ravel" and b.get("store_path"):
            seen_builds.setdefault(b["name"], set()).add(b["store_path"])
    for name, builds in seen_builds.items():
        if len(builds) > 1:
            warn.append(f"{name}: the files measure different builds ({', '.join(sorted(Path(x).name[:12] for x in builds))})")
    for w in warn:
        print(f"  WARNING: {w}")
    print()

    def values(doc: dict, metric: str) -> list[float]:
        if metric == "Score":
            return [r["score"] for r in doc["runs"] if r.get("ok")]
        return [r["metrics"][metric]["mean"] for r in doc["runs"] if metric in r.get("metrics", {})]

    metrics = ["Score"]
    all_names = sorted(base["summary"]["subtests"].keys())
    if args.all:
        metrics += [n for n in all_names if n != "Score"]
    else:
        metrics += [n for n in all_names if is_suite_metric(n)]

    # Per comparison (B vs A, C vs A, ...): the Score is the primary result and is tested on its
    # own. The other rows are a family of many tests, so their p-values are Holm-adjusted within
    # the comparison, and only the adjusted value decides "better"/"worse".
    cells: list[list[tuple[str, str, float, float, str]]] = []
    for _, d in docs[1:]:
        col = []
        for m in metrics:
            av, bv = values(base, m), values(d, m)
            if not av or not bv:
                col.append(("-", "-", float("nan"), float("nan"), ""))
                continue
            ma, mb = sum(av) / len(av), sum(bv) / len(bv)
            pct = 100.0 * (mb - ma) / ma if ma else float("nan")
            _, pv = welch(av, bv)
            better = (mb > ma) if m == "Score" else (mb < ma)
            col.append((f"{pct:+.1f}%", "better" if better else "worse", pv, float("nan"), ""))
        adjusted = holm([c[2] for c in col[1:]])
        col = [col[0]] + [(c[0], c[1], c[2], a, "") for c, a in zip(col[1:], adjusted)]
        cells.append(col)

    header = ["metric", "A"] + [f"{chr(66 + i)}" for i in range(len(docs) - 1)]
    for i in range(1, len(docs)):
        header += [f"{chr(65 + i)} vs A", "p", "p Holm", ""]
    rows = [header]
    for j, m in enumerate(metrics):
        row = [m + (" (higher=better)" if m == "Score" else "")]
        row.append(fmt_stat(describe(values(base, m))))
        for _, d in docs[1:]:
            row.append(fmt_stat(describe(values(d, m))))
        for col in cells:
            pct, direction, pv, padj, _ = col[j]
            decisive = pv if j == 0 else padj
            if pct == "-":
                row += ["-", "-", "-", ""]
                continue
            sig = "n<2" if math.isnan(pv) else (direction if decisive < 0.05 else "")
            row += [pct, fmt_p(pv), "(primary)" if j == 0 else fmt_p(padj), sig]
        rows.append(row)
    widths = [max(len(r[i]) for r in rows) for i in range(len(header))]
    for j, r in enumerate(rows):
        print("  ".join(cell.ljust(widths[i]) if i == 0 else cell.rjust(widths[i]) for i, cell in enumerate(r)).rstrip())
        if j == 0:
            print("  ".join("-" * w for w in widths))
    print()
    print("Score is Speedometer's 1000 / geometric mean of the suite times in ms (higher is better);")
    print("the other rows are milliseconds (lower is better). Values are mean ± 95% confidence half-width.")
    print("p is Welch's t-test. The Score is the primary result and is judged on its own p. The other rows")
    print(f"are judged on the Holm-adjusted p (family: the {len(metrics) - 1} non-Score rows of each comparison);")
    print("'better'/'worse' means the deciding p is under 0.05.")
    return 0


def cmd_gate(args) -> int:
    cpus = parse_cpus(args.cpus)
    ok, reasons, info = gate_check(args, cpus)
    print(json.dumps({"idle": ok, "reasons": reasons, **info}, indent=1))
    return 0 if ok else 75


def cmd_fetch(args) -> int:
    fetch_speedometer(force=args.force)
    print(fetch_weston())
    return 0


def add_gate_args(p: argparse.ArgumentParser) -> None:
    p.add_argument("--cpus", default=os.environ.get("RAVEL_BENCH_CPUS", DEFAULT_CPUS),
                   help=f"CPUs the browser may use (default {DEFAULT_CPUS}: four physical cores and their SMT siblings)")
    p.add_argument("--max-load", type=float, default=float(os.environ.get("RAVEL_BENCH_MAX_LOAD", DEFAULT_MAX_LOAD)),
                   help=f"1-minute load average must be under this (default {DEFAULT_MAX_LOAD})")
    p.add_argument("--max-core-busy", type=float,
                   default=float(os.environ.get("RAVEL_BENCH_MAX_CORE_BUSY", DEFAULT_MAX_CORE_BUSY)),
                   help=f"each benchmark CPU must be under this %% busy before starting (default {DEFAULT_MAX_CORE_BUSY:.0f})")
    p.add_argument("--busy-pattern", action="append",
                   default=[x for x in os.environ.get("RAVEL_BENCH_BUSY_PATTERNS", "").split(",") if x],
                   help="extra regex (process name or command line) that means the machine is busy; repeatable. "
                        "Env: RAVEL_BENCH_BUSY_PATTERNS=comma,separated")


def main(argv: list[str]) -> int:
    if len(argv) >= 2 and argv[0] == "_inner":
        return inner_main(argv[1])
    ap = argparse.ArgumentParser(prog="speedometer.py", description="Ravel Speedometer 3.1 benchmark harness (RAV-52)")
    sub = ap.add_subparsers(dest="cmd", required=True)

    r = sub.add_parser("run", help="benchmark one browser")
    r.add_argument("--browser", required=True,
                   help="ravel, ladybird, helium, firefox or chromium; several comma-separated (e.g. ravel,ladybird) "
                        "alternate run by run and write one results file each")
    r.add_argument("--iterations", type=int, default=10, help="fresh-browser runs (default 10)")
    r.add_argument("--warmup", type=int, default=1,
                   help="discarded warm-up runs per browser before the timed ones (default 1)")
    r.add_argument("--inner-iterations", type=int, default=1,
                   help="Speedometer iterations inside each run (Speedometer's iterationCount, default 1)")
    r.add_argument("--out", help="results file or directory (default ~/.local/share/ravel/bench/<date>-<browser>-<commit>.json)")
    r.add_argument("--display", choices=("weston", "weston-pixman", "offscreen"), default="weston",
                   help="weston = headless weston with GPU (GL) compositing (default); weston-pixman = CPU compositing; "
                        "offscreen = Qt offscreen platform / browser --headless")
    r.add_argument("--window", default=DEFAULT_WINDOW, help=f"output size, the browser is fullscreen in it (default {DEFAULT_WINDOW})")
    r.add_argument("--suites", help="comma-separated Speedometer suites (default: all)")
    r.add_argument("--wait-idle", type=float, default=float(os.environ.get("RAVEL_BENCH_WAIT_IDLE", 0)),
                   help="seconds to wait for the idle gate before refusing (default 0: refuse at once)")
    r.add_argument("--gate-poll", type=float, default=30.0, help="seconds between idle checks while waiting")
    r.add_argument("--between-wait", type=float, default=1800.0,
                   help="between runs, how long to wait for builds/other benchmarks to finish before stopping (default 1800)")
    r.add_argument("--cooldown", type=float, default=5.0, help="seconds of rest between runs (default 5)")
    r.add_argument("--timeout", type=int, default=1200, help="seconds allowed per run (default 1200)")
    r.add_argument("--skip-gate", action="store_true", help="run even if the machine is busy (results flagged)")
    r.add_argument("--no-netns", dest="netns", action="store_false",
                   help="do not isolate the browser in a loopback-only network namespace")
    r.add_argument("--no-fetch", dest="fetch", action="store_false", help="never download Speedometer/weston")
    r.add_argument("--stop-on-failure", action="store_true")
    r.add_argument("--keep-sandbox", action="store_true", help="keep each run's throwaway HOME/profile/logs")
    r.add_argument("--sandbox-root", default=None, help="where throwaway profiles go (default: $TMPDIR)")
    r.add_argument("--ravel-bin", help="ravel-shell to run (default: the Nix release build of this checkout)")
    r.add_argument("--ladybird-bin", help=f"ladybird to run (default: {LADYBIRD_GC_ROOT}/bin/ladybird)")
    r.add_argument("--firefox-bin")
    r.add_argument("--chromium-bin")
    r.add_argument("--helium-bin", help="helium to run (default: helium on PATH)")
    r.add_argument("--weston", help="weston binary (default: cached or from PATH)")
    add_gate_args(r)
    r.set_defaults(func=cmd_run)

    c = sub.add_parser("compare", help="compare two or more results files (first is the baseline)")
    c.add_argument("files", nargs="+")
    c.add_argument("--all", action="store_true", help="every subtest, not only the suites")
    c.set_defaults(func=cmd_compare)

    g = sub.add_parser("gate", help="print whether the machine is idle enough to benchmark")
    add_gate_args(g)
    g.set_defaults(func=cmd_gate)

    f = sub.add_parser("fetch", help="download the pinned Speedometer 3.1 and headless weston")
    f.add_argument("--force", action="store_true", help="reset the Speedometer checkout to the pin")
    f.set_defaults(func=cmd_fetch)

    args = ap.parse_args(argv)
    if args.cmd == "compare" and len(args.files) < 2:
        ap.error("compare needs at least two files")
    if args.cmd == "run":
        install_interrupt_handlers()
    try:
        return args.func(args)
    except KeyboardInterrupt:
        log("interrupted; the browser, compositor, scope and sandbox of the current run were cleaned up "
            "and no results file was written")
        return 130


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
