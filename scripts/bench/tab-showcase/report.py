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
import numpy as np
from PIL import Image, ImageDraw, ImageFont

ORDER = ["ravel", "ravel-aggressive", "ravel-as-installed", "chromium", "firefox", "helium", "zen"]
NAMES = {"ravel": "Ravel (default sleep)", "ravel-aggressive": "Ravel (most aggressive sleep)",
         "ravel-as-installed": "Ravel (as installed, ad blocker on)",
         "chromium": "Chromium (Memory Saver: Maximum)", "firefox": "Firefox (tab unloading on)",
         "helium": "Helium (Memory Saver: Maximum)", "zen": "Zen (tab unloading on)"}
SHORT = {"ravel": "Ravel", "ravel-aggressive": "Ravel, aggressive", "ravel-as-installed": "Ravel, as installed", "chromium": "Chromium", "firefox": "Firefox",
         "helium": "Helium", "zen": "Zen"}
# Categorical slots in fixed order (validated reference palette, light surface): blue, orange, aqua, yellow.
COLOR = {"ravel": "#257de0", "chromium": "#f47230", "firefox": "#00b894", "ravel-aggressive": "#f2a600",
         "ravel-as-installed": "#257de0",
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
                  "samples": own_samples(b, read_csv(d / "samples.csv")), "opened": read_csv(d / "opened.csv"),
                  "wakes": read_csv(d / "wakes.csv"),
                  "events": [json.loads(x) for x in (d / "events.jsonl").read_text().splitlines() if x.strip()]
                  if (d / "events.jsonl").exists() else []}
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
            ys.append((v + (fnum(r.get("swap_pss_mb")) or 0)) / 1024)
        if not xs:
            continue
        ax.plot(xs, ys, color="#bbbbbb" if b in skip else COLOR[b], linewidth=2, solid_capstyle="round",
                linestyle="--" if b in skip else "-")
        ends.append([ys[-1], xs[-1], b])
        ax.plot([xs[-1]], [ys[-1]], marker="o", markersize=5, color="#bbbbbb" if b in skip else COLOR[b])
    # Direct labels at the line ends, nudged apart so they never collide; the dots stay at the real value.
    ends.sort()
    top = max((e[0] for e in ends), default=1)
    gap = top * 0.06
    name = lambda b: SHORT[b] + (" (not comparable)" if b in skip else "")  # noqa: E731
    ends = [[y, x, name(b)] for y, x, b in ends]
    for i in range(len(ends) - 1, 0, -1):  # lines that end in the same place share one label
        if ends[i][0] - ends[i - 1][0] < gap / 4:
            ends[i - 1][1], ends[i - 1][2] = max(ends[i - 1][1], ends[i][1]), f"{ends[i - 1][2]} / {ends[i][2]}"
            del ends[i]
    for i in range(1, len(ends)):
        if ends[i][0] - ends[i - 1][0] < gap:
            ends[i][0] = ends[i - 1][0] + gap
    for y, x, label in ends:
        ax.annotate(label, xy=(x, y), xytext=(8, 0), textcoords="offset points", va="center",
                    fontsize=10, color=TEXT)
    ax.set_xlabel("minutes since the browser started", color=TEXT2)
    ax.set_ylabel("memory, all processes, swapped-out memory counted (GB)", color=TEXT2)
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
    total = lambda f: ((f.get("pss_mb_last") or f["pss_mb"]) + (f.get("swap_pss_mb") or 0)) / 1024  # noqa: E731
    vals = [total(f) for _, f in rows][::-1]
    cols = ["#cccccc" if b in skip else COLOR[b] for b, _ in rows][::-1]
    bars = ax.barh(labels, vals, color=cols, height=0.55)
    for bar, (_b, f) in zip(bars, rows[::-1]):
        ax.annotate(f"{total(f):.2f} GB", xy=(bar.get_width(), bar.get_y() + bar.get_height() / 2),
                    xytext=(6, 0), textcoords="offset points", va="center", fontsize=10, color=TEXT)
    ax.set_xlabel("memory after the idle time, all processes, swapped-out memory counted (GB)", color=TEXT2)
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


