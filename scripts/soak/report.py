#!/usr/bin/env python3
"""RAV-48 cloud soak: charts and tables from one run's results.

    report.py OUT_DIR            # reads samples.csv, tabs.csv, events.jsonl, profile.json there

Writes OUT_DIR/charts/*.png (needs matplotlib), OUT_DIR/report.md (markdown tables) and
OUT_DIR/stats.json. Memory is private memory (Private_Clean + Private_Dirty) unless a column says
PSS; "swapped" is SwapPss, which on the cloud builder is zram (compressed RAM).
"""

from __future__ import annotations

import csv
import json
import statistics
import sys
from collections import defaultdict
from pathlib import Path

STATES = ["active", "awake", "doze", "frozen", "unloaded"]
COLORS = {"active": "#2563eb", "awake": "#60a5fa", "doze": "#f59e0b", "frozen": "#06b6d4", "unloaded": "#9ca3af"}


def fnum(x, default=0.0) -> float:
    try:
        return float(x)
    except (TypeError, ValueError):
        return default


def pct(vals, q):
    if not vals:
        return None
    s = sorted(vals)
    k = (len(s) - 1) * q
    lo = int(k)
    hi = min(lo + 1, len(s) - 1)
    return s[lo] + (s[hi] - s[lo]) * (k - lo)


def fmt(x, nd=1):
    return "–" if x is None else f"{x:.{nd}f}"


# Two-sided 95% Student-t quantiles by degrees of freedom (1-30); 1.96 beyond.
_T975 = [12.706, 4.303, 3.182, 2.776, 2.571, 2.447, 2.365, 2.306, 2.262, 2.228, 2.201, 2.179, 2.160,
         2.145, 2.131, 2.120, 2.110, 2.101, 2.093, 2.086, 2.080, 2.074, 2.069, 2.064, 2.060, 2.056,
         2.052, 2.048, 2.045, 2.042]


def t975(df: float) -> float:
    d = max(1, int(df))
    return _T975[d - 1] if d <= len(_T975) else 1.96


def slope_ci(ts, ys):
    """Least-squares slope per hour with a 95% interval that allows for autocorrelation.

    Samples 30 s apart are far from independent (residual lag-1 autocorrelation is about 0.9 in
    these runs), so the plain OLS interval is several times too narrow. The residuals are treated
    as AR(1): effective sample size n_eff = n (1 - r1) / (1 + r1), the OLS standard error is scaled
    by sqrt((n - 2) / (n_eff - 2)), and the quantile is Student-t with n_eff - 2 degrees of freedom.
    Returns (slope, half_width, n_eff, r1), all None when there are too few points."""
    n = len(ts)
    if n < 10:
        return None, None, None, None
    mt, my = sum(ts) / n, sum(ys) / n
    sxx = sum((t - mt) ** 2 for t in ts)
    if not sxx:
        return None, None, None, None
    b = sum((t - mt) * (y - my) for t, y in zip(ts, ys)) / sxx
    res = [y - (my + b * (t - mt)) for t, y in zip(ts, ys)]
    ss = sum(r * r for r in res)
    if not ss:
        return b * 3600, 0.0, float(n), 0.0
    r1 = max(0.0, sum(res[i] * res[i - 1] for i in range(1, n)) / ss)
    n_eff = max(3.0, n * (1 - r1) / (1 + r1))
    se_ols = (ss / (n - 2) / sxx) ** 0.5
    se = se_ols * ((n - 2) / (n_eff - 2)) ** 0.5
    return b * 3600, t975(n_eff - 2) * se * 3600, n_eff, r1


def slope_per_hour(ts, ys):
    """Least-squares slope, units per hour."""
    n = len(ts)
    if n < 3:
        return None
    mt, my = sum(ts) / n, sum(ys) / n
    den = sum((t - mt) ** 2 for t in ts)
    if not den:
        return None
    return sum((t - mt) * (y - my) for t, y in zip(ts, ys)) / den * 3600


def opent(path: Path):
    """A CSV/log of a run, plain or gzipped (the repo keeps the big tables as .gz)."""
    if not path.exists() and path.with_name(path.name + ".gz").exists():
        import gzip
        return gzip.open(path.with_name(path.name + ".gz"), "rt")
    return open(path)


def load(out: Path):
    samples = list(csv.DictReader(opent(out / "samples.csv")))
    tabs = list(csv.DictReader(opent(out / "tabs.csv")))
    events = [json.loads(line) for line in open(out / "events.jsonl") if line.strip()]
    prof = json.loads((out / "profile.json").read_text()) if (out / "profile.json").exists() else {}
    return samples, tabs, events, prof


def run_clock(samples):
    """Unix time of run_s = 0, from the samples' wall clock (VM local time, which is UTC)."""
    from datetime import datetime, timezone
    for s in samples:
        if s.get("wall"):
            w = datetime.fromisoformat(s["wall"]).replace(tzinfo=timezone.utc).timestamp()
            return w - fnum(s["run_s"])
    return None


