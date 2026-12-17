#!/usr/bin/env python3
"""Reproducible analysis for RAV-7 sleeping-tab memory investigation (2026-12-17).

Reads only the clean numeric CSVs in raw/ and the committed RAV-48 soak data in
docs/investigations/rav-48-cloud-soak/fix-A-14af9d0/ (no live process inspection,
no personal data). Prints derived summary JSON to stdout by default; pass
--out <path> to write it to a file.
"""

from __future__ import annotations

import argparse
import csv
import gzip
import json
import statistics
from collections import defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
RAW = HERE / "raw"
FIX_A = HERE.parent / "rav-48-cloud-soak" / "fix-A-14af9d0"


def load_csv(path: Path) -> list[dict[str, str]]:
    with path.open(newline="") as f:
        return list(csv.DictReader(f))


def summarize_showcase(name: str, path: Path) -> dict:
    rows = load_csv(path)
    peak_pss = max(rows, key=lambda r: float(r["pss_mb"]))
    peak_tot = max(rows, key=lambda r: float(r["pss_mb"]) + float(r["swap_pss_mb"]))
    peak_swap = max(rows, key=lambda r: float(r["swap_pss_mb"]))
    peak_procs = max(rows, key=lambda r: int(r["procs"]))
    min_avail = min(rows, key=lambda r: float(r["mem_available_mb"]))
    idle_rows = [r for r in rows if r["phase"] == "idle"]
    idle_last = idle_rows[-1] if idle_rows else rows[-1]

    def pick(r: dict[str, str]) -> dict:
        pss = float(r["pss_mb"])
        sw = float(r["swap_pss_mb"])
        priv = float(r["private_mb"])
        return {
            "min": round(float(r["run_s"]) / 60.0, 2),
            "phase": r["phase"],
            "procs": int(r["procs"]),
            "pss_mb": round(pss, 1),
            "private_mb": round(priv, 1),
            "shared_pss_mb": round(pss - priv, 1),
            "swap_pss_mb": round(sw, 1),
            "total_mb": round(pss + sw, 1),
            "rss_mb": round(float(r["rss_mb"]), 1),
            "awake": int(r["awake"]),
            "frozen": int(r["frozen"]),
            "unloaded": int(r["unloaded"]),
            "mem_available_mb": int(r["mem_available_mb"]),
            "swap_used_mb": int(r["swap_used_mb"]),
        }

    return {
        "name": name,
        "samples": len(rows),
        "peak_pss": pick(peak_pss),
        "peak_total": pick(peak_tot),
        "peak_swap": pick(peak_swap),
        "peak_procs": pick(peak_procs),
        "min_mem_available": pick(min_avail),
        "idle_end": pick(idle_last),
    }