def hero(data: dict, summ: dict, out: Path, skip: frozenset = frozenset()) -> None:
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
    draw.text((x, 44), "Ravel, the Linux browser", fill="#5c6b7a", font=font(24, bold=False))
    # Tabs the run put in but never loaded (sites the memory guard skipped) must not count as "open".
    never = max(0, tabs - 1 - sum(1 for o in data[b]["opened"] if o.get("tab")))
    if never:
        loaded = sum(1 for o in data[b]["opened"] if o.get("tab") and o.get("category") != "probe")
        draw.text((x, 86), f"{loaded} sites loaded", fill="#ffffff", font=font(56))
        draw.text((x, 156), f"{asleep} of {tabs} tabs asleep; {never} never loaded", fill="#9fb0c3",
                  font=font(30, bold=False))
    else:
        draw.text((x, 86), f"{tabs} tabs open", fill="#ffffff", font=font(56))
        gone = f.get("unloaded", 0)  # say what sleep means here: an unloaded page is not in memory at all
        draw.text((x, 156), f"{gone} unloaded, load again when opened" if gone == asleep else
                  f"{asleep} asleep, {gone} of them unloaded", fill="#9fb0c3", font=font(30, bold=False))
    # Memory as the total, swapped-out memory included, for every browser: the same way of counting
    # on both sides. In RAM alone would make a browser that pushed its memory into zram look small.
    me = summ[b]
    total, ram = me.get("total_rest_gb") or 0, me.get("pss_last_gb") or 0
    alone = me.get("alone_min") or 0
    draw.text((x, 212), f"{total:.2f} GB", fill="#257de0", font=font(80))
    draw.text((x, 306), f"memory after {alone:.0f} min left alone, swap included", fill="#cfd8e3", font=font(22, bold=False))
    draw.text((x, 336), f"({ram:.2f} GB in RAM + {total - ram:.2f} GB swapped out); peak while loading "
              f"{me.get('peak_total_gb') or 0:.1f} GB", fill="#9fb0c3", font=font(18, bold=False))
    draw.text((x, 376), f"{f.get('idle_cpu_pct', 0):.2f}% CPU", fill="#ffffff", font=font(40))
    draw.text((x, 424), "while idle, % of one core", fill="#cfd8e3", font=font(22, bold=False))
    others = [o for o in ("chromium", "firefox", "helium", "zen") if o not in skip and o in summ
              and summ[o].get("total_rest_gb") is not None]
    if others:
        draw.text((x, 476), "Same sites, same steps, counted the same way. One run per browser.", fill="#9fb0c3", font=font(20, bold=False))
        draw.text((x, 504), "   ·   ".join(f"{SHORT[o]} {summ[o]['total_rest_gb']:.2f} GB, {summ[o]['idle_cpu_pct']:.2f}% CPU"
                                           for o in others), fill="#9fb0c3", font=font(23))
        ff = summ.get("firefox") if "firefox" in others else None
        if ff and not ff.get("unloaded"):  # its number means nothing without this
            draw.text((x, 540), "Firefox unloads tabs only when memory runs low; it never did here.", fill="#9fb0c3", font=font(18, bold=False))
            if (ff.get("lazyfree_gb") or 0) >= 0.5:
                draw.text((x, 564), f"About {ff['lazyfree_gb']:.0f} GB of its memory was already given back, not yet taken by Linux.",
                          fill="#9fb0c3", font=font(18, bold=False))
        less = [SHORT[o] for o in others if summ[o]["total_rest_gb"] < total]
        quieter = [SHORT[o] for o in others if (summ[o].get("idle_cpu_pct") or 0) < (f.get("idle_cpu_pct") or 0)]
        lines = [f"{' and '.join(less)} {'uses' if len(less) == 1 else 'use'} less memory at rest than Ravel." if less else
                 "Ravel used the least memory at rest.",
                 f"{' and '.join(quieter)} {'uses' if len(quieter) == 1 else 'use'} less background CPU than Ravel." if quieter else
                 "Ravel used the least background CPU."]
        bad = [bool(less), bool(quieter)]
        k = "wake_first_content_median_ms"
        waking = [o for o in others if summ[o].get(k) is not None]
        if me.get(k) is not None and waking:
            quicker = [o for o in waking if summ[o][k] < me[k]]
            how = "Slowest" if len(quicker) == len(waking) else "Not the fastest" if quicker else "Fastest"
            lines.append(f"{how} to bring a tab back: {me[k]:.0f} ms, " + ", ".join(f"{SHORT[o]} {summ[o][k]:.0f}" for o in waking) + ".")
            bad.append(bool(quicker))
        for i, ln in enumerate(lines):
            draw.text((x, 606 + i * 34), ln, fill="#f2a600" if bad[i] else "#cfd8e3", font=font(23))
    days = sorted({(summ[o].get("started") or "")[:10] for o in [b, *others] if summ[o].get("started")})
    when = days[0] if len(days) == 1 else f"{days[0]} to {days[-1]}" if days else ""
    draw.text((x, H - 40), f"Measured {when} on " + ("Erik's PC (real hardware)" if "PC" in res.get("where", "") else "a 16-core cloud machine") + "; see results.md",
              fill="#5c6b7a", font=font(18, bold=False))
    img.save(out / "hero.png", optimize=True)


# Each browser's tab-sleeping setting, as the summary card states it.
SETTING = {"ravel": "freeze after 2 min; unload after 15 min or over 4 GB",
           "ravel-as-installed": "defaults, with ad, tracker and cookie-banner blocking on",
           "ravel-aggressive": "freeze after 30 s; unload after 15 min or over 4 GB",
           "chromium": "Memory Saver at Maximum (off by default): after 2 h",
           "firefox": "unloading on (off by default): only when memory is low",
           "helium": "Memory Saver Maximum: discard after 2 h unused",
           "zen": "tab unloading on (unloads only when memory runs low)"}


