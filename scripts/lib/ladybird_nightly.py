#!/usr/bin/env python3
"""Pure logic for scripts/ladybird-nightly.sh (RAV-59): no network, no Nix, no cloud.

Everything here is testable offline (tests/ladybird-nightly/test_ladybird_nightly.py):

  verdict      the run's facts -> pass / build-broke / tests-regressed / infra-error / incomplete (+ exit code)
  decide       one patch's state + its regression-test result -> keep / drop / stop
  header       a patch file's header fields (Why, Upstream, Test, Drop-when)
  areas        a `git log --format='%h%x09%cs%x09%s'` dump -> commits grouped by engine area
  compare      two results tables (cloud-test / smoke) -> what broke, what got fixed, faster/slower
  report       facts.json -> the Markdown + JSON report, and the engine change fragment

Only the Python standard library is used.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

# ---- verdicts -----------------------------------------------------------------------------------

EXIT_CODES = {
    "pass": 0,
    "up-to-date": 0,
    "build-broke": 10,
    "tests-regressed": 11,
    "infra-error": 12,
    "incomplete": 13,
}

# Exit codes of scripts/cloud-build.sh / cloud-test.sh that mean "the machine", not "the code".
# 65 is runic-cloud-build's "built, but it could not be copied back".
INFRA_RCS = {65, 69, 70, 71, 75, 129, 130, 143}

# cloud-test.sh exits 0 when every step passed and 1 when a step failed; anything else (a usage
# error, no D-Bus, an OOM kill, a dropped SSH connection) means its table can't be trusted.
TEST_RCS_WITH_TABLE = {0, 1}


def verdict(facts: dict) -> tuple[str, str]:
    """Classify a run. Returns (verdict, one-line reason).

    `pass` needs positive evidence of a complete run: the build, a cloud-test table that exists and
    agrees with cloud-test's exit code, a baseline table of the current pin, and the smoke. Anything
    missing is `infra-error` (it didn't happen) or `incomplete` (it was skipped on purpose); never
    `pass`.

    facts keys (all optional):
      up_to_date: bool                 the pin already is the requested commit
      infra: str                       a setup/network/VM problem that stopped the run
      already_regressed: str           this pin already regressed on this base in an earlier run
      build_rc: int                    exit code of the cloud build (0 = built)
      build_step: str                  which build failed (for the reason)
      patch_stop: str                  a patch no longer applies and its test still fails
      patch_header_problems: [str]     queue patches whose header lacks Why/Test/Drop-when
      patch_unresolved: [str]          patches left out without a decision to drop them
      patch_tests_failed: [str]        kept patches whose regression test fails with them applied
      skipped: [str]                   parts skipped on purpose (--skip-tests, --no-baseline, ...)
      test_rc: int                     exit code of cloud-test.sh on the new pin (absent = not run)
      tests_rows / tests_failing: int  rows of its table, and how many are not PASS or SKIP
      baseline_rows: int               rows of the current pin's table
      test_build_failed: bool          the table's nix build row failed
      regressions: [str]               steps that passed on the current pin and don't now (missing
                                       rows and PASS -> SKIP included)
      new_failures_no_baseline: [str]  failing steps the baseline has no row for
      smoke_rc: int, smoke_rows: int   scripts/ladybird-smoke.sh's exit code and table rows
      smoke_regressions: [str]         smoke cases that broke (see smoke_regressions())
      off_main: str                    the base is not the main branch's tip: nothing to merge
      main_moved: str                  main moved during the run: what was tested isn't main now
    """
    if facts.get("up_to_date"):
        return "up-to-date", "the pin already is the newest Ladybird commit"
    if facts.get("infra"):
        return "infra-error", facts["infra"]
    if facts.get("already_regressed"):
        return "tests-regressed", facts["already_regressed"]
    if facts.get("patch_stop"):
        return "build-broke", facts["patch_stop"]
    if facts.get("patch_header_problems"):
        return "build-broke", "patch header incomplete: " + "; ".join(facts["patch_header_problems"])
    rc = facts.get("build_rc")
    if rc is not None and rc != 0:
        if rc in INFRA_RCS:
            return "infra-error", "the cloud builder was unavailable during %s (exit %d)" % (
                facts.get("build_step", "the build"), rc)
        return "build-broke", "%s failed (exit %d)" % (facts.get("build_step", "the build"), rc)
    if rc is None:
        return "infra-error", "the build did not run"
    if facts.get("patch_unresolved"):
        return "infra-error", "patches left out with no decision: " + ", ".join(facts["patch_unresolved"])
    skipped = list(facts.get("skipped") or [])
    tests_run = "tests" not in skipped

    if tests_run:
        test_rc = facts.get("test_rc")
        if test_rc is None:
            return "infra-error", "the cloud test did not run"
        if test_rc in INFRA_RCS:
            return "infra-error", "cloud-test lost the cloud builder (exit %d)" % test_rc
        if test_rc not in TEST_RCS_WITH_TABLE:
            return "infra-error", "cloud-test exited %d, so its results can't be trusted" % test_rc
        rows, failing = facts.get("tests_rows") or 0, facts.get("tests_failing") or 0
        if not rows:
            return "infra-error", "cloud-test (exit %d) wrote no results table" % test_rc
        if test_rc == 0 and failing:
            return "infra-error", "cloud-test exited 0 but its table has %d failing step(s)" % failing
        if test_rc == 1 and not failing:
            return "infra-error", "cloud-test exited 1 but its table has no failing step (truncated?)"
        if facts.get("test_build_failed"):
            return "build-broke", "the cloud-test build of .#ravel .#ravel-tests failed"

    # Failures that need no baseline to be sure of: a step that passed on the current pin, a smoke
    # case that broke, a kept patch whose test fails.
    broken = list(facts.get("regressions") or [])
    broken += ["smoke: " + x for x in facts.get("smoke_regressions") or []]
    broken += ["patch test: " + x for x in facts.get("patch_tests_failed") or []]
    if broken:
        return "tests-regressed", "now failing: " + ", ".join(broken)
    # The baseline was meant to run and didn't: a failing step may have failed before too, so
    # nothing is known (not "regressed", and never "pass").
    if tests_run and "baseline" not in skipped and not facts.get("baseline_rows"):
        return "infra-error", "no baseline: the current pin's results are needed to call a pass"
    if facts.get("new_failures_no_baseline"):
        return "tests-regressed", "now failing (no current-pin result to excuse them): " + ", ".join(
            facts["new_failures_no_baseline"])
    if "smoke" not in skipped:
        if facts.get("smoke_rc") is None or not facts.get("smoke_rows"):
            return "infra-error", "the smoke produced no results table (exit %s)" % facts.get("smoke_rc", "none")
        if facts["smoke_rc"] not in (0, 1):
            return "infra-error", "the smoke exited %d (it could not run its cases)" % facts["smoke_rc"]
    if skipped:
        return "incomplete", "not a full run (skipped: %s), so not a pass" % ", ".join(skipped)
    if facts.get("off_main"):
        return "incomplete", facts["off_main"]
    if facts.get("main_moved"):
        return "infra-error", facts["main_moved"]
    return "pass", "built and every test that passed on the current pin still passes"


# ---- patch queue --------------------------------------------------------------------------------

PATCH_STATES = ("applies", "upstream", "conflict")


def decide(state: str, test_passes_without: bool | None) -> tuple[str, str]:
    """What to do with one patch on a bump.

    state: "applies" (applies cleanly, in order), "upstream" (the new source already contains
    the change: it reverse-applies), "conflict" (neither).
    test_passes_without: its regression test's result on the engine built *without* it, or None
    when that test was not run (a patch that applies is built in, so its test isn't needed).
    """
    if state not in PATCH_STATES:
        raise ValueError("unknown patch state %r" % state)
    if state == "applies":
        return "keep", "applies cleanly"
    if test_passes_without is None:
        return "pending", "needs its regression test on the engine built without it"
    if test_passes_without:
        why = "upstream already contains it" if state == "upstream" else "it no longer applies"
        return "drop", "%s, and its regression test passes without it" % why
    if state == "upstream":
        return "stop", "upstream appears to contain the change, but its regression test still fails"
    return "stop", "it no longer applies and its regression test still fails without it"


HEADER_FIELDS = {
    "why": "Why",
    "upstream": "Upstream",
    "test": "Test",
    "drop_when": "Drop-when",
}


def parse_header(text: str) -> dict:
    """Header fields of a queue patch: `Key: value` lines before the first diff (the first of a
    repeated key wins)."""
    out = {k: "" for k in HEADER_FIELDS}
    names = {v.lower(): k for k, v in HEADER_FIELDS.items()}
    for line in text.splitlines():
        if line.startswith(("diff --git", "--- ", "Index: ")):
            break
        m = re.match(r"^([A-Za-z-]+):\s*(.*)$", line)
        if m and m.group(1).lower() in names and not out[names[m.group(1).lower()]]:
            out[names[m.group(1).lower()]] = m.group(2).strip()
    return out


def header_problems(fields: dict) -> list[str]:
    missing = [HEADER_FIELDS[k] for k in ("why", "test", "drop_when") if not fields.get(k)]
    return ["missing %s:" % m for m in missing]


# ---- files upstream downloads while configuring -------------------------------------------------

_SET = re.compile(r'^set\(\s*([A-Za-z0-9_]+)\s+"([^"]*)"\s*\)', re.M)
_DOWNLOAD = re.compile(r'^download_file\(\s*"([^"]+)"\s+"([^"]+)"\s+SHA256\s+"([0-9a-f]{64})"\s*\)', re.M)


def cache_files(cmake_files: dict) -> list[dict]:
    """Files Ladybird's CMake downloads into LADYBIRD_CACHE_DIR at configure time, which the Nix
    sandbox can't fetch: [{"path", "url", "sha256"}], path relative to the cache directory.

    cmake_files: {name: text} of Meta/CMake/*.cmake. Only top-level (unindented) download_file()
    calls with a SHA256 are taken (the conditional ones inside if()/function() blocks, such as the
    HSTS list that nixpkgs already provides, are not); ${var} is expanded from the same file's
    set() lines.
    """
    out = []
    for name in sorted(cmake_files):
        text = cmake_files[name]
        env = {}
        for m in _SET.finditer(text):
            env[m.group(1)] = re.sub(r"\$\{([A-Za-z0-9_]+)\}", lambda v: env.get(v.group(1), v.group(0)), m.group(2))
        for m in _DOWNLOAD.finditer(text):
            url, dest = (re.sub(r"\$\{([A-Za-z0-9_]+)\}", lambda v: env.get(v.group(1), v.group(0)), x)
                         for x in (m.group(1), m.group(2)))
            prefix = "${LADYBIRD_CACHE_DIR}/"
            if not dest.startswith(prefix) or "${" in url or "${" in dest[len(prefix):]:
                continue
            path = dest[len(prefix):]
            if (not re.fullmatch(r"[a-zA-Z0-9_.+-]+(?:/[a-zA-Z0-9_.+-]+)*", path)
                    or ".." in path.split("/") or not re.fullmatch(r"https://[\w.-]+/[\w./+-]+", url)
                    or ".." in url.split("/")):
                raise ValueError("unsafe cache path or download URL")
            out.append({"path": path, "url": url, "sha256": m.group(3)})
    return out


def curl_pin(source: Path) -> dict | None:
    """curl version and archive metadata required by Ladybird's vcpkg curl overlay port.

    Returns {"version", "url", "sha256"} when Meta/CMake/vcpkg/overlay-ports/curl/ carries
    *.patch files, or None when upstream has no curl overlay patches (so flake.nix can use
    nixpkgs' curlFull directly). Reads the archive URL and SHA-256 from Ladybird's Flatpak
    manifest when it matches the overlay port's version; otherwise returns sha256="" so
    scripts/update-ladybird-pin.sh can prefetch it.
    """
    overlay_dir = source / "Meta" / "CMake" / "vcpkg" / "overlay-ports" / "curl"
    if not overlay_dir.is_dir() or not any(overlay_dir.glob("*.patch")):
        return None
    vcpkg_json = overlay_dir / "vcpkg.json"
    if not vcpkg_json.is_file():
        return None
    ver = str(json.loads(vcpkg_json.read_text(errors="replace")).get("version") or "").strip()
    if not ver:
        return None
    if not re.fullmatch(r"[0-9]+(?:\.[0-9]+)+", ver):
        raise ValueError("invalid curl version")
    default_url = f"https://curl.se/download/curl-{ver}.tar.xz"
    flatpak = source / "Meta" / "CMake" / "flatpak" / "org.ladybird.Ladybird.json"
    if flatpak.is_file():
        try:
            manifest = json.loads(flatpak.read_text(errors="replace"))
            for mod in manifest.get("modules") or []:
                if not isinstance(mod, dict) or mod.get("name") != "curl":
                    continue
                for src in mod.get("sources") or []:
                    if not isinstance(src, dict) or src.get("type") != "archive":
                        continue
                    url = str(src.get("url") or "")
                    sha = str(src.get("sha256") or "")
                    if url == default_url and re.fullmatch(r"[0-9a-f]{64}", sha):
                        return {"version": ver, "url": url, "sha256": sha}
        except (ValueError, OSError):
            pass
    return {"version": ver, "url": default_url, "sha256": ""}


# ---- upstream changes ---------------------------------------------------------------------------

AREAS = [
    ("JS", "JavaScript and WebAssembly"),
    ("CSS/layout", "CSS, layout and text"),
    ("DOM/HTML", "DOM, HTML and web APIs"),
    ("Graphics", "Painting, compositing and images"),
    ("Media", "Audio and video"),
    ("Networking", "Networking and security"),
    ("LibWebView API", "LibWebView and browser UI (what Ravel's shell builds on)"),
    ("Build/tests", "Build, tests and tooling"),
    ("Other", "Everything else"),
]

_CSS_WORDS = re.compile(
    r"\b(css|style|styles|layout|grid|flex|flexbox|font|fonts|text|glyph|selector|selectors|box|boxes|"
    r"table|inline|float|floats|margin|padding|border|transform|animation|transition|scroll|cascade|"
    r"calc|color|sizing|line|baseline|block|formatting|counter|media query|@)",
    re.I,
)


def area_of(subject: str) -> str:
    prefix, _, rest = subject.partition(":")
    if not rest:
        return "Other"
    libs = re.split(r"[+/ ,]+", prefix.strip())
    first = libs[0]
    s = subject.lower()
    if first in ("LibJS", "LibWasm", "LibRegex", "LibGC", "LibUnicode") or first.startswith("LibJS"):
        return "JS"
    if first in ("LibWebView", "UI", "Hub", "LibWebCommon", "Ladybird", "WebDriver", "LibDevTools", "Browser"):
        return "LibWebView API"
    if first in ("LibMedia", "LibMediaCodecs", "LibMediaClient", "MediaServer", "LibAudio", "AudioServer",
                 "VideoDecoderServer", "LibVideo", "LibCamera", "CameraServer", "LibWebRTC"):
        return "Media"
    if first in ("RequestServer", "LibRequests", "LibHTTP", "LibTLS", "LibURL", "LibDNS", "LibCrypto"):
        return "Networking"
    if first in ("LibGfx", "LibCompositing", "Compositor", "LibImageDecoderClient", "ImageDecoder", "LibSkia",
                 "LibPainting"):
        return "Graphics"
    if first in ("Meta", "CI", "Tests", "Documentation", "Toolchain", "Fuzzers", "Utilities", "Lagom", "vcpkg",
                 "Flatpak", "Base") or first.startswith("Tests"):
        return "Build/tests"
    if first.startswith("LibWeb"):
        if "/CSS" in prefix or "/Layout" in prefix or "/Painting" in prefix or _CSS_WORDS.search(rest):
            if "/Painting" in prefix or re.search(r"\bpaint", s):
                return "Graphics"
            return "CSS/layout"
        if re.search(r"\b(fetch|http|cookie|cors|csp|websocket)", s):
            return "Networking"
        if re.search(r"\b(media|video|audio)", s):
            return "Media"
        return "DOM/HTML"
    return "Other"


_NOTABLE = re.compile(
    r"\b(implement|add support|support|crash|crashes|hang|faster|speed|slow|cache|port .* to rust|"
    r"fix .*leak|memory|security|sandbox|hardware|vulkan|va-api|now)\b",
    re.I,
)


def parse_log(text: str) -> list[dict]:
    commits = []
    for line in text.splitlines():
        parts = line.split("\t", 2)
        if len(parts) != 3:
            continue
        commits.append({"hash": parts[0], "date": parts[1], "subject": parts[2]})
    return commits


def group_areas(commits: list[dict], per_area: int = 6) -> list[dict]:
    groups = {key: [] for key, _ in AREAS}
    for c in commits:
        groups[area_of(c["subject"])].append(c)
    out = []
    for key, title in AREAS:
        cs = groups[key]
        if not cs:
            continue
        notable = [c for c in cs if _NOTABLE.search(c["subject"].partition(":")[2])]
        notable = notable[:per_area] if notable else cs[:min(3, per_area)]
        out.append({"area": key, "title": title, "count": len(cs),
                    "notable": [{"hash": c["hash"], "subject": c["subject"]} for c in notable]})
    return out


def auto_highlights(groups: list[dict]) -> list[str]:
    """A plain fallback when no hand-written highlights are given: counts per area, no jargon."""
    words = {
        "JS": "to how fast and how correctly pages run scripts",
        "CSS/layout": "to how pages are laid out and styled",
        "DOM/HTML": "to how pages and web features behave",
        "Graphics": "to how pages and images are drawn",
        "Media": "to audio and video playback",
        "Networking": "to how pages load and stay secure",
    }
    out = []
    for g in sorted(groups, key=lambda g: -g["count"]):
        if g["area"] in words and len(out) < 4:
            out.append("%d changes %s." % (g["count"], words[g["area"]]))
    return out or ["Many small fixes from the Ladybird team."]


# ---- results tables -----------------------------------------------------------------------------

ROW = re.compile(r"^\|\s*(?P<name>[^|]+?)\s*\|\s*(?P<status>[A-Z][A-Z-]*)\s*\|\s*(?P<secs>\d+)s\s*\|\s*(?P<detail>.*?)\s*\|\s*$")


def parse_table(text: str) -> dict:
    """Rows of a results table (scripts/lib/test-steps.sh format) keyed by step name."""
    rows = {}
    for line in text.splitlines():
        m = ROW.match(line.strip())
        if not m or m.group("name") in ("Step", "---"):
            continue
        rows[m.group("name")] = {"status": m.group("status"), "secs": int(m.group("secs")),
                                 "detail": m.group("detail")}
    return rows


def _ok(status: str) -> bool:
    return status == "PASS"


def _failing(status: str) -> bool:
    """A row that makes cloud-test or the smoke exit non-zero (KNOWN-BUG and SKIP don't)."""
    return not _ok(status) and not status.startswith("SKIP") and status != "KNOWN-BUG"


def table_problem(text: str, rc: int | None) -> str:
    """Why a results table can't be trusted as a complete run ('' when it can): no rows, an exit
    code other than 0 or 1, an exit code that disagrees with the rows, or a failed build row."""
    rows = parse_table(text)
    if not rows:
        return "no results table"
    if rc is not None:
        if rc not in TEST_RCS_WITH_TABLE:
            return "exit %d" % rc
        failing = sum(1 for v in rows.values() if _failing(v["status"]))
        if rc == 0 and failing:
            return "exit 0 with %d failing row(s)" % failing
        if rc == 1 and not failing:
            return "exit 1 with no failing row (truncated?)"
    if any(k.startswith("nix build") and v["status"] != "PASS" for k, v in rows.items()):
        return "its build failed"
    return ""


# Steps whose time is mostly compiling, so it says how much was already built (in the Nix store or
# Cargo's target dir), not how fast the engine is: never listed as faster or slower.
UNTIMED_STEPS = re.compile(r"^(nix build|cargo test)\b")


def compare(base: dict | None, new: dict, slower_ratio: float = 1.5, min_secs: int = 10) -> dict:
    """What changed between the current pin's results and the new pin's.

    With a baseline, every baseline step must still be there and a step that passed must still
    pass: a missing row or PASS -> SKIP is a regression too (a test binary that vanished, a gate
    that dropped out of AGENTS.md, a harness that went missing, a truncated table)."""
    out = {"regressions": [], "fixed": [], "still_failing": [], "new_failures_no_baseline": [],
           "new_steps": [], "missing_steps": [], "faster": [], "slower": []}
    for name, row in new.items():
        b = base.get(name) if base is not None else None
        if b is None:
            if base is not None:
                out["new_steps"].append(name)
            if _failing(row["status"]):
                out["new_failures_no_baseline"].append(name)
            continue
        if _ok(b["status"]) and not _ok(row["status"]):
            out["regressions"].append(name if not row["status"].startswith("SKIP") else name + " (now skipped)")
        elif not _ok(b["status"]) and _ok(row["status"]):
            out["fixed"].append(name)
        elif not _ok(b["status"]) and not _ok(row["status"]) and not row["status"].startswith("SKIP"):
            out["still_failing"].append(name)
        if (_ok(b["status"]) and _ok(row["status"]) and max(b["secs"], row["secs"]) >= min_secs
                and not UNTIMED_STEPS.match(name)):
            if row["secs"] >= b["secs"] * slower_ratio:
                out["slower"].append({"step": name, "before": b["secs"], "after": row["secs"]})
            elif b["secs"] >= row["secs"] * slower_ratio:
                out["faster"].append({"step": name, "before": b["secs"], "after": row["secs"]})
    if base is not None:
        out["missing_steps"] = [n for n in base if n not in new]
        out["regressions"] += [n + " (missing)" for n in out["missing_steps"]]
    return out


# Smoke cases that load real sites: they can fail for reasons of their own (the network, the site).
SITE_CASE = re.compile(r"^site-")
# A crash or a hang is never the network's fault.
HARD_FAIL = ("CRASH", "HANG")


# Cases that track an open upstream bug (scripts/ladybird-smoke.sh): reported, never blocking.
SENTINEL_CASE = re.compile(r"^known-upstream-")


def smoke_regressions(base: dict | None, new: dict, base_fresh: bool) -> list[str]:
    """Smoke cases that block a bump.

    - Any case that CRASHes or HANGs now and didn't do the same on the current pin (with no
      baseline at all: any CRASH or HANG).
    - A local case (deep DOM, hostile pages) that fails now: with a baseline, when it passed there
      (SKIP and a missing row included); with no baseline row for it, any FAIL (a broken headless
      read fails every local case).
    - A real site (site-*) that passed and doesn't now, only when the baseline smoke ran in this
      same run, so both saw the same network.
    - Never: KNOWN-BUG rows, and known-upstream-* sentinels whatever they do (a half-fixed
      upstream bug may hang instead of crashing; the sentinel only reports it).
    """
    out = []
    for name, row in new.items():
        if SENTINEL_CASE.match(name):
            continue
        st = row["status"]
        b = base.get(name) if base else None
        if st in HARD_FAIL and (b is None or b["status"] != st):
            out.append("%s (%s)" % (name, st))
            continue
        if _ok(st) or st == "KNOWN-BUG" or st.startswith("SKIP") and b is None:
            continue
        if b is None:
            if not SITE_CASE.match(name):
                out.append("%s (%s, no current-pin result)" % (name, st))
            continue
        if not _ok(b["status"]):
            continue
        if SITE_CASE.match(name) and not base_fresh:
            continue
        out.append(name if not st.startswith("SKIP") else name + " (now skipped)")
    if base:
        out += [n + " (missing)" for n in base
                if n not in new and not SITE_CASE.match(n) and not SENTINEL_CASE.match(n)]
    return out


def retried_new_only(base: dict | None, new: dict) -> list[str]:
    """Steps that passed on the new pin only after cloud-test's one timing retry, but passed the
    first time on the current pin: not a regression, but a slowdown that fails about half the
    time would pass most nights this way, so the report warns about them."""
    out = []
    for name, row in new.items():
        if not _ok(row["status"]) or "retried once" not in row["detail"]:
            continue
        b = (base or {}).get(name)
        if b is not None and _ok(b["status"]) and "retried once" not in b["detail"]:
            out.append(name)
    return out


def retried_last_night(history: str, date: str, steps: list[str]) -> list[str]:
    """Of STEPS, those the retry history ('date<TAB>step' lines) has on the latest date before
    DATE: a step that needed a retry on the new pin only, two nights in a row, should be filed."""
    rows = [(d, st) for d, st in (l.split("\t", 1) for l in history.splitlines() if "\t" in l)]
    earlier = sorted({d for d, _ in rows if d < date})
    if not earlier:
        return []
    last = {st for d, st in rows if d == earlier[-1]}
    return [st for st in steps if st in last]


# ---- own-VM spend ledger ----------------------------------------------------------------------

# One ledger for every nightly, whatever its --state-dir: ~/.cache/ravel/spot-spend.tsv, changed
# only under an exclusive flock on <ledger>.lock. Lines: date, id, status, machine, minutes, dollars.
#   reserved  written before a VM is created, at the worst case (largest machine, whole duration):
#             if the run dies, the worst case stays counted
#   spent     the estimated real cost, replacing the reservation when the VM is gone
#   leftover  the VM may still be running (its delete failed): the worst case stays counted
SPEND_STATUSES = ("reserved", "spent", "leftover")
_SPEND_DATE = re.compile(r"^\d{4}-\d{2}-\d{2}$")


class LedgerError(Exception):
    pass


def parse_ledger(text: str) -> list[dict]:
    """Every line of the ledger, strictly: any line that doesn't parse raises LedgerError, so a
    damaged ledger stops VMs being created instead of counting as no spending (fail closed)."""
    rows = []
    for n, line in enumerate(text.splitlines(), 1):
        if not line.strip():
            continue
        p = line.split("\t")
        try:
            if len(p) != 6 or not _SPEND_DATE.match(p[0]) or p[2] not in SPEND_STATUSES or not p[1]:
                raise ValueError
            minutes, cost = int(p[4]), float(p[5])
            if minutes < 0 or not cost >= 0 or cost == float("inf"):
                raise ValueError
        except ValueError:
            raise LedgerError("line %d doesn't parse: %r" % (n, line[:120])) from None
        rows.append({"date": p[0], "id": p[1], "status": p[2], "machine": p[3], "minutes": minutes, "cost": cost})
    return rows


def _ledger_line(r: dict) -> str:
    return "%s\t%s\t%s\t%s\t%d\t%.2f\n" % (r["date"], r["id"], r["status"], r["machine"], r["minutes"], r["cost"])


def _with_ledger(path: Path, fn):
    """Run fn(rows) -> (new rows or None, result) with the ledger locked; write new rows atomically."""
    import fcntl
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(str(path) + ".lock", "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        rows = parse_ledger(path.read_text() if path.exists() else "")
        new_rows, result = fn(rows)
        if new_rows is not None:
            tmp = path.with_name(path.name + ".tmp")
            tmp.write_text("".join(_ledger_line(r) for r in new_rows))
            tmp.replace(path)
        return result


def spend_reserve(path: Path, run_id: str, date: str, machine: str, minutes: int, worst: float,
                  cap: float) -> float:
    """Reserve WORST dollars for a VM today, or raise LedgerError when that would take the day's
    spending (reservations and leftovers at their worst case) over CAP. Returns the day's spend
    before this reservation."""
    def fn(rows):
        today = round(sum(r["cost"] for r in rows if r["date"] == date), 2)
        if today + worst > cap + 1e-9:
            raise LedgerError("an own Spot VM could cost up to $%.2f, and $%.2f went on own VMs today: "
                              "over the daily cap of $%.2f" % (worst, today, cap))
        return rows + [{"date": date, "id": run_id, "status": "reserved", "machine": machine,
                        "minutes": minutes, "cost": worst}], today
    return _with_ledger(path, fn)


def spend_settle(path: Path, run_id: str, status: str, machine: str, minutes: int, cost: float | None) -> None:
    """Replace RUN_ID's reservation: status spent with the real cost, or leftover keeping the
    reserved worst case (cost None)."""
    if status not in ("spent", "leftover"):
        raise ValueError(status)

    def fn(rows):
        out, found = [], False
        for r in rows:
            if r["id"] == run_id and r["status"] == "reserved" and not found:
                found = True
                r = dict(r, status=status, machine=machine or r["machine"],
                         minutes=minutes if status == "spent" else r["minutes"],
                         cost=r["cost"] if cost is None or status == "leftover" else cost)
            out.append(r)
        if not found:
            raise LedgerError("no reservation for %s" % run_id)
        return out, None
    _with_ledger(path, fn)


# ---- report -------------------------------------------------------------------------------------

def arch_check(run: Path) -> dict | None:
    """What scripts/arch-early-check.sh found (RAV-347), for one line in the report; never part of the
    verdict. None when it didn't run. Anything unreadable is "not checked": this must not raise."""
    p = (_read(run / "arch_check.tsv").strip().split("\t") + ["", "", ""])[:3]
    if not p[0]:
        return None
    result = _read(run / "arch-check" / "result.txt").strip().partition("\t")
    # The exit code decides; the words only count when they belong to it.
    words = result[2].strip() if result[0] == p[1] else ""
    errors = [e.strip() for e in _read(run / "arch-check" / "errors.txt").splitlines() if e.strip()]
    return {"pin": "current" if p[0] == "base" else "new", "secs": int(p[2]) if p[2].isdecimal() else 0,
            "state": {"0": "compiles", "10": "broken"}.get(p[1], "not-checked"),
            "words": words or "the check ended with exit %s" % (p[1] or "?"),
            "errors": errors[:40] if p[1] == "10" else []}


def arch_line(a: dict) -> str:
    pin = "with the current pin, as the new one doesn't build" if a["pin"] == "current" else "with the new pin"
    if a["state"] == "compiles":
        text = "%s (%s)" % (a["words"], pin)
    elif a["state"] == "broken":
        text = "**Warning: %s** (%s)" % (a["words"], pin)
        if a["errors"]:
            text += ". First of %d error line(s): `%s`" % (len(a["errors"]), a["errors"][0].replace("`", "'"))
    else:
        text = "not checked (%s): %s" % (pin, a["words"])
    return "Arch Linux: %s. This does not count for the verdict." % text


def _md_table(rows: dict) -> list[str]:
    lines = ["| Step | Result | Time | Detail |", "| --- | --- | --- | --- |"]
    for name, r in rows.items():
        lines.append("| %s | %s | %ds | %s |" % (name, r["status"], r["secs"], r["detail"]))
    return lines


def render_report(f: dict) -> str:
    """The Markdown report. f is the facts JSON written by scripts/ladybird-nightly.sh."""
    L = []
    date = f["date"]
    L.append("# Ladybird nightly %s: %s" % (date, f["verdict"]))
    L.append("")
    L.append("**Verdict: `%s`** (exit %d). %s" % (f["verdict"], EXIT_CODES[f["verdict"]], f["reason"]))
    L.append("")
    old, new = f["old"], f["new"]
    L.append("| | Ladybird commit | Date |")
    L.append("| --- | --- | --- |")
    L.append("| Current pin | `%s` | %s |" % (old["rev"][:12], old["commit_date"]))
    L.append("| New pin | `%s` | %s |" % (new["rev"][:12], new["commit_date"]))
    L.append("")
    L.append("%d upstream commits from %s to %s. Branch: `%s`%s." % (
        f.get("commit_count", 0), old["commit_date"][:10], new["commit_date"][:10], f.get("branch", "-"),
        "" if f["verdict"] == "pass" else " (not created: the run did not pass)"))
    L.append("")
    if f.get("base_sha"):
        L.append("Tested on Ravel `%s`%s%s. Attempt %d for this pin and base%s." % (
            f["base_sha"][:12], " (%s's tip when the run started)" % f["main_ref"] if f.get("main_ref") else "",
            ", on %s" % f["backend"] if f.get("backend") else "", f.get("attempt", 1),
            ("; earlier: " + ", ".join(f["earlier"])) if f.get("earlier") else ""))
        L.append("")
    if f.get("arch"):
        L.append(arch_line(f["arch"]))
        L.append("")
    hl = f.get("highlights") or []
    if hl:
        L.append("## Engine highlights")
        L.append("")
        L.append("Highlights from the Ladybird team's work on the engine (for the release notes):")
        L.append("")
        L.extend("- " + h for h in hl)
        L.append("")
    L.append("## Ravel results compared with the current pin")
    L.append("")
    cmp_ = f.get("compare") or {}
    def items(key):
        v = cmp_.get(key) or []
        return ", ".join(x if isinstance(x, str) else "%s (%ds -> %ds)" % (x["step"], x["before"], x["after"])
                         for x in v) or "none"
    if f.get("baseline_label"):
        L.append("Baseline: %s." % f["baseline_label"])
        L.append("")
    L.append("- **Broke** (passed on the current pin, fails now): %s" % items("regressions"))
    if cmp_.get("new_failures_no_baseline"):
        L.append("- **Failing with no baseline to compare**: %s" % items("new_failures_no_baseline"))
    L.append("- **Fixed** (failed on the current pin, passes now): %s" % items("fixed"))
    L.append("- **Still failing on both**: %s" % items("still_failing"))
    L.append("- **Faster** (at least 1.5x): %s" % items("faster"))
    L.append("- **Slower** (at least 1.5x): %s" % items("slower"))
    if f.get("retried_new_only"):
        L.append("- **Warning: retried on the new pin only** (passed only after the one timing retry, "
                 "first time on the current pin): %s" % ", ".join("`%s`" % x for x in f["retried_new_only"]))
    if f.get("retried_two_nights"):
        L.append("- **Warning: needed that retry two nights in a row; file a backlog issue**: %s"
                 % ", ".join("`%s`" % x for x in f["retried_two_nights"]))
    sm = f.get("smoke_compare") or {}
    if f.get("smoke"):
        L.append("- **Smoke** (real sites, deep DOM, hostile pages): broke: %s; fixed: %s; faster: %s; slower: %s" % (
            ", ".join(sm.get("blocking") or []) or "none", ", ".join(sm.get("fixed") or []) or "none",
            ", ".join("%s (%ds -> %ds)" % (x["step"], x["before"], x["after"]) for x in sm.get("faster") or []) or "none",
            ", ".join("%s (%ds -> %ds)" % (x["step"], x["before"], x["after"]) for x in sm.get("slower") or []) or "none"))
    L.append("")
    pq = f.get("patches") or []
    L.append("## Patch queue")
    L.append("")
    if not pq:
        L.append("No patches in `pins/ladybird-patches/`: the engine is plain upstream Ladybird (plus the NixOS "
                 "packaging patch).")
    else:
        L.append("| Patch | State on the new source | Regression test without it | Decision |")
        L.append("| --- | --- | --- | --- |")
        for p in pq:
            t = p.get("test_without")
            if p.get("state") == "applies":
                test_col = "not needed"
            elif t is True:
                test_col = "passes"
            elif t is False:
                test_col = "fails"
            elif p.get("test") == "error":
                test_col = "error (exit 77)"
            else:
                test_col = "not run"
            why = p["why"].replace("|", "\\|")
            L.append("| `%s` | %s | %s | **%s**: %s |" % (
                p["name"], p["state"], test_col, p["decision"], why))
    L.append("")
    L.append("## Notable upstream changes, by area")
    L.append("")
    for g in f.get("areas") or []:
        L.append("### %s (%d commits)" % (g["title"], g["count"]))
        L.append("")
        for c in g["notable"]:
            L.append("- %s (`%s`)" % (c["subject"], c["hash"][:9]))
        L.append("")
    if f.get("build"):
        L.append("## Build")
        L.append("")
        for b in f["build"]:
            L.append("- `.#%s`: %s in %ds%s" % (b["attr"], "built" if b["rc"] == 0 else "FAILED (exit %d)" % b["rc"],
                                              b["secs"], (" -> `%s`" % b["out"]) if b.get("out") else ""))
            if b.get("errors"):
                L.append("")
                L.append("```text")
                L.extend(b["errors"])
                L.append("```")
        L.append("")
    for key, title in (("tests_new", "Full cloud test on the new pin"), ("tests_base", "Full cloud test on the current pin"),
                       ("smoke", "Smoke on the new pin"), ("smoke_base", "Smoke on the current pin")):
        if f.get(key):
            L.append("## " + title)
            L.append("")
            L.extend(_md_table(f[key]))
            L.append("")
    if f.get("notes"):
        L.append("## Notes")
        L.append("")
        L.extend("- " + n for n in f["notes"])
        L.append("")
    return "\n".join(L).rstrip() + "\n"


def render_fragment(highlights: list[str]) -> str:
    return "---\nkind: engine\n---\n" + "".join("- %s\n" % h for h in highlights[:6])


# ---- build log errors ---------------------------------------------------------------------------

_ANSI_RE = re.compile(r"\x1b\[[0-9;?]*[ -/]*[@-~]")
_NIX_SUMMARY_RE = re.compile(r"^\s*error:\s+(?:Cannot build|builder for)\s+'/nix/store/")
_COMPILER_ERR_RE = re.compile(
    r"(?::\d+(?::\d+)?:\s*(?:fatal )?error:"
    r"|\berror\[E\d+\]:"
    r"|\bCMake Error\b"
    r"|\bundefined reference to\b"
    r"|\bcannot find -l\S+"
    r"|\bHunk #\d+ FAILED\b"
    r"|\berror: patch failed:"
    r"|\bcollect2: error:"
    r"|\bld(?:\.\w+)?: error:"
    r"|^\s*(?:[^>\s]+>\s*)?(?:fatal )?error:\s)",
    re.I,
)
_BUILD_FAIL_RE = re.compile(r"(?:\bFAILED:|ninja: build stopped|\berror: )")
_DIAG_STOP_RE = re.compile(
    r"^\s*(?:[^>\s]+>\s*)?(?:\[\d+/\d+\]\s|cc1(?:plus)?: note:|At global scope:|ninja: build stopped)"
)


def extract_build_errors(text: str, max_lines: int = 25) -> list[str]:
    """Pull compiler/configure/link error lines (with minimal diagnostic context) from a Nix build
    log so a failing parallel build's actual error is never buried under finished ninja jobs or
    Nix's outer wrapper lines. Falls back to the tail when no error pattern matches."""
    raw = [_ANSI_RE.sub("", line).rstrip() for line in text.splitlines()]
    raw = [line for line in raw if line.strip()]
    if not raw:
        return []

    split_idx = next((i for i, line in enumerate(raw) if _NIX_SUMMARY_RE.match(line)), len(raw))
    sections = [raw[:split_idx], raw] if split_idx < len(raw) else [raw]

    for lines in sections:
        hits = [
            i for i, line in enumerate(lines)
            if _COMPILER_ERR_RE.search(line) and not _NIX_SUMMARY_RE.match(line)
        ]
        if not hits:
            continue
        selected: set[int] = set()
        for idx in hits:
            if idx > 0 and len(lines[idx - 1]) <= 200 and not _DIAG_STOP_RE.match(lines[idx - 1]):
                prev = lines[idx - 1]
                if (
                    "In function " in prev
                    or "In member function " in prev
                    or "In file included from " in prev
                    or "CMake Error" in prev
                    or prev.rstrip().endswith(":")
                ):
                    selected.add(idx - 1)
            selected.add(idx)
            for nxt in range(idx + 1, min(len(lines), idx + 5)):
                if _DIAG_STOP_RE.match(lines[nxt]) or _NIX_SUMMARY_RE.match(lines[nxt]):
                    break
                if len(lines[nxt]) > 240:
                    break
                selected.add(nxt)
                if len(selected) >= max_lines:
                    break
            if len(selected) >= max_lines:
                break
        return [lines[i] for i in sorted(selected)[:max_lines]]

    hits = [i for i, line in enumerate(raw) if _BUILD_FAIL_RE.search(line)]
    if hits:
        return [raw[i] for i in hits[:max_lines]]

    return raw[-max_lines:]


# ---- assembling a run ---------------------------------------------------------------------------

def _read(p: Path) -> str:
    return p.read_text(errors="replace") if p.exists() else ""


def _env(p: Path) -> dict:
    out = {}
    for line in _read(p).splitlines():
        k, sep, v = line.partition("=")
        if sep:
            out[k.strip()] = v
    return out


def assemble(run: Path) -> dict:
    """Collect what scripts/ladybird-nightly.sh left in its run directory into one facts dict,
    with the verdict. Files (all optional but meta.env):
      meta.env           date, branch, old_rev, old_date, new_rev, new_date, commit_count,
                         baseline_label, up_to_date=1, skipped=<tests,baseline,smoke,sites>,
                         base_sha, main_ref (set when the base was its tip), main_ref_name,
                         off_main=1, backend, attempt, earlier, smoke_base_fresh=1
      infra.txt          why the run could not go on (machine/network)
      already_regressed.txt  this pin already regressed on this base (no --rerun)
      main_moved.txt     main moved during the run (what was tested is not main's tip any more)
      patch_stop.txt     why the patch queue stopped the run
      patch_headers.txt  queue patches with an incomplete header, one per line
      build.tsv          attr, rc, seconds, store path
      test_rc.txt        exit code of cloud-test.sh on the new pin
      smoke_rc.txt       exit code of scripts/ladybird-smoke.sh on the new pin
      tests-new.md, tests-base.md, smoke-new.md, smoke-base.md   results tables
      retries-before.tsv date<TAB>step of earlier runs' retried-on-the-new-pin-only steps
      queue-check.tsv    name, state, detail: the queue check before the build
      queue.tsv          name, state, test (pass/fail/error/none), decision, why, upstream
      upstream.log       git log --format='%H%x09%cs%x09%s' old..new
      highlights.txt     engine highlights, one per line
      arch_check.tsv     which pin (new/base), exit code, seconds of scripts/arch-early-check.sh, and
      arch-check/        its result.txt and errors.txt: a line in the report, never in the verdict
      notes.txt          notes for the report, one per line
    """
    m = _env(run / "meta.env")
    f: dict = {
        "date": m.get("date", ""),
        "branch": m.get("branch", ""),
        "old": {"rev": m.get("old_rev", ""), "commit_date": m.get("old_date", "")},
        "new": {"rev": m.get("new_rev", ""), "commit_date": m.get("new_date", "")},
        "commit_count": int(m.get("commit_count") or 0),
        "baseline_label": m.get("baseline_label", ""),
        "base_sha": m.get("base_sha", ""),
        "main_ref": m.get("main_ref", ""),
        "backend": m.get("backend", ""),
        "attempt": int(m.get("attempt") or 1),
        "earlier": [e for e in m.get("earlier", "").split(";") if e],
        "notes": [n for n in _read(run / "notes.txt").splitlines() if n.strip()],
        "highlights": [h.strip().lstrip("-* ").strip() for h in _read(run / "highlights.txt").splitlines() if h.strip()],
    }
    facts: dict = {}
    if m.get("up_to_date") == "1":
        facts["up_to_date"] = True
    if _read(run / "infra.txt").strip():
        facts["infra"] = _read(run / "infra.txt").strip()
    if m.get("off_main") == "1":
        facts["off_main"] = "tested on Ravel %s, which is not the tip of %s, so there is nothing to merge" % (
            m.get("base_sha", "")[:12] or "?", m.get("main_ref_name", "main"))
    if _read(run / "main_moved.txt").strip():
        facts["main_moved"] = _read(run / "main_moved.txt").strip()
    if _read(run / "already_regressed.txt").strip():
        facts["already_regressed"] = _read(run / "already_regressed.txt").strip()
    if _read(run / "patch_stop.txt").strip():
        facts["patch_stop"] = _read(run / "patch_stop.txt").strip()
    headers = [h for h in _read(run / "patch_headers.txt").splitlines() if h.strip()]
    if headers:
        facts["patch_header_problems"] = headers
    skipped = [x for x in m.get("skipped", "").split(",") if x]
    if skipped:
        facts["skipped"] = skipped
    build = []
    for line in _read(run / "build.tsv").splitlines():
        p = line.split("\t")
        if len(p) >= 3:
            entry: dict = {"attr": p[0], "rc": int(p[1]), "secs": int(p[2]), "out": p[3] if len(p) > 3 else ""}
            if entry["rc"] != 0:
                log_path = run / ("build-%s.log" % entry["attr"])
                if log_path.exists():
                    errs = extract_build_errors(_read(log_path))
                    if errs:
                        entry["errors"] = errs
            build.append(entry)
    f["build"] = build
    if build:
        bad = [b for b in build if b["rc"] != 0]
        facts["build_rc"] = bad[0]["rc"] if bad else 0
        facts["build_step"] = "the cloud build of .#%s" % (bad[0]["attr"] if bad else build[-1]["attr"])
    if _read(run / "test_rc.txt").strip():
        facts["test_rc"] = int(_read(run / "test_rc.txt").strip())
    new_t = parse_table(_read(run / "tests-new.md"))
    base_t = parse_table(_read(run / "tests-base.md")) or None
    facts["tests_rows"] = len(new_t)
    facts["tests_failing"] = sum(1 for v in new_t.values() if _failing(v["status"]))
    facts["baseline_rows"] = len(base_t or {})
    if new_t:
        f["tests_new"] = new_t
        f["compare"] = compare(base_t, new_t)
        f["retried_new_only"] = retried_new_only(base_t, new_t)
        f["retried_two_nights"] = retried_last_night(_read(run / "retries-before.tsv"), f["date"],
                                                     f["retried_new_only"])
        facts["regressions"] = f["compare"]["regressions"]
        facts["new_failures_no_baseline"] = f["compare"]["new_failures_no_baseline"]
        facts["test_build_failed"] = any(k.startswith("nix build") and v["status"] == "FAIL" for k, v in new_t.items())
    if base_t:
        f["tests_base"] = base_t
    if _read(run / "smoke_rc.txt").strip():
        facts["smoke_rc"] = int(_read(run / "smoke_rc.txt").strip())
    smoke_new = parse_table(_read(run / "smoke-new.md"))
    smoke_base = parse_table(_read(run / "smoke-base.md")) or None
    facts["smoke_rows"] = len(smoke_new)
    if smoke_new:
        f["smoke"] = smoke_new
        f["smoke_compare"] = compare(smoke_base, smoke_new, min_secs=5)
        facts["smoke_regressions"] = smoke_regressions(smoke_base, smoke_new, m.get("smoke_base_fresh") == "1")
        f["smoke_compare"]["blocking"] = facts["smoke_regressions"]
    if smoke_base:
        f["smoke_base"] = smoke_base
    patches, failed_kept, unresolved = [], [], []
    for line in _read(run / "queue.tsv").splitlines():
        p = (line.split("\t") + [""] * 6)[:6]
        if not p[0]:
            continue
        t = {"pass": True, "fail": False}.get(p[2])
        patches.append({"name": p[0], "state": p[1], "test_without": None if p[1] == "applies" else t,
                        "test": p[2], "decision": p[3], "why": p[4], "upstream": p[5]})
        if p[1] == "applies" and p[2] in ("fail", "error"):
            failed_kept.append(p[0])
        if p[1] != "applies" and p[3] not in ("drop", "stop"):
            unresolved.append("%s (%s)" % (p[0], p[3] or "no decision"))
    # Include patches from queue-check.tsv when queue.tsv never ran (e.g. build-broke), so the
    # report does not claim the patch queue is empty; every patch left out without a decision also
    # remains recorded in patch_unresolved.
    decided = {p["name"] for p in patches}
    for line in _read(run / "queue-check.tsv").splitlines():
        p = (line.split("\t") + ["", "", ""])[:3]
        if not p[0] or p[0] in decided:
            continue
        state, detail = p[1], p[2].strip()
        if state == "applies":
            decision, why = "keep", "applies cleanly (regression test did not run)"
        else:
            unresolved.append("%s (%s, never tested)" % (p[0], state))
            why = "not tested (%s)" % ("the run stopped before its test" if facts.get("build_rc") == 0
                                       else "build did not finish")
            if detail:
                why += ": " + detail
            decision = "pending"
        patches.append({"name": p[0], "state": state, "test_without": None,
                        "test": "none", "decision": decision, "why": why, "upstream": ""})
    f["patches"] = patches
    f["arch"] = arch_check(run)
    facts["patch_tests_failed"] = failed_kept
    if unresolved:
        facts["patch_unresolved"] = unresolved
    log = _read(run / "upstream.log")
    if log:
        f["areas"] = group_areas(parse_log(log))
        if not f["commit_count"]:
            f["commit_count"] = len(parse_log(log))
    if not f["highlights"] and f.get("areas") and not facts.get("up_to_date"):
        f["highlights"] = auto_highlights(f["areas"])
    v, why = verdict(facts)
    f["verdict"], f["reason"], f["exit_code"] = v, why, EXIT_CODES[v]
    f["facts"] = facts
    return f


# ---- CLI ----------------------------------------------------------------------------------------

def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("verdict"); s.add_argument("facts")
    s = sub.add_parser("decide"); s.add_argument("state"); s.add_argument("test", choices=["pass", "fail", "none"])
    s = sub.add_parser("header"); s.add_argument("patch")
    s = sub.add_parser("areas"); s.add_argument("log")
    s = sub.add_parser("compare"); s.add_argument("base"); s.add_argument("new")
    s = sub.add_parser("table"); s.add_argument("file")
    s = sub.add_parser("table-check"); s.add_argument("file"); s.add_argument("--rc", type=int)
    s = sub.add_parser("report"); s.add_argument("facts"); s.add_argument("--md", required=True)
    s.add_argument("--json", required=True); s.add_argument("--fragment")
    s = sub.add_parser("assemble"); s.add_argument("run_dir"); s.add_argument("--out", required=True)
    s = sub.add_parser("cache-files"); s.add_argument("source")
    s = sub.add_parser("curl-pin"); s.add_argument("source")
    s = sub.add_parser("build-errors"); s.add_argument("log")
    s = sub.add_parser("spend-reserve"); s.add_argument("ledger"); s.add_argument("--id", required=True)
    s.add_argument("--date", required=True); s.add_argument("--machine", required=True)
    s.add_argument("--minutes", type=int, required=True); s.add_argument("--worst", type=float, required=True)
    s.add_argument("--cap", type=float, required=True)
    s = sub.add_parser("spend-settle"); s.add_argument("ledger"); s.add_argument("--id", required=True)
    s.add_argument("--status", choices=["spent", "leftover"], required=True); s.add_argument("--machine", default="")
    s.add_argument("--minutes", type=int, default=0); s.add_argument("--cost", type=float)
    a = ap.parse_args(argv)

    if a.cmd == "cache-files":
        files = {p.name: p.read_text(errors="replace") for p in sorted(Path(a.source, "Meta", "CMake").glob("*.cmake"))}
        print(json.dumps(cache_files(files)))
        return 0

    if a.cmd == "curl-pin":
        print(json.dumps(curl_pin(Path(a.source))))
        return 0

    if a.cmd == "build-errors":
        for line in extract_build_errors(Path(a.log).read_text(errors="replace") if Path(a.log).exists() else ""):
            print(line)
        return 0

    if a.cmd in ("spend-reserve", "spend-settle"):
        try:
            if a.cmd == "spend-reserve":
                today = spend_reserve(Path(a.ledger), a.id, a.date, a.machine, a.minutes, a.worst, a.cap)
                print("%.2f" % today)
            else:
                spend_settle(Path(a.ledger), a.id, a.status, a.machine, a.minutes, a.cost)
        except LedgerError as e:
            print(str(e))
            return 1
        return 0

    if a.cmd == "table-check":
        problem = table_problem(Path(a.file).read_text(errors="replace") if Path(a.file).exists() else "", a.rc)
        if problem:
            print(problem)
            return 1
        return 0

    if a.cmd == "assemble":
        f = assemble(Path(a.run_dir))
        Path(a.out).write_text(json.dumps(f, indent=2, sort_keys=True) + "\n")
        print("%s\t%d\t%s" % (f["verdict"], f["exit_code"], f["reason"]))
        return 0

    if a.cmd == "verdict":
        v, why = verdict(json.loads(Path(a.facts).read_text()))
        print("%s\t%d\t%s" % (v, EXIT_CODES[v], why))
    elif a.cmd == "decide":
        d, why = decide(a.state, {"pass": True, "fail": False, "none": None}[a.test])
        print("%s\t%s" % (d, why))
    elif a.cmd == "header":
        fields = parse_header(Path(a.patch).read_text(errors="replace"))
        fields["problems"] = header_problems(fields)
        print(json.dumps(fields))
    elif a.cmd == "areas":
        print(json.dumps(group_areas(parse_log(Path(a.log).read_text(errors="replace")))))
    elif a.cmd == "table":
        print(json.dumps(parse_table(Path(a.file).read_text(errors="replace"))))
    elif a.cmd == "compare":
        base = parse_table(Path(a.base).read_text(errors="replace")) if a.base != "-" else None
        print(json.dumps(compare(base, parse_table(Path(a.new).read_text(errors="replace")))))
    elif a.cmd == "report":
        f = json.loads(Path(a.facts).read_text())
        Path(a.md).parent.mkdir(parents=True, exist_ok=True)
        Path(a.md).write_text(render_report(f))
        Path(a.json).write_text(json.dumps(f, indent=2, sort_keys=True) + "\n")
        if a.fragment and f.get("highlights"):
            Path(a.fragment).parent.mkdir(parents=True, exist_ok=True)
            Path(a.fragment).write_text(render_fragment(f["highlights"]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
