"""RAV-63 tab showcase: one driver per browser, each through the browser's own automation.

* Chromium: the Chrome DevTools Protocol over ``--remote-debugging-pipe`` (no port, no websocket).
* Firefox: Marionette (Firefox's own automation protocol, the one geckodriver speaks), on a
  loopback port, with ``-remote-allow-system-access`` so tab switching and tab-state reads use the
  browser window's own tab strip (``gBrowser``), the same code a click on a tab runs.
* Ravel: its local sockets: ``palette.sock`` (switching tabs, the path a desktop launcher uses) and
  ``automation.sock`` (key presses, clicks and typing in a page; opt-in, enabled in the run's config).

No synthetic desktop input anywhere: nothing is sent to the X display. Every browser gets a
throwaway profile and runs inside its own systemd user scope, so its memory and CPU can be counted
from that scope (plus, for Ravel, the per-tab scopes its kernel tab freezer creates).
Python 3 standard library only.
"""

from __future__ import annotations

import contextlib
import fcntl
import json
import os
import re
import select
import shutil
import signal
import socket
import subprocess
import threading
import time
from pathlib import Path

UID = os.getuid()
USER_CG = Path(f"/sys/fs/cgroup/user.slice/user-{UID}.slice/user@{UID}.service")
APP_SLICE = USER_CG / "app.slice"


def log(msg: str) -> None:
    print(f"[showcase {time.strftime('%H:%M:%S')}] {msg}", flush=True)


def scope_launch(unit: str, argv: list[str], env: dict, logf, pass_fds=(), preexec=None) -> subprocess.Popen:
    """Run argv in a new transient user scope (systemd-run --scope execs it in place)."""
    # systemd-run finds the user manager through XDG_RUNTIME_DIR (newer systemd: only there), so it keeps
    # the real one; a browser with a sandboxed runtime directory (Ravel) gets its own through env(1).
    real_rt = os.environ.get("XDG_RUNTIME_DIR", "")
    if real_rt and env.get("XDG_RUNTIME_DIR", real_rt) != real_rt:
        argv = ["env", f"XDG_RUNTIME_DIR={env['XDG_RUNTIME_DIR']}", *argv]
        env = dict(env, XDG_RUNTIME_DIR=real_rt)
    cmd = ["systemd-run", "--user", "--scope", "--quiet", "--collect", f"--unit={unit}", *argv]
    return subprocess.Popen(cmd, env=env, stdin=subprocess.DEVNULL, stdout=logf, stderr=subprocess.STDOUT,
                            start_new_session=True, pass_fds=pass_fds, preexec_fn=preexec)  # noqa: PLW1509 (moves the CDP pipe fds; no threads touch fds then)


def scope_path(unit: str) -> Path:
    return APP_SLICE / f"{unit}.scope"


def stop_scope(unit: str) -> None:
    subprocess.run(["systemctl", "--user", "stop", f"{unit}.scope"], capture_output=True, timeout=60, check=False)


class Driver:
    kind = "base"
    label = "base"

    def __init__(self, tools: dict, work: Path, display_env: dict, base_env: dict, run_id: str):
        self.tools = tools
        self.work = work
        self.display_env = display_env
        self.base_env = base_env
        self.run_id = run_id
        self.unit = f"showcase-{self.label}-{run_id}"
        self.proc: subprocess.Popen | None = None
        self.log_path = work / f"{self.label}.log"

    # Every process of the browser: its own scope, plus extra cgroups (Ravel's tab scopes).
    def cgroups(self) -> list[Path]:
        return [scope_path(self.unit)]

    def version(self) -> str:
        return ""

    def settings_note(self) -> str:
        return ""

    def alive(self) -> bool:
        return self.proc is not None and self.proc.poll() is None

    def stop(self) -> None:
        stop_scope(self.unit)
        if self.proc:
            try:
                self.proc.wait(timeout=20)
            except subprocess.TimeoutExpired:
                self.proc.kill()

    # Interface every driver implements.
    def start(self, home_url: str) -> None: ...
    def open_tab(self, url: str) -> str: ...
    def activate(self, tab: str) -> None: ...
    def key(self, tab: str, key: str) -> bool: ...
    def click(self, tab: str, selector: str) -> bool: ...
    def type_text(self, tab: str, selector: str, text: str) -> bool: ...
    def eval(self, tab: str, js: str):  # None when the browser offers no page scripting
        return None
    def tab_states(self) -> dict[str, str]: ...
    def tab_title(self, tab: str) -> str:
        return ""


# ------------------------------------------------------------------------------------------ Chromium