def summary_card(groups: list[tuple[str, dict, dict]], out: Path, bg_min, n_sites=100) -> None:
    """One screenshot-friendly image: every browser's numbers side by side, one block per machine.

    Each group is (title, summary, flags): a flagged browser is greyed out with the flag's text, for a
    result that must not be compared (for example a content blocker that was on).
    """
    cols = [("Sites open", 140), ("Peak memory, swap incl.", 270), (f"Memory after {bg_min} min, swap incl.", 330),
            ("Background CPU", 190), ("Wake (median)", 180), ("Back where left", 230)]
    name_w, pad, row_h = 470, 40, 74
    W = pad * 2 + name_w + sum(w for _, w in cols)
    rows = sum(len(s) for _, s, _f in groups)
    H = 150 + len(groups) * 186 + rows * row_h + 110
    img = Image.new("RGB", (W, H), "white")
    d = ImageDraw.Draw(img)
    d.text((pad, 36), f"{n_sites} real sites open, then left alone: memory, CPU and waking. One run per browser", fill=TEXT, font=font(34))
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
            peak = gb(r.get("peak_total_gb"))
            if r.get("peak_total_gb") and r["peak_total_gb"] - (r.get("peak_pss_gb") or 0) >= 0.05:
                peak += f" ({r['peak_pss_gb']:.1f} in RAM)"
            rest = "–"
            if r.get("total_rest_gb") is not None:
                sw = r["total_rest_gb"] - (r.get("pss_last_gb") or 0)
                rest = gb(r["total_rest_gb"]) + (f" ({r['pss_last_gb']:.2f} + {sw:.2f} sw.)" if sw >= 0.005 else "")
            cells = [f"{r.get('sites_opened', 0)} of {n_sites}", peak, rest,
                     "–" if cpu is None else (f"{cpu:.3f}%" if cpu < 10 else f"{cpu:.1f}%"), "not measured" if wake is None else f"{wake:,.0f} ms", back]
            x = pad + name_w
            for (c, w), v in zip(cols, cells):
                d.text((x, y + 24), v, fill=ink, font=font(19, bold=False))
                if c.startswith("Sites") and r.get("blocked"):
                    d.text((x, y + 48), f"{r['sites_opened'] - len(r['blocked'])} real pages", fill=TEXT2, font=font(13, bold=False))
                if c.startswith("Memory after") and (r.get("lazyfree_gb") or 0) >= 0.05:
                    d.text((x, y + 48), f"about {r['lazyfree_gb']:.0f} GB of it already given back",
                           fill=TEXT2, font=font(13, bold=False))
                if c.startswith("Wake") and r.get("wake_states"):
                    d.text((x, y + 48), r["wake_states"], fill=TEXT2, font=font(13, bold=False))
                x += w
            y += row_h
            d.line((pad, y, W - pad, y), fill=GRID, width=1)
        wins, losses, level = verdict(s, "ravel", flags)
        if wins or losses or level:
            d.text((pad, y + 12), "Ravel (default) wins: " + ("; ".join(wins) or "nothing"), fill="#1a7f37", font=font(17))
            d.text((pad, y + 38), "Ravel (default) loses: " + ("; ".join(losses) or "nothing"), fill="#b3261e", font=font(17))
            d.text((pad, y + 64), f"About level (within {TIE:.0%}): " + ("; ".join(level) or "nothing"), fill=TEXT2, font=font(17))
            y += 76
        y += 36
    d.text((pad, H - 80), "Background CPU: % of one core over the last 5 idle minutes. Wake: switch to the first painted frame "
           "of a sleeping tab. Back where left: pictures before and after compared (YouTube and DuckDuckGo by eye, the probe page reports itself).",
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


def own_samples(browser: str, samples: list[dict]) -> list[dict]:
    """The samples that show the browser and not the harness. Until Dec 23 2026 the harness opened
    chrome://discards every 5 minutes to read Chromium's tab states. That took up to 30 s, about 150% CPU and up
    to 2.5 GB of Chromium's memory, and the sample due meanwhile was taken the moment it ended, under 15 s after
    the one before. Those samples are left out; the other browsers' states cost nothing measurable."""
    if browser not in ("chromium", "helium"):
        return samples
    out, prev = [], None
    for x in samples:
        t = fnum(x.get("run_s"))
        if prev is None or t is None or t - prev >= 15:
            out.append(x)
        prev = t if t is not None else prev
    return out


def phase_span(samples: list[dict], phases: tuple) -> float | None:
    t = [fnum(x["run_s"]) for x in samples if x.get("phase") in phases and fnum(x["run_s"]) is not None]
    return round((max(t) - min(t)) / 60, 1) if len(t) > 1 else None


def cpu_core_min(samples: list[dict], phases: tuple) -> float | None:
    """CPU used over those phases, in core-minutes: each sample's CPU share times the time since the last."""
    tot, prev, seen = 0.0, None, False
    for x in samples:
        t, c = fnum(x.get("run_s")), fnum(x.get("cpu_pct"))
        if x.get("phase") in phases and t is not None and c is not None and prev is not None:
            tot += c / 100 * (t - prev) / 60
            seen = True
        prev = t if t is not None else prev
    return round(tot, 1) if seen else None


def wake_state(results: dict, w: dict) -> str:
    """What a woken tab was before the switch. Chromium gives a discarded tab a new DevTools id, so an
    older harness wrote "?": then chrome://discards, read at the end of the idle time, says what it was."""
    st = w.get("state_before") or "?"
    if st == "?" and results.get("chrome_discards_table"):
        rows = results["chrome_discards_table"]
        head = rows[0] if rows else []
        ui = next((i for i, c in enumerate(head) if "URL" in c), None)
        li = next((i for i, c in enumerate(head) if "Lifecycle" in c), None)
        for row in rows[1:]:
            if ui is not None and li is not None and len(row) > max(ui, li) and row[ui] == w.get("url"):
                return "discarded" if "discard" in row[li].lower() else ("frozen" if "frozen" in row[li].lower() else "awake")
    return {"unloaded": "unloaded" if not results.get("chrome_discards_table") else "discarded",
            "?": "unknown"}.get(st, st)


def place_shift(left: Path, woken: Path) -> tuple[float, int, float] | None:
    """Did the page come back at the same place? Slides the picture taken after waking up and down over the
    one taken before sleep and returns (best match, its offset in picture pixels, match at offset 0), where a
    match is the correlation of the two (1 = identical, 0 = unrelated)."""
    if not left.exists() or not woken.exists():
        return None
    a, b = (np.asarray(Image.open(p).convert("L"), dtype=np.float32)[:, ::4] for p in (left, woken))
    if a.shape != b.shape:
        return None

    def match(x, y):
        x, y = x - x.mean(), y - y.mean()
        d = float(np.sqrt((x * x).sum() * (y * y).sum()))
        return float((x * y).sum()) / d if d > 1e-3 else 0.0
    h, best = a.shape[0], (-2.0, 0)
    for off in range(-int(h * 0.8), int(h * 0.8) + 1):
        m = match(a[off:], b[:h - off]) if off >= 0 else match(a[:h + off], b[-off:])
        if m > best[0]:
            best = (m, off)
    return round(best[0], 2), best[1], round(match(a, b), 2)


def judge_places(d: dict) -> None:
    """Fill each wake's "back", the same way for every browser. Tabs that were only scrolled are judged from
    the two pictures (same place: best match within 3 pixels of no offset, and a match of at least 0.7). The
    probe page reports itself. The video and the typed text on real sites can't be told from a correlation:
    a person looks at the two pictures and writes the answer in by_eye.json ({"youtube": "yes", ...})."""
    eye = json.loads((d["dir"] / "by_eye.json").read_text()) if (d["dir"] / "by_eye.json").exists() else {}
    for w in d["wakes"]:
        shots = d["dir"] / "shots"
        p = place_shift(shots / f"left-{w['key']}.png", shots / f"woken-{w['key']}.png")
        w["pic_match"], w["pic_offset"], w["pic_match_at_0"] = p or ("", "", "")
        if w["key"] == "probe":
            w["back"], w["back_how"] = {"True": "yes", "False": "no"}.get(w.get("kept"), "can't tell"), "page's own report"
        elif w["key"] in eye:
            w["back"], w["back_how"] = eye[w["key"]], "pictures, by eye"
        elif w.get("action") == "scroll" and p:
            w["back"], w["back_how"] = "yes" if abs(p[1]) <= 3 and p[2] >= 0.7 else "no", "pictures, compared"
        else:
            w["back"], w["back_how"] = "can't tell", "-"


def total_gb_at(samples: list[dict], at_s: float) -> float | None:
    """Memory (swapped-out memory counted) that many seconds after the browser started, between two samples."""
    prev = None
    for x in samples:
        t = fnum(x.get("run_s"))
        if t is None:
            continue
        v = (fnum(x.get("pss_mb"), 0) + fnum(x.get("swap_pss_mb"), 0)) / 1024
        if t >= at_s:
            return round(prev[1] + (v - prev[1]) * (at_s - prev[0]) / (t - prev[0]), 3) if prev and t > prev[0] else round(v, 3)
        prev = (t, v)
    return None


def page_area(box) -> str:
    return f"{int(box[2]) - int(box[0])} x {int(box[3]) - int(box[1])}" if box else "not recorded"


def same_tabs_wake(data: dict) -> dict[str, tuple]:
    """Median first paint and settle time on the tabs Chromium had really discarded, for every browser: its other
    woken tabs were still awake and only repainted."""
    if "chromium" not in data:
        return {}
    ch = data["chromium"]
    keys = {w["key"] for w in ch["wakes"] if wake_state(ch["results"], w) == "discarded"}
    out = {}
    for b, d in data.items():
        ws = [w for w in d["wakes"] if w["key"] in keys]
        if keys and len(ws) == len(keys):
            out[b] = (len(keys), median([fnum(w.get("first_content_ms")) for w in ws]), median([fnum(w.get("settled_ms")) for w in ws]))
    return out


def mean_total_gb(samples: list[dict], phases: tuple) -> float | None:
    """Average memory (swapped-out memory counted) over those phases, weighted by the time between samples."""
    area = span = 0.0
    prev = None
    for x in samples:
        t = fnum(x.get("run_s"))
        if x.get("phase") not in phases or t is None:
            continue
        v = (fnum(x.get("pss_mb"), 0) + fnum(x.get("swap_pss_mb"), 0)) / 1024
        if prev:
            area += (v + prev[1]) / 2 * (t - prev[0])
            span += t - prev[0]
        prev = (t, v)
    return round(area / span, 3) if span else None


def other_load(samples: list[dict], phases: tuple) -> dict:
    """CPU the rest of the machine used meanwhile (another build), % of one core."""
    xs = []
    for x in samples:
        v = fnum(x.get("other_cpu_pct"))
        if x.get("phase") not in phases or v is None:
            continue
        # Harness 89cd191 counted a kernel worker's CPU since boot whenever it renamed itself: leave those out.
        # They are the kernel's own work (mostly for the browser under test), never another program.
        for part in (x.get("other_top") or "").split("; "):
            name, _, pct = part.rpartition(" ")
            if name.startswith("kworker"):
                v -= fnum(pct, 0)
        xs.append((round(max(0.0, v), 1), x.get("other_top", "")))
    if not xs:
        return {}
    top = max(xs)
    return {"median": round(statistics.median(x[0] for x in xs), 1), "max": top[0], "max_top": top[1],
            "samples_over_100": sum(1 for x in xs if x[0] > 100), "samples": len(xs)}


def run_info(d: dict) -> dict:
    """Harness and build of a run: results.json's run_info, else run_info.json beside it (reconstructed
    after the fact for runs made before the harness recorded it)."""
    ri = d["results"].get("run_info") or {}
    if not ri and (d["dir"] / "run_info.json").exists():
        ri = json.loads((d["dir"] / "run_info.json").read_text())
    h = ri.get("harness_commit") or "unknown"
    return {"harness": h + ("-dirty" if ri.get("harness_dirty") else ""), "build": ri.get("ravel_commit") or "-",
            "reconstructed": ri.get("reconstructed", False)}


# One run each: a smaller difference than this says nothing. On nightly 12 the peaks of Ravel's two runs, which sleep
# differently but load alike, were 7% apart, and Chromium's were 8% apart from one week to the next.
TIE = 0.10
EARLY_MIN = 5  # while the sites are opening: every browser is about a third of the way


def verdict(s: dict, me: str = "ravel", flags: dict | None = None) -> tuple[list[str], list[str], list[str]]:
    """Where `me` beats every other comparable browser, where any of them beats it, and where nobody beats
    it but one is level. Times, CPU and memory within TIE of each other count as level."""
    flags = flags or {}
    others = [b for b in s if b != me and not b.startswith("ravel") and b not in flags and s[b].get("ok")]
    if me not in s or not others:
        return [], [], []
    metrics = [("idle CPU", "idle_cpu_pct"), ("CPU over the time left alone", "alone_cpu_core_min"),
               ("memory at rest, counting swap", "total_rest_gb"), ("memory in RAM at rest", "pss_last_gb"),
               ("average memory while left alone", "alone_mean_gb"), ("peak memory", "peak_total_gb"),
               (f"memory {EARLY_MIN} min after the start, while opening", "early_gb"), ("time to open the sites", "open_min"),
               ("wake time", "wake_first_content_median_ms"),
               ("tabs back where they were left", "kept_true")]
    if all((s[b].get("total_rest_gb") or 0) - (s[b].get("pss_last_gb") or 0) < 0.005 for b in [me, *others]):
        metrics = [m for m in metrics if m[1] != "pss_last_gb"]  # nothing swapped: the same number twice
    wins, losses, level = [], [], []
    for name, k in metrics:
        mine = s[me].get(k)
        theirs = {o: s[o].get(k) for o in others if s[o].get(k) is not None}
        if mine is None or not theirs:
            continue
        if k == "kept_true":  # a count where more is better; not comparable without the same number of wakes
            theirs = {o: v for o, v in theirs.items() if s[o].get("wakes") == s[me].get("wakes") and s[me].get("wakes")}
            if not theirs:
                continue
            better = [SHORT[o] for o, v in theirs.items() if v > mine]
            same = [SHORT[o] for o, v in theirs.items() if v == mine]
        else:
            tied = {o for o, v in theirs.items() if abs(v - mine) <= TIE * max(v, mine)}
            better = [SHORT[o] for o, v in theirs.items() if v < mine and o not in tied]
            same = [SHORT[o] for o in theirs if o in tied]
        if better:
            losses.append(f"{name} (to {', '.join(better)})")
        elif same:
            level.append(f"{name} (with {', '.join(same)})")
        else:
            wins.append(name)
    return wins, losses, level


def summarise(data: dict) -> dict:
    s = {}
    for b, d in data.items():
        r = d["results"]
        f = r.get("final", {})
        wakes = d["wakes"]
        fc = [fnum(w.get("first_content_ms")) for w in wakes]
        st = [fnum(w.get("settled_ms")) for w in wakes]
        kept = [{"yes": "True", "no": "False"}.get(w.get("back"), w.get("back")) for w in wakes]
        opened = d["opened"]
        samples = d["samples"]
        peak = max(samples, key=lambda x: fnum(x["pss_mb"], 0) + fnum(x["swap_pss_mb"], 0), default={})
        # One basis for "at rest": the last sample of the idle time for both PSS and swap.
        pss_last = f.get("pss_mb_last", f.get("pss_mb")) if f else None
        swap_last = f.get("swap_pss_mb") if f else None
        info = run_info(d)
        s[b] = {
            "version": r.get("version", ""), "ok": r.get("ok"), "error": r.get("error"),
            "started": r.get("started"), "ended": r.get("ended"),
            "pss_gb": round(f.get("pss_mb", 0) / 1024, 3) if f else None,
            "swap_pss_gb": round(f.get("swap_pss_mb", 0) / 1024, 3) if f else None,
            "peak_pss_gb": round(fnum(peak.get("pss_mb"), 0) / 1024, 3),  # of the same sample as the peak below
            # The same peak with swapped-out memory added: freed RAM that went to zram still exists.
            "peak_total_gb": round((fnum(peak.get("pss_mb"), 0) + fnum(peak.get("swap_pss_mb"), 0)) / 1024, 3),
            "early_gb": total_gb_at(samples, EARLY_MIN * 60),
            "lazyfree_gb": round(f.get("lazyfree_mb", 0) / 1024, 3) if f.get("lazyfree_mb") is not None else None,
            "blocked": json.loads((d["dir"] / "blocked.json").read_text()) if (d["dir"] / "blocked.json").exists() else None,
            "ended_hm": (r.get("ended") or "")[11:16], "page_area": page_area(r.get("content_box")),
            "idle_cpu_pct": f.get("idle_cpu_pct"), "idle_cpu_seconds": f.get("idle_cpu_seconds"),
            "tabs": f.get("tabs"), "awake": f.get("awake"), "frozen": f.get("frozen"), "unloaded": f.get("unloaded"),
            "procs": f.get("procs"),
            "pss_last_gb": round(pss_last / 1024, 3) if pss_last is not None else None,
            "total_rest_gb": round((pss_last + (swap_last or 0)) / 1024, 3) if pss_last is not None else None,
            "peak_procs": int(fnum(peak.get("procs"), 0)) if peak else None,
            # Chromium's tab states were read rarely and mostly failed, so its count at the peak is not known.
            "peak_loaded": int(fnum(peak.get("awake"), 0) + fnum(peak.get("frozen"), 0)) if peak and b not in ("chromium", "helium") else None,
            "open_min": phase_span(samples, ("open",)),
            "alone_min": phase_span(samples, ("background", "idle")),
            "alone_cpu_core_min": cpu_core_min(samples, ("background", "idle")),
            "max_frozen": max((int(fnum(x.get("frozen"), 0)) for x in samples), default=0),
            "freezer_off": b.startswith("ravel") and not any("tab-process" in c for c in r.get("cgroups_counted") or [])
                           and bool(r.get("cgroups_counted")),
            "other_load_idle": other_load(samples, ("idle",)),
            "other_load_run": other_load(samples, ("open", "use", "background", "idle", "wake")),
            "decoys": (r.get("run_info") or {}).get("decoys"),
            "alone_mean_gb": mean_total_gb(samples, ("background", "idle")),
            "guard_waits": sum(1 for e in d.get("events", []) if e.get("event") == "memory_guard_wait"),
            "harness": info.get("harness", "unknown"), "build": info.get("build", "-"),
            "run_info_reconstructed": bool(info.get("reconstructed")),
            "wake_first_content_median_ms": median(fc), "wake_first_content_max_ms": max([v for v in fc if v is not None], default=None),
            "wake_settled_median_ms": median(st),
            # What the woken tabs were before the switch: an awake tab only repaints, an unloaded one reloads.
            "wake_states": ", ".join(f"{n} {k}" for k, n in sorted(
                collections.Counter(wake_state(r, w) for w in wakes).items(), key=lambda kv: -kv[1])),
            "wakes": len(wakes), "kept_true": sum(k == "True" for k in kept), "kept_false": sum(k == "False" for k in kept),
            "kept_unknown": sum(k not in ("True", "False") for k in kept),
            "sites_opened": len([o for o in opened if o.get("category") != "probe"]),
            "sites_blank": len([o for o in opened if o.get("category") != "probe" and o.get("blank") == "1"]),
        }
    for b, v in same_tabs_wake(data).items():
        s[b]["same_tabs"] = v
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
    wins, losses, level = verdict(s, "ravel", dict(f.split("=", 1) for f in args.flag))
    if wins or losses or level:
        L.append("**Ravel (default) wins:** " + ("; ".join(wins) or "nothing") + ".  ")
        L.append("**Ravel (default) loses:** " + ("; ".join(losses) or "nothing") + ".  ")
        L.append(f"**About level (within {TIE:.0%}):** " + ("; ".join(level) or "nothing") + ".\n")
    L.append("One run per browser.\n")
    if "chromium" in s:
        L.append("Chromium's samples taken right after the harness had opened its `chrome://discards` page are left out: "
                 "that page itself cost Chromium up to 2.5 GB for some seconds. They are still in `raw/`.\n")
    L.append("## Totals after the idle time\n")
    L.append("| | " + " | ".join(NAMES[b] for b in bs) + " |")
    L.append("| --- | " + " | ".join("---" for _ in bs) + " |")
    n_same = next((s[b]["same_tabs"][0] for b in bs if s[b].get("same_tabs")), 0)
    rows = [
        ("Memory at the end, PSS (GB)", lambda x: fmt(x.get("pss_last_gb"), 2)),
        ("Swapped out at the end, SwapPss (GB)", lambda x: fmt(x["swap_pss_gb"], 2)),
        ("**Memory at the end, PSS + swapped (GB)**", lambda x: fmt(x.get("total_rest_gb"), 2)),
        ("Average memory over the whole time left alone, PSS + swapped (GB)", lambda x: fmt(x.get("alone_mean_gb"), 2)),
        ("PSS averaged over the idle-CPU window (GB)", lambda x: fmt(x["pss_gb"], 2)),
        ("Of the memory at the end: already given back, taken by Linux when needed (LazyFree) (GB)", lambda x: fmt(x.get("lazyfree_gb"), 2)),
        ("Peak memory, PSS + swapped out (GB)", lambda x: fmt(x.get("peak_total_gb"), 2)),
        ("Of that peak: in RAM / swapped (GB)",
         lambda x: f"{fmt(x['peak_pss_gb'], 2)} / {fmt(x['peak_total_gb'] - x['peak_pss_gb'], 2)}"),
        (f"Memory {EARLY_MIN} min after the browser started, while opening (GB)", lambda x: fmt(x.get("early_gb"), 2)),
        (f"Background CPU, {args.idle_min} min idle (% of one core)", lambda x: fmt(x["idle_cpu_pct"], 3, "%")),
        ("CPU time used in that window (s)", lambda x: fmt(x["idle_cpu_seconds"], 2)),
        ("Tabs: awake / frozen / unloaded", lambda x: f"{x['awake']} / {x['frozen']} / {x['unloaded']}"),
        ("Processes at the end of the idle time", lambda x: fmt(x["procs"])),
        ("Processes at the peak, and tabs loaded then (awake or frozen, not unloaded)",
         lambda x: f"{fmt(x.get('peak_procs'))}, " + ("tabs not read" if x.get("peak_loaded") is None else f"{x['peak_loaded']} loaded")),
        ("Time to open the sites (min)", lambda x: fmt(x.get("open_min"), 0)),
        ("Memory guard pauses while opening", lambda x: fmt(x.get("guard_waits"))),
        ("Time left alone, and CPU used in it (min, core-minutes)",
         lambda x: f"{fmt(x.get('alone_min'), 0)} min, {fmt(x.get('alone_cpu_core_min'), 1)}"),
        ("Wake, switch to first paint, median (ms)", lambda x: fmt(x["wake_first_content_median_ms"], 0)),
        ("Wake, slowest of 10 (ms)", lambda x: fmt(x["wake_first_content_max_ms"], 0)),
        ("Wake, until the page settles, median (ms)", lambda x: fmt(x["wake_settled_median_ms"], 0)),
        *([(f"Wake, only the {n_same} tabs Chromium had discarded: first paint, settled, median (ms)",
            lambda x: f"{fmt(x['same_tabs'][1], 0)}, {fmt(x['same_tabs'][2], 0)}" if x.get("same_tabs") else "not measured")] if n_same else []),
        ("Woken tabs back where they were left (yes / no / can't tell)",
         lambda x: f"{x['kept_true']} / {x['kept_false']} / {x['kept_unknown']}"),
        ("Decoys on the probe page (ad script / tracker / cookie banner)",
         lambda x: " / ".join(x["decoys"].values()) if x.get("decoys") else "not recorded"),
        ("Other programs' CPU, idle window: median, highest (% of one core)",
         lambda x: f"{x['other_load_idle']['median']}, {x['other_load_idle']['max']}" if x.get("other_load_idle") else "not recorded"),
        ("Other programs' CPU, whole run: median, highest (% of one core)",
         lambda x: f"{x['other_load_run']['median']}, {x['other_load_run']['max']}" if x.get("other_load_run") else "not recorded"),
        ("Sites blank after opening (of those opened)", lambda x: f"{x['sites_blank']} of {x['sites_opened']}"),
        ("Sites that showed a block or check page instead (judged by eye)",
         lambda x: "not recorded" if x.get("blocked") is None else f"{len(x['blocked'])} of {x['sites_opened']}"),
        ("Size of the page area (pixels)", lambda x: x.get("page_area")),
        ("Run, UTC", lambda x: f"{(x.get('started') or '')[:16].replace('T', ' ')} to {x.get('ended_hm')}"),
        ("Version", lambda x: x["version"]),
        ("Harness commit, Ravel commit", lambda x: f"{x['harness']}, {x['build']}" + (" (reconstructed)" if x.get("run_info_reconstructed") else "")),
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
                 "Picture offset (match) | Scroll, video, text by page script | Back where left | How |")
        L.append("| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |")
        for w in data[b]["wakes"]:
            yn = {"True": "yes", "False": "**no**"}
            kept = {"no": "**no**"}.get(w.get("back"), w.get("back"))
            parts = [yn.get(w.get(k), "–") for k in ("kept_scroll", "kept_video", "kept_type")]
            L.append(f"| {w['key']} | {w['action']} | {wake_state(data[b]['results'], w)} | {w['action_ok']} | "
                     f"{fmt(w.get('first_content_ms'))} | {fmt(w.get('settled_ms'))} | {fmt(w.get('same_view'), 2)} | "
                     + f"{w.get('pic_offset')} ({w.get('pic_match_at_0')}) | " + ", ".join(parts) + f" | {kept} | {w.get('back_how')} |")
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
    if any(s[b].get("blocked") is not None for b in bs):
        L.append("## Sites that showed a block or check page instead of their own\n")
        L.append("Judged by eye from the contact sheets, `raw/<browser>/blocked.json`.\n")
        for b in bs:
            if s[b].get("blocked") is not None:
                L.append(f"- **{NAMES[b]}** ({len(s[b]['blocked'])}): " + ", ".join(s[b]["blocked"]))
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
    for d in data.values():
        judge_places(d)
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
        for n in ("results.json", "run_info.json", "samples.csv", "opened.csv", "wakes.csv", "events.jsonl", "beacons.jsonl", "by_eye.json", "blocked.json"):
            if (d["dir"] / n).exists():
                shutil.copy2(d["dir"] / n, raw / n)
        logs = [ln for ln in (d["dir"] / f"{b}.log").read_text(errors="replace").splitlines() if "unloading sleeping tab" in ln] \
            if b.startswith("ravel") and (d["dir"] / f"{b}.log").exists() else []
        if logs:  # Ravel's own reasons for unloading early; the rest of its log stays out
            (raw / "unloads.txt").write_text("\n".join(logs) + "\n")
        contact_sheet(d, b, a.out)
        asleep = d["dir"] / "shots" / "asleep.png"
        if asleep.exists():
            Image.open(asleep).convert("RGB").save(a.out / f"asleep-{b}.jpg", quality=85, optimize=True)
    counts = [sum(1 for o in d["opened"] if o.get("category") != "probe") for d in data.values()]
    n_open = (f"{min(counts)} to {max(counts)}" if min(counts) != max(counts) else counts[0]) if counts else 0
    # A Ravel run whose tab freezer was off is not the setting it claims to measure.
    for b, d in data.items():
        cg = d["results"].get("cgroups_counted") or []
        if b.startswith("ravel") and cg and not any("tab-process" in c for c in cg) and not any(
                x.startswith(b + "=") for x in a.flag):
            a.flag.append(f"{b}=Ravel's tab freezer was off (it made no tab scopes), so no tab froze")
    skip = frozenset(x.split("=", 1)[0] for x in a.flag)
    chart_over_time(data, a.out, n_open, skip)
    chart_final(data, a.out, n_open, skip)
    if a.ravel_rev:
        for b, d in data.items():
            if b.startswith("ravel") and "-ravel-" in d["results"].get("version", ""):
                d["results"]["version"] = f"Ravel {d['results']['version'].rsplit('-', 1)[-1]}, commit {a.ravel_rev}"
    s = summarise(data)
    hero(data, s, a.out, skip=skip)
    (a.out / "summary.json").write_text(json.dumps(s, indent=1))
    (a.out / "results.md").write_text(results_md(data, s, a))
    machine = a.where or "Cloud machine: 16-core AMD Zen 3, 32 GB, 8 GB zram"
    flags = lambda xs: dict(x.split("=", 1) for x in xs)  # noqa: E731
    groups = [(machine, s, flags(a.flag))]
    if a.pc_summary and a.pc_summary.exists():
        groups.append(("Erik's PC (real hardware): 16 cores, 30 GB, his own session running beside it",
                       json.loads(a.pc_summary.read_text()), flags(a.pc_flag)))
    summary_card(groups, a.out, a.background_min, a.sites_count if isinstance(a.sites_count, int) else n_open)
    print(json.dumps(s, indent=1))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
