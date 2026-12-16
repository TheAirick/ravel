#!/usr/bin/env python3
"""Read-only process-tree memory/CPU sampler for the RAV-54 measurement (runs inside the bwrap sandbox).

snap <rootpid> <label>        one JSON line: every descendant with PSS, private, SwapPss, RSS, CPU ticks
peak <rootpid> <out.json>     sample every 50 ms until root exits; write peak PSS / private / process count
"""
import json, os, sys, time


def children_map():
    m = {}
    for d in os.listdir("/proc"):
        if not d.isdigit():
            continue
        try:
            with open(f"/proc/{d}/stat") as f:
                s = f.read()
            rest = s[s.rindex(")") + 2:].split()
            m.setdefault(int(rest[1]), []).append(int(d))
        except Exception:
            pass
    return m


def tree(root):
    m = children_map()
    out, stack = [], [root]
    while stack:
        p = stack.pop()
        out.append(p)
        stack.extend(m.get(p, []))
    return out


def rollup(pid):
    r = {}
    try:
        with open(f"/proc/{pid}/smaps_rollup") as f:
            for line in f:
                parts = line.split()
                if len(parts) >= 2 and parts[0].endswith(":") and parts[1].isdigit():
                    r[parts[0][:-1]] = int(parts[1])
    except Exception:
        return None
    return r


def info(pid):
    try:
        comm = open(f"/proc/{pid}/comm").read().strip()
        s = open(f"/proc/{pid}/stat").read()
        rest = s[s.rindex(")") + 2:].split()
        ticks = int(rest[11]) + int(rest[12])
    except Exception:
        return None
    r = rollup(pid) or {}
    return {
        "pid": pid,
        "comm": comm,
        "pss_kb": r.get("Pss", 0),
        "private_kb": r.get("Private_Clean", 0) + r.get("Private_Dirty", 0),
        "swappss_kb": r.get("SwapPss", 0),
        "rss_kb": r.get("Rss", 0),
        "ticks": ticks,
    }


def snap(root, label):
    procs = [i for i in (info(p) for p in tree(root)) if i and i["comm"] not in ("bash", "sh", "sleep", "python3")]
    tot = lambda k: sum(p[k] for p in procs)
    print(json.dumps({
        "label": label,
        "t": time.time(),
        "n": len(procs),
        "pss_kb": tot("pss_kb"),
        "private_kb": tot("private_kb"),
        "rss_kb": tot("rss_kb"),
        "swappss_kb": tot("swappss_kb"),
        "ticks": tot("ticks"),
        "procs": procs,
    }), flush=True)


def peak(root, out):
    best = {"pss_kb": 0, "private_kb": 0, "n": 0}
    while os.path.exists(f"/proc/{root}"):
        procs = [i for i in (info(p) for p in tree(root)) if i]
        pss = sum(p["pss_kb"] for p in procs)
        priv = sum(p["private_kb"] for p in procs)
        best["pss_kb"] = max(best["pss_kb"], pss)
        best["private_kb"] = max(best["private_kb"], priv)
        best["n"] = max(best["n"], len(procs))
        time.sleep(0.05)
    json.dump(best, open(out, "w"))


if __name__ == "__main__":
    if sys.argv[1] == "snap":
        snap(int(sys.argv[2]), sys.argv[3])
    elif sys.argv[1] == "peak":
        peak(int(sys.argv[2]), sys.argv[3])