class CDP:
    """Chrome DevTools Protocol over the --remote-debugging-pipe file descriptors."""

    def __init__(self, wfd: int, rfd: int):
        self.wfd, self.rfd = wfd, rfd
        self.next_id = 1
        self.buf = b""
        self.lock = threading.Lock()
        self.pending: dict[int, dict] = {}
        self.events: list[dict] = []

    def send(self, method: str, params: dict | None = None, session: str | None = None, timeout: float = 30.0) -> dict:
        with self.lock:
            mid = self.next_id
            self.next_id += 1
            msg = {"id": mid, "method": method, "params": params or {}}
            if session:
                msg["sessionId"] = session
            data = json.dumps(msg).encode() + b"\0"
            while data:
                n = os.write(self.wfd, data)
                data = data[n:]
            deadline = time.monotonic() + timeout
            while mid not in self.pending:
                left = deadline - time.monotonic()
                if left <= 0:
                    raise TimeoutError(f"CDP {method} timed out")
                self._read(left)
            r = self.pending.pop(mid)
        if "error" in r:
            raise RuntimeError(f"CDP {method}: {r['error'].get('message')}")
        return r.get("result", {})

    def _read(self, timeout: float) -> None:
        r, _, _ = select.select([self.rfd], [], [], min(timeout, 1.0))
        if not r:
            return
        chunk = os.read(self.rfd, 1 << 20)
        if not chunk:
            raise ConnectionError("CDP pipe closed")
        self.buf += chunk
        while b"\0" in self.buf:
            raw, self.buf = self.buf.split(b"\0", 1)
            try:
                m = json.loads(raw)
            except ValueError:
                continue
            if "id" in m:
                self.pending[m["id"]] = m
            elif len(self.events) < 2000:
                self.events.append(m)


KEYS = {"Space": (" ", "Space", 32, " "), "ArrowDown": ("ArrowDown", "ArrowDown", 40, ""),
        "PageDown": ("PageDown", "PageDown", 34, "")}


