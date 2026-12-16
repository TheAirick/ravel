#!/usr/bin/env python3
"""Helpers for scripts/matrix/run.sh: read the matrix file, estimate cost, write the report.

  matrix.py rows FILE [--select ID,ID]       row ids, in file order
  matrix.py row-env FILE ID                  shell assignments for one row (for eval)
  matrix.py estimate FILE [--select ...] [--hours H]
  matrix.py report OUTDIR [--out FILE]       the combined Markdown results from a run directory

Standard library only (Python 3.11+, for tomllib).
"""

from __future__ import annotations

import argparse
import json
import re
import shlex
import sys
import tomllib
from pathlib import Path

DESKTOPS = ["weston", "sway", "kde", "gnome", "hyprland"]
DESKTOP_NAMES = {"weston": "Weston", "sway": "Sway", "kde": "KDE (KWin)", "gnome": "GNOME (Mutter)",
                 "hyprland": "Hyprland", "offscreen": "offscreen"}
DISK_USD_PER_GB_HOUR = 0.10 / 730
# Each VM's external IPv4 address (Spot VM rate).
IPV4_USD_PER_HOUR = 0.0025
# Every VM deletes itself after this long (MATRIX_MAX_RUN), so a row can never cost more.
MAX_ROW_HOURS = 2.0
# A full row (setup, offscreen pass, 2-5 desktops) takes about this long, including boot and setup.
DEFAULT_ROW_HOURS = 1.25


def load(path: str) -> list[dict]:
    data = tomllib.loads(Path(path).read_text())
    defaults = data.get("defaults", {})
    rows = []
    for raw in data.get("row", []):
        row = dict(defaults)
        row.update(raw)
        row.setdefault("gpu", "")
        row.setdefault("min_cpu_platform", "")
        row.setdefault("skip", "")
        row.setdefault("render_node", "")
        row.setdefault("desktops", [])
        bad = [d for d in row["desktops"] if d not in DESKTOPS]
        if bad:
            sys.exit(f"matrix: row {row['id']}: unknown desktop(s) {bad}")
        if not re.fullmatch(r"[a-z0-9-]{1,30}", row["id"]):
            sys.exit(f"matrix: row id {row['id']!r} must be 1-30 of a-z 0-9 -")
        rows.append(row)
    return rows


def select(rows: list[dict], sel: str | None) -> list[dict]:
    if not sel or sel == "all":
        return rows
    want = [s for s in sel.split(",") if s]
    ids = {r["id"] for r in rows}
    missing = [w for w in want if w not in ids]
    if missing:
        sys.exit(f"matrix: no such row(s): {', '.join(missing)} (rows: {', '.join(r['id'] for r in rows)})")
    return [r for r in rows if r["id"] in want]


def cmd_rows(a) -> None:
    for r in select(load(a.file), a.select):
        print(r["id"])


def cmd_row_env(a) -> None:
    row = next((r for r in load(a.file) if r["id"] == a.id), None)
    if row is None:
        sys.exit(f"matrix: no row {a.id}")
    project, _, family = row["image"].partition("/")
    out = {
        "ROW_ID": row["id"], "ROW_TITLE": row["title"], "MACHINE": row["machine"],
        "MIN_CPU": row["min_cpu_platform"], "GPU": row["gpu"], "ZONES": " ".join(row["zones"]),
        "IMAGE_PROJECT": project, "IMAGE_FAMILY": family, "SSH_USER": row["ssh_user"],
        "DISTRO": row["distro"], "DESKTOPS": " ".join(row["desktops"]), "DISK_GB": str(row["disk_gb"]),
        "USD_PER_HOUR": str(row["usd_per_hour"]), "ROW_SKIP": row["skip"], "RENDER_NODE": row["render_node"],
    }
    for k, v in out.items():
        print(f"{k}={shlex.quote(v)}")


def row_hourly(row: dict) -> float:
    return float(row["usd_per_hour"]) + float(row["disk_gb"]) * DISK_USD_PER_GB_HOUR + IPV4_USD_PER_HOUR


