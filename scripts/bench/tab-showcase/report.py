#!/usr/bin/env python3
"""RAV-63 tab showcase: tables, charts, contact sheets and the hero image from fetched results.

Reads ``<cache>/<browser>/`` (results.json, samples.csv, opened.csv, wakes.csv, shots/) for every
browser that ran, and writes into ``--out``:

  results.md             the numbers: memory, idle CPU, sleeping tabs, wake times, kept-your-place
  summary.json           the same, machine-readable
  memory-over-time.png/.svg, memory-final.png/.svg
  hero.png               Ravel's window with every tab asleep, and the memory readout
  render-<browser>.jpg   contact sheet of every site as it looked after opening
  asleep-<browser>.jpg   each browser's screen at the end of the idle window
  raw/<browser>/         the small result files (CSV, JSON), for anyone who wants to recompute

Needs matplotlib, numpy and Pillow (run.sh runs it with the pinned nixpkgs' Python).
"""

from __future__ import annotations

import argparse
import collections
import csv
import json
import shutil
import statistics
import subprocess
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from PIL import Image, ImageDraw, ImageFont

ORDER = ["ravel", "ravel-aggressive", "chromium", "firefox", "helium", "zen"]
NAMES = {"ravel": "Ravel (default sleep)", "ravel-aggressive": "Ravel (most aggressive sleep)",
         "chromium": "Chromium (Memory Saver: Maximum)", "firefox": "Firefox (tab unloading on)",
         "helium": "Helium (Memory Saver: Maximum)", "zen": "Zen (tab unloading on)"}
SHORT = {"ravel": "Ravel", "ravel-aggressive": "Ravel, aggressive", "chromium": "Chromium", "firefox": "Firefox",
         "helium": "Helium", "zen": "Zen"}
# Categorical slots in fixed order (validated reference palette, light surface): blue, orange, aqua, yellow.
COLOR = {"ravel": "#257de0", "chromium": "#f47230", "firefox": "#00b894", "ravel-aggressive": "#f2a600",
         # The PC run (Helium, Zen) is charted on its own: Chromium's and Firefox's slots by engine family.
         "helium": "#f47230", "zen": "#00b894"}
TEXT, TEXT2, GRID = "#191919", "#666666", "#e6e6e6"


def read_csv(p: Path) -> list[dict]:
    if not p.exists():
        return []
    with open(p, newline="") as f:
        return list(csv.DictReader(f))


def fnum(x, default=None):
    try:
        return float(x)
    except (TypeError, ValueError):
        return default


def load(cache: Path) -> dict[str, dict]:
    out = {}
    for b in ORDER:
        d = cache / b
        if not (d / "results.json").exists():
            continue
        out[b] = {"dir": d, "results": json.loads((d / "results.json").read_text()),
                  "samples": read_csv(d / "samples.csv"), "opened": read_csv(d / "opened.csv"),
                  "wakes": read_csv(d / "wakes.csv")}
    return out


def style(ax) -> None:
    for s in ("top", "right"):
        ax.spines[s].set_visible(False)
    for s in ("left", "bottom"):
        ax.spines[s].set_color("#bbbbbb")
    ax.tick_params(colors=TEXT2, labelsize=10)
    ax.grid(axis="y", color=GRID, linewidth=0.8)
    ax.set_axisbelow(True)


