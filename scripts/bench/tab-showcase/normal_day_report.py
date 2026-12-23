#!/usr/bin/env python3
"""RAV-63 normal day: tables, a chart and the raw files, from what normal-day.sh left in its cache folder.

  normal_day_report.py --cache ~/.cache/ravel/nday/2026-12-22 --out docs/investigations/rav-63-tab-showcase/2026-12-22-normal-day

Writes results.md, summary.json, memory-over-time.{png,svg} and raw/<browser>/. The README is written by hand.
Browser logs and page screenshots stay behind: they show this PC's address and town.
"""

from __future__ import annotations

import argparse
import csv
import json
import shutil
from pathlib import Path

NAMES = {"ravel": "Ravel", "helium": "Helium"}
COLOURS = {"ravel": "#2a78d6", "helium": "#eb6834"}
RAW = ["results.json", "run_info.json", "events.jsonl", "samples.csv", "machine.csv", "opened.csv"]
WINDOWS = [("background", "Reading an article, nothing else happening (the everyday number)"),
           ("video", "Watching the video"),
           ("saver", "As the first row, after the 30 quiet tabs were put to sleep by hand (Helium only)")]


def rows(p: Path) -> list[dict]:
    try:
        with open(p, newline="") as f:
            return list(csv.DictReader(f))
    except OSError:
        return []


def num(x) -> float | None:
    try:
        return float(x)
    except (TypeError, ValueError):
        return None


def gb(mb) -> str:
    return "–" if mb is None else f"{mb / 1024:.2f} GB"


def once(w: dict | None) -> float | None:
    """The window's average, plus what counting shared file pages in full added in the one look taken right after
    it. (That look's own total isn't comparable with the average: memory moves on in the meantime.)"""
    c = (w or {}).get("counted_once")
    return w["memory_mb"] + c["alone_mb"] - c["pss_plus_swap_mb"] if c else None


def tabs(t: dict) -> str:
    q = ", ".join(f"{n} {k}" for k, n in t.get("quiet", {}).items())
    b = ", ".join(f"{k} {v}" for k, v in t.get("busy", {}).items())
    return f"quiet: {q}; busy: {b}"


def load(cache: Path) -> dict:
    out = {}
    for b in NAMES:
        f = cache / b / "results.json"
        if f.exists():
            r = json.loads(f.read_text())
            s = rows(cache / b / "samples.csv")
            for x in s:
                x["t"], x["total"] = num(x["run_s"]) / 60, (num(x["pss_mb"]) or 0) + (num(x["swap_pss_mb"]) or 0)
            use = [x for x in s if x["phase"] == "use"]
            mach = rows(cache / b / "machine.csv")
            quiet_cpu = {w: [num(m["other_cpu_pct"]) for m in mach if m["phase"] == w] for w, _ in WINDOWS}
            out[b] = {"r": r, "samples": s,
                      "peak": max((x["total"] for x in s), default=None),
                      "use_avg": sum(x["total"] for x in use) / len(use) if use else None,
                      "use_cpu": (lambda v: sum(v) / len(v) if v else None)([c for x in use if (c := num(x["cpu_pct"])) is not None]),
                      "other": {w: (round(sum(v) / len(v)), round(max(v))) for w, v in quiet_cpu.items() if v},
                      "low": min((num(m["mem_available_mb"]) for m in mach), default=None)}
    return out


