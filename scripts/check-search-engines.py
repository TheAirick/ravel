#!/usr/bin/env python3
"""Pre-release check: every built-in search engine on a brand-new profile (RAV-193).

    python3 scripts/check-search-engines.py --ravel /nix/store/...-ravel-0.1.0
    python3 scripts/check-search-engines.py --ravel /usr --engine duckduckgo --engine google

NOT part of the automated test pass: it uses the real search sites, signed out, with two neutral
searches per engine. Run it by hand before each release and look at the screenshots.

For each engine it starts Ravel the way a new user's first launch does (new HOME, search words on the
command line, that engine as the default), offscreen and with software drawing, then starts it a second
time with other words, which opens a second search in the running browser. It reads both pages back with Ravel's own CLI, sends no keyboard or mouse
input, and never touches your profile or a running Ravel. The CLI may only see a tab if Automation is
on, so the throwaway settings file turns it on for that engine's site; that is the one difference
from a new user's settings.

The engine list comes from RavelConfigAddressBar.cpp, so a new built-in engine is checked without a change here.

Verdicts: RESULTS, HUMAN CHECK (the site asks for a CAPTCHA or an "are you human" page; recorded, never
worked around), SIGN IN (the site wants an account first), LOAD FAILED (Ravel's error page), CRASHED, NO RESULTS (the page loaded without
results), TIMEOUT. Exit status: 0 when every search ended in RESULTS, HUMAN CHECK or SIGN IN, 1
otherwise, 2 when the check could not run.
"""
import argparse
import base64
import concurrent.futures
import json
import os
import pathlib
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from urllib.parse import urlsplit

ROOT = pathlib.Path(__file__).resolve().parent.parent
QUERIES = ("linux browser", "open source software")
LOAD_LIMIT = 25  # seconds until a search counts as TIMEOUT
SETTLE = 2.0  # results that a page's own scripts add after it finished loading
HUMAN = re.compile(r"verify(ing)? (that )?you.?re (a )?human|are you a robot|unusual traffic|not a robot|"
                   r"complete the following challenge|captcha|/turnstile|/sorry/", re.I)
SIGN_IN = re.compile(r"(sign|log) in to (continue|keep|use)|create an account to continue", re.I)
OK = ("RESULTS", "HUMAN CHECK", "SIGN IN")
FAILED = re.compile(r"^Can.t reach |Load failed: ")


def built_in_engines(source):
    """{engine: search address with %s} from RavelConfig::searchTemplateForEngine()."""
    body = re.search(r"QString RavelConfig::searchTemplateForEngine\(.*?\n}\n", source, re.S)
    if not body:
        raise ValueError("searchTemplateForEngine() not found in RavelConfigAddressBar.cpp")
    engines = dict(re.findall(r'engine == QStringLiteral\("([a-z]+)"\)\)\s*return QStringLiteral\("([^"]+)"\)', body[0]))
    default = re.findall(r'return QStringLiteral\("([^"]+)"\);\n}', body[0])
    engines = {"duckduckgo": default[-1], **engines} if default else engines
    presets = set(re.findall(r'QStringLiteral\("value"\), QStringLiteral\("([a-z]+)"\)',
                             source[source.index("RavelConfig::searchEnginePresets()"):][:4000])) - {"custom"}
    if set(engines) != presets or not all("%s" in u for u in engines.values()):
        raise ValueError(f"engine lists disagree: templates {sorted(engines)}, Settings {sorted(presets)}")
    return engines


def verdict(page, site):
    """What a person would see, from {title, url, text, markdown, blocked}."""
    text, title, url = page.get("text") or "", page.get("title") or "", page.get("url") or ""
    if page.get("crashed"):
        return "CRASHED"
    if FAILED.search(title) or FAILED.search(text[:400]):
        return "LOAD FAILED"
    if page.get("blocked") == "captcha" or HUMAN.search(url) or (len(text) < 1500 and HUMAN.search(text)):
        return "HUMAN CHECK"
    if len(text) < 1500 and SIGN_IN.search(text):
        return "SIGN IN"
    if page.get("loading"):
        return "TIMEOUT"
    links = re.findall(r"\]\((https?://[^)\s]+)", page.get("markdown") or "")
    outside = {u for u in links if not (urlsplit(u).hostname or "").endswith(site) or "/url?" in u or "/ck/a" in u}
    words = QUERIES[page["search"]].split()
    mentions = min(len(re.findall(re.escape(w), text, re.I)) for w in words)
    # An answer engine shows its own text instead of links, so a page that talks about the search counts too.
    return "RESULTS" if len(outside) >= 3 or (mentions >= 4 and len(text) > 600) else "NO RESULTS"