class Chromium(Driver):
    kind = "chromium"
    label = "chromium"

    def __init__(self, *a, **kw):
        super().__init__(*a, **kw)
        self.profile = self.work / "chromium-profile"
        self.cdp: CDP | None = None
        self.order: list[str] = []
        self.saver: dict = {}
        self.known_url: dict[str, str] = {}  # tab (its first target id) -> its last known address
        self.current: dict[str, str] = {}  # tab -> the target id it has now, after a discard
        self.alias: dict[str, str] = {}  # a later target id -> the tab it belongs to

    def binary(self) -> str:
        return str(Path(self.tools["chromium"]) / "bin" / "chromium")

    def version(self) -> str:
        try:
            return self.cdp.send("Browser.getVersion").get("product", "")
        except Exception:  # noqa: BLE001
            return ""

    def start(self, home_url: str) -> None:
        self.profile.mkdir(parents=True, exist_ok=True)
        # chrome://discards (the only place Chromium shows which tabs Memory Saver discarded) is an
        # "internal debugging page", off by default; this Local State switch only unlocks those pages.
        (self.profile / "Local State").write_text(json.dumps({"internal_only_uis_enabled": True}))
        to_chrome_r, to_chrome_w = os.pipe()
        from_chrome_r, from_chrome_w = os.pipe()

        def preexec():
            # Chromium reads commands on fd 3 and writes on fd 4. Move both out of the way first,
            # so neither dup2 can overwrite the other.
            r = fcntl.fcntl(to_chrome_r, fcntl.F_DUPFD, 64)
            w = fcntl.fcntl(from_chrome_w, fcntl.F_DUPFD, 64)
            os.dup2(r, 3)
            os.dup2(w, 4)
            os.close(r)
            os.close(w)

        env = dict(self.base_env, **self.display_env)
        argv = [self.binary(), f"--user-data-dir={self.profile}", "--remote-debugging-pipe",
                "--no-first-run", "--no-default-browser-check", "--password-store=basic",
                "--window-position=0,0", "--window-size=1280,800", "--disable-session-crashed-bubble",
                home_url]
        logf = open(self.log_path, "ab")  # noqa: SIM115 (handed to the child)
        self.proc = scope_launch(self.unit, argv, env, logf, pass_fds=(3, 4, to_chrome_r, from_chrome_w), preexec=preexec)
        logf.close()
        os.close(to_chrome_r)
        os.close(from_chrome_w)
        self.cdp = CDP(to_chrome_w, from_chrome_r)
        deadline = time.monotonic() + 60
        while True:
            try:
                self.cdp.send("Browser.getVersion", timeout=5)
                break
            except (TimeoutError, RuntimeError):
                if time.monotonic() > deadline or not self.alive():
                    raise RuntimeError("chromium did not answer on the DevTools pipe")
        time.sleep(2)
        self.order = [t["targetId"] for t in self.page_targets()]

    def page_targets(self) -> list[dict]:
        return [t for t in self.cdp.send("Target.getTargets").get("targetInfos", []) if t.get("type") == "page"]

    def remember_urls(self) -> list[dict]:
        """Note each live tab's address: a tab Memory Saver discarded comes back under a new target id."""
        ts = self.page_targets()
        for t in ts:
            tid = self.alias.get(t["targetId"], t["targetId"])
            if t.get("url"):
                self.known_url[tid] = t["url"]
        return ts

    def _tab_key(self, tid: str, url: str, live: set[str]) -> str:
        """The tab a target is: its own id, or for a target that came back after a discard (a new id) the
        tab first opened at that address. Without this, woken discarded tabs read as state "?"."""
        if tid in self.alias:
            return self.alias[tid]
        opened = set(self.order)
        if tid in opened:
            return tid
        for tab in self.order:
            if self.known_url.get(tab) == url and tab not in live and self.current.get(tab, tab) not in live:
                self.current[tab] = tid
                self.alias[tid] = tab
                return tab
        return tid

    def _resolve(self, tab: str) -> str:
        """The target that is this tab now (the same id, or after a discard the target at its address)."""
        cur = self.current.get(tab, tab)
        ts = self.page_targets()
        if any(t["targetId"] == cur for t in ts):
            return cur
        url = self.known_url.get(tab)
        taken = set(self.current.values())
        for t in ts:
            if url and t.get("url") == url and t["targetId"] not in taken:
                self.current[tab] = t["targetId"]
                self.alias[t["targetId"]] = tab
                return t["targetId"]
        return cur

    def _session(self, tab: str) -> str:
        return self.cdp.send("Target.attachToTarget", {"targetId": self._resolve(tab), "flatten": True})["sessionId"]

    def _detach(self, sid: str) -> None:
        with contextlib.suppress(Exception):
            self.cdp.send("Target.detachFromTarget", {"sessionId": sid}, timeout=10)

    def open_tab(self, url: str) -> str:
        tid = self.cdp.send("Target.createTarget", {"url": url, "background": False})["targetId"]
        self.order.append(tid)
        self.known_url[tid] = url
        return tid

    def activate(self, tab: str) -> None:
        self.cdp.send("Target.activateTarget", {"targetId": self._resolve(tab)})

    def eval(self, tab: str, js: str):
        sid = self._session(tab)
        try:
            r = self.cdp.send("Runtime.evaluate", {"expression": js, "returnByValue": True, "awaitPromise": True},
                              session=sid, timeout=20)
            return r.get("result", {}).get("value")
        finally:
            self._detach(sid)

    def key(self, tab: str, key: str) -> bool:
        k, code, vk, text = KEYS[key]
        sid = self._session(tab)
        try:
            down = {"type": "keyDown", "key": k, "code": code, "windowsVirtualKeyCode": vk}
            if text:
                down["text"] = text
            self.cdp.send("Input.dispatchKeyEvent", down, session=sid)
            self.cdp.send("Input.dispatchKeyEvent", {"type": "keyUp", "key": k, "code": code,
                                                     "windowsVirtualKeyCode": vk}, session=sid)
            return True
        finally:
            self._detach(sid)

    def _center(self, sid: str, selector: str):
        js = (f"(function(){{var e=document.querySelector({json.dumps(selector)});if(!e)return null;"
              "e.scrollIntoView({block:'center'});var r=e.getBoundingClientRect();"
              "return [r.left+r.width/2,r.top+r.height/2];})()")
        r = self.cdp.send("Runtime.evaluate", {"expression": js, "returnByValue": True}, session=sid)
        return r.get("result", {}).get("value")

    def click(self, tab: str, selector: str) -> bool:
        sid = self._session(tab)
        try:
            c = self._center(sid, selector)
            if not c:
                return False
            for t in ("mousePressed", "mouseReleased"):
                self.cdp.send("Input.dispatchMouseEvent", {"type": t, "x": c[0], "y": c[1], "button": "left",
                                                           "clickCount": 1}, session=sid)
            return True
        finally:
            self._detach(sid)

    def type_text(self, tab: str, selector: str, text: str) -> bool:
        if not self.click(tab, selector):
            return False
        sid = self._session(tab)
        try:
            for ch in text:  # one key at a time, like typing
                self.cdp.send("Input.dispatchKeyEvent", {"type": "keyDown", "key": ch, "text": ch}, session=sid)
                self.cdp.send("Input.dispatchKeyEvent", {"type": "keyUp", "key": ch}, session=sid)
            return True
        finally:
            self._detach(sid)

    def tab_title(self, tab: str) -> str:
        cur = self._resolve(tab)
        for t in self.page_targets():
            if t["targetId"] == cur:
                return t.get("title", "")
        return ""

    # Memory Saver, set the way Settings > Performance sets it (chrome.settingsPrivate on the
    # settings page itself), then read back.
    def set_memory_saver(self, aggressiveness: int = 2) -> dict:
        tid = self.cdp.send("Target.createTarget", {"url": "chrome://settings/performance", "background": False})["targetId"]
        time.sleep(4)
        sid = self._session(tid)
        try:
            def ev(js):
                r = self.cdp.send("Runtime.evaluate", {"expression": js, "returnByValue": True, "awaitPromise": True},
                                  session=sid, timeout=20)
                return r.get("result", {}).get("value")
            all_js = ("new Promise(r=>chrome.settingsPrivate.getAllPrefs(p=>r(p.filter(x=>/performance_tuning|"
                      "memory_saver|high_efficiency/.test(x.key)).map(x=>[x.key,x.value]))))")
            before = ev(all_js) or []
            keys = [k for k, _ in before]
            state_key = next((k for k in keys if re.search(r"(memory_saver|high_efficiency)_mode\.state$", k)), None)
            aggr_key = next((k for k in keys if k.endswith("aggressiveness")), None)
            done = {}
            if state_key:
                # 1 = on ("Memory Saver" toggle; 2 was the old timed mode).
                done[state_key] = ev(f"new Promise(r=>chrome.settingsPrivate.setPref({json.dumps(state_key)}, 1, '', r))")
            if aggr_key:
                done[aggr_key] = ev(f"new Promise(r=>chrome.settingsPrivate.setPref({json.dumps(aggr_key)}, {aggressiveness}, '', r))")
            time.sleep(1)
            after = ev(all_js) or []
            self.saver = {"before": before, "set": done, "after": after}
            return self.saver
        finally:
            self._detach(sid)
            with contextlib.suppress(Exception):
                self.cdp.send("Target.closeTarget", {"targetId": tid})

    def settings_note(self) -> str:
        return json.dumps(self.saver.get("after", []))

    def tab_states(self) -> dict[str, str]:
        """chrome://discards, read in a temporary background tab: each tab's lifecycle state."""
        with contextlib.suppress(Exception):
            self.remember_urls()
        tid = self.cdp.send("Target.createTarget", {"url": "chrome://discards", "background": True})["targetId"]
        out: dict[str, str] = {}
        try:
            time.sleep(3)
            sid = self._session(tid)
            try:
                js = r"""
(function(){
  function walk(n, acc){ if(!n) return; if(n.shadowRoot) walk(n.shadowRoot, acc);
    if(n.tagName==='TR') acc.push(n); for(const c of n.children||[]) walk(c, acc); }
  const rows=[]; walk(document.body, rows);
  return rows.map(r=>{ const cells=[]; function txt(n){ if(n.shadowRoot) for(const c of n.shadowRoot.children) txt(c);
      if(n.tagName==='TD'||n.tagName==='TH'){ cells.push((n.innerText||'').trim()); return; }
      for(const c of n.children||[]) txt(c);} txt(r); return cells; });
})()"""
                r = self.cdp.send("Runtime.evaluate", {"expression": js, "returnByValue": True}, session=sid)
                rows = r.get("result", {}).get("value") or []
            finally:
                self._detach(sid)
        finally:
            with contextlib.suppress(Exception):
                self.cdp.send("Target.closeTarget", {"targetId": tid})
        self.discards_rows = rows
        header = next((r for r in rows if any("Lifecycle" in c or "Loading" in c for c in r)), None)
        if not header:
            return out
        try:
            ui = next(i for i, c in enumerate(header) if "URL" in c)
            li = next(i for i, c in enumerate(header) if "Lifecycle" in c)
        except StopIteration:
            return out
        targets = self.page_targets()
        live = {t["targetId"] for t in targets}
        by_url: dict[str, list[str]] = {}
        for t in targets:
            by_url.setdefault(t.get("url", ""), []).append(self._tab_key(t["targetId"], t.get("url", ""), live))
        for row in rows:
            if row is header or len(row) <= max(ui, li):
                continue
            url, state = row[ui], row[li].lower()
            ids = by_url.get(url) or []
            if ids:
                out[ids.pop(0)] = "unloaded" if "discard" in state else ("frozen" if "frozen" in state else "awake")
        return out