def chart_over_time(data: dict, out: Path, n, skip: frozenset = frozenset()) -> None:
    fig, ax = plt.subplots(figsize=(10, 5.6), dpi=150)
    style(ax)
    ends = []
    for b, d in data.items():
        xs, ys = [], []
        for r in d["samples"]:
            if r.get("phase") in ("wake", "done"):
                continue  # the line ends with the idle time; waking reloads tabs on purpose
            t, v = fnum(r["run_s"]), fnum(r["pss_mb"])
            if t is None or v is None:
                continue
            xs.append(t / 60)
            ys.append(v / 1024)
        if not xs:
            continue
        ax.plot(xs, ys, color="#bbbbbb" if b in skip else COLOR[b], linewidth=2, solid_capstyle="round",
                linestyle="--" if b in skip else "-")
        ends.append([ys[-1], xs[-1], b])
    # Direct labels at the line ends, nudged apart so they never collide.
    ends.sort()
    top = max((e[0] for e in ends), default=1)
    gap = top * 0.06
    for i in range(1, len(ends)):
        if ends[i][0] - ends[i - 1][0] < gap:
            ends[i][0] = ends[i - 1][0] + gap
    for y, x, b in ends:
        ax.annotate(f"{SHORT[b]}" + (" (not comparable)" if b in skip else ""), xy=(x, y), xytext=(8, 0), textcoords="offset points", va="center",
                    fontsize=10, color=TEXT)
        ax.plot([x], [y], marker="o", markersize=5, color="#bbbbbb" if b in skip else COLOR[b])
    ax.set_xlabel("minutes since the browser started", color=TEXT2)
    ax.set_ylabel("memory, all processes (PSS, GB)", color=TEXT2)
    ax.set_ylim(bottom=0)
    ax.set_title(f"Memory with {n} sites open, over time", loc="left", color=TEXT, fontsize=14, pad=14)
    ax.margins(x=0.02)
    fig.subplots_adjust(right=0.82)
    for ext in ("png", "svg"):
        fig.savefig(out / f"memory-over-time.{ext}", bbox_inches="tight")
    plt.close(fig)


def chart_final(data: dict, out: Path, n, skip: frozenset = frozenset()) -> None:
    rows = [(b, d["results"].get("final", {})) for b, d in data.items() if d["results"].get("final")]
    if not rows:
        return
    fig, ax = plt.subplots(figsize=(10, 0.9 + 0.75 * len(rows)), dpi=150)
    style(ax)
    ax.grid(axis="x", color=GRID, linewidth=0.8)
    ax.grid(axis="y", visible=False)
    labels = [NAMES[b] + ("\n(not comparable)" if b in skip else "") for b, _ in rows][::-1]
    vals = [f["pss_mb"] / 1024 for _, f in rows][::-1]
    cols = ["#cccccc" if b in skip else COLOR[b] for b, _ in rows][::-1]
    bars = ax.barh(labels, vals, color=cols, height=0.55)
    for bar, (_b, f) in zip(bars, rows[::-1]):
        ax.annotate(f"{f['pss_mb'] / 1024:.2f} GB", xy=(bar.get_width(), bar.get_y() + bar.get_height() / 2),
                    xytext=(6, 0), textcoords="offset points", va="center", fontsize=10, color=TEXT)
    ax.set_xlabel("memory after the idle time, all processes (PSS, GB)", color=TEXT2)
    ax.set_title(f"Final memory with {n} sites open", loc="left", color=TEXT, fontsize=14, pad=12)
    ax.set_xlim(0, max(vals) * 1.18 if vals else 1)
    for ext in ("png", "svg"):
        fig.savefig(out / f"memory-final.{ext}", bbox_inches="tight")
    plt.close(fig)