def markdown(d: dict) -> str:
    bs = list(d)
    o = ["# Normal day: full tables", "", "Made by `scripts/bench/tab-showcase/normal_day_report.py`. Memory is PSS plus swapped-out "
         "memory over all of a browser's processes. GB is 1024³ bytes. CPU is in percent of one core.", ""]
    head = "| | " + " | ".join(NAMES[b] for b in bs) + " |"
    line = "| --- |" + " --- |" * len(bs)

    def row(name, f):
        o.append(f"| {name} | " + " | ".join(f(d[b]) for b in bs) + " |")

    o += ["## Memory and CPU", "", head, line]
    for w, label in WINDOWS:
        def cell(x, k=w):
            v = x["r"].get("windows", {}).get(k)
            return "–" if not v else (f"**{gb(v['memory_mb'])}** ({gb(v['pss_mb'])} in RAM + {gb(v['swap_pss_mb'])} swapped), "
                                      f"CPU **{v['cpu_pct']:.2f}%**, {v['procs']} processes")
        row(label, cell)
    row("During the ordinary use, average", lambda x: f"{gb(x['use_avg'])}, CPU {x['use_cpu']:.1f}%" if x["use_avg"] else "–")
    row("Highest reading (one every 30 s)", lambda x: gb(x["peak"]))
    o += ["", "## The same memory, counted as if no other program shared it", "",
          "PSS splits shared pages with every process that maps them. The owner's own Ravel and RunicOS's own Helium come from the same "
          "packages, so they lower the test browser's PSS. Here each file page counts once and in full.", "", head, line]
    for w, label in WINDOWS:
        row(label, lambda x, k=w: gb(once(x["r"].get("windows", {}).get(k))))
    o += ["", "## Which tabs slept", "", head, line]
    for w, label in WINDOWS:
        row(label, lambda x, k=w: tabs(v["tabs"]) if (v := x["r"].get("windows", {}).get(k)) else "–")
    o += ["", "## Where the background CPU went", "", head, line]
    row("CPU seconds by process", lambda x: ", ".join(f"{k} {v}" for k, v in (x["r"].get("windows", {}).get("background") or {})
                                                      .get("cpu_s_by_process", {}).items()) or "–")
    o += ["", "## Can the runs be trusted", "", head, line]
    row("Finished", lambda x: "yes" if x["r"].get("ok") else f"NO: {x['r'].get('error')}")
    row("Minutes", lambda x: str(x["r"].get("duration_min")))
    row("Video played and paused, per round", lambda x: f"{sum(x['r'].get('use', {}).get('video_rounds_ok', []))} of "
                                                        f"{len(x['r'].get('use', {}).get('video_rounds_ok', []))}")
    row("Video playing during its window", lambda x: str(x["r"].get("video_playing_in_window") and x["r"].get("video_playing_after_window")))
    row("Video paused in the background window", lambda x: str(x["r"].get("video_paused_for_background")))
    row("Scrolls, clicks and keys that failed", lambda x: f"{x['r'].get('use', {}).get('actions_failed')} of {x['r'].get('use', {}).get('actions')}")
    row("Cut off from the owner's session", lambda x: ", ".join(f"{i['when']}: {'yes' if not i['problems'] else 'NO'}"
                                                               for i in x["r"].get("isolation", [])))
    row("Other programs' CPU, average (highest 10 s), background window", lambda x: "{}% ({}%)".format(*x["other"]["background"])
        if "background" in x["other"] else "–")
    row("Least memory available on the PC", lambda x: gb(x["low"]))
    row("Version", lambda x: x["r"].get("version", ""))
    row("Harness", lambda x: x["r"]["run_info"]["harness_commit"] + ("-dirty" if x["r"]["run_info"]["harness_dirty"] else ""))
    o += ["", "## The pages, as each browser named them", "", "A page can have its normal title and still show a wall. The README "
          "says which pages differed on the screenshots.", "", "| # | Page | " + " | ".join(NAMES[b] for b in bs) + " |",
          "| --- | --- |" + " --- |" * len(bs)]
    opened = {b: {r["n"]: r for r in d[b]["opened"]} for b in bs}
    for n in opened[bs[0]] if bs else []:
        o.append(f"| {n} | {opened[bs[0]][n]['name']} | " + " | ".join(
            ("BLANK " if opened[b].get(n, {}).get("blank") == "1" else "") + opened[b].get(n, {}).get("title", "–").replace("|", "/")[:70]
            for b in bs) + " |")
    return "\n".join(o) + "\n"


def chart(d: dict, out: Path) -> None:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    fig, ax = plt.subplots(figsize=(10, 4.8))
    for b, x in d.items():
        t, y = [s["t"] for s in x["samples"]], [s["total"] / 1024 for s in x["samples"]]
        ax.plot(t, y, color=COLOURS[b], lw=2, label=NAMES[b])
        if t:
            ax.annotate(f" {NAMES[b]}", (t[-1], y[-1]), color="#222", va="center")
    marks = next(iter(d.values()))["samples"]
    for ph, name in (("open", "opening"), ("use", "ordinary use"), ("video", "video"), ("background", "background")):
        ts = [s["t"] for s in marks if s["phase"] == ph]
        if ts:
            ax.axvline(ts[0], color="#ccc", lw=0.8, zorder=0)
            ax.text(ts[0] + 0.2, ax.get_ylim()[1] * 0.99, name, fontsize=8, color="#666", va="top", rotation=90 if ph != "use" else 0)
    ax.set(xlabel="minutes", ylabel="GB, with swapped-out memory", title="Memory during a normal hour: 4 tabs in use, 30 left alone")
    ax.set_ylim(bottom=0)
    ax.spines[["top", "right"]].set_visible(False)
    ax.legend(frameon=False, loc="lower right")
    fig.tight_layout()
    for e in ("png", "svg"):
        fig.savefig(out / f"memory-over-time.{e}", dpi=130)


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cache", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True)
    a = p.parse_args()
    d = load(a.cache)
    if not d:
        raise SystemExit(f"no results in {a.cache}")
    a.out.mkdir(parents=True, exist_ok=True)
    for b in d:
        d[b]["opened"] = rows(a.cache / b / "opened.csv")
        (a.out / "raw" / b).mkdir(parents=True, exist_ok=True)
        for f in RAW:
            if (a.cache / b / f).exists():
                shutil.copy(a.cache / b / f, a.out / "raw" / b / f)
    (a.out / "results.md").write_text(markdown(d))
    (a.out / "summary.json").write_text(json.dumps(
        {b: {k: x[k] for k in ("peak", "use_avg", "use_cpu", "other", "low")} | {"windows": x["r"].get("windows"), "ok": x["r"].get("ok")}
         for b, x in d.items()}, indent=1))
    chart(d, a.out)
    print(a.out / "results.md")


if __name__ == "__main__":
    main()