# ------------------------------------------------------------------------------------------ Firefox

class Helium(Chromium):
    """Helium (a Chromium-based browser): the same DevTools pipe and Memory Saver settings as Chromium."""
    kind = "chromium"
    label = "helium"

    def __init__(self, *a, **kw):
        super().__init__(*a, **kw)
        self.profile = self.work / "helium-profile"

    def binary(self) -> str:
        return self.tools["helium"]


class Marionette:
    def __init__(self, port: int):
        self.port = port
        self.sock: socket.socket | None = None
        self.mid = 0
        self.buf = b""

    def connect(self, timeout: float = 60.0) -> None:
        deadline = time.monotonic() + timeout
        while True:
            try:
                self.sock = socket.create_connection(("127.0.0.1", self.port), timeout=5)
                break
            except OSError:
                if time.monotonic() > deadline:
                    raise
                time.sleep(0.5)
        self.sock.settimeout(120)
        self._recv()  # hello

    def _recv(self):
        while b":" not in self.buf:
            self.buf += self.sock.recv(65536)
        n, _, rest = self.buf.partition(b":")
        n = int(n)
        while len(rest) < n:
            rest += self.sock.recv(1 << 20)
        msg, self.buf = rest[:n], rest[n:]
        return json.loads(msg)

    def send(self, cmd: str, params: dict | None = None):
        self.mid += 1
        data = json.dumps([0, self.mid, cmd, params or {}]).encode()
        self.sock.sendall(str(len(data)).encode() + b":" + data)
        while True:
            m = self._recv()
            if m[0] == 1 and m[1] == self.mid:
                if m[2]:
                    raise RuntimeError(f"marionette {cmd}: {m[2].get('error')}: {m[2].get('message')}")
                r = m[3]
                return r.get("value", r) if isinstance(r, dict) else r