def analyze_local_natural_experiment() -> dict:
    """Decompose local 2026-12-17 Ravel frozen plateau into:
    - 25 earlier (ad-heavy/mixed) tabs unloaded at t=30.7-40.2m
    - 9 normal used tabs unloaded at t=59.2-61.7m
    - 1 awake home + 1 stuck post-result tab + shell + GPU + helpers remaining at t=67.7-160.7m
    """
    rows = load_csv(RAW / "local-2026-12-17-ravel-samples.csv")

    def window_median(lo_min: float, hi_min: float) -> dict:
        w = [r for r in rows if lo_min <= float(r["run_s"]) / 60.0 <= hi_min]
        return {
            "n": len(w),
            "procs": round(statistics.median(int(r["procs"]) for r in w), 1),
            "pss_mb": round(statistics.median(float(r["pss_mb"]) for r in w), 1),
            "private_mb": round(statistics.median(float(r["private_mb"]) for r in w), 1),
            "shared_pss_mb": round(
                statistics.median(float(r["pss_mb"]) - float(r["private_mb"]) for r in w), 1
            ),
            "swap_pss_mb": round(statistics.median(float(r["swap_pss_mb"]) for r in w), 1),
            "total_mb": round(
                statistics.median(float(r["pss_mb"]) + float(r["swap_pss_mb"]) for r in w), 1
            ),
            "rss_mb": round(statistics.median(float(r["rss_mb"]) for r in w), 1),
            "awake": int(statistics.median(int(r["awake"]) for r in w)),
            "frozen": int(statistics.median(int(r["frozen"]) for r in w)),
            "unloaded": int(statistics.median(int(r["unloaded"]) for r in w)),
            "mem_available_mb": round(statistics.median(int(r["mem_available_mb"]) for r in w)),
            "swap_used_mb": round(statistics.median(int(r["swap_used_mb"]) for r in w)),
        }

    p_35 = window_median(12.7, 29.2)   # 1 awake, 35 frozen, zram 100% full
    p_10 = window_median(40.2, 59.2)   # 1 awake, 10 frozen (9 normal + 1 post-result), zram 9 GB free
    p_1 = window_median(67.7, 160.7)   # 1 awake, 1 frozen (post-result), 100 unloaded

    def diff(a: dict, b: dict, tabs: int) -> dict:
        d_procs = a["procs"] - b["procs"]
        d_pss = a["pss_mb"] - b["pss_mb"]
        d_sw = a["swap_pss_mb"] - b["swap_pss_mb"]
        d_tot = a["total_mb"] - b["total_mb"]
        return {
            "tabs": tabs,
            "procs_total": round(d_procs, 1),
            "procs_per_tab": round(d_procs / tabs, 2),
            "pss_mb_total": round(d_pss, 1),
            "pss_mb_per_tab": round(d_pss / tabs, 1),
            "swap_pss_mb_total": round(d_sw, 1),
            "swap_pss_mb_per_tab": round(d_sw / tabs, 1),
            "total_mb": round(d_tot, 1),
            "total_mb_per_tab": round(d_tot / tabs, 1),
        }

    return {
        "plateau_35_frozen": p_35,
        "plateau_10_frozen": p_10,
        "plateau_1_frozen_100_unloaded": p_1,
        "delta_25_early_tabs": diff(p_35, p_10, 25),
        "delta_9_normal_tabs": diff(p_10, p_1, 9),
    }