def other_work_windows(out: Path, t0: float):
    """Windows (run_s start, run_s end, label) when other workers' cloud-tests ran on the soak VM.

    From activity.csv (scripts/soak/vm-activity-logger.sh: the holder of the cloud-test run lock every
    30 s) if present, else from other-tests.csv (start,end,label in unix seconds, written by hand from
    the cloud-test run directories for runs that predate the logger)."""
    wins = []
    act = out / "activity.csv"
    if act.exists() or act.with_name("activity.csv.gz").exists():
        rows = list(csv.DictReader(opent(act)))
        cur = None
        for r in rows:
            t = fnum(r["t"]) - t0
            label = (r.get("cloud_test_run") or "").rsplit("/", 1)[-1] or (
                f"pid {r['cloud_test_lock_pid']}" if r.get("cloud_test_lock_pid") else "")
            if label and cur and cur[2] == label and t - cur[1] <= 95:
                cur[1] = t
            else:
                if cur:
                    wins.append(tuple(cur))
                cur = [t - 30, t, label] if label else None
        if cur:
            wins.append(tuple(cur))
        return wins, rows
    other = out / "other-tests.csv"
    if other.exists():
        for r in csv.DictReader(open(other)):
            wins.append((fnum(r["start"]) - t0, fnum(r["end"]) - t0, r["label"]))
    return wins, []


def psi_discards(out: Path, tabs):
    """PSI discards: the shell logs `memory pressure (...) unloading idle tab N` (no time stamp), so
    each line is matched to that tab's next change to unloaded in tabs.csv. The lines come from the
    shell logs, or from psi-discards.txt (just those lines, kept with a run when its shell logs are
    not). With neither, the count is unknown (None), not 0."""
    import re
    lines = []
    sources = sorted(out.glob("shell-*.log")) or sorted(out.glob("psi-discards.txt"))
    for log in sources:
        for line in open(log, errors="replace"):
            m = re.search(r"memory pressure \((.*)\) unloading idle tab (\d+)", line)
            if m:
                lines.append((int(m.group(2)), m.group(1)))
    trans = defaultdict(list)
    prev = {}
    for r in tabs:
        tid = r["tab"]
        if r["state"] == "unloaded" and prev.get(tid) not in (None, "unloaded"):
            trans[tid].append(fnum(r["run_s"]))
        prev[tid] = r["state"]
    used = defaultdict(int)
    res = []
    for tid, info in lines:
        ts = trans.get(str(tid), [])
        i = used[str(tid)]
        res.append((ts[i] if i < len(ts) else None, tid, info))
        used[str(tid)] += 1
    return (res if sources else None), trans


def inside(t, wins):
    return any(a <= t <= b for a, b, _ in wins)