def contact_sheet(d: dict, b: str, out: Path) -> None:
    shots = sorted((d["dir"] / "shots").glob("open-*.png"))
    if not shots:
        return
    cols, tw = 10, 240
    ims = [Image.open(p).convert("RGB") for p in shots]
    th = round(tw * ims[0].height / ims[0].width)
    rows = (len(ims) + cols - 1) // cols
    sheet = Image.new("RGB", (cols * (tw + 6) + 6, rows * (th + 24) + 6), "white")
    draw = ImageDraw.Draw(sheet)
    font = ImageFont.load_default()
    names = {int(r["n"]): r for r in d["opened"]}
    for i, im in enumerate(ims):
        x, y = 6 + (i % cols) * (tw + 6), 6 + (i // cols) * (th + 24)
        sheet.paste(im.resize((tw, th)), (x, y))
        r = names.get(i + 1, {})
        draw.text((x, y + th + 4), f"{i + 1}. {r.get('name', '')}"[:38], fill=(40, 40, 40), font=font)
    sheet.save(out / f"render-{b}.jpg", quality=80, optimize=True)


def font(size, bold=True):
    # fontconfig first: NixOS keeps DejaVu in the Nix store, not in a fixed directory.
    try:
        path = subprocess.run(["fc-match", "-f", "%{file}", "DejaVu Sans:bold" if bold else "DejaVu Sans"],
                              capture_output=True, text=True, timeout=10).stdout.strip()
        if path:
            return ImageFont.truetype(path, size)
    except (OSError, subprocess.SubprocessError):
        pass
    names = ("DejaVuSans-Bold.ttf", "DejaVuSans.ttf")[0 if bold else 1:]
    for d in ("/run/current-system/sw/share/X11/fonts/", "/usr/share/fonts/truetype/dejavu/", ""):
        for n in names:
            try:
                return ImageFont.truetype(d + n, size)
            except OSError:
                continue
    return ImageFont.load_default(size=size)


def hero(data: dict, out: Path, skip: frozenset = frozenset()) -> None:
    """Ravel's sidebar as the screen showed it with every tab asleep, beside a memory readout."""
    b = "ravel" if "ravel" in data else next((x for x in data if x.startswith("ravel")), None)
    if not b or not (data[b]["dir"] / "shots" / "asleep.png").exists():
        return
    res = data[b]["results"]
    shot = Image.open(data[b]["dir"] / "shots" / "asleep.png").convert("RGB")
    box = res.get("content_box")  # [x0, y0, x1, y1] of the page area; the sidebar is left of it
    side_w = int(box[0]) - 4 if box and int(box[0]) > 100 else shot.width // 4  # no page pixels
    side = shot.crop((0, 0, side_w, shot.height))
    f = res.get("final", {})
    W, H = 1280, shot.height
    img = Image.new("RGB", (W, H), "#101418")
    img.paste(side, (0, 0))

    draw = ImageDraw.Draw(img)
    x = side_w + 64
    tabs = f.get("tabs", 0)
    asleep = f.get("frozen", 0) + f.get("unloaded", 0)
    draw.text((x, 56), "Ravel, the Linux browser", fill="#5c6b7a", font=font(24, bold=False))
    # Tabs the run put in but never loaded (sites the memory guard skipped) must not count as "open".
    never = max(0, tabs - 1 - sum(1 for o in data[b]["opened"] if o.get("tab")))
    if never:
        loaded = sum(1 for o in data[b]["opened"] if o.get("tab") and o.get("category") != "probe")
        draw.text((x, 120), f"{loaded} sites loaded", fill="#ffffff", font=font(64))
        draw.text((x, 200), f"{asleep} of {tabs} tabs asleep; {never} never loaded", fill="#9fb0c3",
                  font=font(34, bold=False))
    else:
        draw.text((x, 120), f"{tabs} tabs open", fill="#ffffff", font=font(64))
        draw.text((x, 200), f"{asleep} of them asleep", fill="#9fb0c3", font=font(34, bold=False))
    draw.text((x, 300), f"{f.get('pss_mb', 0) / 1024:.2f} GB", fill="#257de0", font=font(96))
    swap = f.get("swap_pss_mb", 0) / 1024
    draw.text((x, 410), "memory, every Ravel process (PSS)" + (f", plus {swap:.2f} GB swapped out" if swap >= 0.05 else ""),
              fill="#cfd8e3", font=font(28 if swap < 0.05 else 24, bold=False))
    draw.text((x, 480), f"{f.get('idle_cpu_pct', 0):.2f}% CPU", fill="#ffffff", font=font(44))
    draw.text((x, 534), "while idle, % of one core", fill="#cfd8e3", font=font(28, bold=False))
    def other(o):
        fo = data[o]["results"]["final"]
        sw = fo.get("swap_pss_mb", 0) / 1024
        return f"{SHORT[o]} {fo['pss_mb'] / 1024:.1f} GB" + (f" (+{sw:.1f} swapped)" if sw >= 0.05 else "")
    others = [other(o) for o in ("chromium", "firefox", "helium", "zen")
              if o not in skip
              if o in data and data[o]["results"].get("final")]
    if others:
        draw.text((x, 640), "Same sites, same steps:", fill="#9fb0c3", font=font(26, bold=False))
        draw.text((x, 676), "   ·   ".join(others), fill="#9fb0c3", font=font(30))
    draw.text((x, H - 40), f"Measured {res.get('started', '')[:10]} on " + ("Erik's PC (real hardware)" if "PC" in res.get("where", "") else "a 16-core cloud machine") + "; see results.md",
              fill="#5c6b7a", font=font(18, bold=False))
    img.save(out / "hero.png", optimize=True)


# Each browser's tab-sleeping setting, as the summary card states it.
SETTING = {"ravel": "defaults: freeze after 2 min, unload after 30 min",
           "ravel-aggressive": "most aggressive: freeze after 30 s, unload after 15 min",
           "chromium": "Memory Saver Maximum: discard after 2 h unused",
           "firefox": "tab unloading on (unloads only when memory runs low)",
           "helium": "Memory Saver Maximum: discard after 2 h unused",
           "zen": "tab unloading on (unloads only when memory runs low)"}


def summary_card(groups: list[tuple[str, dict, dict]], out: Path, bg_min) -> None:
    """One screenshot-friendly image: every browser's numbers side by side, one block per machine.

    Each group is (title, summary, flags): a flagged browser is greyed out with the flag's text, for a
    result that must not be compared (for example a content blocker that was on).
    """
    cols = [("Sites open", 140), ("Peak memory", 270), (f"Memory after {bg_min} min idle", 300),
            ("Background CPU", 190), ("Wake (median)", 180), ("Back where left", 230)]
    name_w, pad, row_h = 470, 40, 74
    W = pad * 2 + name_w + sum(w for _, w in cols)
    rows = sum(len(s) for _, s, _f in groups)
    H = 150 + len(groups) * 110 + rows * row_h + 110
    img = Image.new("RGB", (W, H), "white")
    d = ImageDraw.Draw(img)
    d.text((pad, 36), "100 real sites open, then left alone: memory, CPU and waking", fill=TEXT, font=font(34))
    d.text((pad, 86), "Lower is better for memory, CPU and wake time. Memory is PSS summed over every browser process; "
           "\"+ swapped\" is memory the kernel moved to zram, which still exists.", fill=TEXT2, font=font(17, bold=False))
    y = 140
    gb = lambda v: "–" if v is None else f"{v:.2f} GB"
    for title, s, flags in groups:
        d.text((pad, y), title, fill=TEXT, font=font(24))
        y += 44
        x = pad + name_w
        for c, w in cols:
            d.text((x, y), c, fill=TEXT2, font=font(16))
            x += w
        y += 30
        d.line((pad, y, W - pad, y), fill=GRID, width=2)
        for b in [b for b in ORDER if b in s]:
            r = s[b]
            flag = flags.get(b)
            ink = "#9a9a9a" if flag else TEXT
            d.rectangle((pad, y + 16, pad + 12, y + 46), fill="#cccccc" if flag else COLOR.get(b, "#999999"))
            d.text((pad + 24, y + 12), NAMES[b].split(" (")[0] + ("" if r.get("ok") else "  (run incomplete)"),
                   fill=ink, font=font(21))
            d.text((pad + 24, y + 42), f"NOT COMPARABLE: {flag}" if flag else SETTING.get(b, ""),
                   fill="#b3261e" if flag else TEXT2, font=font(15, bold=bool(flag)))
            wk = r.get("wakes") or 0
            back = (f"{r['kept_true']} of {wk}" + (f" ({r['kept_unknown']} can't tell)" if r["kept_unknown"] else "")
                    if wk else "not measured")
            cpu = r.get("idle_cpu_pct")
            wake = r.get("wake_first_content_median_ms")
            peak = gb(r.get("peak_pss_gb"))
            if r.get("peak_total_gb") and r["peak_total_gb"] - (r.get("peak_pss_gb") or 0) >= 0.05:
                peak += f" ({r['peak_total_gb']:.1f} w/ swap)"
            cells = [f"{r.get('sites_opened', 0)} of 100", peak,
                     f"{gb(r.get('pss_gb'))} + {gb(r.get('swap_pss_gb'))} swapped" if r.get("pss_gb") is not None else "–",
                     "–" if cpu is None else f"{cpu:.3f}%", "not measured" if wake is None else f"{wake:,.0f} ms", back]
            x = pad + name_w
            for (c, w), v in zip(cols, cells):
                d.text((x, y + 24), v, fill=ink, font=font(19, bold=False))
                if c.startswith("Wake") and r.get("wake_states"):
                    d.text((x, y + 48), r["wake_states"], fill=TEXT2, font=font(13, bold=False))
                x += w
            y += row_h
            d.line((pad, y, W - pad, y), fill=GRID, width=1)
        y += 36
    d.text((pad, H - 80), "Background CPU: % of one core over the last 5 idle minutes. Wake: switch to the first painted frame "
           "of a sleeping tab. Back where left: scroll, video time and typed text checked after waking.",
           fill=TEXT2, font=font(15, bold=False))
    d.text((pad, H - 52), "Every browser drew with software rendering in its own virtual display. Full method and tables: "
           "results.md and the README beside this image.", fill=TEXT2, font=font(15, bold=False))
    img.save(out / "summary.png", optimize=True)


def fmt(x, nd=0, unit=""):
    v = fnum(x)
    if v is None:
        return "–"
    return f"{v:,.{nd}f}{unit}"


def median(vals):
    vals = [v for v in vals if v is not None]
    return statistics.median(vals) if vals else None


def summarise(data: dict) -> dict:
    s = {}
    for b, d in data.items():
        r = d["results"]
        f = r.get("final", {})
        wakes = d["wakes"]
        fc = [fnum(w.get("first_content_ms")) for w in wakes]
        st = [fnum(w.get("settled_ms")) for w in wakes]
        kept = [w.get("kept") for w in wakes]
        opened = d["opened"]
        s[b] = {
            "version": r.get("version", ""), "ok": r.get("ok"), "error": r.get("error"),
            "started": r.get("started"), "ended": r.get("ended"),
            "pss_gb": round(f.get("pss_mb", 0) / 1024, 3) if f else None,
            "swap_pss_gb": round(f.get("swap_pss_mb", 0) / 1024, 3) if f else None,
            "peak_pss_gb": round(max((fnum(x["pss_mb"], 0) for x in d["samples"]), default=0) / 1024, 3),
            # The same peak with swapped-out memory added: freed RAM that went to zram still exists.
            "peak_total_gb": round(max((fnum(x["pss_mb"], 0) + fnum(x["swap_pss_mb"], 0) for x in d["samples"]),
                                       default=0) / 1024, 3),
            "idle_cpu_pct": f.get("idle_cpu_pct"), "idle_cpu_seconds": f.get("idle_cpu_seconds"),
            "tabs": f.get("tabs"), "awake": f.get("awake"), "frozen": f.get("frozen"), "unloaded": f.get("unloaded"),
            "procs": f.get("procs"),
            "wake_first_content_median_ms": median(fc), "wake_first_content_max_ms": max([v for v in fc if v is not None], default=None),
            "wake_settled_median_ms": median(st),
            # What the woken tabs were before the switch: an awake tab only repaints, an unloaded one reloads.
            "wake_states": ", ".join(f"{n} {k if k != '?' else 'unknown'}" for k, n in sorted(
                collections.Counter(w.get("state_before") or "?" for w in wakes).items(), key=lambda kv: -kv[1])),
            "wakes": len(wakes), "kept_true": sum(k == "True" for k in kept), "kept_false": sum(k == "False" for k in kept),
            "kept_unknown": sum(k not in ("True", "False") for k in kept),
            "sites_opened": len([o for o in opened if o.get("category") != "probe"]),
            "sites_blank": len([o for o in opened if o.get("category") != "probe" and o.get("blank") == "1"]),
        }
    return s


def results_md(data: dict, s: dict, args) -> str:
    bs = [b for b in ORDER if b in s]
    L = []
    L.append("# RAV-63 tab showcase: results" + (f", {args.where}" if args.where else "") + "\n")
    L.append("Generated by `scripts/bench/tab-showcase/report.py` from the runs' raw files in `raw/`.\n")
    L.append(f"Scenario: {args.sites_count} sites from `{Path(args.sites).name}` plus 1 local probe page and the home tab, "
             f"opened in the same order in every browser (each shown {args.dwell} s); 10 tabs used; then "
             f"{args.background_min} min left alone, the last {args.idle_min} min of it the idle-CPU window.\n")
    for fl in args.flag:
        b, _, why = fl.partition("=")
        L.append(f"> **{NAMES.get(b, b)} is not comparable:** {why}. Its numbers are kept below only as a record.\n")
    L.append("## Totals after the idle time\n")
    L.append("| | " + " | ".join(NAMES[b] for b in bs) + " |")
    L.append("| --- | " + " | ".join("---" for _ in bs) + " |")
    rows = [
        ("Memory, PSS (GB)", lambda x: fmt(x["pss_gb"], 2)),
        ("Swapped out, SwapPss (GB)", lambda x: fmt(x["swap_pss_gb"], 2)),
        ("Peak memory, PSS (GB)", lambda x: fmt(x["peak_pss_gb"], 2)),
        ("Peak memory, PSS + swapped out (GB)", lambda x: fmt(x.get("peak_total_gb"), 2)),
        (f"Background CPU, {args.idle_min} min idle (% of one core)", lambda x: fmt(x["idle_cpu_pct"], 3, "%")),
        ("CPU time used in that window (s)", lambda x: fmt(x["idle_cpu_seconds"], 2)),
        ("Tabs: awake / frozen / unloaded", lambda x: f"{x['awake']} / {x['frozen']} / {x['unloaded']}"),
        ("Processes", lambda x: fmt(x["procs"])),
        ("Wake, switch to first paint, median (ms)", lambda x: fmt(x["wake_first_content_median_ms"], 0)),
        ("Wake, slowest of 10 (ms)", lambda x: fmt(x["wake_first_content_max_ms"], 0)),
        ("Wake, until the page settles, median (ms)", lambda x: fmt(x["wake_settled_median_ms"], 0)),
        ("Woken tabs back where they were left (yes / no / can't tell)",
         lambda x: f"{x['kept_true']} / {x['kept_false']} / {x['kept_unknown']}"),
        ("Sites blank after opening (of those opened)", lambda x: f"{x['sites_blank']} of {x['sites_opened']}"),
        ("Version", lambda x: x["version"]),
    ]
    for name, fn in rows:
        L.append(f"| {name} | " + " | ".join(str(fn(s[b])) for b in bs) + " |")
    L.append("")
    L.append("![Memory over time](memory-over-time.png)\n")
    L.append("![Final memory](memory-final.png)\n")
    L.append("## The 10 woken tabs\n")
    for b in bs:
        L.append(f"### {NAMES[b]}\n")
        L.append("| Tab | Action | State before | Action worked | First paint (ms) | Settled (ms) | Same view | "
                 "Scroll kept | Video time kept | Typed text kept | Back where left |")
        L.append("| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |")
        for w in data[b]["wakes"]:
            yn = {"True": "yes", "False": "**no**"}
            kept = yn.get(w.get("kept"), "can't tell")
            parts = [yn.get(w.get(k), "–") for k in ("kept_scroll", "kept_video", "kept_type")]
            L.append(f"| {w['key']} | {w['action']} | {w['state_before']} | {w['action_ok']} | "
                     f"{fmt(w.get('first_content_ms'))} | {fmt(w.get('settled_ms'))} | {fmt(w.get('same_view'), 2)} | "
                     + " | ".join(parts) + f" | {kept} |")
        L.append("")
    L.append("## Where the idle CPU went\n")
    L.append(f"CPU seconds in the {args.idle_min}-minute idle window, by process name (processes alive at both ends).\n")
    for b in bs:
        bp = data[b]["results"].get("final", {}).get("idle_cpu_s_by_process") or {}
        items = ", ".join(f"{k} {v:.2f} s" for k, v in list(bp.items())[:8])
        L.append(f"- **{NAMES[b]}**: " + (items or "not recorded"))
    L.append("")
    L.append("## Sites that showed a blank page after opening\n")
    for b in bs:
        blank = [o["name"] for o in data[b]["opened"] if o.get("blank") == "1" and o.get("category") != "probe"]
        L.append(f"- **{NAMES[b]}** ({len(blank)}): " + (", ".join(blank) if blank else "none"))
    L.append("")
    L.append("Blank means the page area was one flat colour after the dwell time; it says nothing about pages "
             "that drew something wrong. See the contact sheets `render-<browser>.jpg` for every site.\n")
    return "\n".join(L)


def main() -> int:
    p = argparse.ArgumentParser()
    p.add_argument("--cache", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--sites", required=True)
    p.add_argument("--background-min", default="130")
    p.add_argument("--idle-min", default="5")
    p.add_argument("--dwell", default="8")
    p.add_argument("--ravel-rev", default="", help="the Ravel commit measured, for the version line")
    p.add_argument("--where", default="", help="the machine, shown in titles (e.g. a local PC run)")
    p.add_argument("--pc-summary", type=Path, help="summary.json of a run on real hardware, added to summary.png")
    p.add_argument("--flag", action="append", default=[], metavar="BROWSER=WHY",
                   help="grey out a cloud result in summary.png as not comparable, with the reason")
    p.add_argument("--pc-flag", action="append", default=[], metavar="BROWSER=WHY",
                   help="the same for a --pc-summary result")
    a = p.parse_args()
    a.sites_count = sum(1 for line in Path(a.sites).read_text().splitlines() if line.strip() and not line.startswith("#"))
    data = load(a.cache)
    if not data:
        print("report: no results in", a.cache)
        return 1
    if any(d["results"].get("args", {}).get("limit") not in (None, "0") for d in data.values()):
        lim = {d["results"]["args"]["limit"] for d in data.values()}
        a.sites_count = f"first {','.join(sorted(lim))}"
    a.out.mkdir(parents=True, exist_ok=True)
    for b, d in data.items():
        raw = a.out / "raw" / b
        raw.mkdir(parents=True, exist_ok=True)
        for n in ("results.json", "samples.csv", "opened.csv", "wakes.csv", "events.jsonl", "beacons.jsonl"):
            if (d["dir"] / n).exists():
                shutil.copy2(d["dir"] / n, raw / n)
        contact_sheet(d, b, a.out)
        asleep = d["dir"] / "shots" / "asleep.png"
        if asleep.exists():
            Image.open(asleep).convert("RGB").save(a.out / f"asleep-{b}.jpg", quality=85, optimize=True)
    counts = [sum(1 for o in d["opened"] if o.get("category") != "probe") for d in data.values()]
    n_open = (f"{min(counts)} to {max(counts)}" if min(counts) != max(counts) else counts[0]) if counts else 0
    skip = frozenset(x.split("=", 1)[0] for x in a.flag)
    chart_over_time(data, a.out, n_open, skip)
    chart_final(data, a.out, n_open, skip)
    if a.ravel_rev:
        for b, d in data.items():
            if b.startswith("ravel") and "-ravel-" in d["results"].get("version", ""):
                d["results"]["version"] = f"Ravel {d['results']['version'].rsplit('-', 1)[-1]}, commit {a.ravel_rev}"
    hero(data, a.out, skip=skip)
    s = summarise(data)
    (a.out / "summary.json").write_text(json.dumps(s, indent=1))
    (a.out / "results.md").write_text(results_md(data, s, a))
    machine = a.where or "Cloud machine: 16-core AMD Zen 3, 32 GB, 8 GB zram"
    flags = lambda xs: dict(x.split("=", 1) for x in xs)  # noqa: E731
    groups = [(machine, s, flags(a.flag))]
    if a.pc_summary and a.pc_summary.exists():
        groups.append(("Erik's PC (real hardware): 16 cores, 30 GB, his own session running beside it",
                       json.loads(a.pc_summary.read_text()), flags(a.pc_flag)))
    summary_card(groups, a.out, a.background_min)
    print(json.dumps(s, indent=1))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