FF_PREFS = {
    # First-run noise off, so every run starts the same way.
    "browser.shell.checkDefaultBrowser": False,
    "browser.startup.homepage_override.mstone": "ignore",
    "browser.aboutwelcome.enabled": False,
    "trailhead.firstrun.didSeeAboutWelcome": True,
    "datareporting.policy.dataSubmissionPolicyBypassNotification": True,
    "browser.tabs.warnOnClose": False,
    "browser.sessionstore.resume_from_crash": False,
    "app.update.auto": False,
    "app.update.disabledForTesting": True,
    # Tab unloading on: Firefox's only automatic tab sleeping (off by default on Linux).
    "browser.tabs.unloadOnLowMemory": True,
}


FF_ADDONS_JS = """
const {AddonManager} = ChromeUtils.importESModule("resource://gre/modules/AddonManager.sys.mjs");
return AddonManager.getAllAddons().then(all => all.filter(a => a.isActive).map(a =>
  ({id: a.id, type: a.type, builtin: !!a.isBuiltin, system: !!a.isSystem})));
"""
FF_ETP_JS = 'return Services.prefs.getStringPref("browser.contentblocking.category", "standard");'
# The tab-unloading setting as the running browser has it, not as the harness wrote it.
FF_UNLOAD_JS = 'return Services.prefs.getBoolPref("browser.tabs.unloadOnLowMemory", false);'


def _locked(fn):
    """One Marionette conversation at a time: the sampler thread and the scenario share it."""
    def wrapper(self, *a, **kw):
        with self.mlock:
            return fn(self, *a, **kw)
    wrapper.__name__ = fn.__name__
    wrapper.__doc__ = fn.__doc__
    return wrapper


