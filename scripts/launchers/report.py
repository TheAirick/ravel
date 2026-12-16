#!/usr/bin/env python3
"""RAV-60: turns a launcher run (results.tsv + each row's packages.json) into report.md:
one row per launcher x distro with PASS/FAIL, the measured time and notes."""
import collections
import json
import os
import sys

CHECKS = ["connect", "list", "switch", "space", "deep", "hidden", "clean", "speed", "switch-off", "not-running", "disconnect"]
PACKAGE = {"rofi-script": ("rofi-wayland", "rofi"), "rofi-dmenu": ("rofi-wayland", "rofi"),
           "bemenu": ("bemenu",), "walker": ("walker",)}


def main(run_dir):
    env = {}
    try:
        with open(os.path.join(run_dir, "run.env")) as f:
            env = dict(l.rstrip("\n").split("=", 1) for l in f if "=" in l)
    except OSError:
        pass
    out_dir = os.path.join(run_dir, "out")
    rows = collections.OrderedDict()
    ravel = []
    with open(os.path.join(out_dir, "results.tsv")) as f:
        next(f)
        for line in f:
            parts = line.rstrip("\n").split("\t")
            if len(parts) < 6:
                continue
            row, launcher, check, status, ms, detail = parts[:6]
            if row == "ravel":
                ravel.append((check, status, ms, detail))
                continue
            rows.setdefault((launcher, row), []).append((check, status, ms, detail))
    meta = {}
    for d in os.listdir(os.path.join(out_dir, "rows")) if os.path.isdir(os.path.join(out_dir, "rows")) else []:
        try:
            with open(os.path.join(out_dir, "rows", d, "packages.json")) as f:
                meta[d] = json.load(f)
        except OSError:
            pass

    def version(launcher, row):
        pk = meta.get(row, {}).get("packages", {})
        if launcher == "krunner":
            # KRunner itself (Plasma) isn't installed: the runner is called over its D-Bus API,
            # org.kde.krunner1, exactly as KRunner calls it.
            return "org.kde.krunner1 over D-Bus (no Plasma)"
        if launcher == "walker" and pk.get("elephant", "-") != "-":
            return "walker %s, elephant %s" % (pk.get("walker", "?"), pk["elephant"])
        names = PACKAGE.get(launcher, (launcher.split("-")[0],))
        for n in names:
            v = pk.get(n)
            if v and v != "-":
                return "%s %s" % (n, v)
        return ""

    print("# RAV-60 launcher matrix: run %s" % env.get("RUN_ID", "?"))
    print()
    print("Commit %s; Ravel %s; nixpkgs %s." % (env.get("COMMIT", "?"), os.path.basename(env.get("RAVEL", "?")),
                                                env.get("NIXPKGS_REV", "?")[:12]))
    for r, m in meta.items():
        print("- %s: %s" % (r, m.get("os", "")))
    print()
    print("| Launcher | Distro | Package | Result | List time (500 tabs) | Checks | Notes |")
    print("|---|---|---|---|---|---|---|")
    order = ["walker", "rofi-script", "rofi-dmenu", "fuzzel", "wofi", "vicinae", "krunner", "ulauncher", "tofi", "bemenu", "anyrun"]
    keys = sorted(rows, key=lambda k: (order.index(k[0]) if k[0] in order else 99, ["arch", "fedora", "ubuntu", "nixpkgs"].index(k[1]) if k[1] in ("arch", "fedora", "ubuntu", "nixpkgs") else 9))
    totals = collections.Counter()
    for key in keys:
        launcher, row = key
        checks = rows[key]
        st = {c: s for c, s, _, _ in checks}
        if any(s == "SKIP" for c, s, _, _ in checks if c == "available"):
            note = next(d for c, s, _, d in checks if c == "available")
            print("| %s | %s | - | SKIP | - | - | %s |" % (launcher, row, note))
            totals["SKIP"] += 1
            continue
        failed = [c for c, s, _, _ in checks if s == "FAIL"]
        result = "FAIL" if failed else "PASS"
        totals[result] += 1
        speed = next((ms for c, s, ms, _ in checks if c == "speed" and ms), "")
        passed = sum(1 for c, s, _, _ in checks if s == "PASS")
        notes = "; ".join("%s: %s" % (c, d) for c, s, _, d in checks if s == "FAIL")
        print("| %s | %s | %s | %s | %s | %d/%d | %s |" % (launcher, row, version(launcher, row) or "-", result,
                                                         (speed + " ms") if speed else "-", passed, len(checks),
                                                         notes.replace("|", "/")[:400]))
    print()
    print("Totals: %s." % ", ".join("%d %s" % (n, k) for k, n in sorted(totals.items())))
    print()
    print("Ravel side:")
    for check, status, ms, detail in ravel:
        print("- %s: %s. %s" % (check, status, detail))
    print()
    print("Checks per launcher: %s (deep: picking a tab outside the 200 most relevant, only for the"
          " launchers that pass what you type to Ravel: Walker, KRunner, Ulauncher)." % ", ".join(CHECKS))
    if "VM_USD" in env:
        print()
        print("Spot VM: %s for %s min, about $%s." % (env.get("MACHINE"), env.get("VM_MINUTES"), env.get("VM_USD")))


if __name__ == "__main__":
    main(sys.argv[1])