def vm_sharing_section(md, stats, out, samples, tabs, events, t_start):
    t0 = run_clock(samples)
    if t0 is None:
        return [], []
    wins, act_rows = other_work_windows(out, t0)
    discards, trans = psi_discards(out, tabs)
    soak = [s for s in samples if fnum(s["run_s"]) >= t_start]
    t_end = fnum(soak[-1]["run_s"]) if soak else t_start
    wins_soak = [(max(a, t_start), min(b, t_end), l) for a, b, l in wins if b >= t_start and a <= t_end]
    covered = sum(b - a for a, b, _ in wins_soak)
    md.append("\n**Sharing the VM with other workers' cloud-tests**\n")
    if not wins:
        md.append("No record of other cloud-tests during this run (no activity.csv or other-tests.csv).\n")
        stats["vm_sharing"] = {"windows": 0}
        return wins, act_rows
    md.append(f"{len(wins_soak)} cloud-test runs overlapped the soak phase, covering {covered / 60:.0f} of "
              f"{(t_end - t_start) / 60:.0f} min ({100 * covered / max(1, t_end - t_start):.0f}%). Source: "
              f"{'activity.csv (run-lock holder every 30 s)' if act_rows else 'other-tests.csv (cloud-test run directories)'}.\n")
    md.append("| Cloud-test run | From (run min) | To (run min) |")
    md.append("| --- | ---: | ---: |")
    for a, b, l in wins_soak:
        md.append(f"| {l} | {a / 60:.1f} | {b / 60:.1f} |")

    def split(vals):
        i = [v for t, v in vals if inside(t, wins)]
        o = [v for t, v in vals if not inside(t, wins)]
        return i, o

    def med(v, nd=1):
        return fmt(statistics.median(v), nd) if v else "–"

    rows = []
    def add(name, vals, nd=1, agg="median"):
        i, o = split(vals)
        if agg == "median":
            rows.append((name, med(i, nd), med(o, nd), len(i), len(o)))
        elif agg == "p95":
            rows.append((name, fmt(pct(i, 0.95), nd) if i else "–", fmt(pct(o, 0.95), nd) if o else "–", len(i), len(o)))
        else:
            rows.append((name, fmt(max(i), nd) if i else "–", fmt(max(o), nd) if o else "–", len(i), len(o)))
    st = [(fnum(s["run_s"]), s) for s in soak]
    add("VM load average (1 min)", [(t, fnum(s["load1"])) for t, s in st])
    add("VM MemAvailable GB", [(t, fnum(s["mem_available_mb"]) / 1024) for t, s in st], 1)
    if act_rows:
        ar = [(fnum(r["t"]) - t0, r) for r in act_rows if fnum(r["t"]) - t0 >= t_start]
        add("CPU used by everything but the soak, % of one core", [(t, fnum(r["other_cpu_pct"])) for t, r in ar], 0)
        add("Memory PSI some avg10 %, max", [(t, fnum(r["psi_mem_some10"])) for t, r in ar], 2, "max")
        add("Memory PSI full avg10 %, max", [(t, fnum(r["psi_mem_full10"])) for t, r in ar], 2, "max")
        add("CPU PSI some avg10 %", [(t, fnum(r["psi_cpu_some10"])) for t, r in ar], 1)
    add("Browser CPU % of one core", [(t, fnum(s["cpu_pct"])) for t, s in st])
    add("Shell answer time ms", [(t, fnum(s["palette_rtt_ms"])) for t, s in st if s.get("palette_rtt_ms")], 1)
    add("Shell answer time ms, p95", [(t, fnum(s["palette_rtt_ms"])) for t, s in st if s.get("palette_rtt_ms")], 1, "p95")
    wk = [e for e in events if e["event"] == "wake"]
    add("Thaw ms", [(e["run_s"], e["thaw_ms"]) for e in wk if e.get("thaw_ms") is not None], 2)
    add("Thaw ms, max", [(e["run_s"], e["thaw_ms"]) for e in wk if e.get("thaw_ms") is not None], 2, "max")
    add("Wake command ms", [(e["run_s"], e["exec_rtt_ms"]) for e in wk if e.get("exec_rtt_ms") is not None], 1)
    add("Unloaded tab → renderer back ms", [(e["run_s"], e["renderer_back_ms"]) for e in wk
                                             if e.get("renderer_back_ms") is not None], 0)
    rd = [e for e in events if e["event"] == "agent_read" and e.get("ok")]
    add("Agent read s", [(e["run_s"], e["ms"] / 1000) for e in rd], 1)
    md.append("\n| Measure (soak phase) | With a cloud-test running | Without (other builds may still run) | n with | n without |")
    md.append("| --- | ---: | ---: | ---: | ---: |")
    for r in rows:
        md.append(f"| {r[0]} | {r[1]} | {r[2]} | {r[3]} | {r[4]} |")
    # Whole-browser memory follows the soak's own timeline (tabs reach their timers after the load
    # phase), so it is not compared in/out; a PSI discard is what other work could cause.
    unl = [t for ts in trans.values() for t in ts if t_start <= t <= t_end]
    ui = sum(1 for t in unl if inside(t, wins))
    md.append(f"\nTabs that went to unloaded in the soak phase: {len(unl)} ({ui} while a cloud-test ran). "
              + (f"Memory-pressure (PSI) unloads by Ravel among them: {len(discards)}; the rest are sleep timers, "
                 "`ravel sleep-tab` or closes by the soak." if discards is not None else
                 "Memory-pressure (PSI) unloads by Ravel: unknown here (no shell log or psi-discards.txt)."))
    for t, tid, info in discards or []:
        md.append(f"- tab {tid} at {fmt(t and t / 60, 1)} min ({'during' if t is not None and inside(t, wins) else 'outside'} "
                  f"a cloud-test): {info}")
    # Sudden whole-browser memory changes (> 400 MB between two samples) and what lined up with them.
    by_t = defaultdict(dict)
    for r in tabs:
        by_t[fnum(r["run_s"])][r["tab"]] = r
    tab_times = sorted(by_t)

    def changes(ta, tb):
        """Tab state changes between the tab samples at or before ta and at or before tb."""
        pa = max((t for t in tab_times if t <= ta + 1), default=None)
        pb = max((t for t in tab_times if t <= tb + 1), default=None)
        if pa is None or pb is None or pa == pb:
            return []
        a, b = by_t[pa], by_t[pb]
        out_ = []
        for tid, r in b.items():
            old = a.get(tid, {}).get("state", "new")
            if old != r["state"]:
                out_.append(f"{r['title'][:18]} {old}→{r['state']}")
        for tid, r in a.items():
            if tid not in b:
                out_.append(f"{r['title'][:18]} closed")
        return out_

    jumps = []
    for (ta, a), (tb, b) in zip(st, st[1:]):
        d = fnum(b["total_pss_mb"]) - fnum(a["total_pss_mb"])
        if abs(d) > 400:
            near = [e for e in events if e["event"] not in ("log_crash_line",) and ta - 5 <= e["run_s"] <= tb + 5]
            acts = sorted({(e.get("action") or e.get("event")) + (f" {e.get('title', '')[:18]}" if e.get("title") else "")
                           for e in near})
            what = "; ".join(acts + changes(ta, tb))
            jumps.append((tb, d, inside(tb, wins), what[:220]))
    md.append(f"\nSudden changes in whole-browser PSS (more than 400 MB between two samples): {len(jumps)}, "
              f"{sum(1 for j in jumps if j[2])} of them while a cloud-test ran.\n")
    if jumps:
        md.append("| Run min | Change MB | Cloud-test running | Soak actions and tab state changes in the same 30 s |")
        md.append("| ---: | ---: | --- | --- |")
        for t, d, i, what in jumps[:40]:
            md.append(f"| {t / 60:.1f} | {d:+.0f} | {'yes' if i else 'no'} | {what or '–'} |")
    stats["vm_sharing"] = {"windows": len(wins_soak), "covered_min": covered / 60,
                           "rows": rows, "psi_discards": len(discards) if discards is not None else None, "jumps": len(jumps),
                           "jumps_in_windows": sum(1 for j in jumps if j[2]),
                           "unloads_in": ui, "unloads_out": len(unl) - ui}
    return wins, act_rows


def shade(ax, wins, label=True, strip=False):
    """Mark other workers' cloud-test windows: a full-height band, or a strip along the top of
    the axes for charts whose filled areas a band would hide."""
    for k, (a, b, _) in enumerate(wins):
        kw = {"ymin": 0.965, "ymax": 1.0, "color": "#d97706", "alpha": 0.8} if strip else \
             {"color": "#fde68a", "alpha": 0.35}
        ax.axvspan(a / 60, b / 60, lw=0, label="other worker's cloud-test" if (label and k == 0) else None, **kw)