class Session:
    """One brand-new profile with a running Ravel in it."""

    def __init__(self, ravel, engine, template, out):
        self.bin, self.out = pathlib.Path(ravel) / "bin", out
        self.site = ".".join(urlsplit(template).hostname.split(".")[-2:])
        self.dir = pathlib.Path(tempfile.mkdtemp(prefix="ravel-se-"))
        for name in ("home", "config/ravel", "data", "state", "cache", "run", "tmp"):
            (self.dir / name).mkdir(parents=True)
        (self.dir / "run").chmod(0o700)
        custom = f'custom_url = "{template}"\n' if engine == "custom" else ""
        (self.dir / "config/ravel/config.toml").write_text(
            f'[search]\nengine = "{engine}"\n{custom}'
            # The second search in a tab, which the CLI can read, instead of in Mini Ravel.
            "[peek]\nopen_external_links_in_peek = false\n"
            "[automation]\nenabled = true\nallow_agent_auth = true\n"
            '[automation.spaces.default]\ntrust = "full-control"\nlogins = "shared"\nallow_agent_auth = true\n'
            f'allowed_domains = ["{self.site}"]\n')
        d = str(self.dir)
        self.env = {
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"), "LANG": "C.UTF-8", "HOME": f"{d}/home",
            "XDG_CONFIG_HOME": f"{d}/config", "XDG_DATA_HOME": f"{d}/data", "XDG_STATE_HOME": f"{d}/state",
            "XDG_CACHE_HOME": f"{d}/cache", "XDG_RUNTIME_DIR": f"{d}/run", "TMPDIR": f"{d}/tmp",
            "QT_QPA_PLATFORM": "offscreen", "DBUS_SESSION_BUS_ADDRESS": "disabled:",
            # Software drawing: the check must not depend on (or disturb) this computer's graphics card.
            "VK_DRIVER_FILES": "/nonexistent", "VK_ICD_FILENAMES": "/nonexistent",
        }
        self.log = open(out / f"{engine}.log", "wb")
        self.start = time.monotonic()
        self.shell = self.launch(QUERIES[0])

    def launch(self, words):
        return subprocess.Popen([str(self.bin / "ravel-shell"), words], env=self.env, stdin=subprocess.DEVNULL,
                                stdout=self.log, stderr=self.log, start_new_session=True)

    def cli(self, *args):
        try:
            run = subprocess.run([str(self.bin / "ravel"), "--json", *args], env=self.env, capture_output=True,
                                 text=True, timeout=30)
            return json.loads(run.stdout or run.stderr)
        except (ValueError, subprocess.TimeoutExpired):
            return {}

    def tabs(self):
        return {t["tab_id"]: t for t in self.cli("tabs", "--space", "default").get("tabs", []) if t.get("url")}

    def page(self, search, started, before=()):
        """Waits for a search to load in a tab that isn't in `before`, then reads it."""
        page, tab, seen = {"search": search, "loading": True}, {}, None
        while time.monotonic() - started < LOAD_LIMIT and self.shell.poll() is None:
            tab = next((t for tab_id, t in self.tabs().items() if tab_id not in before), {})
            if tab.get("title"):
                read = self.cli("read", "--space", "default", "--tab", str(tab["tab_id"]))
                seen = seen or time.monotonic() - started
                page.update(title=tab["title"], url=tab["url"], text=read.get("text"), markdown=read.get("markdown"),
                            blocked=read.get("status") if not read.get("ok") else None, loading=False)
                if verdict(page, self.site) != "NO RESULTS":
                    break
            time.sleep(0.2)
        page["crashed"] = self.shell.poll() is not None or bool(self.cli("crashes").get("crashes"))
        page["seconds"] = round(seen if seen is not None else time.monotonic() - started, 1)
        return page, tab

    def finish(self, engine, page, tab):
        time.sleep(SETTLE)
        tab_id = str(tab.get("tab_id", 1))
        shot = self.cli("screenshot", "--space", "default", "--tab", tab_id).get("png_base64")
        name = f"{engine}-{page['search'] + 1}.png"
        if shot:
            (self.out / name).write_bytes(base64.b64decode(shot))
        console = self.cli("console", "--space", "default", "--tab", tab_id).get("entries", [])
        return {"search": QUERIES[page["search"]], "verdict": verdict(page, self.site), "seconds": page["seconds"],
                "url": page.get("url"), "title": page.get("title"), "screenshot": name if shot else None,
                "console_errors": [e for e in console if "error" in str(e.get("level", "")).lower()],
                "text": (page.get("text") or "")[:300]}

    def close(self):
        if self.shell.poll() is None:
            os.killpg(self.shell.pid, signal.SIGTERM)
            try:
                self.shell.wait(8)
            except subprocess.TimeoutExpired:
                os.killpg(self.shell.pid, signal.SIGKILL)
                self.shell.wait()
        self.log.close()
        shutil.rmtree(self.dir, ignore_errors=True)
        if "ignoring unknown config entries" in pathlib.Path(self.log.name).read_text(errors="replace"):
            raise RuntimeError(f"this Ravel doesn't know a setting the check relies on, see {self.log.name}")