class Firefox(Driver):
    kind = "firefox"
    label = "firefox"

    def __init__(self, *a, **kw):
        super().__init__(*a, **kw)
        self.profile = self.work / "firefox-profile"
        self.port = 2828 + (os.getpid() % 1000)
        self.m = Marionette(self.port)
        self.handles: list[str] = []
        self.ver = ""
        self.mlock = threading.RLock()

    def start(self, home_url: str) -> None:
        self.profile.mkdir(parents=True, exist_ok=True)
        prefs = dict(FF_PREFS, **{"marionette.port": self.port, "browser.startup.homepage": home_url,
                                  "browser.startup.page": 1})
        (self.profile / "user.js").write_text(
            "".join(f"user_pref({json.dumps(k)}, {json.dumps(v)});\n" for k, v in prefs.items()))
        env = dict(self.base_env, **self.display_env, MOZ_ENABLE_WAYLAND="0", MOZ_REMOTE_ALLOW_SYSTEM_ACCESS="1")
        logf = open(self.log_path, "ab")  # noqa: SIM115 (handed to the child)
        self.proc = scope_launch(self.unit, self.argv(home_url), env, logf)
        logf.close()
        self.m.connect()
        caps = self.m.send("WebDriver:NewSession", {"capabilities": {"alwaysMatch": {"pageLoadStrategy": "none"}}})
        self.ver = (caps.get("capabilities") or {}).get("browserVersion", "") if isinstance(caps, dict) else ""
        try:
            self.m.send("WebDriver:SetWindowRect", {"x": 0, "y": 0, "width": 1280, "height": 800})
        except RuntimeError:
            pass
        time.sleep(2)
        self.handles = list(self.m.send("WebDriver:GetWindowHandles"))

    def argv(self, home_url: str) -> list[str]:
        return [str(Path(self.tools["firefox"]) / "bin" / "firefox"), "--profile", str(self.profile), "--no-remote",
                "--new-instance", "-marionette", "-remote-allow-system-access", home_url]

    def version(self) -> str:
        return f"Firefox {self.ver}"

    def settings_note(self) -> str:
        note: dict = {k: v for k, v in FF_PREFS.items() if k.startswith("browser.tabs.")}
        # Anything else that could block content: every active add-on (Firefox's built-in ones too) and
        # the tracking-protection level. A failed read is recorded and never stops the run.
        for key, script in (("active_addons", FF_ADDONS_JS), ("contentblocking_category", FF_ETP_JS),
                            ("unloadOnLowMemory_read_back", FF_UNLOAD_JS)):
            try:
                note[key] = self.chrome(script)
            except Exception as e:  # noqa: BLE001
                note[key] = f"unread: {e!r}"[:200]
        return json.dumps(note)

    @_locked
    def chrome(self, script: str, args: list | None = None):
        self.m.send("Marionette:SetContext", {"value": "chrome"})
        try:
            return self.m.send("WebDriver:ExecuteScript", {"script": script, "args": args or []})
        finally:
            self.m.send("Marionette:SetContext", {"value": "content"})

    @_locked
    def open_tab(self, url: str) -> str:
        h = self.m.send("WebDriver:NewWindow", {"type": "tab", "focus": True})["handle"]
        self.m.send("WebDriver:SwitchToWindow", {"handle": h, "focus": True})
        self.m.send("WebDriver:Navigate", {"url": url})
        self.handles.append(h)
        return h

    def _index(self, tab: str) -> int:
        return self.handles.index(tab)

    @_locked
    def activate(self, tab: str) -> None:
        # The same thing a click on the tab does.
        self.chrome("gBrowser.selectedTab = gBrowser.tabs[arguments[0]]; return true;", [self._index(tab)])

    def _content(self, tab: str) -> None:
        self.m.send("WebDriver:SwitchToWindow", {"handle": tab, "focus": False})

    @_locked
    def eval(self, tab: str, js: str):
        self._content(tab)
        return self.m.send("WebDriver:ExecuteScript", {"script": f"return ({js});", "args": []})

    @_locked
    def key(self, tab: str, key: str) -> bool:
        self._content(tab)
        v = {"Space": " ", "ArrowDown": "\ue015", "PageDown": "\ue00f"}[key]
        self.m.send("WebDriver:PerformActions", {"actions": [{"type": "key", "id": "kb", "actions": [
            {"type": "keyDown", "value": v}, {"type": "keyUp", "value": v}]}]})
        self.m.send("WebDriver:ReleaseActions")
        return True

    def _find(self, selector: str):
        el = self.m.send("WebDriver:FindElement", {"using": "css selector", "value": selector})
        if isinstance(el, dict):
            return next(iter(el.values()))
        return el

    @_locked
    def click(self, tab: str, selector: str) -> bool:
        self._content(tab)
        try:
            self.m.send("WebDriver:ElementClick", {"id": self._find(selector)})
            return True
        except RuntimeError:
            return False

    @_locked
    def type_text(self, tab: str, selector: str, text: str) -> bool:
        self._content(tab)
        try:
            self.m.send("WebDriver:ElementSendKeys", {"id": self._find(selector), "text": text})
            return True
        except RuntimeError:
            return False

    @_locked
    def tab_title(self, tab: str) -> str:
        return self.chrome("return gBrowser.tabs[arguments[0]].label;", [self._index(tab)]) or ""

    @_locked
    def tab_states(self) -> dict[str, str]:
        st = self.chrome("""return gBrowser.tabs.map(t => ({pending: t.hasAttribute('pending'),
            connected: !!(t.linkedBrowser && t.linkedBrowser.isConnected), selected: t.selected}));""") or []
        out = {}
        for h, s in zip(self.handles, st):
            out[h] = "unloaded" if (s.get("pending") or not s.get("connected")) else ("active" if s.get("selected") else "awake")
        return out


# ------------------------------------------------------------------------------------------ Ravel