def main() -> int:
    out = Path(sys.argv[1])
    samples, tabs, events, prof = load(out)
    md: list[str] = []
    stats: dict = {}
    soak = [s for s in samples if s["phase"] in ("soak", "steady", "end")]
    t_start = fnum(soak[0]["run_s"]) if soak else 0.0
    steady = [s for s in samples if s["phase"] == "steady"]
    # Steady window: the quiet tail if there is one, else the last 20% of the soak.
    if steady:
        w0 = fnum(steady[0]["run_s"])
        w1 = fnum(steady[-1]["run_s"])
    elif soak:
        w1 = fnum(soak[-1]["run_s"])
        w0 = w1 - 0.2 * (w1 - t_start)
    else:
        w0 = w1 = 0
    md.append(f"Samples: {len(samples)} (every 30 s); soak phase from {t_start / 60:.1f} min; "
              f"steady window {w0 / 60:.1f}–{w1 / 60:.1f} min of run time.\n")

    # ---- per-tab MB by state ----
    by_state = defaultdict(list)
    by_state_win = defaultdict(list)
    riders = defaultdict(int)
    riders_win = defaultdict(int)
    for r in tabs:
        t = fnum(r["run_s"])
        if t < t_start or r["kind"] == "agent":
            continue
        rec = (fnum(r["private_mb"]), fnum(r["pss_mb"]), fnum(r["swap_mb"]), int(fnum(r["procs"])))
        # A loaded tab with no process in its own scope shares a same-site renderer that lives in
        # another tab's scope ("rider"); its memory is counted on that tab. Unloaded tabs have none.
        if r["state"] != "unloaded" and rec[3] == 0:
            riders[r["state"]] += 1
            if w0 <= t <= w1:
                riders_win[r["state"]] += 1
            continue
        by_state[r["state"]].append(rec)
        if w0 <= t <= w1:
            by_state_win[r["state"]].append(rec)

    def state_table(data, title, rid):
        md.append(f"\n**{title}**\n")
        md.append("| State | Tab-samples | Private MB median | p90 | max | PSS MB median | Swapped (zram) MB median | Processes median | Same-site riders |")
        md.append("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |")
        res = {}
        for st in STATES:
            v = data.get(st, [])
            if not v:
                md.append(f"| {st} | 0 | – | – | – | – | – | – | {rid.get(st, 0)} |")
                continue
            priv = [x[0] for x in v]
            pss = [x[1] for x in v]
            swp = [x[2] for x in v]
            prc = [x[3] for x in v]
            res[st] = {"n": len(v), "private_median": statistics.median(priv), "private_p90": pct(priv, 0.9),
                       "private_max": max(priv), "pss_median": statistics.median(pss),
                       "swap_median": statistics.median(swp)}
            md.append(f"| {st} | {len(v)} | {statistics.median(priv):.1f} | {pct(priv, 0.9):.1f} | {max(priv):.1f} | "
                      f"{statistics.median(pss):.1f} | {statistics.median(swp):.1f} | {statistics.median(prc):.0f} | {rid.get(st, 0)} |")
        return res

    md.append("Each row counts tab-samples of tabs with a renderer in a cgroup scope. Since the RAV-48 soak fix "
              "every renderer has its own scope, labelled with the tabs it serves (user.ravel.tabs), so a renderer "
              "shared by same-site tabs counts for each of them; with older shells (one scope per tab) it lived in "
              "one of their scopes and the others (\"riders\", no process of their own) are counted in the last "
              "column only.\n")
    stats["per_state_all"] = state_table(by_state, "Per-tab memory by state, whole soak", riders)
    stats["per_state_steady"] = state_table(by_state_win, "Per-tab memory by state, steady window", riders_win)

    # ---- per-tab table at the last sample of the window ----
    last_t = max((fnum(r["run_s"]) for r in tabs if fnum(r["run_s"]) <= w1), default=None)
    if last_t is not None:
        rows = [r for r in tabs if fnum(r["run_s"]) == last_t]
        rows.sort(key=lambda r: (STATES.index(r["state"]) if r["state"] in STATES else 9, -fnum(r["private_mb"])))
        md.append(f"\n**Every tab at {last_t / 60:.1f} min**\n")
        md.append("| Tab | Site | Space | Kind | Level | State | Private MB | PSS MB | Swapped MB | Processes |")
        md.append("| --- | --- | --- | --- | --- | --- | ---: | ---: | ---: | ---: |")
        for r in rows:
            md.append(f"| {r['title'][:40]} | {r.get('site', '')} | {r['space']} | {r['kind']} | {r['level']} | {r['state']} | "
                      f"{fnum(r['private_mb']):.1f} | {fnum(r['pss_mb']):.1f} | {fnum(r['swap_mb']):.1f} | {r['procs']} |")
        stats["last_sample_tabs"] = [{k: r[k] for k in ("tab", "title", "kind", "level", "state", "private_mb",
                                                         "pss_mb", "swap_mb", "procs")} for r in rows]

    # ---- whole browser ----
    if soak:
        def col(name, rows=soak):
            return [fnum(s[name]) for s in rows if s.get(name) not in ("", None)]
        md.append("\n**Whole browser (soak phase)**\n")
        # The leak check: the slope after the first 20 min of the soak, once the tabs opened in the
        # load phase have frozen, compressed and unloaded (before that everything falls).
        settled = [s for s in soak if fnum(s["run_s"]) >= t_start + 20 * 60]
        md.append(f"Slope after settling: least-squares slope from {(t_start + 1200) / 60:.0f} min to the end "
                  f"({len(settled)} samples, {(fnum(settled[-1]['run_s']) - fnum(settled[0]['run_s'])) / 3600 if len(settled) > 1 else 0:.1f} h).\n")
        md.append("The ± is a 95% interval allowing for autocorrelation (residuals as AR(1); n_eff is the "
                  "effective number of independent samples). A falling trend, such as tabs reaching their "
                  "unload timers, can hide a smaller leak inside it, so the upper bound is the most growth "
                  "the data rules out, not a leak floor.\n")
        md.append("| Measure | min | median | max | slope per hour | slope per hour after settling (± 95%) | n_eff | 95% upper bound per hour | settled start → end |")
        md.append("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |")
        ts = [fnum(s["run_s"]) for s in soak]
        tss = [fnum(s["run_s"]) for s in settled]
        stats["browser"] = {}
        for name, label in (("total_pss_mb", "Total PSS MB"), ("total_private_mb", "Total private MB"),
                            ("total_swap_mb", "Total swapped MB"), ("tabs_private_mb", "Tabs private MB"),
                            ("shell_pss_mb", "Shell PSS MB"), ("network_pss_mb", "Network helper PSS MB"),
                            ("image_pss_mb", "Image decoder PSS MB"), ("gpu_pss_mb", "GPU process PSS MB"),
                            ("unscoped_renderer_pss_mb", "Renderers outside tab scopes PSS MB"),
                            ("media_pss_mb", "Media helper processes PSS MB"),
                            ("media_unscoped", "Media helpers outside tab scopes"),
                            ("renderer_anon_mb", "Renderers' anonymous memory MB"),
                            ("scopes_anon_mb", "…of which charged to tab scopes MB"),
                            ("shell_cg_anon_mb", "Anonymous memory charged to the shell's cgroup MB"),
                            ("procs", "Processes"), ("threads", "Threads"), ("cpu_pct", "CPU % of one core"),
                            ("shell_fds", "Shell open files"), ("shell_fd_pipe", "Shell pipes"),
                            ("shell_fd_socket", "Shell sockets"), ("shell_fd_deleted", "Shell deleted/shm files"),
                            ("shell_fd_pidfd", "Shell pidfds"), ("family_fds", "Open files, whole browser"),
                            ("palette_rtt_ms", "Shell answer time ms")):
            v = col(name)
            if not v:
                continue
            sl = slope_per_hour(ts[:len(v)], v) if len(v) == len(ts) else None
            vs = col(name, settled)
            sls, ci, neff, r1 = slope_ci(tss, vs) if len(vs) == len(tss) else (None, None, None, None)
            ends = f"{statistics.median(vs[:10]):.0f} → {statistics.median(vs[-10:]):.0f}" if len(vs) > 20 else "–"
            stats["browser"][name] = {"min": min(v), "median": statistics.median(v), "max": max(v), "slope_h": sl,
                                      "settled_slope_h": sls, "settled_ci95_h": ci, "settled_n_eff": neff,
                                      "settled_r1": r1,
                                      "settled_upper95_h": (sls + ci) if sls is not None and ci is not None else None,
                                      "settled_first10_median": statistics.median(vs[:10]) if len(vs) > 20 else None,
                                      "settled_last10_median": statistics.median(vs[-10:]) if len(vs) > 20 else None}
            pm = f"{sls:.1f} ± {ci:.1f}" if sls is not None and ci is not None else "–"
            up = fmt(sls + ci, 1) if sls is not None and ci is not None else "–"
            md.append(f"| {label} | {min(v):.1f} | {statistics.median(v):.1f} | {max(v):.1f} | {fmt(sl, 2)} | {pm} | "
                      f"{fmt(neff, 0)} | {up} | {ends} |")
        gpu = col("gpu_procs")
        stats["gpu_procs_max"] = max(gpu) if gpu else 0

    # ---- wakes, thaw latency, resume ----
    wakes = [e for e in events if e["event"] == "wake"]
    thaws = [e["thaw_ms"] for e in wakes if e.get("thaw_ms") is not None]
    frozen_wakes = [e for e in wakes if e.get("state_before") == "frozen"]
    stats["thaw"] = {"wakes_of_frozen": len(frozen_wakes), "measured": len(thaws),
                     "median_ms": statistics.median(thaws) if thaws else None, "p95_ms": pct(thaws, 0.95),
                     "max_ms": max(thaws) if thaws else None,
                     "under_50ms": sum(1 for t in thaws if t < 50)}
    md.append("\n**Waking tabs (palette socket, the launcher path)**\n")
    md.append(f"Frozen tabs woken: {len(frozen_wakes)}; thaw measured {len(thaws)} times; median "
              f"{fmt(stats['thaw']['median_ms'], 2)} ms, p95 {fmt(stats['thaw']['p95_ms'], 2)} ms, max "
              f"{fmt(stats['thaw']['max_ms'], 2)} ms; under 50 ms: {stats['thaw']['under_50ms']}/{len(thaws)}. "
              "Thaw time is from sending the palette command until the tab's cgroup reports `frozen 0`.\n")
    md.append("| Run min | Tab | Before | Thaw ms | Command ms | Renderer back ms | Probe | Scroll before → after | "
              "Video s before → after | Resume |")
    md.append("| ---: | --- | --- | ---: | ---: | ---: | --- | --- | --- | --- |")
    for e in wakes:
        scroll = f"{e.get('before_y', '–')} → {e.get('after_y', '–')}" if e.get("probe") else ""
        video = (f"{e.get('before_vt', '–')} → {e.get('after_vt', '–')}"
                 if e.get("probe") and fnum(e.get("before_vt"), -1) >= 0 else "")
        res = {True: "ok", False: "**WRONG**", None: e.get("resume_note", "–")}.get(e.get("resume_ok"), "–") \
            if e.get("probe") else ""
        md.append(f"| {e['run_s'] / 60:.1f} | {e['title'][:28]} | {e['state_before']} | {fmt(e.get('thaw_ms'), 2)} | "
                  f"{fmt(e.get('exec_rtt_ms'), 1)} | {fmt(e.get('renderer_back_ms'), 0)} | {e.get('probe', '')} | "
                  f"{scroll} | {video} | {res} |")
    probes = [e for e in wakes if e.get("probe")]
    stats["resume"] = {"probe_wakes": len(probes),
                       "unloaded_probe_wakes": sum(1 for e in probes if e["state_before"] == "unloaded"),
                       "ok": sum(1 for e in probes if e.get("resume_ok") is True),
                       "wrong": sum(1 for e in probes if e.get("resume_ok") is False),
                       "unknown": sum(1 for e in probes if e.get("resume_ok") is None)}

    # ---- agent reads ----
    reads = [e for e in events if e["event"] == "agent_read"]
    if reads:
        okr = [e for e in reads if e.get("ok")]
        ms = [e["ms"] for e in okr]
        stats["reads"] = {"count": len(reads), "ok": len(okr), "median_ms": statistics.median(ms) if ms else None,
                          "peak_mb_max": max(e["peak_reader_pss_mb"] for e in reads),
                          "leftover_procs_max": max(e["leftover_reader_procs"] for e in reads),
                          "automation_tabs_after_max": max(e["automation_tabs_after"] for e in reads)}
        md.append("\n**Agent reads (`ravel read --space automation`)**\n")
        md.append(f"{len(okr)}/{len(reads)} reads returned content; median {fmt(stats['reads']['median_ms'] and stats['reads']['median_ms'] / 1000, 1)} s. "
                  f"Reader peak PSS up to {stats['reads']['peak_mb_max']:.0f} MB; 10 s after each read: at most "
                  f"{stats['reads']['leftover_procs_max']} reader processes left and at most "
                  f"{stats['reads']['automation_tabs_after_max']} Automation Space tabs.\n")
        fails = [e for e in reads if not e.get("ok")]
        if fails:
            md.append("| Run min | URL | Status |")
            md.append("| ---: | --- | --- |")
            for e in fails[:20]:
                md.append(f"| {e['run_s'] / 60:.1f} | {e['url']} | {str(e.get('status', ''))[:80]} "
                          f"{str(e.get('stderr', '')).strip()[-80:]} |")

    # ---- churn, fuzz, crashes ----
    churn = [e for e in events if e["event"] == "churn"]
    if churn:
        agg = defaultdict(lambda: [0, 0])
        for e in churn:
            okv = e.get("ok", e.get("rc") == 0)
            agg[e["action"]][0] += 1
            agg[e["action"]][1] += 1 if okv else 0
        md.append("\n**Tab churn**\n")
        md.append("| Action | Count | Succeeded |")
        md.append("| --- | ---: | ---: |")
        for k, (n, s) in sorted(agg.items()):
            md.append(f"| {k} | {n} | {s} |")
        stats["churn"] = {k: {"count": n, "ok": s} for k, (n, s) in agg.items()}
    fuzz = [e for e in events if e["event"] == "fuzz"]
    if fuzz:
        bad = [e for e in fuzz if e["verdict"] != "ok"]
        stats["fuzz"] = {"calls": len(fuzz), "unexpected": len(bad)}
        md.append(f"\n**Fuzz-like calls:** {len(fuzz)} calls, {len(bad)} with an unexpected outcome.\n")
        if bad:
            md.append("| Run min | Case | Verdict | Response |")
            md.append("| ---: | --- | --- | --- |")
            for e in bad[:30]:
                md.append(f"| {e['run_s'] / 60:.1f} | {e['case']} | {e['verdict']} | {e['summary'][:90].replace('|', '/')} |")
    crash_kinds = ("shell_crash", "shell_hang", "palette_unresponsive", "freezer_unavailable",
                   "unloaded_tab_has_processes", "sampler_error", "stale_scopes_after_crash")
    problems = [e for e in events if e["event"] in crash_kinds]
    log_lines = [e for e in events if e["event"] == "log_crash_line"]
    stopped = [e for e in events if e["event"] == "shell_stopped"]
    stats["problems"] = {k: sum(1 for e in problems if e["event"] == k) for k in crash_kinds}
    stats["log_crash_lines"] = len(log_lines)
    stats["shell_stopped"] = stopped[-1] if stopped else None
    md.append("\n**Crashes, hangs and other problems**\n")
    md.append("| Kind | Count |")
    md.append("| --- | ---: |")
    for k in crash_kinds:
        md.append(f"| {k} | {stats['problems'][k]} |")
    md.append(f"| shell log lines that look like a crash | {len(log_lines)} |")
    pauses = [e for e in events if e["event"] == "memory_guard_pause"]
    waits = [e for e in events if e["event"] == "memory_guard_wait"]
    if pauses or waits:
        md.append(f"| memory guard: waits before opening a tab / pauses of wakes, reads and churn | "
                  f"{len(waits)} / {len(pauses)} |")
    stats["memory_guard"] = {"load_waits": len(waits), "soak_pauses": len(pauses)}
    if stopped:
        s = stopped[-1]
        md.append(f"\nAt the end the shell was {'running' if s['was_alive'] else 'NOT running'}; SIGTERM exit code "
                  f"{s['rc']}; tab scopes left behind: {s['stale_scopes']} ({s['stale_scope_procs']} processes, "
                  f"{s['stale_frozen']} frozen).\n")
    if log_lines:
        md.append("\nFirst crash-like log lines:\n")
        md.append("```")
        seen = set()
        for e in log_lines:
            line = e["line"][:200]
            if line not in seen:
                seen.add(line)
                md.append(f"{e['run_s'] / 60:6.1f} min  {line}")
            if len(seen) >= 15:
                break
        md.append("```")

    wins, act_rows = vm_sharing_section(md, stats, out, samples, tabs, events, t_start)

    (out / "report.md").write_text("\n".join(md) + "\n")
    (out / "stats.json").write_text(json.dumps(stats, indent=2, default=str))

    # ---- charts ----
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        print("matplotlib not available: no charts", file=sys.stderr)
        return 0
    charts = out / "charts"
    charts.mkdir(exist_ok=True)
    times = sorted({fnum(r["run_s"]) for r in tabs})
    per_t = defaultdict(lambda: defaultdict(float))
    cnt_t = defaultdict(lambda: defaultdict(int))
    for r in tabs:
        if r["kind"] == "agent":
            continue
        t = fnum(r["run_s"])
        per_t[t][r["state"]] += fnum(r["private_mb"])
        cnt_t[t][r["state"]] += 1
    xm = [t / 60 for t in times]

    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(11, 7.5), sharex=True, gridspec_kw={"height_ratios": [3, 2]})
    ys = [[per_t[t][st] for t in times] for st in STATES]
    ax1.stackplot(xm, ys, labels=[f"{s} tabs" for s in STATES], colors=[COLORS[s] for s in STATES], alpha=0.85)
    st_t = [fnum(s["run_s"]) / 60 for s in samples]
    ax1.plot(st_t, [fnum(s["total_pss_mb"]) for s in samples], color="#111827", lw=1.4, label="whole browser (PSS)")
    ax1.plot(st_t, [fnum(s["total_swap_mb"]) for s in samples], color="#7c3aed", lw=1.0, ls="--",
             label="whole browser, swapped to zram")
    ax1.set_ylabel("MB (tabs: private memory)")
    ax1.set_title("Tab memory by sleep state over time")
    ax1.grid(alpha=0.3)
    ys2 = [[cnt_t[t][st] for t in times] for st in STATES]
    ax2.stackplot(xm, ys2, colors=[COLORS[s] for s in STATES], alpha=0.85)
    ax2.set_ylabel("tabs")
    ax2.set_xlabel("run time (min)")
    ax2.grid(alpha=0.3)
    for ax in (ax1, ax2):
        shade(ax, wins, label=(ax is ax1), strip=True)
        ax.axvline(t_start / 60, color="#6b7280", lw=0.8, ls=":")
        if w0 and steady:
            ax.axvspan(w0 / 60, w1 / 60, color="#d1fae5", alpha=0.4, lw=0)
    ax1.legend(loc="upper left", fontsize=8, ncol=3)
    fig.tight_layout()
    fig.savefig(charts / "memory-by-state.png", dpi=110)
    plt.close(fig)

    # Per-tab private MB by state (each dot = one tab in one sample, soak phase).
    fig, ax = plt.subplots(figsize=(9, 5))
    import random as _r
    rnd = _r.Random(1)
    for i, st in enumerate(STATES):
        v = [x[0] for x in by_state.get(st, [])]
        if not v:
            continue
        if len(v) > 3000:
            v = rnd.sample(v, 3000)
        ax.scatter([i + rnd.uniform(-0.3, 0.3) for _ in v], v, s=5, alpha=0.35, color=COLORS[st])
        med = statistics.median(v)
        ax.plot([i - 0.38, i + 0.38], [med, med], color="#111827", lw=2)
        ax.text(i + 0.4, med, f"{med:.1f}", va="center", fontsize=8)
    ax.set_xticks(range(len(STATES)), STATES)
    ax.set_yscale("symlog", linthresh=1)
    ax.set_ylim(bottom=0)
    ax.set_ylabel("private MB per tab (log scale above 1 MB)")
    ax.set_title("Per-tab private memory by state (black bar = median)")
    ax.grid(alpha=0.3, axis="y")
    fig.tight_layout()
    fig.savefig(charts / "per-tab-by-state.png", dpi=110)
    plt.close(fig)

    # Leak watch: shell and helpers over time.
    fig, ax = plt.subplots(figsize=(11, 4.5))
    for name, label, color in (("shell_pss_mb", "shell (ravel-shell)", "#2563eb"),
                               ("network_pss_mb", "network helper", "#f59e0b"),
                               ("image_pss_mb", "image decoder", "#10b981"),
                               ("gpu_pss_mb", "GPU process", "#ef4444"),
                               ("media_pss_mb", "media helpers", "#f472b6"),
                               ("unscoped_renderer_pss_mb", "renderers outside tab scopes", "#8b5cf6")):
        v = [fnum(s[name]) for s in samples]
        if any(v):
            ax.plot(st_t, v, label=label, color=color, lw=1.2)
    ax.set_ylabel("PSS MB")
    ax.set_xlabel("run time (min)")
    shade(ax, wins)
    ax.set_title("Leak watch: browser processes that are not tabs")
    ax.legend(fontsize=8)
    ax.grid(alpha=0.3)
    fig.tight_layout()
    fig.savefig(charts / "leak-watch.png", dpi=110)
    plt.close(fig)

    if any(fnum(s.get("shell_fds")) for s in samples):
        fig, ax = plt.subplots(figsize=(11, 3.8))
        for name, label, color in (("shell_fds", "shell: all open files", "#111827"),
                                   ("shell_fd_pipe", "pipes", "#f59e0b"), ("shell_fd_socket", "sockets", "#2563eb"),
                                   ("shell_fd_deleted", "deleted/shm files", "#10b981"),
                                   ("shell_fd_pidfd", "pidfds", "#ef4444")):
            ax.plot(st_t, [fnum(s.get(name)) for s in samples], label=label, color=color, lw=1.1)
        lim = [fnum(s.get("shell_fd_limit")) for s in samples if s.get("shell_fd_limit")]
        ax.set_ylabel("open files")
        ax.set_xlabel("run time (min)")
        ax.set_title(f"Shell open files (soft limit in this run: {int(max(lim)) if lim else '?'}; desktop default 1024)")
        ax.axhline(1024, color="#ef4444", ls=":", lw=1)
        ax.legend(fontsize=8)
        ax.grid(alpha=0.3)
        fig.tight_layout()
        fig.savefig(charts / "shell-fds.png", dpi=110)
        plt.close(fig)

    # CPU and process count.
    fig, ax = plt.subplots(figsize=(11, 3.8))
    ax.plot(st_t, [fnum(s["cpu_pct"]) for s in samples], color="#111827", lw=1, label="browser CPU % (of one core)")
    ax.set_ylabel("CPU %")
    ax2 = ax.twinx()
    ax2.plot(st_t, [fnum(s["procs"]) for s in samples], color="#f59e0b", lw=1, label="processes")
    ax2.set_ylabel("processes")
    ax.set_xlabel("run time (min)")
    shade(ax, wins)
    ax.set_title("Browser CPU and process count")
    ax.grid(alpha=0.3)
    fig.legend(loc="upper right", fontsize=8)
    fig.tight_layout()
    fig.savefig(charts / "cpu-procs.png", dpi=110)
    plt.close(fig)

    if thaws:
        fig, ax = plt.subplots(figsize=(7, 3.5))
        ax.hist(thaws, bins=30, color="#06b6d4")
        ax.axvline(50, color="#ef4444", ls="--", lw=1, label="50 ms target")
        ax.set_xlabel("thaw time (ms): palette command sent → cgroup reports frozen 0")
        ax.set_ylabel("wakes")
        ax.legend(fontsize=8)
        fig.tight_layout()
        fig.savefig(charts / "thaw-latency.png", dpi=110)
        plt.close(fig)
    if wins:
        t0 = run_clock(samples)
        fig, (a1, a2, a3) = plt.subplots(3, 1, figsize=(11, 8), sharex=True)
        a1.plot(st_t, [fnum(s["load1"]) for s in samples], color="#111827", lw=1, label="VM load average (1 min)")
        if act_rows:
            at = [(fnum(r["t"]) - t0) / 60 for r in act_rows]
            a1.plot(at, [fnum(r["other_cpu_pct"]) / 100 for r in act_rows], color="#ef4444", lw=0.8,
                    label="CPUs used by everything but the soak")
        a1.set_ylabel("load / CPUs")
        a1.set_title("The soak next to other workers' cloud-tests (yellow)")
        a1.legend(fontsize=8, loc="upper right")
        a2.plot(st_t, [fnum(s["mem_available_mb"]) / 1024 for s in samples], color="#2563eb", lw=1, label="VM MemAvailable GB")
        a2.plot(st_t, [fnum(s["total_pss_mb"]) / 1024 for s in samples], color="#111827", lw=1, label="whole browser PSS GB")
        a2.set_ylabel("GB")
        if act_rows:
            b2 = a2.twinx()
            b2.plot(at, [fnum(r["psi_mem_some10"]) for r in act_rows], color="#f59e0b", lw=0.8, label="memory PSI some avg10 %")
            b2.plot(at, [fnum(r["psi_mem_full10"]) for r in act_rows], color="#b91c1c", lw=0.8, label="memory PSI full avg10 %")
            b2.set_ylabel("PSI %")
            b2.legend(fontsize=8, loc="lower right")
        a2.legend(fontsize=8, loc="upper right")
        a3.plot(st_t, [fnum(s["palette_rtt_ms"]) for s in samples], color="#6b7280", lw=0.8, label="shell answer time ms")
        wk = [e for e in events if e["event"] == "wake" and e.get("thaw_ms") is not None]
        a3.scatter([e["run_s"] / 60 for e in wk], [e["thaw_ms"] for e in wk], s=12, color="#06b6d4", label="thaw ms", zorder=3)
        rd = [e for e in events if e["event"] == "agent_read" and e.get("ok")]
        a3.scatter([e["run_s"] / 60 for e in rd], [e["ms"] for e in rd], s=10, color="#8b5cf6", marker="x", label="agent read ms", zorder=3)
        a3.set_yscale("log")
        a3.set_ylabel("ms (log)")
        a3.set_xlabel("run time (min)")
        a3.legend(fontsize=8, loc="upper right")
        for ax in (a1, a2, a3):
            shade(ax, wins, label=False)
            ax.grid(alpha=0.3)
        fig.tight_layout()
        fig.savefig(charts / "vm-sharing.png", dpi=110)
        plt.close(fig)
    print(f"report: {out / 'report.md'}; charts in {charts}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