def cmd_estimate(a) -> None:
    rows = select(load(a.file), a.select)
    total = cap = 0.0
    print(f"{'row':22} {'$/h':>7} {'hours':>6} {'$':>7}")
    for r in rows:
        if r["skip"]:
            print(f"{r['id']:22} {'-':>7} {'-':>6} {'0.00':>7}  (skip: {r['skip'][:50]})")
            continue
        h = a.hours
        usd = row_hourly(r) * h
        total += usd
        cap += row_hourly(r) * MAX_ROW_HOURS
        print(f"{r['id']:22} {row_hourly(r):7.3f} {h:6.2f} {usd:7.2f}")
    print(f"{'total':22} {'':7} {'':6} {total:7.2f}")
    print(f"at most (every VM running its full {MAX_ROW_HOURS:g} h before it deletes itself): ${cap:.2f}")
    print(f"ESTIMATE_USD={total:.2f}")
    print(f"CAP_USD={cap:.2f}")


# ---------------------------------------------------------------- report

def read_tsv(path: Path) -> list[dict]:
    out = []
    if not path.exists():
        return out
    for line in path.read_text(errors="replace").splitlines():
        parts = line.split("\t")
        if len(parts) < 4:
            continue
        out.append({"name": parts[0], "status": parts[1], "secs": parts[2], "detail": parts[3]})
    return out


def read_env(path: Path) -> dict:
    env = {}
    if path.exists():
        for line in path.read_text().splitlines():
            if "=" in line:
                k, _, v = line.partition("=")
                env[k] = v
    return env


def kind(status: str) -> str:
    return status.split("(")[0].strip()


def cell(status: str, note: str = "") -> str:
    note = note.replace("|", "/").strip()
    return f"**{status}**" + (f" {note}" if note else "") if kind(status) != "PASS" else ("PASS" + (f" {note}" if note else ""))


def aggregate(results: list[dict], label: str = "") -> tuple[str, str]:
    """Worst of a group: ERROR > CRASH > FAIL > SKIP > PASS; never PASS if anything was skipped."""
    if not results:
        return "SKIP(not run)", ""
    n = len(results)
    errors = [r for r in results if kind(r["status"]) == "ERROR"]
    if errors:
        return errors[0]["status"], f"{len(errors)}/{n}"
    crashed = [r for r in results if kind(r["status"]) == "CRASH"]
    failed = [r for r in results if kind(r["status"]) == "FAIL"]
    skipped = [r for r in results if kind(r["status"]).startswith("SKIP")]
    if crashed or failed:
        bad = crashed + failed
        names = ", ".join(short(r["name"]) for r in bad[:4]) + (", …" if len(bad) > 4 else "")
        return ("CRASH" if crashed else "FAIL"), f"{len(bad)}/{n}: {names}"
    if skipped:
        reasons = sorted({skip_reason(r) for r in skipped})
        return f"SKIP({len(skipped)}/{n}: {'; '.join(reasons)[:80]})", ""
    return "PASS", f"{n}/{n}"


def skip_reason(r: dict) -> str:
    m = re.match(r"SKIP\((.*)\)", r["status"])
    return m.group(1) if m else (r["detail"] or "skipped")


def short(name: str) -> str:
    name = re.sub(r"^ravel-shell ", "", name)
    name = re.sub(r"^ravel-(.*)-tests$", r"\1", name)
    name = name.replace("--verify-", "")
    return name


def gate_groups(results: list[dict]) -> dict[str, list[dict]]:
    g = {"cxx": [], "smoke": [], "verify": [], "resume": [], "pre": []}
    for r in results:
        n = r["name"]
        if re.match(r"ravel-.*-tests$", n):
            g["cxx"].append(r)
        elif "smoke-test" in n:
            g["smoke"].append(r)
        elif n.startswith("--verify-resume"):
            g["resume"].append(r)
        elif n.startswith("--verify-"):
            g["verify"].append(r)
        else:
            g["pre"].append(r)
    return g


DESKTOP_GATES = ["smoke test (as shipped)", "compositor starts", "graphics info", "smoke test (Wayland)", "render check",
                 "pixel check (rounded corners)", "startup cold", "startup warm", "GPU-probe cache",
                 "compositor stayed up"]


def row_died(d: Path, meta: dict) -> str:
    """'' if the row's test script ran to its end, else why not (it never PASSes then)."""
    rc = meta.get("ROW_RC", "")
    log = d / "row.log"
    finished = log.exists() and "[matrix] done:" in log.read_text(errors="replace")
    if rc not in ("", "0"):
        return f"test script exited {rc} part-way"
    if not finished:
        return "test script stopped part-way (no end line in row.log)"
    return ""