class Ravel(Driver):
    kind = "ravel"

    def __init__(self, *a, aggressive: bool = False, as_installed: bool = False, **kw):
        self.aggressive = aggressive
        self.as_installed = as_installed
        self.label = "ravel-aggressive" if aggressive else "ravel-as-installed" if as_installed else "ravel"
        super().__init__(*a, **kw)
        self.sb = self.work / "ravel-sandbox"
        for d in ("home", "config", "data", "state", "cache", "run", "tmp"):
            (self.sb / d).mkdir(parents=True, exist_ok=True)
        os.chmod(self.sb / "run", 0o700)
        self.tabs: list[dict] = []
        self.shell_pid = 0

    def env(self) -> dict:
        env = dict(self.base_env)
        env.update(
            HOME=str(self.sb / "home"), XDG_CONFIG_HOME=str(self.sb / "config"), XDG_DATA_HOME=str(self.sb / "data"),
            XDG_STATE_HOME=str(self.sb / "state"), XDG_CACHE_HOME=str(self.sb / "cache"),
            XDG_RUNTIME_DIR=str(self.sb / "run"), TMPDIR=str(self.sb / "tmp"),
            RAVEL_DISABLE_MPRIS="1", RAVEL_DISABLE_HYPRLAND_PIP_IPC="1")
        return env

    def config_toml(self, domains: list[str]) -> str:
        dom = ", ".join(json.dumps(d) for d in sorted(set(domains)))
        life = ('freeze_after = "30s"\n\n[lifecycle.today]\nsleep = "unload"\nunload_after = "15m"\n'
                if self.aggressive else "")
        return (
            "# RAV-63 tab showcase (throwaway HOME). Sleep settings: "
            + ("most aggressive presets in Settings > Performance.\n" if self.aggressive else "defaults.\n")
            + "# Automation is on only so the harness can scroll, click and type in the 10 used tabs.\n"
            # Shared logins: since Dec 19 2026 Ravel otherwise refuses to act on any page of a site that has set
            # a cookie. The profile is empty and signed out everywhere.
            "[automation]\nenabled = true\nallow_agent_auth = true\n\n"
            f"[automation.spaces.default]\ntrust = \"full-control\"\nlogins = \"shared\"\nallow_agent_auth = true\n"
            f"allowed_domains = [{dom}]\n\n"
            # Since Dec 19 2026 Ravel blocks ads and trackers and hides cookie banners by default. Chromium and
            # Firefox run without a blocker, so the comparison runs switch it off: every browser loads the same.
            + ("" if self.as_installed else
               "[privacy]\nblock_ads_and_trackers = false\nhide_cookie_popups = false\n\n")
            + "[lifecycle]\nenabled = true\n" + life)

    def prepare(self, home_url: str, urls: list[str], domains: list[str]) -> None:
        """A session with every tab (restored tabs load when first shown), like soak.py's profile."""
        (self.sb / "config" / "ravel").mkdir(parents=True, exist_ok=True)
        (self.sb / "state" / "ravel").mkdir(parents=True, exist_ok=True)
        cfg = self.sb / "config" / "ravel" / "config.toml"
        cfg.write_text(self.config_toml(domains))
        chk = subprocess.run([str(Path(self.tools["ravel"]) / "bin" / "raveld"), "--check-config", "--config", str(cfg)],
                             capture_output=True, text=True, check=False)
        if chk.returncode != 0:
            raise RuntimeError("generated config.toml is invalid: " + (chk.stderr or chk.stdout)[-500:])
        now = int(time.time() * 1000)
        all_urls = [home_url] + urls
        tabs = []
        for i, u in enumerate(all_urls, start=1):
            tabs.append({"id": i, "title": u, "url": u, "faviconSource": "", "isPinned": False, "isEssential": False,
                         "groupId": "", "stackId": "", "splitGroupId": "", "workspaceId": "default",
                         "lastActiveMs": now - i * 1000, "unloaded": False})
        root = {"version": 1, "sidebar": {"width": 308, "collapsed": False, "pinnedCollapsed": False},
                "activeWorkspaceId": "default",
                "workspaces": [{"id": "default", "name": "Personal", "icon": "", "accent": "", "lastActiveTabId": 1,
                                "profileKey": "space-default"}],
                "nextWorkspaceId": 2, "groups": [], "stacks": [], "splitGroups": [], "essentialSlots": [],
                "tabs": tabs, "activeTabId": 1, "archivedTabs": []}
        (self.sb / "state" / "ravel" / "session.json").write_text(json.dumps(root, indent=1))
        self.tabs = [{"id": i, "url": u} for i, u in enumerate(all_urls, start=1)]
        self.next_url = 1

    def start(self, home_url: str) -> None:
        env = dict(self.env(), **self.display_env, QT_QPA_PLATFORM="xcb", QT_QUICK_BACKEND="software")
        logf = open(self.log_path, "ab")  # noqa: SIM115 (handed to the child)
        self.proc = scope_launch(self.unit, [str(Path(self.tools["ravel"]) / "bin" / "ravel-shell")], env, logf)
        logf.close()
        deadline = time.monotonic() + 120
        while time.monotonic() < deadline:
            try:
                if self.palette_tabs():
                    break
            except (OSError, ValueError):
                pass
            if not self.alive():
                raise RuntimeError("ravel-shell exited at start")
            time.sleep(1)
        else:
            raise RuntimeError("ravel-shell did not come up")
        self.shell_pid = self._find_shell_pid()

    def _find_shell_pid(self) -> int:
        for p in (scope_path(self.unit) / "cgroup.procs").read_text().split():
            try:
                comm = Path(f"/proc/{p}/comm").read_text().strip()
            except OSError:
                continue
            if comm.lstrip(".").startswith("ravel-shell"):
                return int(p)
        return 0

    def version(self) -> str:
        return "Ravel " + Path(self.tools["ravel"]).name

    def settings_note(self) -> str:
        return (self.sb / "config" / "ravel" / "config.toml").read_text()

    def cgroups(self) -> list[Path]:
        own = [scope_path(self.unit)]
        if self.shell_pid:
            own += sorted(APP_SLICE.glob(f"ravel-tab-*{self.shell_pid}-*.scope"))
        return own

    def _sock(self, name: str, cmd: dict, timeout: float = 30.0) -> dict:
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.settimeout(timeout)
        try:
            s.connect(str(self.sb / "run" / "ravel" / name))
            s.sendall((json.dumps({"version": 1, "id": 1, "command": cmd}) + "\n").encode())
            buf = b""
            while not buf.endswith(b"\n"):
                c = s.recv(1 << 20)
                if not c:
                    break
                buf += c
        finally:
            s.close()
        return json.loads(buf.decode() or "{}")

    def tab_scopes(self) -> list[Path]:
        """This shell's per-process tab scopes: there only while Ravel's tab freezer is working."""
        return sorted(APP_SLICE.glob(f"ravel-tab-process-{self.shell_pid}-*.scope")) if self.shell_pid else []

    def palette_tabs(self) -> list[dict]:
        r = self._sock("palette.sock", {"type": "palette_list", "query": "", "kind": "tab", "limit": 1000}, 10)
        payload = (r.get("result") or {}).get("payload") or {}
        items = payload.get("items") if isinstance(payload, dict) else payload
        return [i for i in (items or []) if str(i.get("id", "")).startswith("tab:")]

    def open_tab(self, url: str) -> str:
        # The session already holds the tab (restored, not loaded yet): showing it loads it.
        # Tabs are opened in session order; sites skipped by the memory guard are passed over.
        nxt = next((i for i in range(self.next_url, len(self.tabs)) if self.tabs[i]["url"] == url), None)
        if nxt is None:
            raise RuntimeError(f"tab not in the session after tab {self.next_url}: {url}")
        self.next_url = nxt + 1
        tid = str(self.next_url)
        self.activate(tid)
        return tid

    def activate(self, tab: str) -> None:
        r = self._sock("palette.sock", {"type": "palette_exec", "item_id": f"tab:{tab}"}, 15)
        res = r.get("result") or {}
        if res.get("status") != "ok":
            raise RuntimeError(f"palette_exec tab:{tab}: {r}")

    def _auto(self, cmd: dict) -> bool:
        r = self._sock("automation.sock", cmd, 60)
        res = r.get("result") or {}
        ok = res.get("status") == "ok" and (res.get("payload") or {}).get("ok", True) is not False
        if not ok:
            log(f"ravel automation {cmd.get('type')} failed: {json.dumps(r)[:400]}")
        return ok

    def key(self, tab: str, key: str) -> bool:
        return self._auto({"type": "key", "tab_id": tab, "key": key})

    def click(self, tab: str, selector: str) -> bool:
        return self._auto({"type": "click", "tab_id": tab, "selector": selector})

    def type_text(self, tab: str, selector: str, text: str) -> bool:
        if not self.click(tab, selector):
            return False
        return self._auto({"type": "type", "tab_id": tab, "text": text})

    def tab_title(self, tab: str) -> str:
        for it in self.palette_tabs():
            if it.get("id") == f"tab:{tab}":
                return it.get("title", "")
        return ""

    def tab_states(self) -> dict[str, str]:
        out = {}
        frozen_tabs = set()
        if self.shell_pid:
            for sc in APP_SLICE.glob(f"ravel-tab-process-{self.shell_pid}-*.scope"):
                try:
                    label = os.getxattr(sc, "user.ravel.tabs").decode()
                except OSError:
                    label = ""
                if "frozen 1" in (sc / "cgroup.events").read_text():
                    frozen_tabs.update(x for x in label.split(",") if x.strip())
        for it in self.palette_tabs():
            tid = str(it["id"]).split(":", 1)[1]
            badges = it.get("badges") or []
            if "Unloaded" in badges:
                out[tid] = "unloaded"
            elif "Active" in badges:
                out[tid] = "active"
            elif "Frozen" in badges or tid in frozen_tabs:
                out[tid] = "frozen"
            else:
                out[tid] = "awake"
        return out


def make(name: str, tools: dict, work: Path, display_env: dict, base_env: dict, run_id: str) -> Driver:
    if name == "chromium":
        return Chromium(tools, work, display_env, base_env, run_id)
    if name == "firefox":
        return Firefox(tools, work, display_env, base_env, run_id)
    if name == "helium":
        return Helium(tools, work, display_env, base_env, run_id)
    if name == "ravel":
        return Ravel(tools, work, display_env, base_env, run_id)
    if name == "ravel-aggressive":
        return Ravel(tools, work, display_env, base_env, run_id, aggressive=True)
    if name == "ravel-as-installed":
        return Ravel(tools, work, display_env, base_env, run_id, as_installed=True)
    raise ValueError(name)


def kill_leftovers(unit: str) -> None:  # pragma: no cover - cleanup helper
    p = scope_path(unit)
    if p.exists():
        for pid in (p / "cgroup.procs").read_text().split():
            try:
                os.kill(int(pid), signal.SIGKILL)
            except (ProcessLookupError, ValueError):
                pass


_ = shutil  # kept for callers that copy profiles