def analyze_fix_a() -> dict:
    srows = load_csv(FIX_A / "samples.csv")
    at_7m = srows[14]  # t=7.0m, 40 tabs loaded
    at_peak = max(srows, key=lambda r: float(r["total_pss_mb"]))
    at_end = srows[-1]

    def proc_breakdown(r: dict[str, str]) -> dict:
        return {
            "min": round(float(r["run_s"]) / 60.0, 1),
            "procs": int(r["procs"]),
            "total_pss_mb": round(float(r["total_pss_mb"]), 1),
            "total_swap_mb": round(float(r["total_swap_mb"]), 1),
            "shell_pss_mb": round(float(r["shell_pss_mb"]), 1),
            "gpu_pss_mb": round(float(r["gpu_pss_mb"]), 1),
            "network_pss_mb": round(float(r["network_pss_mb"]), 1),
            "image_pss_mb": round(float(r["image_pss_mb"]), 1),
            "media_pss_mb": round(float(r["media_pss_mb"]), 1),
            "media_unscoped_pss_mb": round(float(r["media_unscoped_pss_mb"]), 1),
            "other_pss_mb": round(float(r["other_pss_mb"]), 1),
            "renderer_anon_mb": round(float(r["renderer_anon_mb"]), 1),
            "scopes_anon_mb": round(float(r["scopes_anon_mb"]), 1),
            "shell_cg_anon_mb": round(float(r["shell_cg_anon_mb"]), 1),
            "zram_orig_mb": round(float(r["zram_orig_mb"]), 1),
            "zram_compr_mb": round(float(r["zram_compr_mb"]), 1),
        }

    # Per-tab breakdown at t=7.0m (all 40 loaded)
    with gzip.open(FIX_A / "tabs.csv.gz", "rt", newline="") as f:
        trows = list(csv.DictReader(f))
    t7 = [r for r in trows if 410 <= float(r["run_s"]) <= 430]
    multi = [r for r in t7 if int(r["procs"]) > 2]
    single = [r for r in t7 if int(r["procs"]) <= 2]

    # Kernel memory per frozen scope from memstat.log.gz (idx=12, steady compressed)
    by_ts: dict[int, list[dict[str, str]]] = defaultdict(list)
    with gzip.open(FIX_A / "memstat.log.gz", "rt") as f:
        for line in f:
            parts = line.strip().split()
            if len(parts) < 4:
                continue
            ts = int(parts[0])
            kv = {"scope": parts[1]}
            for p in parts[2:]:
                if "=" in p:
                    k, v = p.split("=", 1)
                    kv[k] = v
            by_ts[ts].append(kv)
    ts_list = sorted(by_ts.keys())
    steady_frozen = [r for r in by_ts[ts_list[12]] if r.get("frozen") == "1"]
    kernel_per_scope_mb = round(
        sum(int(r.get("kernel", 0)) for r in steady_frozen) / max(1, len(steady_frozen)) / 1e6, 2
    )
    pt_per_scope_mb = round(
        sum(int(r.get("pagetables", 0)) for r in steady_frozen) / max(1, len(steady_frozen)) / 1e6, 2
    )
    kstk_per_scope_mb = round(
        sum(int(r.get("kernel_stack", 0)) for r in steady_frozen) / max(1, len(steady_frozen)) / 1e6, 2
    )
    slab_per_scope_mb = round(
        sum(int(r.get("slab", 0)) for r in steady_frozen) / max(1, len(steady_frozen)) / 1e6, 2
    )

    return {
        "at_peak_load": proc_breakdown(at_peak),
        "at_7m_all_40_loaded": proc_breakdown(at_7m),
        "at_26_5m_steady": proc_breakdown(at_end),
        "tabs_at_7m": {
            "multi_proc_gt2_count": len(multi),
            "multi_proc_gt2_procs": sum(int(r["procs"]) for r in multi),
            "multi_proc_gt2_total_mb": round(
                sum(float(r["private_mb"]) + float(r["swap_mb"]) for r in multi), 1
            ),
            "single_le2_count": len(single),
            "single_le2_procs": sum(int(r["procs"]) for r in single),
            "single_le2_median_total_mb": round(
                statistics.median(float(r["private_mb"]) + float(r["swap_mb"]) for r in single), 1
            ),
        },
        "steady_compressed_scope_kernel_mb": {
            "scopes": len(steady_frozen),
            "kernel_mb_per_scope": kernel_per_scope_mb,
            "pagetables_mb_per_scope": pt_per_scope_mb,
            "kernel_stack_mb_per_scope": kstk_per_scope_mb,
            "slab_mb_per_scope": slab_per_scope_mb,
            "anon_mb_total": round(sum(int(r.get("anon", 0)) for r in steady_frozen) / 1e6, 2),
            "file_mb_total": round(sum(int(r.get("file", 0)) for r in steady_frozen) / 1e6, 2),
            "shmem_mb_total": round(sum(int(r.get("shmem", 0)) for r in steady_frozen) / 1e6, 2),
            "swap_mb_total": round(sum(int(r.get("swap", 0)) for r in steady_frozen) / 1e6, 1),
        },
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--out",
        type=Path,
        default=None,
        help="Optional output path to write JSON (default: stdout only, leaves raw/summary.json untouched).",
    )
    args = parser.parse_args()

    out = {
        "showcase": {
            "local_ravel": summarize_showcase("local-2026-12-17/ravel", RAW / "local-2026-12-17-ravel-samples.csv"),
            "local_helium": summarize_showcase("local-2026-12-17/helium", RAW / "local-2026-12-17-helium-samples.csv"),
            "cloud_ravel": summarize_showcase("cloud-2026-12-16/ravel", RAW / "cloud-2026-12-16-ravel-samples.csv"),
            "cloud_chromium": summarize_showcase("cloud-2026-12-16/chromium", RAW / "cloud-2026-12-16-chromium-samples.csv"),
        },
        "local_natural_experiment": analyze_local_natural_experiment(),
        "fix_a_breakdown": analyze_fix_a(),
    }
    rendered = json.dumps(out, indent=2) + "\n"
    if args.out is not None:
        args.out.write_text(rendered)
    else:
        print(rendered, end="")


if __name__ == "__main__":
    main()