def fill_missing(results: list[dict], expected: list[str], why: str) -> list[dict]:
    """Adds SKIP(not run: why) for every expected step the results don't have."""
    have = {r["name"] for r in results}
    return results + [{"name": n, "status": f"SKIP(not run: {why})", "secs": "0", "detail": ""}
                      for n in expected if n not in have]


def gl_shimmed(sysinfo: dict) -> bool:
    return sysinfo.get("GL_DRIVERS", "").startswith("linked by the matrix")


GL_NOTE = "GL driver supplied by the matrix"
UDMABUF_NOTE = "udmabuf given"


def udmabuf_given(gpu_env: dict) -> bool:
    """KWin 6 on a machine with no DRM render node: the matrix gave it /dev/udmabuf (bug 5)."""
    return "/dev/udmabuf" in gpu_env.get("COMPOSITOR", "")


def report_header(out: Path, run: dict) -> str:
    """Which build and which workarounds the tables below ran with."""
    h = []
    inv = out / "invocations.log"
    if inv.exists():
        h.append("Invocations into this run directory (run id, commit, rows, estimate, actual):\n")
        h += [f"- `{line}`" for line in inv.read_text().splitlines() if line.strip()]
        h.append("")
    else:
        h.append(f"Run `{run.get('RUN_ID', '?')}` of commit `{run.get('COMMIT', '?')}`.\n")
    if run.get("RAVEL_PORTABLE"):
        h.append(f"- Ravel under test: `.#ravel` `{run.get('RAVEL', '?')}` on NixOS rows, `.#ravel-portable` "
                 f"`{run['RAVEL_PORTABLE']}` (ships Mesa) on the other distros, and `{run.get('TESTS', '?')}`.")
    else:
        h.append(f"- Ravel under test: `{run.get('RAVEL', '?')}` and `{run.get('TESTS', '?')}`.")
    fx = run.get("FIXTURES_NOT_IN_CLOSURE", "").strip()
    if run.get("FIXTURES_SCAN", "ok") != "ok":
        h.append("- The scan for test fixtures missing from the ravel-tests closure **failed**: none were shipped, "
                 "so C++ tests that need them may fail for that reason.")
    elif fx:
        h.append(f"- The C++ tests ran with fixtures the matrix **shipped separately** (not in the ravel-tests "
                 f"closure, bug 2): `{fx}`.")
    if run.get("GL_DRIVERS"):
        h.append(f"- GL driver workaround **on**: after \"smoke test (as shipped)\", rows without a native "
                 f"/run/opengl-driver ran with Mesa from Ravel's nixpkgs linked there (`{run['GL_DRIVERS']}`). "
                 f"Those cells say \"{GL_NOTE}\".")
    else:
        h.append("- GL driver workaround **off** (`--no-gl-shim`): every desktop check ran with the package as shipped.")
    if run.get("REPEAT_FLAKY", "0") not in ("", "0"):
        h.append(f"- `--repeat-flaky {run['REPEAT_FLAKY']}`: the checks that used to be flaky ran that many more times "
                 "(table at the end).")
    return "\n".join(h) + "\n"