def check(ravel, engine, template, out):
    session = Session(ravel, engine, template, out)
    try:
        page, tab = session.page(0, session.start)
        rows = [session.finish(engine, page, tab)]
        if rows[0]["verdict"] in ("RESULTS", "NO RESULTS"):
            before, started = set(session.tabs()), time.monotonic()
            second = session.launch(QUERIES[1])
            page, tab = session.page(1, started, before)
            rows.append(session.finish(engine, page, tab))
            try:
                second.wait(10)
            except subprocess.TimeoutExpired:
                os.killpg(second.pid, signal.SIGKILL)  # should have handed over and quit
                second.wait()
        return engine, rows
    finally:
        session.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--ravel", required=True, help="installed Ravel to check: a store path, or /usr")
    parser.add_argument("--engine", action="append", help="check only this engine (repeatable; 'custom' too)")
    parser.add_argument("--custom-url", default="https://www.bing.com/search?q=%s", help="address for the custom engine")
    parser.add_argument("--out", type=pathlib.Path, help="where to put the table, screenshots and logs")
    args = parser.parse_args()
    if not all(os.access(pathlib.Path(args.ravel) / "bin" / b, os.X_OK) for b in ("ravel", "ravel-shell")):
        print(f"check-search-engines: no ravel and ravel-shell in {args.ravel}/bin", file=sys.stderr)
        return 2
    try:
        engines = built_in_engines((ROOT / "shell/src/config/RavelConfigAddressBar.cpp").read_text())
    except ValueError as error:
        print(f"check-search-engines: {error}", file=sys.stderr)
        return 2
    engines["custom"] = args.custom_url
    if unknown := set(args.engine or ()) - set(engines):
        print(f"check-search-engines: unknown engine {sorted(unknown)}; known: {sorted(engines)}", file=sys.stderr)
        return 2
    wanted = {e: t for e, t in engines.items() if not args.engine or e in args.engine}
    out = args.out or pathlib.Path(tempfile.mkdtemp(prefix="ravel-search-engines-"))
    out.mkdir(parents=True, exist_ok=True)
    try:
        with concurrent.futures.ThreadPoolExecutor(3) as pool:
            results = dict(pool.map(lambda item: check(args.ravel, *item, out), wanted.items()))
    except RuntimeError as error:
        print(f"check-search-engines: {error}", file=sys.stderr)
        return 2
    version = subprocess.run([f"{args.ravel}/bin/ravel", "--version"], capture_output=True, text=True).stdout.strip()
    lines = [f"Search engines on a brand-new profile: {version}", "",
             "| Engine | Search | Result | Seconds | Console errors | Ended at |", "| --- | --- | --- | --- | --- | --- |"]
    for engine, rows in results.items():
        for i, row in enumerate(rows):
            url = (row["url"] or "-").split("&")[0].replace("|", "%7C")[:90]
            lines.append(f"| {engine} | {('first', 'second')[i]} | {row['verdict']} | {row['seconds']} "
                         f"| {len(row['console_errors'])} | {url} |")
    (out / "results.md").write_text("\n".join(lines) + "\n")
    (out / "results.json").write_text(json.dumps({"version": version, "engines": results}, indent=1, ensure_ascii=False))
    print("\n".join(lines), f"\nScreenshots, page text and logs: {out}", sep="\n")
    return 0 if all(r["verdict"] in OK for rows in results.values() for r in rows) else 1


if __name__ == "__main__":
    sys.exit(main())
