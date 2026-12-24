#!/usr/bin/env python3
"""RAV-307: how often a real loss would be called "about the same", worked out from the saved runs in this folder.

    python3 docs/investigations/rav-307-build-figures/can_miss.py        (about 15 seconds; measures nothing)

It invents pairs of builds, one really worse by a known amount, whose runs differ as much as the saved runs of nightly 12
did, and judges them with the real rules of scripts/bench/build_figures.py. The runs are drawn in two ways: spread
like a bell curve, and picked from the saved differences. The table shows the share that was missed, both ways.
"""
import json
import random
import statistics
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2] / "scripts" / "bench"))
sys.dont_write_bytecode = True
import build_figures as bf  # noqa: E402

SAVED = (("n13-vs-n12", "old"), ("handicap-vs-n12", "old"), ("n12-vs-n12", "new"), ("n12-vs-n12", "old"))  # all nightly 12
LOSSES = {"new_tab_ms": (2.0, 2.1, 2.2, 2.3, 2.5), "idle_cpu_pct": (0.04, 0.05, 0.06, 0.07, 0.08)}  # the rest in percent
PERCENT = (2, 3, 4, 5, 6, 7, 8, 10)
TRIES = 1000


def main() -> None:
    dice = random.Random(307)
    runs: dict[str, list[list[float]]] = {}
    for folder, build in SAVED:
        doc = {k: json.loads((HERE / folder / f"{k}.json").read_text()) for k in ("speed", "memory")}
        for key, v in bf.values(doc, build).items():
            runs.setdefault(key, []).append(v)
    for key, name, unit, _, higher_better, min_pct, min_abs in bf.FIGURES:
        middle = statistics.median(statistics.median(v) for v in runs[key])
        off = [x - statistics.median(v) for v in runs[key] for x in v]
        spread = (sum(x * x for x in off) / (len(off) - len(runs[key]))) ** 0.5
        n = len(runs[key][0])
        cells = []
        for loss in LOSSES.get(key, PERCENT):
            worse = loss if key in LOSSES else middle * loss / 100 * (-1 if higher_better else 1)
            missed = []
            for draw in (lambda: dice.gauss(0, spread), lambda: dice.choice(off)):
                miss = sum(bf.judge([middle + worse + draw() for _ in range(n)], [middle + draw() for _ in range(n)],
                                    higher_better, min_pct, min_abs)["verdict"] != "worse" for _ in range(TRIES))
                missed.append(f"{100 * miss / TRIES:.0f}")
            size = f"{loss}%" if key not in LOSSES else f"{loss} {'points' if unit == '%' else unit}"
            cells.append(f"{size}: {' / '.join(missed)}")
        print(f"{name} ({n} runs): missed in % of tries\n    " + ", ".join(cells), flush=True)


if __name__ == "__main__":
    main()