def cmd_report(a) -> None:
    out = Path(a.outdir)
    run = read_env(out / "run.env")
    rows_dir = out / "rows"
    rows = []
    for d in sorted(rows_dir.iterdir()) if rows_dir.exists() else []:
        if not d.is_dir():
            continue
        meta = read_env(d / "meta.env")
        if not meta:
            continue
        order = int(meta.get("ORDER", "999"))
        rows.append((order, d, meta))
    rows.sort(key=lambda t: t[0])

    lines: list[str] = []
    w = lines.append
    total_usd = sum(float(m.get("USD", "0") or 0) for _, _, m in rows)

    # ---- combined table
    w("| Machine | CPU | Distro | GPU | host and test setup | C++ tests | smoke | offscreen --verify-* gates | --verify-resume | "
      + " | ".join(DESKTOP_NAMES[d] for d in DESKTOPS) + " | Cost |")
    w("| " + " | ".join(["---"] * (10 + len(DESKTOPS))) + " |")
    per_gate_cols: list[str] = []
    per_gate: dict[str, dict[str, dict]] = {}
    desktop_rows: list[tuple[str, str, dict[str, dict], dict]] = []
    for _, d, meta in rows:
        rid = meta.get("ROW_ID", d.name)
        title = meta.get("ROW_TITLE", rid)
        status = meta.get("STATUS", "")
        sysinfo = read_env(d / "sysinfo.env")
        cpu = sysinfo.get("CPU_PLATFORM") or sysinfo.get("CPU_MODEL", meta.get("MACHINE", ""))
        flags = []
        if sysinfo.get("AVX512") == "yes":
            flags.append("AVX-512")
        if sysinfo.get("AMX") == "yes":
            flags.append("AMX")
        cpu_cell = f"{cpu}" + (f" ({', '.join(flags)})" if flags else "") + (f", {sysinfo['NPROC']} vCPU, {sysinfo.get('MEM_GB', '?')} GB" if sysinfo.get("NPROC") else "")
        distro = sysinfo.get("OS", meta.get("DISTRO", ""))
        if meta.get("RAVEL_PACKAGE"):
            distro += f" (`.#{meta['RAVEL_PACKAGE']}`)"
        if sysinfo:
            gpu = sysinfo.get("GPU", "") or "none (Mesa software)"
        else:  # the row never ran: say what it asked for
            gpu = meta.get("GPU") or ("nvidia-l4 (built into G2)" if meta.get("MACHINE", "").startswith("g2-")
                                      else "none (Mesa software)")
        if sysinfo.get("NVIDIA_DRIVER"):
            gpu += f", driver {sysinfo['NVIDIA_DRIVER']}"
        cost = f"${float(meta.get('USD', '0') or 0):.3f}"
        if status in ("skip", "nocapacity", "error", "preempted"):
            reason = meta.get("REASON", status)
            label = {"skip": f"SKIP({reason})", "nocapacity": f"SKIP(no capacity: {reason})",
                     "error": f"ERROR(setup failed: {reason})", "preempted": f"SKIP(Spot VM preempted: {reason})"}[status]
            off = read_tsv(d / "results-offscreen.tsv")
            if not off:
                # The reason once, in the first column; the other cells point back to it.
                wanted = meta.get("DESKTOPS", "").split()
                rest = [cell("SKIP(row skipped)")] * 4 + [
                    cell("SKIP(row skipped)" if desk in wanted else "SKIP(not in covering set)") for desk in DESKTOPS]
                w(f"| {title} | {cpu_cell if sysinfo else meta.get('MACHINE', '')} | {distro} | {gpu} | "
                  + " | ".join([cell(label)] + rest) + f" | {cost} |")
                continue
        off = read_tsv(d / "results-offscreen.tsv")
        died = row_died(d, meta) if status == "ran" else ""
        exp = d / "expected-offscreen.txt"
        if exp.exists():
            off = fill_missing(off, [n for n in exp.read_text().splitlines() if n.strip()], died or "missing from the results")
        if died:
            off = [{"name": "test script finished", "status": f"ERROR({died})", "secs": "0",
                    "detail": "see row.log"}] + off
        shim = gl_shimmed(sysinfo)
        g = gate_groups(off)
        cells = []
        for key in ("pre", "cxx", "smoke", "verify", "resume"):
            st, note = aggregate(g[key]) if off else ("SKIP(not run)", "")
            cells.append(cell(st, note))
        wanted = meta.get("DESKTOPS", "").split()
        dcells = []
        drs: dict[str, dict] = {}
        for desk in DESKTOPS:
            res = read_tsv(d / f"results-{desk}.tsv")
            if desk not in wanted:
                dcells.append(cell("SKIP(not in covering set)"))
                continue
            if died:
                res = fill_missing(res, DESKTOP_GATES, died)
            st, note = aggregate(res)
            gp = read_env(d / f"gpu-{desk}.env")
            extra = gp.get("PATH_SHORT", "")
            udma = UDMABUF_NOTE if udmabuf_given(gp) and res else ""
            dcells.append(cell(st, "; ".join(x for x in (note, extra, GL_NOTE if shim and res else "", udma) if x)))
            drs[desk] = {r["name"]: r for r in res}
        desktop_rows.append((rid, title, drs, {"d": d, "shim": shim}))
        w(f"| {title} | {cpu_cell} | {distro} | {gpu} | " + " | ".join(cells + dcells) + f" | {cost} |")
        for r in off:
            if r["name"] not in per_gate_cols:
                per_gate_cols.append(r["name"])
            per_gate.setdefault(rid, {})[r["name"]] = r

    table = "\n".join(lines)
    lines.clear()

    # ---- every offscreen gate
    w("| Machine | " + " | ".join(short(c) for c in per_gate_cols) + " |")
    w("| " + " | ".join(["---"] * (1 + len(per_gate_cols))) + " |")
    for _, d, meta in rows:
        rid = meta.get("ROW_ID", d.name)
        if rid not in per_gate:
            continue
        cells = []
        for c in per_gate_cols:
            r = per_gate[rid].get(c)
            cells.append(cell(r["status"]) if r else cell("SKIP(not run)"))
        w(f"| {rid} | " + " | ".join(cells) + " |")
    full_table = "\n".join(lines)
    lines.clear()

    # ---- desktops
    # Leave out checks no row ran (e.g. one added after these rows ran).
    gates = [gname for gname in DESKTOP_GATES if any(gname in res for _, _, drs, _ in desktop_rows for res in drs.values())]
    w("| Machine · desktop | " + " | ".join(gates) + " | GPU path the shell picked |")
    w("| " + " | ".join(["---"] * (2 + len(gates))) + " |")
    for rid, title, drs, ctx in desktop_rows:
        for desk, res in drs.items():
            cells = []
            for gname in gates:
                r = res.get(gname)
                if not r:
                    cells.append(cell("SKIP(not run)"))
                    continue
                note = ""
                if gname.startswith("startup") and kind(r["status"]) == "PASS":
                    note = r["detail"]
                elif kind(r["status"]) not in ("PASS",) and not r["status"].startswith("SKIP("):
                    note = r["detail"][:120]
                cells.append(cell(r["status"], note))
            gp = read_env(ctx["d"] / f"gpu-{desk}.env")
            path = gp.get("PATH_LONG", "unknown")
            notes = [n for n in (GL_NOTE if ctx["shim"] else "", UDMABUF_NOTE if udmabuf_given(gp) else "") if n]
            label = f"{rid} · {DESKTOP_NAMES[desk]}" + (f" ({'; '.join(notes)})" if notes else "")
            w(f"| {label} | " + " | ".join(cells) + f" | {path} |")
    desk_table = "\n".join(lines)
    lines.clear()

    # ---- repeated runs (--repeat-flaky N)
    for _, d, meta in rows:
        for r in read_tsv(d / "results-repeat.tsv"):
            if not lines:
                w("| Machine | Check | Result | Runs | Time |")
                w("| --- | --- | --- | --- | --- |")
            w(f"| {meta.get('ROW_ID', d.name)} | {r['name']} | {cell(r['status'])} | {r['detail']} | {r['secs']} s |")
    repeat_table = "\n".join(lines)

    res = {
        "combined": table, "full": full_table, "desktops": desk_table, "repeat": repeat_table,
        "total_usd": f"{total_usd:.3f}",
        "run": run,
    }
    text = json.dumps(res, indent=1) if a.json else (
        "## Build and workarounds\n\n" + report_header(out, run) + "\n## Combined results\n\n" + table + "\n\n## Every offscreen gate\n\n" + full_table
        + "\n\n## Desktops\n\n" + desk_table
        + (f"\n\n## Repeated runs of the checks that were flaky\n\n{repeat_table}" if repeat_table else "")
        + f"\n\nVM cost of this run directory: ${total_usd:.3f}\n")
    if a.out:
        Path(a.out).write_text(text)
    print(text)


def main() -> int:
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("rows"); p.add_argument("file"); p.add_argument("--select"); p.set_defaults(fn=cmd_rows)
    p = sub.add_parser("row-env"); p.add_argument("file"); p.add_argument("id"); p.set_defaults(fn=cmd_row_env)
    p = sub.add_parser("estimate"); p.add_argument("file"); p.add_argument("--select")
    p.add_argument("--hours", type=float, default=DEFAULT_ROW_HOURS); p.set_defaults(fn=cmd_estimate)
    p = sub.add_parser("report"); p.add_argument("outdir"); p.add_argument("--out"); p.add_argument("--json", action="store_true")
    p.set_defaults(fn=cmd_report)
    a = ap.parse_args()
    a.fn(a)
    return 0


if __name__ == "__main__":
    sys.exit(main())
