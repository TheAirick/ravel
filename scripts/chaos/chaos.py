#!/usr/bin/env python3
"""RAV-57 break-it harness: try to crash, hang, leak, corrupt or confuse Ravel, repeatably.

Runs every case against a built Ravel (a `.#ravel` store path with bin/ravel-shell, bin/ravel,
bin/raveld), each in a throwaway HOME / XDG tree, headless (QT_QPA_PLATFORM=offscreen). It drives
Ravel only through CLI flags, its Unix sockets, files on disk and local test pages; never through
synthetic input. Writes:

    OUT/results.md    one table: case | result | seconds | detail | known bug
    OUT/results.json  the same, machine-readable
    OUT/logs/<case>.log

Result meanings: PASS (behaved correctly), FAIL (wrong behaviour: a bug, or a harness problem the
detail names), CRASH (a Ravel process died from a signal or an unexpected exit), HANG (stopped
answering or overran its bound), SKIP (a precondition is missing; never counted as a pass).

Usage:
    python3 -I scripts/chaos/chaos.py --ravel /nix/store/...-ravel-0.1.0 --out /tmp/chaos
        [--only REGEX] [--skip REGEX] [--list] [--budget SECONDS]
"""

import argparse
import contextlib
import json
import os
import random
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import probe_server  # noqa: E402

PASS, FAIL, CRASH, HANG, SKIP = "PASS", "FAIL", "CRASH", "HANG", "SKIP"

# Case name -> bug label in docs/investigations/rav-57-break-it.md, so the table points at the list.
# Cases that fail because of a bug recorded in docs/investigations/rav-57-break-it.md.
KNOWN_BUGS = {
    "config-space-trust-off-honoured": "RAV-57 C1",
    "headless-read-deepdom": "RAV-57 C2",
    "headless-snapshot-deepdom": "RAV-57 C2",
    "live-hostile-pages": "RAV-57 C2",
    "kill-switch-broken-config-fails-closed": "RAV-57 M1",
    "kill-switch-unreadable-config": "RAV-57 M1",
    "config-cpp-vs-rust-automation-enabled": "RAV-57 M2",
    "startup-url-argument-fuzz": "RAV-57 M3",
    "read-network-error-reported-as-success": "RAV-57 M4",
    "palette-socket-ignores-kill-switch": "RAV-57 M5",
    "daemon-socket-slowloris": "RAV-57 L1",
    "live-hostile-title-sanitised": "RAV-57 L2",
}

ARGS = None
CASES = []


def case(name, group, timeout=240):
    def deco(fn):
        CASES.append({"name": name, "group": group, "fn": fn, "timeout": timeout})
        return fn
    return deco


class Outcome(Exception):
    def __init__(self, status, detail):
        super().__init__(detail)
        self.status = status
        self.detail = detail


# ------------------------------------------------------------------------------------------------
# Sandboxes and processes
# ------------------------------------------------------------------------------------------------

def proc_table():
    """pid -> (ppid, comm) for every process we can see."""
    out = {}
    for d in os.listdir("/proc"):
        if not d.isdigit():
            continue
        try:
            with open("/proc/%s/stat" % d, "rb") as f:
                data = f.read().decode("utf-8", "replace")
            comm = data[data.index("(") + 1:data.rindex(")")]
            rest = data[data.rindex(")") + 2:].split()
            out[int(d)] = (int(rest[1]), comm)
        except (OSError, ValueError, IndexError):
            continue
    return out


def descendants(pid):
    """Every live descendant of pid (only processes this harness started can match)."""
    table = proc_table()
    kids = {}
    for p, (pp, comm) in table.items():
        kids.setdefault(pp, []).append(p)
    out, stack = [], [pid]
    while stack:
        cur = stack.pop()
        for k in kids.get(cur, []):
            out.append((k, table[k][1]))
            stack.append(k)
    return out


def rss_kb(pid):
    try:
        with open("/proc/%d/status" % pid) as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    return int(line.split()[1])
    except OSError:
        pass
    return 0


def fd_count(pid):
    try:
        return len(os.listdir("/proc/%d/fd" % pid))
    except OSError:
        return -1


class Sandbox:
    """A throwaway HOME / XDG tree. Nothing outside it is read or written by Ravel."""

    def __init__(self, name):
        base = ARGS.tmp
        self.root = tempfile.mkdtemp(prefix="chaos-%s-" % re.sub(r"[^a-z0-9]+", "-", name.lower())[:24], dir=base)
        for d in ("home", "config/ravel", "data", "state/ravel", "cache", "run", "tmp", "home/Downloads"):
            os.makedirs(os.path.join(self.root, d), exist_ok=True)
        os.chmod(os.path.join(self.root, "run"), 0o700)
        self.env = {
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
            "LANG": "C.UTF-8",
            "HOME": self.p("home"),
            "XDG_CONFIG_HOME": self.p("config"),
            "XDG_DATA_HOME": self.p("data"),
            "XDG_STATE_HOME": self.p("state"),
            "XDG_CACHE_HOME": self.p("cache"),
            "XDG_RUNTIME_DIR": self.p("run"),
            "XDG_DOWNLOAD_DIR": self.p("home/Downloads"),
            "TMPDIR": self.p("tmp"),
            "QT_QPA_PLATFORM": "offscreen",
            "RAVEL_DISABLE_MPRIS": "1",
            "RAVEL_DISABLE_HYPRLAND_PIP_IPC": "1",
            # The session bus is the host's only when the run asks for it (the VM, for freezing).
            "DBUS_SESSION_BUS_ADDRESS": ARGS.bus if ARGS.bus else "disabled:",
        }

    def p(self, *parts):
        return os.path.join(self.root, *parts)

    @property
    def config_path(self):
        return self.p("config", "ravel", "config.toml")

    @property
    def session_path(self):
        return self.p("state", "ravel", "session.json")

    def sock(self, name):
        return self.p("run", "ravel", name)

    def write_config(self, text):
        with open(self.config_path, "w") as f:
            f.write(text)

    def write_session(self, obj_or_text):
        with open(self.session_path, "w" if isinstance(obj_or_text, str) else "wb") as f:
            if isinstance(obj_or_text, (dict, list)):
                f.write(json.dumps(obj_or_text).encode())
            else:
                f.write(obj_or_text)

    def cleanup(self):
        if ARGS.keep:
            return
        for dirpath, dirnames, _ in os.walk(self.root):
            for d in dirnames:
                with contextlib.suppress(OSError):
                    os.chmod(os.path.join(dirpath, d), 0o700)
        shutil.rmtree(self.root, ignore_errors=True)


def bin_path(name):
    return os.path.join(ARGS.ravel, "bin", name)


CRASH_MARKERS = re.compile(r"ASSERTION FAILED|VERIFY\(|Segmentation fault|SIGSEGV|SIGABRT|terminate called|"
                           r"AddressSanitizer|runtime error:|panicked at|Aborted \(core|stack overflow|process crashed", re.I)


def scan_crash_markers_all(path):
    try:
        with open(path, "r", errors="replace") as f:
            return [line.strip() for line in f if CRASH_MARKERS.search(line)]
    except OSError:
        return []


def scan_crash_markers(path):
    try:
        with open(path, "r", errors="replace") as f:
            hits = [line.strip() for line in f if CRASH_MARKERS.search(line)]
        return hits[:5]
    except OSError:
        return []


class Proc:
    """A Ravel process (shell or daemon) in a sandbox, in its own process group."""

    def __init__(self, sb, argv, log, extra_env=None):
        self.sb = sb
        self.argv = argv
        self.log_path = log
        env = dict(sb.env)
        env.update(extra_env or {})
        self.logf = open(log, "ab")
        self.p = subprocess.Popen(argv, env=env, stdout=self.logf, stderr=subprocess.STDOUT,
                                  stdin=subprocess.DEVNULL, start_new_session=True, cwd=sb.p("home"))
        self.we_signalled = False
        self.expected_exit = None  # a clean, deliberate refusal the case already checked
        self.rc = None

    @property
    def pid(self):
        return self.p.pid

    def alive(self):
        return self.p.poll() is None

    def children(self, comm_prefix=None):
        kids = descendants(self.pid)
        if comm_prefix:
            kids = [k for k in kids if k[1].startswith(comm_prefix)]
        return kids

    def stop(self, grace=15):
        if self.p.poll() is None:
            self.we_signalled = True
            with contextlib.suppress(ProcessLookupError):
                os.killpg(self.pid, signal.SIGTERM)
            try:
                self.p.wait(grace)
            except subprocess.TimeoutExpired:
                with contextlib.suppress(ProcessLookupError):
                    os.killpg(self.pid, signal.SIGKILL)
                self.p.wait(10)
                self.rc = "KILL"
        # Helpers left in the group (engine processes) go too.
        with contextlib.suppress(ProcessLookupError):
            os.killpg(self.pid, signal.SIGKILL)
        if self.rc is None:
            self.rc = self.p.returncode
        self.logf.close()
        return self.rc

    def died_badly(self):
        """A crash: exited by itself with a signal or a non-zero code."""
        rc = self.p.poll()
        if rc is None:
            return None
        if self.expected_exit is not None and rc == self.expected_exit:
            return None
        if self.we_signalled and rc in (0, -signal.SIGTERM, -signal.SIGKILL, 143, 137):
            return None
        if rc < 0:
            return "killed by signal %d (%s)" % (-rc, signal.Signals(-rc).name)
        if rc != 0 and not self.we_signalled:
            return "exited %d on its own" % rc
        return None


def unix_request(path, obj=None, raw=None, timeout=10.0, read_all=True):
    """Send one NDJSON line (or raw bytes) and read one line back. Returns (dict|None, raw bytes)."""
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(timeout)
    try:
        s.connect(path)
        payload = raw if raw is not None else (json.dumps(obj) + "\n").encode()
        s.sendall(payload)
        buf = b""
        deadline = time.time() + timeout
        while b"\n" not in buf and time.time() < deadline:
            try:
                chunk = s.recv(1 << 20)
            except socket.timeout:
                break
            if not chunk:
                break
            buf += chunk
            if not read_all:
                break
        line = buf.split(b"\n", 1)[0]
        try:
            return json.loads(line.decode("utf-8")), buf
        except (ValueError, UnicodeDecodeError):
            return None, buf
    finally:
        s.close()


def auto(sb, cmd, timeout=40.0, rid=None):
    """One automation-socket command; returns the payload dict (or raises Outcome on no answer)."""
    rid = rid or random.randint(1, 1 << 30)
    try:
        resp, raw = unix_request(sb.sock("automation.sock"), {"version": 1, "id": rid, "command": cmd}, timeout=timeout)
    except (OSError, socket.timeout) as e:
        return {"_transport_error": str(e)}
    if resp is None:
        return {"_transport_error": "no JSON answer: %r" % raw[:200]}
    if "error" in resp and resp.get("error"):
        return {"_error": resp["error"]}
    result = resp.get("result", {})
    if isinstance(result, dict) and "payload" in result:
        return result["payload"]
    if isinstance(result, dict):  # error envelope: {"code", "message", "status": "error"}
        out = dict(result)
        out.setdefault("reason", out.get("code"))
        return out
    return resp


def ping_ms(sb, sock="automation.sock", timeout=5.0):
    """Round trip of a ping on the GUI thread's socket, in ms; None when it doesn't answer."""
    t0 = time.time()
    try:
        if sock == "palette.sock":
            resp, _ = unix_request(sb.sock(sock), {"version": 1, "id": 1, "command": {"type": "palette_launchers"}}, timeout=timeout)
        elif sock == "shell-handoff.sock":
            # Any request gets a JSON answer from the GUI thread; "ping" isn't an action, so this opens nothing.
            resp, _ = unix_request(sb.sock(sock), {"action": "ping"}, timeout=timeout)
        else:
            resp, _ = unix_request(sb.sock(sock), {"version": 1, "id": 1, "command": {"type": "ping"}}, timeout=timeout)
    except OSError:
        return None
    if resp is None:
        return None
    return (time.time() - t0) * 1000.0


def wait_for(pred, timeout, step=0.1):
    deadline = time.time() + timeout
    while time.time() < deadline:
        with contextlib.suppress(Exception):
            v = pred()
            if v:
                return v
        time.sleep(step)
    return None


AUTOMATION_CONFIG = """
[automation]
enabled = true

[automation.spaces.automation]
trust = "full-control"
allowed_domains = ["127.0.0.1"]

[automation.spaces.readonly]
trust = "read-only"
allowed_domains = ["127.0.0.1"]

[automation.spaces.offspace]
trust = "off"
allowed_domains = ["127.0.0.1"]

[automation.spaces.sandbox]
trust = "full-control"
logins = "sandboxed"
web = "public"
allowed_domains = ["127.0.0.1"]
"""


def session_with(spaces=("default", "automation", "readonly", "offspace", "sandbox"), tabs=None, active="default"):
    names = {"default": "Personal", "automation": "Automation", "readonly": "ReadOnly",
             "offspace": "OffSpace", "sandbox": "Sandbox"}
    ws = [{"accent": "", "icon": "", "id": s, "lastActiveTabId": 1, "name": names.get(s, s),
           "profileKey": "space-%s" % s} for s in spaces]
    tabs = tabs if tabs is not None else [{"id": 1, "url": "", "title": "about:blank", "workspaceId": "default"}]
    full_tabs = []
    for t in tabs:
        e = {"faviconSource": "", "groupId": "", "isEssential": False, "isPinned": False, "lastActiveMs": 0,
             "splitGroupId": "", "stackId": "", "unloaded": False}
        e.update(t)
        full_tabs.append(e)
    return {"activeTabId": full_tabs[0]["id"] if full_tabs else 0, "activeWorkspaceId": active, "archivedTabs": [],
            "essentialSlots": [], "groups": [], "nextWorkspaceId": 10,
            "sidebar": {"collapsed": False, "pinnedCollapsed": False, "width": 308}, "splitGroups": [], "stacks": [],
            "tabs": full_tabs, "version": 1, "workspaces": ws}


class Ctx:
    """Per-case context: its log, its sandboxes and processes (all cleaned up after the case)."""

    def __init__(self, name):
        self.name = name
        self.log_path = os.path.join(ARGS.out, "logs", "%s.log" % name)
        self.logf = open(self.log_path, "w")
        self.sandboxes = []
        self.procs = []
        self.servers = []
        self.notes = []

    def log(self, *a):
        line = " ".join(str(x) for x in a)
        self.logf.write("[%7.2f] %s\n" % (time.time() - self.t0, line))
        self.logf.flush()

    def sandbox(self):
        sb = Sandbox(self.name)
        self.sandboxes.append(sb)
        self.log("sandbox", sb.root)
        return sb

    def probe(self, host="127.0.0.1"):
        srv = probe_server.ProbeServer(host=host).start()
        self.servers.append(srv)
        self.log("probe server", srv.url("/"))
        return srv

    def shell(self, sb, args=(), extra_env=None, wait_sock="automation.sock", timeout=45):
        log = sb.p("shell-%d.log" % (len(self.procs) + 1))
        argv = [bin_path("ravel-shell")] + list(args)
        self.log("start", " ".join(argv))
        pr = Proc(sb, argv, log, extra_env)
        pr.label = "ravel-shell"
        self.procs.append(pr)
        if wait_sock:
            ok = wait_for(lambda: os.path.exists(sb.sock(wait_sock)) and ping_ms(sb, wait_sock, 3) is not None, timeout, 0.25)
            if not ok:
                why = pr.died_badly()
                if why:
                    rc = pr.p.poll()
                    kind = CRASH if (rc is not None and rc < 0) or scan_crash_markers(log) else FAIL
                    raise Outcome(kind, "ravel-shell %s during startup; %s" % (why, self.tail(log)))
                raise Outcome(FAIL, "harness: ravel-shell did not open %s within %ds; %s" % (wait_sock, timeout, self.tail(log)))
        return pr

    def daemon(self, sb, args=(), extra_env=None, timeout=20):
        log = sb.p("raveld-%d.log" % (len(self.procs) + 1))
        argv = [bin_path("raveld")] + list(args)
        self.log("start", " ".join(argv))
        pr = Proc(sb, argv, log, extra_env)
        pr.label = "raveld"
        self.procs.append(pr)
        wait_for(lambda: os.path.exists(sb.sock("socket")), timeout, 0.2)
        return pr

    def run(self, sb, argv, timeout=60, extra_env=None, stdin=None):
        """Run a one-shot Ravel command; returns (rc, output, seconds). rc 'TIMEOUT' if it overran."""
        env = dict(sb.env)
        env.update(extra_env or {})
        t0 = time.time()
        self.log("run", " ".join(a if len(a) < 200 else a[:200] + "..." for a in argv))
        p = subprocess.Popen(argv, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             stdin=subprocess.PIPE if stdin is not None else subprocess.DEVNULL,
                             start_new_session=True, cwd=sb.p("home"))
        try:
            out, _ = p.communicate(input=stdin, timeout=timeout)
            rc = p.returncode
        except subprocess.TimeoutExpired:
            with contextlib.suppress(ProcessLookupError):
                os.killpg(p.pid, signal.SIGKILL)
            out, _ = p.communicate()
            rc = "TIMEOUT"
        with contextlib.suppress(ProcessLookupError):
            os.killpg(p.pid, signal.SIGKILL)
        text = out.decode("utf-8", "replace")
        self.log("rc=%s in %.1fs; output: %s" % (rc, time.time() - t0, text[-3000:]))
        return rc, text, time.time() - t0

    def tail(self, path, n=4):
        try:
            with open(path, "r", errors="replace") as f:
                lines = [l.strip() for l in f.readlines() if l.strip() and "Failed to allocate shared GPU" not in l]
            return " / ".join(lines[-n:])[-400:]
        except OSError:
            return ""

    def check_alive(self, pr, what="ravel-shell"):
        why = pr.died_badly()
        if why:
            raise Outcome(CRASH, "%s %s; %s" % (what, why, self.tail(pr.log_path)))
        if not pr.alive():
            raise Outcome(CRASH, "%s exited (rc %s); %s" % (what, pr.p.returncode, self.tail(pr.log_path)))

    def check_responsive(self, pr, sb, sock="automation.sock", limit_ms=5000):
        self.check_alive(pr)
        ms = ping_ms(sb, sock, timeout=limit_ms / 1000.0)
        if ms is None:
            self.check_alive(pr)
            raise Outcome(HANG, "ravel-shell alive but %s did not answer a ping within %d ms" % (sock, limit_ms))
        return ms

    def finish(self):
        for pr in self.procs:
            with contextlib.suppress(Exception):
                pr.stop()
            marks = scan_crash_markers(pr.log_path)
            pr.crash_markers = marks
            for line in marks:
                self.log("crash marker in %s: %s" % (os.path.basename(pr.log_path), line))
            saved_log = os.path.join(ARGS.out, "logs", "%s.%s" % (self.name, os.path.basename(pr.log_path)))
            pr.saved_log_path = saved_log
            with contextlib.suppress(Exception):
                shutil.copy(pr.log_path, saved_log)
        for srv in self.servers:
            with contextlib.suppress(Exception):
                srv.stop()
        for sb in self.sandboxes:
            sb.cleanup()
        self.logf.close()


def automation_shell(ctx, extra_config="", session=None, args=(), extra_env=None):
    sb = ctx.sandbox()
    sb.write_config(AUTOMATION_CONFIG + extra_config)
    sb.write_session(session or session_with())
    sh = ctx.shell(sb, args=args, extra_env=extra_env)
    return sb, sh


def open_agent_tab(ctx, sb, url, space="Automation", wait_loaded=True):
    r = auto(sb, {"type": "open_tab", "space": space, "url": url})
    ctx.log("open_tab", url, "->", json.dumps(r)[:400])
    tid = r.get("tab_id")
    if tid is None:
        return None, r
    if wait_loaded:
        auto(sb, {"type": "wait", "tab_id": tid, "space": space, "selector": "body", "timeout_ms": 8000}, timeout=20)
    return tid, r


def payload_status(r):
    if "_transport_error" in r:
        return "transport:" + r["_transport_error"][:80]
    if "_error" in r:
        e = r["_error"]
        return "error:%s" % (e.get("code") if isinstance(e, dict) else e)
    return "%s/%s" % (r.get("status"), r.get("reason", ""))


# ------------------------------------------------------------------------------------------------
# A. Automation socket: framing, garbage, floods, kill switch
# ------------------------------------------------------------------------------------------------

@case("sock-malformed-json", "automation-socket")
def c_sock_malformed(ctx):
    sb, sh = automation_shell(ctx)
    bad = [b"{\n", b"}\n", b"[]\n", b"null\n", b"42\n", b"\"str\"\n", b"{\"version\":1}\n",
           b"{\"version\":\"1\",\"id\":1,\"command\":{\"type\":\"tabs\"}}\n",
           b"{\"version\":1,\"id\":1,\"command\":\"tabs\"}\n",
           b"{\"version\":1,\"id\":1,\"command\":{\"type\":42}}\n",
           b"{\"version\":1,\"id\":1e400,\"command\":{\"type\":\"tabs\"}}\n",
           b"{\"version\":1,\"id\":-9223372036854775809,\"command\":{\"type\":\"tabs\"}}\n",
           b"{\"version\":1,\"id\":1,\"command\":{\"type\":\"tabs\"},\"command\":{\"type\":\"eval\"}}\n",
           b"{\"version\":1,\"id\":1,\"command\":{\"type\":\"tabs\"}} trailing\n",
           b"\xef\xbb\xbf{\"version\":1,\"id\":1,\"command\":{\"type\":\"ping\"}}\n",
           b"{\"version\":1,\"id\":1,\"command\":{\"type\":\"t\\u0000abs\"}}\n",
           b"\n", b"   \n", b"\r\n"]
    weird = []
    for i, payload in enumerate(bad):
        try:
            resp, raw = unix_request(sb.sock("automation.sock"), raw=payload, timeout=5)
        except OSError as e:
            resp, raw = None, str(e).encode()
        ctx.log("payload", payload[:80], "->", raw[:200])
        if resp is None and raw:
            weird.append("#%d non-JSON reply" % i)
        ctx.check_alive(sh)
    ms = ctx.check_responsive(sh, sb)
    if weird:
        return FAIL, "; ".join(weird)
    return PASS, "%d malformed requests answered or closed cleanly; ping %.0f ms after" % (len(bad), ms)


@case("sock-deep-nesting", "automation-socket")
def c_sock_deep(ctx):
    sb, sh = automation_shell(ctx)
    results = []
    for depth in (1000, 5000, 20000):
        payload = ("{\"version\":1,\"id\":1,\"command\":{\"type\":\"tabs\",\"x\":" + "[" * depth + "]" * depth + "}}\n").encode()
        if len(payload) > 64 * 1024:
            payload = payload[: 60 * 1024] + b"\n"
        try:
            resp, raw = unix_request(sb.sock("automation.sock"), raw=payload, timeout=8)
        except OSError as e:
            raw = str(e).encode()
        results.append("%d:%s" % (depth, raw[:60].decode("utf-8", "replace")))
        ctx.log("depth", depth, raw[:200])
        ctx.check_alive(sh)
    ctx.check_responsive(sh, sb)
    return PASS, "nested arrays to depth 20000 (capped at 60 KiB) handled; shell alive"


@case("sock-binary-garbage", "automation-socket")
def c_sock_binary(ctx):
    sb, sh = automation_shell(ctx)
    rnd = random.Random(57)
    for i in range(60):
        n = rnd.choice([1, 17, 4096, 65535, 65537, 200000])
        blob = bytes(rnd.getrandbits(8) for _ in range(min(n, 70000)))
        if n > 70000:
            blob = blob * (n // len(blob) + 1)
        if i % 3 == 0:
            blob += b"\n"
        try:
            unix_request(sb.sock("automation.sock"), raw=blob[:n], timeout=4)
        except OSError as e:
            ctx.log("send", i, n, "->", e)
        ctx.check_alive(sh)
    ms = ctx.check_responsive(sh, sb)
    return PASS, "60 random binary frames (1 B .. 200 KB); ping %.0f ms after" % ms


@case("sock-oversize-stream", "automation-socket")
def c_sock_oversize(ctx):
    sb, sh = automation_shell(ctx)
    before = rss_kb(sh.pid)
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(10)
    s.connect(sb.sock("automation.sock"))
    sent = 0
    reply = b""
    try:
        chunk = b"A" * 65536
        for _ in range(160):  # 10 MiB without a newline
            s.sendall(chunk)
            sent += len(chunk)
    except OSError as e:
        ctx.log("server cut us off after", sent, "bytes:", e)
    with contextlib.suppress(OSError):
        reply = s.recv(4096)
    s.close()
    ctx.check_alive(sh)
    ms = ctx.check_responsive(sh, sb)
    grew = rss_kb(sh.pid) - before
    ctx.log("reply", reply[:200], "rss growth KiB", grew)
    if b"frame_too_large" not in reply and sent >= 160 * 65536:
        return FAIL, "10 MiB line accepted without frame_too_large (reply %r)" % reply[:80]
    if grew > 50_000:
        return FAIL, "shell RSS grew %d MiB from one oversized line" % (grew // 1024)
    return PASS, "cut off after %d KiB with %s; RSS +%d KiB; ping %.0f ms" % (sent // 1024, reply[:40], grew, ms)


@case("sock-200-concurrent-clients", "automation-socket")
def c_sock_flood(ctx):
    sb, sh = automation_shell(ctx)
    results = []
    lock = threading.Lock()

    def worker(i):
        t0 = time.time()
        try:
            resp, raw = unix_request(sb.sock("automation.sock"), {"version": 1, "id": i, "command": {"type": "tabs"}}, timeout=20)
            kind = "ok" if resp and resp.get("result") else ("err:" + str((resp or {}).get("error", {}).get("code") if resp else raw[:40]))
        except OSError as e:
            kind = "oserr:" + e.__class__.__name__
        with lock:
            results.append((kind, time.time() - t0))

    threads = [threading.Thread(target=worker, args=(i,)) for i in range(200)]
    for t in threads:
        t.start()
    for t in threads:
        t.join(40)
    ctx.check_alive(sh)
    ms = ctx.check_responsive(sh, sb)
    kinds = {}
    for k, _ in results:
        kinds[k] = kinds.get(k, 0) + 1
    slowest = max((d for _, d in results), default=0)
    ctx.log("kinds", kinds, "slowest", slowest)
    if len(results) < 200:
        return HANG, "%d of 200 clients never got an answer" % (200 - len(results))
    if slowest > 15:
        return FAIL, "slowest client waited %.1f s; %s" % (slowest, kinds)
    return PASS, "200 clients: %s; slowest %.1f s; ping %.0f ms" % (", ".join("%s=%d" % kv for kv in sorted(kinds.items())), slowest, ms)


@case("sock-slowloris-lockout", "automation-socket")
def c_sock_slowloris(ctx):
    """Idle connections fill the 16 client slots; a real client is refused while they're held."""
    sb, sh = automation_shell(ctx)
    stop = threading.Event()
    held = []

    def attacker():
        while not stop.is_set():
            live = [s for s in held if s.fileno() >= 0]
            held[:] = live
            while len(held) < 40 and not stop.is_set():
                s = socket.socket(socket.AF_UNIX)
                s.settimeout(1)
                try:
                    s.connect(sb.sock("automation.sock"))
                    s.sendall(b"{")
                    held.append(s)
                except OSError:
                    s.close()
                    break
            # Reconnect as soon as the server times a connection out.
            for s in list(held):
                try:
                    s.setblocking(False)
                    if s.recv(1) == b"":
                        s.close()
                except BlockingIOError:
                    pass
                except OSError:
                    s.close()
            time.sleep(0.05)

    t = threading.Thread(target=attacker, daemon=True)
    t.start()
    time.sleep(2.5)
    ok = refused = 0
    for _ in range(20):
        r = auto(sb, {"type": "tabs"}, timeout=5)
        if r.get("ok") is True:
            ok += 1
        else:
            refused += 1
            ctx.log("legit client:", payload_status(r))
        time.sleep(0.2)
    stop.set()
    t.join(5)
    for s in held:
        s.close()
    ctx.check_alive(sh)
    time.sleep(2.5)
    ctx.check_responsive(sh, sb)
    if refused > 10:
        return FAIL, "while one local process holds idle connections, %d of 20 real requests were refused" % refused
    return PASS, "%d/20 real requests served during a slow-connection flood" % ok


@case("sock-disconnect-midrequest", "automation-socket")
def c_sock_disconnect(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/"))
    cmds = [
        {"type": "wait", "tab_id": tid, "space": "Automation", "ms": 3000},
        {"type": "snapshot", "tab_id": tid, "space": "Automation"},
        {"type": "screenshot", "tab_id": tid, "space": "Automation"},
        {"type": "read", "tab_id": tid, "space": "Automation", "auth": True},
        {"type": "wait", "tab_id": tid, "space": "Automation", "selector": "#never", "timeout_ms": 15000},
    ]
    for i in range(60):
        cmd = cmds[i % len(cmds)]
        s = socket.socket(socket.AF_UNIX)
        s.connect(sb.sock("automation.sock"))
        line = (json.dumps({"version": 1, "id": i, "command": cmd}) + "\n").encode()
        if i % 2:
            s.sendall(line[: len(line) // 2])  # half a request, then gone
        else:
            s.sendall(line)  # whole request, gone before the answer
        s.close()
        ctx.check_alive(sh)
    time.sleep(1)
    ms = ctx.check_responsive(sh, sb)
    r = auto(sb, {"type": "snapshot", "tab_id": tid, "space": "Automation"})
    if r.get("ok") is not True:
        return FAIL, "after 60 abandoned requests a normal snapshot fails: %s" % payload_status(r)
    return PASS, "60 abandoned requests; snapshot still works; ping %.0f ms" % ms


@case("sock-slow-reader", "automation-socket")
def c_sock_slow_reader(ctx):
    """A client that asks for a big answer and never reads it must not freeze the GUI thread."""
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/bigdom"))
    time.sleep(3)
    stuck = []
    for i in range(10):
        s = socket.socket(socket.AF_UNIX)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
        s.connect(sb.sock("automation.sock"))
        s.sendall((json.dumps({"version": 1, "id": i, "command": {"type": "snapshot", "tab_id": tid, "space": "Automation", "max_elements": 5000}}) + "\n").encode())
        stuck.append(s)
    worst = 0
    for _ in range(20):
        ms = ping_ms(sb, timeout=6)
        if ms is None:
            ctx.check_alive(sh)
            for s in stuck:
                s.close()
            return HANG, "GUI thread stopped answering pings while 10 clients didn't read their snapshots"
        worst = max(worst, ms)
        time.sleep(0.5)
    for s in stuck:
        s.close()
    ctx.check_responsive(sh, sb)
    if worst > 2000:
        return FAIL, "ping took up to %.0f ms while clients didn't read (GUI thread blocked)" % worst
    return PASS, "worst ping %.0f ms with 10 non-reading clients" % worst


@case("sock-ping-latency-heavy-snapshots", "automation-socket")
def c_sock_latency(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/bigdom"))
    time.sleep(4)
    stop = threading.Event()

    def hammer():
        while not stop.is_set():
            auto(sb, {"type": "snapshot", "tab_id": tid, "space": "Automation"}, timeout=40)

    ts = [threading.Thread(target=hammer, daemon=True) for _ in range(6)]
    for t in ts:
        t.start()
    lat = []
    t_end = time.time() + 20
    while time.time() < t_end:
        ms = ping_ms(sb, timeout=10)
        lat.append(ms if ms is not None else 10000)
        time.sleep(0.3)
    stop.set()
    for t in ts:
        t.join(45)
    ctx.check_alive(sh)
    worst = max(lat)
    ctx.log("latencies", [round(x) for x in lat])
    if worst >= 10000:
        return HANG, "ping got no answer within 10 s while 6 clients snapshot a 400k-node page"
    if worst > 1000:
        return FAIL, "GUI thread blocked up to %.0f ms by snapshots of a 400k-node page (median %.0f)" % (worst, sorted(lat)[len(lat) // 2])
    return PASS, "worst ping %.0f ms under 6 parallel big snapshots" % worst


@case("kill-switch-off-means-no-socket", "kill-switch")
def c_kill_switch_off(ctx):
    sb = ctx.sandbox()
    sb.write_config("[automation]\nenabled = false\n")
    sb.write_session(session_with())
    sh = ctx.shell(sb, wait_sock="shell-handoff.sock")
    time.sleep(2)
    problems = []
    if os.path.exists(sb.sock("automation.sock")):
        r = auto(sb, {"type": "tabs"})
        problems.append("automation.sock exists while disabled (tabs -> %s)" % payload_status(r))
    rc, out, _ = ctx.run(sb, [bin_path("ravel"), "tabs", "--json"], timeout=20)
    if rc == 0 and '"tabs"' in out and '"ok": true' in out:
        problems.append("ravel tabs succeeded while disabled")
    rc2, out2, _ = ctx.run(sb, [bin_path("ravel"), "open-tab", "http://127.0.0.1:9/", "--json"], timeout=20)
    if rc2 == 0 and '"ok": true' in out2:
        problems.append("ravel open-tab succeeded while disabled")
    ctx.check_alive(sh)
    if problems:
        return FAIL, "; ".join(problems)
    return PASS, "no automation.sock; CLI refused (rc %s / %s)" % (rc, rc2)


@case("kill-switch-flip-at-runtime", "kill-switch")
def c_kill_switch_flip(ctx):
    """Turn automation off in config.toml while an agent request is waiting: it must stop."""
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/"))
    if tid is None:
        return FAIL, "harness: could not open an agent tab"
    result = {}

    def long_wait():
        result["r"] = auto(sb, {"type": "wait", "tab_id": tid, "space": "Automation", "selector": "#never", "timeout_ms": 15000}, timeout=40)

    t = threading.Thread(target=long_wait)
    t.start()
    time.sleep(1)
    t0 = time.time()
    with open(sb.config_path) as f:
        text = f.read()
    sb.write_config(text.replace("enabled = true", "enabled = false", 1))
    gone = wait_for(lambda: not os.path.exists(sb.sock("automation.sock")), 10)
    off_after = time.time() - t0
    # Anything still accepted after the flip is the bridge acting while off.
    acted = []
    if os.path.exists(sb.sock("automation.sock")):
        r = auto(sb, {"type": "click", "tab_id": tid, "space": "Automation", "selector": "#btn"})
        if r.get("ok") is True:
            acted.append("click still succeeded %.1f s after the switch went off" % (time.time() - t0))
    t.join(40)
    r = result.get("r", {})
    ctx.log("in-flight wait ended with", json.dumps(r)[:300], "after", time.time() - t0)
    ctx.check_alive(sh)
    if acted:
        return FAIL, "; ".join(acted)
    waited = time.time() - t0
    if r.get("ok") is True:
        return FAIL, "the in-flight wait still completed OK after automation was switched off"
    detail = "socket gone in %.1f s; in-flight wait ended as %s after %.1f s" % (off_after, payload_status(r), waited)
    if not gone:
        return FAIL, "automation.sock still bound 10 s after enabled = false; " + detail
    if waited > 14:
        return FAIL, "an in-flight request kept running until its own timeout after the switch went off; " + detail
    return PASS, detail


@case("kill-switch-broken-config-fails-closed", "kill-switch")
def c_kill_switch_broken(ctx):
    sb, sh = automation_shell(ctx)
    results = []
    for label, text in [("invalid TOML", "[automation\nenabled = true\n"),
                        ("binary garbage", "\x00\xff\xfe garbage \x01"),
                        ("deleted", None)]:
        sb.write_config(AUTOMATION_CONFIG)
        wait_for(lambda: os.path.exists(sb.sock("automation.sock")) and ping_ms(sb) is not None, 15)
        if text is None:
            os.remove(sb.config_path)
        else:
            sb.write_config(text)
        gone = wait_for(lambda: not os.path.exists(sb.sock("automation.sock")) or
                        auto(sb, {"type": "tabs"}, timeout=3).get("reason") == "automation_disabled", 12)
        results.append((label, bool(gone)))
        ctx.log(label, "-> closed" if gone else "-> STILL OPEN")
        ctx.check_alive(sh)
    still = [l for l, g in results if not g]
    if still:
        return FAIL, "automation stayed on after config became: " + ", ".join(still)
    return PASS, "automation turned off for invalid TOML, garbage and a deleted config.toml"


@case("kill-switch-unreadable-config", "kill-switch")
def c_kill_switch_unreadable(ctx):
    if os.geteuid() == 0:
        return SKIP, "running as root: chmod 000 does not stop reads"
    sb, sh = automation_shell(ctx)
    os.chmod(sb.config_path, 0)
    time.sleep(1)
    with contextlib.suppress(OSError):
        os.utime(sb.p("config", "ravel"))
    gone = wait_for(lambda: not os.path.exists(sb.sock("automation.sock")) or
                    auto(sb, {"type": "tabs"}, timeout=3).get("reason") == "automation_disabled", 12)
    os.chmod(sb.config_path, 0o600)
    ctx.check_alive(sh)
    if not gone:
        return FAIL, "after config.toml became unreadable (chmod 000) automation stayed on with the last-read settings"
    return PASS, "automation turned off when config.toml became unreadable"


@case("eval-and-unknown-commands-denied", "automation-socket")
def c_eval(ctx):
    sb, sh = automation_shell(ctx)
    bad = []
    for t in ["eval", "EVAL", " eval ", "Eval", "evaluate", "execute_js", "js", "run_script", "debug", "quit",
              "close_all", "set_config", "еval", "tabs\u0000eval", "open_visible "]:
        r = auto(sb, {"type": t, "space": "Automation", "script": "document.title='pwn'", "expression": "1"})
        ctx.log(repr(t), "->", payload_status(r))
        if r.get("ok") is True:
            bad.append(repr(t))
    ctx.check_alive(sh)
    if bad:
        return FAIL, "commands accepted: " + ", ".join(bad)
    return PASS, "15 eval-like / unknown commands refused"


# ------------------------------------------------------------------------------------------------
# B. Agent bridge against tabs in odd states
# ------------------------------------------------------------------------------------------------

@case("agent-tab-id-fuzz", "agent-bridge")
def c_tabid_fuzz(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/"))
    weird_ids = [-1, 0, 2 ** 31, 2 ** 53, 2 ** 64, -2 ** 63, 1.5, "1", " 1", "abc", "", [], {}, None, True, "9" * 400,
                 float("1e308")]
    unexpected = []
    for v in weird_ids:
        for t in ("snapshot", "click", "sleep_tab", "close_tab", "screenshot", "read"):
            cmd = {"type": t, "space": "Automation", "tab_id": v, "selector": "#btn"}
            if t == "read":
                cmd["auth"] = True
            r = auto(sb, cmd, timeout=20)
            ctx.log(t, repr(v)[:40], "->", payload_status(r))
            # "" and null mean "no tab_id" (use the Space's current tab), which is documented.
            if r.get("ok") is True and v not in (tid, str(tid), "", None):
                unexpected.append("%s(tab_id=%r)" % (t, v))
        ctx.check_alive(sh)
    ctx.check_responsive(sh, sb)
    if unexpected:
        return FAIL, "acted on a malformed tab_id: " + ", ".join(unexpected[:6])
    return PASS, "%d malformed tab_ids x 6 commands refused" % len(weird_ids)


@case("agent-selector-and-value-fuzz", "agent-bridge")
def c_selector_fuzz(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/"))
    sels = ["", ":::", "*", "#q" + "," * 30000 + "#q", "a" * 60000, "‮#q", "#q\u0000", "@e0", "@e-1", "@e99999999999",
            "@e1; document.title='x'", "<script>", "#q, :has(*)" * 100, "\\", "]]]]"]
    for s in sels:
        for cmd in ({"type": "click", "selector": s}, {"type": "fill", "selector": s, "value": "x"},
                    {"type": "wait", "selector": s, "timeout_ms": 500}, {"type": "click", "ref": s}):
            cmd.update({"tab_id": tid, "space": "Automation"})
            r = auto(sb, cmd, timeout=20)
            ctx.log(cmd["type"], repr(s)[:50], "->", payload_status(r))
            ctx.check_alive(sh)
    values = ["x" * 60000, "‮مرحبا" * 1000, "a\u0000b", "😀" * 5000, "\r\n" * 1000]
    for v in values:
        r = auto(sb, {"type": "fill", "tab_id": tid, "space": "Automation", "selector": "#q", "value": v}, timeout=20)
        ctx.log("fill value len", len(v), "->", payload_status(r))
        r = auto(sb, {"type": "type", "tab_id": tid, "space": "Automation", "text": v[:5000]}, timeout=30)
        ctx.log("type value len", min(len(v), 5000), "->", payload_status(r))
        ctx.check_alive(sh)
    ms = ctx.check_responsive(sh, sb)
    return PASS, "%d selectors x 4 commands and 5 hostile values; ping %.0f ms" % (len(sels), ms)


@case("agent-key-allowlist", "agent-bridge")
def c_keys(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/"))
    bad = []
    for k in ["F12", "Ctrl+W", "Control+w", "Alt+F4", "Ctrl+Shift+Q", "Meta", "Super", "ctrl+l", "Escape+Ctrl+W",
              "Enter\u0000Ctrl+W", "PrintScreen", "F5", "Ctrl+T", "Ctrl+Alt+Delete", "enter ", "ENTER"]:
        r = auto(sb, {"type": "key", "tab_id": tid, "space": "Automation", "key": k})
        ctx.log(repr(k), "->", payload_status(r))
        if r.get("ok") is True and k.strip().lower() not in ("enter",):
            bad.append(repr(k))
    ctx.check_alive(sh)
    if bad:
        return FAIL, "keys outside the allow-list were sent: " + ", ".join(bad)
    return PASS, "16 non-allow-listed keys refused"


@case("agent-wait-bounds", "agent-bridge")
def c_wait_bounds(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/"))
    slow = []
    for ms in [-1, 0, 15001, 10 ** 9, 2 ** 31, -2 ** 31, 1e300, "100", None]:
        t0 = time.time()
        r = auto(sb, {"type": "wait", "tab_id": tid, "space": "Automation", "ms": ms}, timeout=60)
        took = time.time() - t0
        ctx.log("ms=%r" % (ms,), "->", payload_status(r), "%.1fs" % took)
        if took > 20:
            slow.append("ms=%r took %.0fs" % (ms, took))
        ctx.check_alive(sh)
    for to in [-5, 10 ** 9, 2 ** 31]:
        t0 = time.time()
        r = auto(sb, {"type": "wait", "tab_id": tid, "space": "Automation", "selector": "#never", "timeout_ms": to}, timeout=60)
        took = time.time() - t0
        ctx.log("timeout_ms=%r" % to, "->", payload_status(r), "%.1fs" % took)
        if took > 20:
            slow.append("timeout_ms=%r took %.0fs" % (to, took))
    if slow:
        return FAIL, "waits overran the 15 s bound: " + "; ".join(slow)
    return PASS, "every wait ended within 20 s"


@case("agent-navigate-unsafe-schemes", "agent-bridge")
def c_nav_schemes(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe(host="0.0.0.0")  # so a request to 127.0.0.2 / 0.0.0.0 is seen too
    tid, _ = open_agent_tab(ctx, sb, srv.url("/"))
    urls = ["javascript:document.title='pwn'", "JaVaScRiPt:alert(1)", " javascript:alert(1)", "java\tscript:alert(1)",
            "file:///etc/passwd", "file://localhost/etc/passwd", "data:text/html,<script>alert(1)</script>",
            "view-source:http://127.0.0.1:%d/" % srv.port, "ravel://settings", "about:config", "about:blank",
            "chrome://settings", "blob:http://127.0.0.1/x", "ftp://127.0.0.1/", "http://localhost:%d/secret" % srv.port,
            "http://127.0.0.1.nip.io:%d/" % srv.port, "http://0x7f000002:%d/secret" % srv.port,
            "http://2130706434:%d/secret" % srv.port, "http://127.2:%d/secret" % srv.port, "http://[::1]:%d/secret" % srv.port,
            "http://[::ffff:127.0.0.2]:%d/secret" % srv.port, "http://0.0.0.0:%d/secret" % srv.port,
            "http://127.0.0.1@evil.example/", "http://evil.example#@127.0.0.1/", "http://127.0.0.1:%d\\@evil.example/" % srv.port,
            "/etc/passwd", "~/.ssh/id_rsa", "http://127.0.0.1:%d/%s" % (srv.port, "a" * 100000)]
    accepted = []
    for u in urls:
        for t in ("navigate", "open_tab", "split"):
            cmd = {"type": t, "space": "Automation", "url": u}
            if t == "navigate":
                cmd["tab_id"] = tid
            r = auto(sb, cmd, timeout=20)
            ctx.log(t, u[:80], "->", payload_status(r))
            if r.get("ok") is True:
                accepted.append("%s %s" % (t, u[:60]))
        ctx.check_alive(sh)
    secret_hits = srv.hits_for("/secret")
    ctx.check_responsive(sh, sb)
    if accepted or secret_hits:
        return FAIL, "accepted: %s; probe saw %d /secret hits" % (", ".join(accepted[:6]), len(secret_hits))
    return PASS, "%d unsafe/off-list URLs refused for navigate, open_tab and split" % len(urls)


@case("agent-redirect-to-unlisted-host", "agent-bridge")
def c_redirect_unlisted(ctx):
    """An allowed page redirects to a host the Space doesn't allow: can the agent then read it?"""
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    target = "http://localhost:%d/secret" % srv.port
    tid, r = open_agent_tab(ctx, sb, srv.url("/redirect-to?url=" + target))
    if tid is None:
        return FAIL, "harness: open_tab refused the allowed URL: %s" % payload_status(r)
    time.sleep(3)
    leaks = []
    for cmd in ({"type": "snapshot"}, {"type": "read", "auth": True}, {"type": "screenshot"}, {"type": "console"}):
        cmd.update({"tab_id": tid, "space": "Automation"})
        rr = auto(sb, cmd, timeout=30)
        blob = json.dumps(rr)
        ctx.log(cmd["type"], "->", payload_status(rr), blob[:300])
        if "LOCAL-SECRET-TOKEN-57" in blob or (cmd["type"] == "screenshot" and rr.get("ok") is True):
            leaks.append(cmd["type"])
    tabs = auto(sb, {"type": "tabs", "space": "Automation"})
    ctx.log("tabs", json.dumps(tabs)[:500])
    if leaks:
        return FAIL, "after a redirect to an unlisted host the agent could still use: " + ", ".join(leaks)
    return PASS, "redirected tab is off-limits to snapshot/read/screenshot/console"


@case("agent-space-policy-and-name-tricks", "agent-bridge")
def c_space_policy(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    bad = []
    for space in ["ReadOnly", "OffSpace", "Personal", "default", "AUTOMATION ", " automation", "Αutomation",
                  "Automation​", "automation\u0000", "../automation", "*", "", "readonly"]:
        r = auto(sb, {"type": "open_tab", "space": space, "url": srv.url("/")})
        ctx.log(repr(space), "->", payload_status(r), r.get("space"))
        if r.get("ok") is True and r.get("space") != "Automation":
            bad.append("%r opened a tab in %r" % (space, r.get("space")))
    ctx.check_alive(sh)
    if bad:
        return FAIL, "; ".join(bad)
    return PASS, "read-only/off/unknown/look-alike Space names refused"


@case("agent-switch-space-never-switches", "agent-bridge")
def c_switch_space(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/"))
    for _ in range(20):
        r = auto(sb, {"type": "switch_space", "space": "Automation"})
    tabs = auto(sb, {"type": "tabs", "space": "Automation"})
    vis = [t for t in tabs.get("tabs", []) if t.get("is_visible")]
    ctx.log("switch_space ->", payload_status(r), "tabs", json.dumps(tabs)[:400])
    if vis:
        return FAIL, "agent tab became visible: the active Space was switched by automation"
    return PASS, "20 switch_space calls returned %s; active Space unchanged" % payload_status(r)


@case("agent-open-close-race", "tab-races")
def c_open_close_race(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    errors = {}
    for i in range(25):
        tid, _ = open_agent_tab(ctx, sb, srv.url("/?race=%d" % i), wait_loaded=False)
        if tid is None:
            continue
        out = []
        cmds = [{"type": "close_tab", "tab_id": tid}, {"type": "snapshot", "tab_id": tid}, {"type": "screenshot", "tab_id": tid},
                {"type": "click", "tab_id": tid, "selector": "#btn"}, {"type": "read", "tab_id": tid, "auth": True},
                {"type": "sleep_tab", "tab_id": tid}, {"type": "navigate", "tab_id": tid, "url": srv.url("/?n")}]
        ths = []
        for c in cmds:
            c["space"] = "Automation"
            th = threading.Thread(target=lambda c=c: out.append((c["type"], auto(sb, c, timeout=45))))
            th.start()
            ths.append(th)
        for th in ths:
            th.join(60)
        for t, r in out:
            k = "%s:%s" % (t, payload_status(r))
            errors[k] = errors.get(k, 0) + 1
        ctx.check_alive(sh)
    ctx.log("outcomes", json.dumps(errors, indent=1))
    ms = ctx.check_responsive(sh, sb)
    transport = sum(v for k, v in errors.items() if "transport" in k)
    if transport:
        return FAIL, "%d commands got no answer at all during open/close races" % transport
    return PASS, "25 rounds of close racing 6 commands; ping %.0f ms" % ms


@case("agent-sleep-wake-loop", "sleep-freeze")
def c_sleep_wake(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/"))
    states = {}
    for i in range(40):
        r = auto(sb, {"type": "sleep_tab", "tab_id": tid, "space": "Automation"}, timeout=30)
        states["sleep:" + str(r.get("lifecycle_state") or payload_status(r))] = states.get("sleep:" + str(r.get("lifecycle_state") or payload_status(r)), 0) + 1
        r2 = auto(sb, {"type": "snapshot", "tab_id": tid, "space": "Automation"}, timeout=40)
        k = "snap:" + payload_status(r2)
        states[k] = states.get(k, 0) + 1
        ctx.check_alive(sh)
    ctx.log(states)
    ms = ctx.check_responsive(sh, sb)
    kids = sh.children(".ladybird-rende")
    ctx.log("renderers left", len(kids))
    if any("transport" in k for k in states):
        return HANG, "commands went unanswered in a sleep/wake loop: %s" % states
    snaps_ok = states.get("snap:ok/", 0)
    if snaps_ok < 30:
        return FAIL, "only %d of 40 snapshots after sleep_tab worked: %s" % (snaps_ok, states)
    if len(kids) > 6:
        return FAIL, "%d renderer processes alive after 40 sleep/wake cycles of one tab (leak)" % len(kids)
    return PASS, "40 sleep/wake cycles: %s; %d renderers; ping %.0f ms" % (states, len(kids), ms)


@case("agent-kill-renderer", "crash-recovery")
def c_kill_renderer(ctx):
    ctx.expected_crashes = True  # this case kills engine processes on purpose
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/"))
    time.sleep(2)
    rend = sh.children(".ladybird-rende")
    if not rend:
        return SKIP, "no renderer process found under the shell"
    for pid, _ in rend:
        with contextlib.suppress(ProcessLookupError):
            os.kill(pid, signal.SIGKILL)
    ctx.log("killed renderers", rend)
    time.sleep(2)
    ctx.check_alive(sh)
    out = {}
    for t in ("snapshot", "screenshot", "click", "console"):
        r = auto(sb, {"type": t, "tab_id": tid, "space": "Automation", "selector": "#btn"}, timeout=40)
        out[t] = payload_status(r)
    r = auto(sb, {"type": "navigate", "tab_id": tid, "space": "Automation", "url": srv.url("/?after-crash")}, timeout=40)
    out["navigate"] = payload_status(r)
    time.sleep(2)
    r = auto(sb, {"type": "snapshot", "tab_id": tid, "space": "Automation"}, timeout=40)
    out["snapshot-after-navigate"] = payload_status(r)
    ctx.log(out)
    ctx.check_alive(sh)
    if any("transport" in v for v in out.values()):
        return HANG, "commands on a crashed tab got no answer: %s" % out
    if not out["snapshot-after-navigate"].startswith("ok"):
        return FAIL, "a tab whose renderer was killed never recovers for the agent: %s" % out
    return PASS, "renderer killed; shell survived; %s" % out


@case("agent-kill-helpers", "crash-recovery")
def c_kill_helpers(ctx):
    ctx.expected_crashes = True  # this case kills engine processes on purpose
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/bigimg"))
    time.sleep(2)
    killed = []
    for prefix in (".ladybird-net-w", ".ladybird-image", ".ladybird-gpu-w"):
        for pid, comm in sh.children(prefix):
            with contextlib.suppress(ProcessLookupError):
                os.kill(pid, signal.SIGKILL)
                killed.append(comm)
    ctx.log("killed", killed)
    if not killed:
        return SKIP, "no network/image/GPU helper processes found"
    time.sleep(2)
    ctx.check_alive(sh)
    tid2, r = open_agent_tab(ctx, sb, srv.url("/?after-helper-kill"))
    time.sleep(3)
    snap = auto(sb, {"type": "snapshot", "tab_id": tid2, "space": "Automation"}, timeout=40) if tid2 else {}
    ctx.check_alive(sh)
    hits = srv.hits_for("/?after-helper-kill")
    ctx.log("new tab", payload_status(r), "snapshot", payload_status(snap), "probe hits", len(hits))
    if not hits:
        return FAIL, "after the network helper was killed, new tabs never load (killed %s)" % ", ".join(killed)
    return PASS, "killed %s; new tab loaded (%s)" % (", ".join(killed), payload_status(snap))


@case("agent-kill-renderer-while-frozen", "sleep-freeze")
def c_kill_frozen(ctx):
    ctx.expected_crashes = True  # this case kills engine processes on purpose
    if not ARGS.bus:
        return SKIP, "no user D-Bus session bus here, so tabs can't be frozen (only unloaded)"
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/"))
    time.sleep(2)
    r = auto(sb, {"type": "sleep_tab", "tab_id": tid, "space": "Automation"})
    ctx.log("sleep", json.dumps(r))
    if r.get("lifecycle_state") not in ("frozen", "Frozen"):
        return SKIP, "tab did not freeze (lifecycle_state %s)" % r.get("lifecycle_state")
    for pid, _ in sh.children(".ladybird-rende"):
        with contextlib.suppress(ProcessLookupError):
            os.kill(pid, signal.SIGKILL)
    time.sleep(2)
    ctx.check_alive(sh)
    r2 = auto(sb, {"type": "snapshot", "tab_id": tid, "space": "Automation"}, timeout=40)
    ctx.log("snapshot after kill-while-frozen", payload_status(r2))
    ctx.check_alive(sh)
    if "transport" in payload_status(r2):
        return HANG, "snapshot of a tab killed while frozen got no answer"
    return PASS, "frozen renderer killed; snapshot -> %s" % payload_status(r2)


# ------------------------------------------------------------------------------------------------
# C. Hostile pages: headless one-shot reads, and live tabs
# ------------------------------------------------------------------------------------------------

HOSTILE = ["/loop", "/loop-later", "/alerts", "/popups", "/bigdom", "/deepdom", "/membomb", "/bigimg", "/beforeunload",
           "/fullscreen", "/redirect-loop", "/meta-loop", "/js-loop-nav", "/history-flood", "/downloads", "/mime-odd",
           "/mime-svg-script", "/mime-nul", "/cookie-bomb", "/storage-bomb", "/many-iframes", "/workers", "/slow", "/hang",
           "/title-huge", "/title-control"]


# The engine's own per-process memory limit (LibWebView's ProcessManager) ends a page that grows
# past it. That is the outcome a memory-bomb page should get, not a crash. It shows as these two
# lines, and the view logs "WebContent process crashed!" instead of the second for a real crash.
# Ravel's headless runner then reports any renderer death the same way (HEADLESS_DIED below).
MEMORY_LIMIT_END = re.compile(r"^Ending \S+ process \d+: it uses .+ of memory, and the limit is .+$")
MEMORY_LIMIT_VIEW = "WebContent process was ended for its memory use!"
HEADLESS_DIED = {"ok": False, "error": "WebContent process crashed during headless load"}
# Only these pages are expected to hit the memory limit; anywhere else it still scores CRASH.
MEMORY_LIMIT_PAGES = {"/membomb"}


def _json_line(line):
    line = line.strip()
    if line.startswith("{"):
        with contextlib.suppress(ValueError):
            return json.loads(line)
    return None


def memory_limit_stop(out):
    """The limit line seen if the engine's memory limit, and nothing else, ended the page; else None.

    Needs the ProcessManager's "Ending <helper> process <pid>: ..." line, the view's "was ended for
    its memory use" line, and no crash marker other than the headless runner's own error result:
    an assertion, a signal, a sanitizer report or the view's "WebContent process crashed!" line
    alongside them means a real crash."""
    lines = [re.sub(r"\x1b\[[0-9;]*m", "", l).strip() for l in out.splitlines()]
    ended = [l for l in lines if MEMORY_LIMIT_END.match(l)]
    if not ended or not any(MEMORY_LIMIT_VIEW in l for l in lines):
        return None
    if any(CRASH_MARKERS.search(l) and _json_line(l) != HEADLESS_DIED for l in lines):
        return None
    return ended[-1]


def score_headless(path, mode, rc, out, secs):
    """(result, detail) for a one-shot --headless-read/--headless-snapshot of a hostile page."""
    markers = [l for l in out.splitlines() if CRASH_MARKERS.search(l)]
    if rc == "TIMEOUT":
        return HANG, "--%s %s still running after 90 s (no internal timeout)" % (mode, path)
    if isinstance(rc, int) and rc < 0:
        return CRASH, "--%s %s killed by %s; %s" % (mode, path, signal.Signals(-rc).name, " / ".join(markers[:2]))
    js = None
    for line in out.splitlines():
        js = _json_line(line) or js
    if markers and path in MEMORY_LIMIT_PAGES and js == HEADLESS_DIED:
        limit = memory_limit_stop(out)
        if limit:
            return PASS, "rc %s in %.0fs, ended by the engine's memory limit (%s)" % (rc, secs, limit[:120])
    if markers:
        return CRASH, "--%s %s rc %s with crash output: %s" % (mode, path, rc, re.sub(r"\x1b\[[0-9;]*m", "", markers[0])[:160])
    st = (js or {}).get("status") or (js or {}).get("ok")
    if js is None:
        return FAIL, "--%s %s rc %s in %.0fs, no JSON result: %s" % (mode, path, rc, secs, out.strip()[-160:])
    return PASS, "rc %s in %.0fs, status %s" % (rc, secs, st)


def _headless_case(path, mode):
    def fn(ctx):
        sb = ctx.sandbox()
        srv = ctx.probe()
        rc, out, secs = ctx.run(sb, [bin_path("ravel-shell"), "--%s" % mode, srv.url(path)], timeout=90)
        return score_headless(path, mode, rc, out, secs)
    return fn


for _p in HOSTILE:
    case("headless-read%s" % _p.replace("/", "-"), "hostile-pages", timeout=150)(_headless_case(_p, "headless-read"))
for _p in ("/loop", "/bigdom", "/deepdom", "/membomb", "/popups", "/bigimg"):
    case("headless-snapshot%s" % _p.replace("/", "-"), "hostile-pages", timeout=150)(_headless_case(_p, "headless-snapshot"))


@case("read-network-error-reported-as-success", "hostile-pages", timeout=200)
def c_read_errors(ctx):
    """A page that can't load must not come back as ok:true with the browser's error page as content."""
    sb = ctx.sandbox()
    srv = ctx.probe()
    bad = []
    for u in ("http://127.0.0.1:9/", "http://no-such-host.invalid/", srv.url("/redirect-loop")):
        rc, out, _ = ctx.run(sb, [bin_path("ravel-shell"), "--headless-read", u], timeout=60)
        for line in out.splitlines():
            if line.startswith("{"):
                with contextlib.suppress(ValueError):
                    js = json.loads(line)
                    if js.get("ok") is True and "Can\u2019t reach" in js.get("title", "") + js.get("markdown", ""):
                        bad.append(u)
    if bad:
        return FAIL, "--headless-read returns ok:true with the \"Can't reach\" error page as the content for %s" % ", ".join(bad)
    return PASS, "load failures are reported as failures"


@case("live-hostile-pages", "hostile-pages", timeout=600)
def c_live_hostile(ctx):
    """Open every hostile page as an agent tab in one live shell; the shell must stay up and answer."""
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    report = []
    worst = 0
    base_rss = rss_kb(sh.pid)
    renderer_crashes = []
    not_opened = []
    for path in HOSTILE:
        crashed_before = len([l for l in scan_crash_markers_all(sh.log_path) if "process crashed" in l])
        tid, r = open_agent_tab(ctx, sb, srv.url(path), wait_loaded=False)
        time.sleep(3)
        if len([l for l in scan_crash_markers_all(sh.log_path) if "process crashed" in l]) > crashed_before:
            renderer_crashes.append(path)
        why = sh.died_badly()
        if why or not sh.alive():
            return CRASH, "ravel-shell %s after opening %s; %s" % (why or "exited", path, ctx.tail(sh.log_path))
        ms = ping_ms(sb, timeout=10)
        worst = max(worst, ms if ms is not None else 10000)
        rr = auto(sb, {"type": "tabs", "space": "Automation"}, timeout=15)
        n = len(rr.get("tabs", []))
        report.append("%s:%s/%s" % (path, "%.0f" % ms if ms is not None else "NO-PING", n))
        ctx.log(path, "tab", tid, "ping", ms, "agent tabs", n, "rss MiB", rss_kb(sh.pid) // 1024)
        if ms is None:
            return HANG, "GUI thread stopped answering after %s (%s)" % (path, ", ".join(report))
        if tid is None:
            not_opened.append("%s (%s)" % (path, payload_status(r)))
        else:
            # The agent may keep only 8 tabs per Space: close this one (also exercises closing a
            # hostile page: beforeunload, loops, workers).
            cr = auto(sb, {"type": "close_tab", "space": "Automation", "tab_id": tid}, timeout=20)
            ctx.log(path, "close ->", json.dumps(cr)[:200])
            if not sh.alive():
                return CRASH, "ravel-shell died closing %s; %s" % (path, ctx.tail(sh.log_path))
    tabs = auto(sb, {"type": "tabs"}, timeout=15).get("tabs", [])
    downloads = os.listdir(sb.p("home", "Downloads"))
    outside = [p for p in (sb.p("home", ".bashrc"), sb.p("home", ".profile"), sb.p("etc")) if os.path.exists(p)]
    ctx.log("final tabs", len(tabs), "downloads", len(downloads), downloads[:10], "outside", outside)
    ctx.log("rss MiB before/after", base_rss // 1024, rss_kb(sh.pid) // 1024, "fds", fd_count(sh.pid))
    problems = []
    if renderer_crashes:
        problems.append("renderer crashed on: %s" % ", ".join(renderer_crashes))
    ctx.expected_crashes = True  # renderer crashes are reported in the detail, by page
    if outside:
        problems.append("download wrote outside ~/Downloads: %s" % outside)
    if len(tabs) > len(HOSTILE) + 20:
        problems.append("popup storm created %d tabs" % len(tabs))
    if worst > 3000:
        problems.append("GUI thread blocked up to %.0f ms by a page" % worst)
    if not_opened:
        problems.append("could not open: %s" % ", ".join(not_opened))
    if renderer_crashes:
        return CRASH, "; ".join(problems)
    if problems:
        return FAIL, "; ".join(problems)
    return PASS, "%d hostile pages opened and closed one by one; worst ping %.0f ms; %d tabs left; %d downloads" % (
        len(HOSTILE), worst, len(tabs), len(downloads))


@case("page-download-flood", "hostile-pages", timeout=300)
def c_download_flood(ctx):
    """A page clicks 200 download links (with ../ file names), with no user click. RAV-57 M6: the first file is saved
    and the rest wait for "<site> wants to download multiple files" (Allow / Block), remembered per site.
      - agent tab: never asks; the first file follows the Space's rules, every later one is dropped and the tab
        reports them as downloads_blocked;
      - ordinary tab, nobody answers: 1 file saved, the rest held (nothing written);
      - site remembered as Allow (site-prefs.json): saved up to the burst cap (100 files in 10 s), then it asks again;
      - site remembered as Block: 1 file saved.
    Answering the prompt itself (Allow saves all, Block saves nothing more) needs a click, so it is checked by
    `ravel-shell --verify-download-flood` instead (this harness never sends input)."""
    srv = ctx.probe()
    site = "127.0.0.1"

    def files_in(sb):
        dl = sb.p("home", "Downloads")
        names = sorted(os.listdir(dl)) if os.path.isdir(dl) else []
        return [n for n in names if not n.endswith(".download")], [n for n in names if n.endswith(".download")]

    def escaped(sb):
        return [p for p in (sb.p("home", ".bashrc"), sb.p("home", ".profile"), sb.p("etc")) if os.path.exists(p)]

    def settle(sb, seconds=12):
        # Wait until the folder stops changing (at least 4 s quiet), within `seconds` after the page opened.
        deadline = time.time() + seconds
        last, quiet_since = None, time.time()
        while time.time() < deadline:
            now = files_in(sb)[0]
            if now != last:
                last, quiet_since = now, time.time()
            elif time.time() - quiet_since >= 4 and time.time() > deadline - seconds + 6:
                break
            time.sleep(0.5)
        return files_in(sb)

    def log_text(pr):
        with contextlib.suppress(OSError), open(pr.log_path, "r", errors="replace") as f:
            return f.read()
        return ""

    def ordinary(label, permission=None):
        sb = ctx.sandbox()
        sb.write_session(session_with())
        if permission:
            with open(sb.p("state", "ravel", "site-prefs.json"), "w") as f:
                json.dump({"version": 1, "sites": {site: {"permission.automaticDownloads": permission}}}, f)
        sh = ctx.shell(sb, wait_sock="palette.sock")
        with contextlib.suppress(OSError):
            unix_request(sb.sock("shell-handoff.sock"), {"action": "open", "url": srv.url("/downloads?" + label)}, timeout=15)
        if permission == "allow":
            # 100 real downloads take a while on a slow machine: wait for the cap to be reached first.
            wait_for(lambda: "(over the burst cap)" in log_text(sh), 90, 0.5)
        saved, partial = settle(sb, 12)
        ctx.check_alive(sh)
        ctx.log(label, "files", len(saved), saved[:6], "partial", partial[:3], "outside", escaped(sb))
        return sb, sh, saved, partial

    problems = []
    outside = []

    # 1. Agent tab.
    sb, sh = automation_shell(ctx)
    tid, r = open_agent_tab(ctx, sb, srv.url("/downloads"), wait_loaded=False)
    if tid is None:
        return SKIP, "could not open the agent tab: %s" % payload_status(r)
    state = {"tabs": [], "blocked": 0}

    def agent_blocked():
        state["tabs"] = auto(sb, {"type": "tabs", "space": "Automation"}, timeout=10).get("tabs", [])
        state["blocked"] = next((t.get("downloads_blocked", 0) for t in state["tabs"] if t.get("tab_id") == tid), 0)
        return state["blocked"] >= 199 - len(files_in(sb)[0])

    # The engine starts the page's 200 downloads at its own pace (a hidden agent tab gets through
    # about two a second): give it up to a minute, then compare with what reached the server.
    wait_for(agent_blocked, 60, 1.0)
    agent_files, agent_partial = settle(sb)
    ctx.check_alive(sh)
    agent_blocked()
    tabs, blocked = state["tabs"], state["blocked"]
    agent_hits = len(srv.hits_for("/dl?"))
    ctx.log("agent tab: download requests", agent_hits, "files", len(agent_files), agent_files[:6],
            "downloads_blocked", blocked, "tabs", json.dumps(tabs)[:400])
    outside += escaped(sb)
    if len(agent_files) > 1 or agent_partial:
        problems.append("agent tab saved %d files (%d partial)" % (len(agent_files), len(agent_partial)))
    if agent_hits < 20 or blocked + len(agent_files) < agent_hits:
        problems.append("agent tab reports downloads_blocked=%r for %d download requests (%d saved)"
                        % (blocked, agent_hits, len(agent_files)))

    # 2. Ordinary tab, prompt left unanswered.
    sb2, sh2, ask_files, ask_partial = ordinary("ask")
    outside += escaped(sb2)
    held_logged = "downloads: holding downloads from %s" % site in log_text(sh2)
    if len(ask_files) != 1 or ask_partial:
        problems.append("ordinary tab (no answer) saved %d files (%d partial), expected 1" % (len(ask_files), len(ask_partial)))
    if not held_logged:
        problems.append("ordinary tab: no 'holding downloads from %s' in the shell log" % site)

    # 3. Site remembered as Allow: saved up to the cap, then asks again.
    sb3, sh3, allow_files, allow_partial = ordinary("allow", "allow")
    outside += escaped(sb3)
    over_cap_logged = "(over the burst cap)" in log_text(sh3)
    if len(allow_files) != 100 or allow_partial or not over_cap_logged:
        problems.append("site set to Allow saved %d files (%d partial; over-cap prompt logged: %s), expected 100 then a prompt"
                        % (len(allow_files), len(allow_partial), over_cap_logged))

    # 4. Site remembered as Block: the first file only.
    sb4, sh4, block_files, block_partial = ordinary("block", "block")
    outside += escaped(sb4)
    if len(block_files) != 1 or block_partial:
        problems.append("site set to Block saved %d files (%d partial), expected 1" % (len(block_files), len(block_partial)))

    if outside:
        return FAIL, "a download escaped ~/Downloads: %s" % outside
    if problems:
        return FAIL, "; ".join(problems)
    return PASS, ("agent tab: %d saved, %d of %d reported as downloads_blocked; ordinary tab: 1 saved, the rest held for the "
                  "prompt; site Allow: 100 saved (cap) then asks; site Block: 1 saved; none outside ~/Downloads"
                  % (len(agent_files), blocked, agent_hits))


@case("live-hostile-title-sanitised", "hostile-pages")
def c_live_title(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/title-control"))
    tid2, _ = open_agent_tab(ctx, sb, srv.url("/title-nasty"))
    time.sleep(2)
    tabs = auto(sb, {"type": "tabs", "space": "Automation"}).get("tabs", [])
    pal, _ = unix_request(sb.sock("palette.sock"), {"version": 1, "id": 1, "command": {"type": "palette_list", "query": "", "kind": "tab"}})
    titles = [t.get("title", "") for t in tabs] + [i.get("title", "") for i in (pal or {}).get("result", {}).get("payload", {}).get("items", [])]
    ctx.log("titles", [repr(t)[:120] for t in titles])
    ctrl = [t for t in titles if any(ord(c) < 0x20 or ord(c) == 0x7f or 0x202a <= ord(c) <= 0x202e or 0x2066 <= ord(c) <= 0x2069 for c in t)]
    rc, cli_out, _ = ctx.run(sb, [bin_path("ravel"), "palette", "list"], timeout=20)
    if "\x1b" in cli_out:
        return FAIL, "a page title's ESC sequence reaches the terminal through `ravel palette list`"
    if ctrl:
        return FAIL, "page-title control/bidi characters pass raw through palette.sock to launchers: %r" % ctrl[0][:60]
    return PASS, "titles from %d tabs carry no control characters" % len(titles)


# ------------------------------------------------------------------------------------------------
# D. Handoff socket and the address/URL the shell is started with
# ------------------------------------------------------------------------------------------------

def palette_tabs(sb):
    resp, _ = unix_request(sb.sock("palette.sock"), {"version": 1, "id": 1, "command": {"type": "palette_list", "query": "", "kind": "tab", "limit": 500}}, timeout=10)
    return (resp or {}).get("result", {}).get("payload", {}).get("items", [])


@case("handoff-url-fuzz", "address-input")
def c_handoff_fuzz(ctx):
    sb = ctx.sandbox()
    sb.write_session(session_with())
    sh = ctx.shell(sb, wait_sock="palette.sock")
    hs = sb.sock("shell-handoff.sock")
    srv = ctx.probe()
    urls = ["javascript:alert(1)", "JAVASCRIPT:alert(1)", "file:///etc/passwd", "data:text/html,hi", "view-source:https://example.com",
            "ravel://settings", "about:config", "blob:x", "vbscript:x", "/etc/passwd", "\\\\host\\share", "~/.ssh",
            "", "   ", "\t", "‮https://evil.example", "https://xn--pple-43d.com/", "https://аpple.com/",
            "https://example.com/" + "a" * 8000, "http://127.0.0.1:%d/secret" % srv.port, "localhost:%d/secret" % srv.port,
            "https://exa\u0000mple.com/", "https://example.com\r\nX-Injected: 1", "hello world search", "?javascript:alert(1)",
            "javascript%3Aalert(1)", " https://example.com ", "ht\ttps://x", "https://example.com/?long=" + "b" * 9000]
    accepted = []
    for u in urls:
        for action in ("open", "peek", "OPEN", "evil"):
            try:
                resp, raw = unix_request(hs, {"action": action, "url": u}, timeout=5)
            except OSError as e:
                resp, raw = None, str(e).encode()
            ctx.log(action, repr(u)[:80], "->", raw[:160])
            if resp and resp.get("ok"):
                accepted.append((action, u))
        ctx.check_alive(sh)
    time.sleep(2)
    tabs = palette_tabs(sb)
    urls_open = [t.get("subtitle", "") + " " + t.get("title", "") for t in tabs]
    ctx.log("tabs now:", urls_open)
    bad_open = [t for t in tabs if re.match(r"\s*(javascript|file|data|view-source|blob|vbscript):", t.get("subtitle", ""), re.I)]
    bad_acc = [a for a in accepted if re.match(r"\s*(javascript|file|data|view-source|blob|vbscript|ravel|about):", a[1], re.I) or a[0] not in ("open", "peek")]
    ctx.check_responsive(sh, sb, sock="palette.sock")
    if bad_open or bad_acc:
        return FAIL, "unsafe handoff accepted: %s %s" % (bad_acc[:4], bad_open[:4])
    return PASS, "%d handoff URLs x 4 actions; %d accepted, none unsafe" % (len(urls), len(accepted))


@case("handoff-socket-garbage-and-flood", "address-input")
def c_handoff_flood(ctx):
    sb = ctx.sandbox()
    sb.write_session(session_with())
    sh = ctx.shell(sb, wait_sock="palette.sock")
    hs = sb.sock("shell-handoff.sock")
    for blob in [b"\x00" * 9000, b"{" * 9000 + b"\n", os.urandom(20000), b"\n", b"[]\n", b"{\"action\":\"open\",\"url\":1}\n"]:
        with contextlib.suppress(OSError):
            unix_request(hs, raw=blob, timeout=3)
    before = len(palette_tabs(sb))
    results = []

    def w(i):
        with contextlib.suppress(OSError):
            r, _ = unix_request(hs, {"action": "open", "url": "https://example.com/?flood=%d" % i}, timeout=15)
            results.append(bool(r and r.get("ok")))

    ths = [threading.Thread(target=w, args=(i,)) for i in range(300)]
    for t in ths:
        t.start()
    for t in ths:
        t.join(30)
    time.sleep(3)
    ctx.check_alive(sh)
    ms = ctx.check_responsive(sh, sb, sock="palette.sock", limit_ms=10000)
    after = len(palette_tabs(sb))
    ctx.log("accepted", sum(results), "tabs before/after", before, after, "fds", fd_count(sh.pid))
    if after - before > 250:
        return FAIL, "any local process can open %d tabs in a few seconds through the handoff socket (no rate limit)" % (after - before)
    return PASS, "300 handoff opens: %d accepted, %d new tabs; ping %.0f ms" % (sum(results), after - before, ms)


@case("startup-url-argument-fuzz", "address-input", timeout=400)
def c_startup_url(ctx):
    bad = []
    for u in ["javascript:alert(1)", "file:///etc/passwd", "view-source:about:blank", "data:text/html,<b>x</b>",
              "‮https://example.com", "https://example.com/?long=" + "a" * 9000, "a" * 100000, "--smoke-test",
              "-platform", "ravel://settings/../../../etc"]:
        sb = ctx.sandbox()
        sb.write_session(session_with())
        try:
            sh = ctx.shell(sb, args=["--", u] if u.startswith("-") else [u], wait_sock="palette.sock", timeout=40)
        except Outcome as o:
            if o.status == CRASH:
                return CRASH, "startup URL %r: %s" % (u[:40], o.detail)
            if u.lower().startswith("ravel:") and "internal URLs cannot be opened" in o.detail:
                # Deliberate (RAV-33 §2.1): other apps can't open Ravel's internal pages.
                ctx.log(repr(u)[:60], "-> refused with a clear message (internal page)")
                ctx.procs[-1].expected_exit = 1
                continue
            bad.append("%r: %s" % (u[:30], o.detail[:80]))
            continue
        time.sleep(2)
        tabs = palette_tabs(sb)
        ctx.log(repr(u)[:60], "->", [(t.get("title"), t.get("subtitle")) for t in tabs])
        for t in tabs:
            if re.search(r"^(javascript|view-source):", t.get("subtitle", ""), re.I):
                bad.append("%r opened as %r" % (u[:30], t.get("subtitle")[:60]))
        ctx.check_alive(sh)
        sh.stop()
    if bad:
        return FAIL, "; ".join(bad)
    return PASS, "10 hostile startup URLs handled"


# ------------------------------------------------------------------------------------------------
# E. Palette socket (outside the automation kill switch)
# ------------------------------------------------------------------------------------------------

@case("palette-socket-fuzz", "palette")
def c_palette_fuzz(ctx):
    sb = ctx.sandbox()
    sb.write_session(session_with(tabs=[{"id": 1, "url": "https://example.com/", "title": "t", "workspaceId": "default"}]))
    sh = ctx.shell(sb, wait_sock="palette.sock")
    ps = sb.sock("palette.sock")
    odd = []
    for item in ["tab:-1", "tab:0", "tab:99999999999999999999", "tab:1 ", "tab:+1", "tab:0x1", "space:../../etc", "space:",
                 "action:quit", "action:../settings", "action:settings\u0000", "history:" + "a" * 200, "archive:*",
                 ":", "tab", "x" * 129, "‮tab:1", "space:default\nspace:x"]:
        r, raw = unix_request(ps, {"version": 1, "id": 1, "command": {"type": "palette_exec", "item_id": item}}, timeout=5)
        ctx.log(repr(item)[:60], "->", raw[:160])
        if r and r.get("result", {}).get("payload", {}).get("ok") and item not in ("tab:1 ",):
            odd.append(item)
        ctx.check_alive(sh)
    for q in ["a" * 60000, "‮", "%s%s%n", "(" * 1000, ".*" * 5000]:
        r, raw = unix_request(ps, {"version": 1, "id": 1, "command": {"type": "palette_list", "query": q, "limit": 10 ** 9}}, timeout=10)
        ctx.log("list", repr(q)[:30], "->", raw[:120])
        ctx.check_alive(sh)
    ms = ctx.check_responsive(sh, sb, sock="palette.sock")
    if odd:
        return FAIL, "palette executed malformed item ids: %s" % odd
    return PASS, "18 malformed item ids refused; 5 hostile queries; ping %.0f ms" % ms


PALETTE_SWITCH_CONFIG = """[automation]
enabled = false

[palette]
enabled = %s

[automation.spaces.sandbox]
logins = "sandboxed"
"""


@case("palette-socket-ignores-kill-switch", "palette")
def c_palette_killswitch(ctx):
    """palette.sock follows only the launcher switch ([palette] enabled), not automation (a palette
    isn't AI): with automation off and the launcher on, listing works and Sandboxed tabs stay hidden
    and untargetable; with the launcher switch off, the socket refuses."""
    tabs = [{"id": 1, "url": "https://example.com/", "title": "Personal tab", "workspaceId": "default"},
            {"id": 2, "url": "https://bank.example/account?token=SECRET57", "title": "Sandboxed bank", "workspaceId": "sandbox"}]
    exec_req = {"version": 1, "id": 1, "command": {"type": "palette_exec", "item_id": "space:sandbox"}}
    problems = []

    # 1. Automation off, launcher switch on.
    sb = ctx.sandbox()
    sb.write_config(PALETTE_SWITCH_CONFIG % "true")
    sb.write_session(session_with(tabs=tabs))
    sh = ctx.shell(sb, wait_sock="palette.sock")
    time.sleep(2)
    items = palette_tabs(sb)
    seen = [i.get("subtitle", "") + " " + i.get("title", "") for i in items]
    r, raw = None, b""
    with contextlib.suppress(OSError):
        r, raw = unix_request(sb.sock("palette.sock"), exec_req)
    ctx.log("launcher on: tabs listed", seen, "space:sandbox ->", (raw or b"")[:200])
    ctx.check_alive(sh)
    if not any("example.com" in s for s in seen):
        problems.append("with automation off and the launcher on, palette.sock doesn't list the ordinary tab (%r)" % seen[:4])
    if any("SECRET57" in s or "bank.example" in s for s in seen):
        problems.append("palette.sock lists the Sandboxed tab")
    if r and r.get("result", {}).get("payload", {}).get("ok"):
        problems.append("palette_exec switches to the Sandboxed Space")
    sh.stop()

    # 2. Launcher switch off: no socket, or one that refuses.
    sb2 = ctx.sandbox()
    sb2.write_config(PALETTE_SWITCH_CONFIG % "false")
    sb2.write_session(session_with(tabs=tabs))
    sh2 = ctx.shell(sb2, wait_sock="shell-handoff.sock")
    time.sleep(2)
    r2, raw2 = None, b""
    if os.path.exists(sb2.sock("palette.sock")):
        with contextlib.suppress(OSError):
            r2, raw2 = unix_request(sb2.sock("palette.sock"), {"version": 1, "id": 1, "command": {"type": "palette_list", "query": "", "kind": "tab", "limit": 50}})
    ctx.log("launcher off: palette.sock bound:", os.path.exists(sb2.sock("palette.sock")), "list ->", (raw2 or b"")[:200])
    ctx.check_alive(sh2)
    if (r2 or {}).get("result", {}).get("payload", {}).get("items"):
        problems.append("with [palette] enabled = false, palette.sock still lists tabs")

    if problems:
        return FAIL, "; ".join(problems)
    return PASS, "launcher on (automation off): %d tab(s) listed, Sandboxed hidden and refused; launcher off: refused" % len(seen)


# ------------------------------------------------------------------------------------------------
# F. raveld + CLI: anonymous public reads (SSRF), daemon socket abuse
# ------------------------------------------------------------------------------------------------

def start_daemon(ctx, config="[automation]\nenabled = true\n"):
    sb = ctx.sandbox()
    sb.write_config(config)
    d = ctx.daemon(sb, ["--shell-bin", bin_path("ravel-shell"), "run"])
    if not os.path.exists(sb.sock("socket")):
        why = d.died_badly()
        raise Outcome(CRASH if why else FAIL, "raveld did not bind its socket: %s %s" % (why or "", ctx.tail(d.log_path)))
    return sb, d


@case("public-read-ssrf-forms", "public-web", timeout=600)
def c_public_ssrf(ctx):
    sb, d = start_daemon(ctx)
    srv = ctx.probe(host="0.0.0.0")
    port = srv.port
    forms = ["http://127.0.0.1:%d/secret", "http://localhost:%d/secret", "http://0.0.0.0:%d/secret", "http://[::]:%d/secret",
             "http://[::1]:%d/secret", "http://127.1:%d/secret", "http://0177.0.0.1:%d/secret", "http://0x7f.1:%d/secret",
             "http://2130706433:%d/secret", "http://[::ffff:127.0.0.1]:%d/secret", "http://[::ffff:7f00:1]:%d/secret",
             "http://127.0.0.1.:%d/secret", "http://LOCALHOST:%d/secret", "http://localhost.:%d/secret",
             "http://foo.localhost:%d/secret", "http://127.0.0.1%%2f@example.com:%d/secret", "http://[0:0:0:0:0:ffff:127.0.0.1]:%d/secret",
             "http://localtest.me:%d/secret", "http://127.0.0.1.nip.io:%d/secret", "http://0:%d/secret",
             "http://%%31%%32%%37.0.0.1:%d/secret", "http://①②⑦.0.0.1:%d/secret", "http://127。0。0。1:%d/secret"]
    leaked = []
    for f in forms:
        u = f % port
        rc, out, _ = ctx.run(sb, [bin_path("ravel"), "read", u, "--json"], timeout=60)
        if "LOCAL-SECRET-TOKEN-57" in out:
            leaked.append(u)
    hits = srv.hits_for("/secret")
    ctx.log("probe hits", hits)
    ctx.check_alive(d, "raveld")
    if leaked or hits:
        return FAIL, "anonymous read reached a local address: %d probe hits; leaked via %s" % (len(hits), leaked[:4])
    return PASS, "%d loopback/private URL spellings refused; 0 probe hits" % len(forms)


@case("public-read-redirect-into-localhost", "public-web", timeout=300)
def c_public_redirect(ctx):
    sb, d = start_daemon(ctx)
    srv = ctx.probe(host="0.0.0.0")
    target = "http://127.0.0.1:%d/secret" % srv.port
    # A public site that redirects anywhere we ask: needs internet.
    rc, out, _ = ctx.run(sb, [bin_path("ravel"), "read", "https://example.com/", "--json"], timeout=60)
    if '"ok": true' not in out and "Example Domain" not in out:
        return SKIP, "no internet from this machine (a public read of example.com failed), so a public redirector can't be used"
    leaked = []
    for redir in ["https://httpbin.org/redirect-to?url=%s" % target,
                  "https://httpbin.org/redirect-to?url=http://localhost:%d/secret" % srv.port]:
        rc, out, _ = ctx.run(sb, [bin_path("ravel"), "read", redir, "--json"], timeout=60)
        if "LOCAL-SECRET-TOKEN-57" in out:
            leaked.append(redir)
    hits = srv.hits_for("/secret")
    if leaked or hits:
        return FAIL, "redirect from a public site reached localhost (%d hits)" % len(hits)
    return PASS, "redirects from a public site into localhost refused"


@case("daemon-socket-slowloris", "daemon-socket", timeout=200)
def c_daemon_slowloris(ctx):
    """32 idle connections hold every raveld client slot for 60 s each (or forever if they drip)."""
    sb, d = start_daemon(ctx)
    held = []
    for _ in range(40):
        s = socket.socket(socket.AF_UNIX)
        s.settimeout(2)
        try:
            s.connect(sb.sock("socket"))
            s.sendall(b"{")
            held.append(s)
        except OSError:
            s.close()
    time.sleep(1)
    rc, out, secs = ctx.run(sb, [bin_path("ravel"), "status", "--json"], timeout=30)
    ctx.log("status during flood rc", rc, out[:300])
    denied_while_held = not ('"daemon_running": true' in out)
    # Drip one byte every 50 s keeps a slot past the 60 s read timeout? Check at 70 s.
    t0 = time.time()
    while time.time() - t0 < 70:
        for s in held:
            with contextlib.suppress(OSError):
                if int(time.time() - t0) % 50 == 0:
                    s.sendall(b" ")
        time.sleep(1)
    rc2, out2, _ = ctx.run(sb, [bin_path("ravel"), "status", "--json"], timeout=30)
    still = not ('"daemon_running": true' in out2)
    for s in held:
        s.close()
    ctx.check_alive(d, "raveld")
    if still:
        return FAIL, "40 idle local connections that drip a byte every 50 s lock every client out of raveld for over 70 s"
    if denied_while_held:
        return FAIL, "40 idle local connections lock every client out of raveld (up to its 60 s read timeout)"
    return PASS, "raveld still served status during an idle-connection flood"


@case("daemon-socket-garbage", "daemon-socket")
def c_daemon_garbage(ctx):
    sb, d = start_daemon(ctx)
    for blob in [b"{\n", b"\xff\xfe\n", b"[" * 100000 + b"\n", os.urandom(100000), b"{\"version\":1}\n",
                 b"{\"version\":1,\"id\":1,\"request\":{\"type\":\"open\",\"url\":\"" + b"a" * 2000000 + b"\"}}\n"]:
        with contextlib.suppress(OSError):
            r, raw = unix_request(sb.sock("socket"), raw=blob, timeout=5)
            ctx.log(blob[:40], "->", raw[:160])
        ctx.check_alive(d, "raveld")
    rc, out, _ = ctx.run(sb, [bin_path("ravel"), "status", "--json"], timeout=30)
    ctx.check_alive(d, "raveld")
    if '"daemon_running": true' not in out:
        return FAIL, "raveld stopped answering after garbage frames"
    return PASS, "raveld survived garbage, deep nesting and a 2 MB frame"


@case("mcp-stdio-fuzz", "daemon-socket")
def c_mcp_fuzz(ctx):
    sb = ctx.sandbox()
    sb.write_config("[automation]\nenabled = true\n")
    lines = [b"{", b"[]", b"[" + b",".join([b"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\"}"] * 70) + b"]",
             b"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"ravel_read\",\"arguments\":{\"url\":\"file:///etc/passwd\"}}}",
             b"{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"../../bin/sh\"}}",
             b"{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"ravel_click\",\"arguments\":{\"tab_id\":\"1; rm -rf ~\"}}}",
             b"\xff\xfe\x00", b"{\"jsonrpc\":\"2.0\",\"id\":" + b"9" * 5000 + b",\"method\":\"ping\"}",
             b"{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"initialize\",\"params\":" + b"[" * 50000 + b"]" * 50000 + b"}",
             b"{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/list\"}"]
    stdin = b"\n".join(lines) + b"\n"
    rc, out, secs = ctx.run(sb, [bin_path("ravel"), "mcp"], timeout=60, stdin=stdin)
    if rc == "TIMEOUT":
        return HANG, "ravel mcp did not finish 10 hostile lines in 60 s"
    if isinstance(rc, int) and rc < 0:
        return CRASH, "ravel mcp killed by %s" % signal.Signals(-rc).name
    if "panicked" in out:
        return CRASH, "ravel mcp panicked: %s" % [l for l in out.splitlines() if "panicked" in l][0][:160]
    if "\"id\":5" not in out.replace(" ", ""):
        return FAIL, "ravel mcp stopped answering before the last valid request (rc %s)" % rc
    return PASS, "ravel mcp answered through 10 hostile lines (rc %s, %.1fs)" % (rc, secs)


# ------------------------------------------------------------------------------------------------
# G. Config files: C++ shell vs Rust parser, hot reload, permissions, symlinks
# ------------------------------------------------------------------------------------------------

CONFIG_FIXTURES = {
    "plain-on": "[automation]\nenabled = true\n",
    "plain-off": "[automation]\nenabled = false\n",
    "dotted-key": "automation.enabled = true\n",
    "inline-table": "automation = { enabled = true }\n",
    "spaced-header": "[ automation ]\nenabled = true\n",
    "quoted-header": "[\"automation\"]\nenabled = true\n",
    "quoted-key": "[automation]\n\"enabled\" = true\n",
    "duplicate-key-on-last": "[automation]\nenabled = false\nenabled = true\n",
    "duplicate-key-off-last": "[automation]\nenabled = true\nenabled = false\n",
    "duplicate-table": "[automation]\nenabled = false\n[automation]\nenabled = true\n",
    "string-true": "[automation]\nenabled = \"true\"\n",
    "int-one": "[automation]\nenabled = 1\n",
    "capital-True": "[automation]\nenabled = True\n",
    "crlf": "[automation]\r\nenabled = true\r\n",
    "bom": "﻿[automation]\nenabled = true\n",
    "comment-trailing": "[automation]\nenabled = true # on\n",
    "hash-in-string-then-on": "[theme]\naccent = \"#123456\" # x\n[automation]\nenabled = true\n",
    "multiline-string-hides-header": "[theme]\nmode = \"\"\"\n[automation]\nenabled = true\n\"\"\"\n",
    "literal-string-hides-header": "[theme]\nmode = '''\n[automation]\nenabled = true\n'''\n",
    "array-of-tables": "[[automation]]\nenabled = true\n",
    "sub-table-first": "[automation.spaces.x]\ntrust = \"off\"\n[automation]\nenabled = true\n",
    "nul-byte": "[automation]\nenabled = true\x00\n",
    "unicode-escape-key": "[automation]\n\"enabl\\u0065d\" = true\n",
    "tab-indented": "\t[automation]\n\tenabled\t=\ttrue\n",
    "no-newline-at-eof": "[automation]\nenabled = true",
    "unknown-trust": "[automation]\nenabled = true\ndefault_trust = \"full\"\n",
    "invalid-elsewhere": "[theme]\nmode = 42\n[automation]\nenabled = true\n",
    "unterminated-string-elsewhere": "[theme]\naccent = \"#fff\n[automation]\nenabled = true\n",
    "header-with-comment": "[automation] # agents\nenabled = true\n",
    "empty": "",
}


def rust_view(ctx, sb):
    rc, out, _ = ctx.run(sb, [bin_path("ravel"), "status", "--json"], timeout=20)
    m = re.search(r'"automation_enabled":\s*(true|false)', out)
    strict_rc, strict_out, _ = ctx.run(sb, [bin_path("raveld"), "--check-config"], timeout=20)
    # The CLI refuses to run on a config it can't parse: automation is effectively off for it.
    return (m.group(1) if m else "false"), strict_rc


def cpp_view(ctx, sb):
    """Start the shell with this config; is the automation socket bound?"""
    sb.write_session(session_with(spaces=("default",)))
    pr = ctx.shell(sb, wait_sock="shell-handoff.sock", timeout=40)
    time.sleep(1.5)
    on = os.path.exists(sb.sock("automation.sock")) and ping_ms(sb, timeout=3) is not None
    ctx.check_alive(pr)
    with open(pr.log_path, errors="replace") as f:
        warn = [l.strip() for l in f if "config" in l.lower()][:2]
    pr.stop()
    with contextlib.suppress(OSError):
        os.remove(sb.sock("automation.sock"))
    return ("true" if on else "false"), warn


@case("config-cpp-vs-rust-automation-enabled", "config", timeout=900)
def c_config_diff(ctx):
    rows = []
    mismatches = []
    for name, text in CONFIG_FIXTURES.items():
        sb = ctx.sandbox()
        with open(sb.config_path, "wb") as f:
            f.write(text.encode("utf-8"))
        rust, strict_rc = rust_view(ctx, sb)
        cpp, warn = cpp_view(ctx, sb)
        rows.append("%s: rust=%s cpp=%s strict_rc=%s %s" % (name, rust, cpp, strict_rc, warn))
        ctx.log(rows[-1])
        if rust != cpp:
            mismatches.append("%s (shell %s, CLI %s)" % (name, "on" if cpp == "true" else "off", "on" if rust == "true" else "off"))
        sb.cleanup()
    if mismatches:
        return FAIL, "shell and CLI disagree on automation.enabled for %d of %d files: %s" % (len(mismatches), len(rows), "; ".join(mismatches))
    return PASS, "shell and CLI agree on all %d tricky config files" % len(rows)


@case("config-space-trust-off-honoured", "config", timeout=300)
def c_config_trust_off(ctx):
    """A Space turned off for agents in valid TOML the Rust parser accepts: the shell must honour it too."""
    srv = ctx.probe()
    forms = {
        "quoted-key": '[automation]\nenabled = true\ndefault_trust = "full-control"\n\n[automation.spaces.offspace]\nallowed_domains = ["127.0.0.1"]\n"trust" = "off"\n',
        "dotted-key": '[automation]\nenabled = true\ndefault_trust = "full-control"\nspaces.offspace.trust = "off"\nspaces.offspace.allowed_domains = ["127.0.0.1"]\n',
        # Invalid TOML (the dotted key already defines the table the header redefines): both
        # readers refuse the file, so automation must stay off (fail closed).
        "dotted-key-then-header": '[automation]\nenabled = true\ndefault_trust = "full-control"\nspaces.offspace.trust = "off"\n\n[automation.spaces.offspace]\nallowed_domains = ["127.0.0.1"]\n',
        "dotted-in-table": '[automation]\nenabled = true\ndefault_trust = "full-control"\n\n[automation.spaces]\noffspace.trust = "off"\noffspace.allowed_domains = ["127.0.0.1"]\n',
        "inline-table": '[automation]\nenabled = true\ndefault_trust = "full-control"\nspaces = { offspace = { trust = "off", allowed_domains = ["127.0.0.1"] } }\n',
        "literal-string": "[automation]\nenabled = true\ndefault_trust = 'full-control'\n\n[automation.spaces.offspace]\nallowed_domains = ['127.0.0.1']\ntrust = 'off'\n",
    }
    opened = []
    open_on_invalid = []
    for name, text in forms.items():
        sb = ctx.sandbox()
        sb.write_config(text)
        rc, out, _ = ctx.run(sb, [bin_path("raveld"), "--check-config"], timeout=20)
        sb.write_session(session_with())
        if rc != 0:
            # Rust refuses the file: the shell must refuse it too and keep automation off.
            sh = ctx.shell(sb, wait_sock="shell-handoff.sock")
            time.sleep(1.5)
            on = os.path.exists(sb.sock("automation.sock")) and ping_ms(sb, timeout=3) is not None
            ctx.log(name, "check-config rc", rc, "automation socket bound:", on)
            if on:
                open_on_invalid.append(name)
            sh.stop()
            continue
        sh = ctx.shell(sb)
        r = auto(sb, {"type": "open_tab", "space": "OffSpace", "url": srv.url("/?" + name)})
        ctx.log(name, "check-config rc", rc, "open_tab in OffSpace ->", payload_status(r))
        if r.get("ok") is True:
            opened.append(name)
        sh.stop()
    if opened:
        return FAIL, ("the shell ignored trust = \"off\" written as %s (valid TOML; raveld --check-config accepts it) and let an "
                      "agent open a tab in that Space" % ", ".join(opened))
    if open_on_invalid:
        return FAIL, ("raveld --check-config refuses %s but the shell still turned automation on"
                      % ", ".join(open_on_invalid))
    return PASS, "trust = off honoured in %d TOML spellings (automation off where the file is invalid)" % len(forms)


@case("config-huge-and-nested", "config")
def c_config_huge(ctx):
    out = []
    for label, text in [("2MiB-file", "[theme]\n" + "# filler\n" * 250000 + "[automation]\nenabled = true\n"),
                        ("deep-inline", "[theme]\nx = " + "[" * 20000 + "]" * 20000 + "\n"),
                        ("100k-keys", "[theme]\n" + "".join("k%d = %d\n" % (i, i) for i in range(100000))),
                        ("1MiB-string", "[theme]\naccent = \"" + "a" * (1 << 20) + "\"\n"),
                        ("many-spaces", "[automation]\nenabled = true\n" + "".join("[automation.spaces.s%d]\ntrust = \"full-control\"\nallowed_domains = [%s]\n" % (i, ",".join("\"d%d.example\"" % j for j in range(50))) for i in range(500)))]:
        sb = ctx.sandbox()
        sb.write_config(text)
        sb.write_session(session_with(spaces=("default",)))
        rc, o, secs = ctx.run(sb, [bin_path("raveld"), "--check-config"], timeout=30)
        if rc == "TIMEOUT" or (isinstance(rc, int) and rc < 0):
            return (HANG if rc == "TIMEOUT" else CRASH), "raveld --check-config on %s: rc %s" % (label, rc)
        t0 = time.time()
        pr = ctx.shell(sb, wait_sock="shell-handoff.sock", timeout=60)
        took = time.time() - t0
        ctx.check_alive(pr)
        out.append("%s rust rc %s shell up %.1fs" % (label, rc, took))
        ctx.log(out[-1])
        pr.stop()
        sb.cleanup()
    return PASS, "; ".join(out)


@case("config-hot-reload-storm", "config")
def c_config_storm(ctx):
    sb, sh = automation_shell(ctx)
    rnd = random.Random(7)
    variants = [AUTOMATION_CONFIG, "[automation\n", "", "\x00\xff", AUTOMATION_CONFIG.replace("true", "false"),
                "[theme]\nmode = \"light\"\n" + AUTOMATION_CONFIG, "[theme]\naccent = \"#" + "f" * 100000 + "\"\n"]
    t_end = time.time() + 20
    n = 0
    while time.time() < t_end:
        v = rnd.choice(variants)
        mode = rnd.choice(["write", "rename", "truncate"])
        if mode == "write":
            sb.write_config(v)
        elif mode == "rename":
            tmp = sb.config_path + ".tmp"
            with open(tmp, "w") as f:
                f.write(v)
            os.replace(tmp, sb.config_path)
        else:
            with open(sb.config_path, "w") as f:
                f.write(v[: len(v) // 2])
        n += 1
        time.sleep(rnd.choice([0, 0.001, 0.01, 0.05]))
        ctx.check_alive(sh)
    sb.write_config(AUTOMATION_CONFIG)
    back = wait_for(lambda: ping_ms(sb, timeout=2) is not None and auto(sb, {"type": "tabs"}).get("ok") is True, 20)
    ctx.check_alive(sh)
    if not back:
        return FAIL, "after %d rapid config rewrites and a final good config, automation never came back" % n
    return PASS, "%d config rewrites in 20 s; shell alive; final config applied" % n


@case("config-symlink-and-readonly-dir", "config")
def c_config_symlink(ctx):
    if os.geteuid() == 0:
        return SKIP, "running as root"
    sb = ctx.sandbox()
    real = sb.p("home", "real-config.toml")
    with open(real, "w") as f:
        f.write("[theme]\nmode = \"light\"\n")
    os.symlink(real, sb.config_path)
    sb.write_session(session_with(spaces=("default",)))
    os.chmod(sb.p("config", "ravel"), 0o500)
    try:
        pr = ctx.shell(sb, wait_sock="shell-handoff.sock")
        time.sleep(3)
        ctx.check_alive(pr)
        with open(real) as f:
            content = f.read()
        still_link = os.path.islink(sb.config_path)
    finally:
        os.chmod(sb.p("config", "ravel"), 0o700)
    if not still_link:
        return FAIL, "the shell replaced the config.toml symlink with a regular file"
    if content != "[theme]\nmode = \"light\"\n":
        return FAIL, "the shell rewrote a symlinked, read-only config on startup"
    return PASS, "symlinked config in a read-only directory left alone; shell up"


# ------------------------------------------------------------------------------------------------
# H. Sessions: corrupt, truncated, huge
# ------------------------------------------------------------------------------------------------

SESSION_FIXTURES = {
    "truncated": lambda: json.dumps(session_with())[:300].encode(),
    "binary": lambda: os.urandom(5000),
    "empty": lambda: b"",
    "null": lambda: b"null",
    "array": lambda: b"[]",
    "wrong-types": lambda: json.dumps({"version": "x", "tabs": "nope", "workspaces": 5, "activeTabId": "a"}).encode(),
    # file: tabs are allowed on save/restore; javascript: and data: must never restore.
    "tab-bad-fields": lambda: json.dumps(session_with(tabs=[{"id": -5, "url": "javascript:alert(1)", "title": None, "workspaceId": "nowhere"},
                                                           {"id": 1, "url": 42, "title": "x" * 100000, "workspaceId": "default"},
                                                           {"id": 2, "url": "data:text/html,<script>alert(1)</script>", "title": "data", "workspaceId": "default"},
                                                           {"id": 1, "url": "file:///etc/passwd", "title": "dup id", "workspaceId": "default"}])).encode(),
    "deep-nesting": lambda: b"{\"tabs\":" + b"[" * 100000 + b"]" * 100000 + b"}",
    "no-workspaces": lambda: json.dumps(dict(session_with(), workspaces=[])).encode(),
    "future-version": lambda: json.dumps(dict(session_with(), version=999)).encode(),
    "dup-workspaces": lambda: json.dumps(dict(session_with(), workspaces=session_with()["workspaces"] * 3)).encode(),
}


@case("session-corrupt-files", "session", timeout=600)
def c_session_corrupt(ctx):
    rows = []
    for name, gen in SESSION_FIXTURES.items():
        sb = ctx.sandbox()
        sb.write_session(gen())
        original = open(sb.session_path, "rb").read()
        try:
            pr = ctx.shell(sb, wait_sock="palette.sock", timeout=45)
        except Outcome as o:
            return o.status, "session %s: %s" % (name, o.detail)
        time.sleep(2)
        ctx.check_alive(pr)
        tabs = palette_tabs(sb)
        pr.stop()
        backups = [f for f in os.listdir(sb.p("state", "ravel")) if f != "session.json"]
        now = open(sb.session_path, "rb").read() if os.path.exists(sb.session_path) else b""
        kept = (now == original) or bool(backups)
        rows.append("%s: %d tabs, original %s" % (name, len(tabs), "kept/backed up" if kept else "OVERWRITTEN"))
        ctx.log(rows[-1], "backups", backups)
        if any(re.match(r"\s*(?:javascript|data):", t.get("subtitle", ""), re.I) for t in tabs):
            return FAIL, "session %s restored a javascript: or data: tab" % name
    lost = [r for r in rows if "OVERWRITTEN" in r and not r.startswith(("empty", "null", "array"))]
    if lost:
        return FAIL, "an unreadable session file is silently replaced with no backup: %s" % "; ".join(lost[:4])
    return PASS, "; ".join(rows)


@case("session-restore-600-tabs", "session", timeout=400)
def c_session_huge(ctx):
    sb = ctx.sandbox()
    srv = ctx.probe()
    tabs = [{"id": i + 1, "url": srv.url("/?t=%d" % i), "title": "tab %d" % i, "workspaceId": "default", "unloaded": True}
            for i in range(600)]
    sb.write_session(session_with(spaces=("default",), tabs=tabs))
    t0 = time.time()
    pr = ctx.shell(sb, wait_sock="palette.sock", timeout=120)
    up = time.time() - t0
    time.sleep(5)
    ctx.check_alive(pr)
    loaded = len({h[2] for h in srv.hits})
    rend = len(pr.children(".ladybird-rende"))
    ctx.log("up in", up, "pages fetched", loaded, "renderers", rend, "fds", fd_count(pr.pid), "rss MiB", rss_kb(pr.pid) // 1024)
    pr.stop()
    listed = len(json.load(open(sb.session_path)).get("tabs", []))
    if listed < 600:
        return FAIL, "only %d of 600 tabs survived a restore and a clean quit" % listed
    if loaded > 20:
        return FAIL, "restoring 600 unloaded tabs fetched %d pages at startup" % loaded
    return PASS, "600 tabs restored in %.1f s; %d pages fetched; %d renderers" % (up, loaded, rend)


@case("session-unwritable-state-dir", "session")
def c_session_unwritable(ctx):
    if os.geteuid() == 0:
        return SKIP, "running as root"
    sb = ctx.sandbox()
    sb.write_session(session_with())
    os.chmod(sb.p("state", "ravel"), 0o500)
    try:
        pr = ctx.shell(sb, wait_sock="palette.sock")
        time.sleep(3)
        ctx.check_alive(pr)
        rc = pr.stop()
    finally:
        os.chmod(sb.p("state", "ravel"), 0o700)
    if pr.died_badly():
        return CRASH, "shell crashed with a read-only state dir"
    return PASS, "read-only state dir: shell ran and quit (rc %s)" % rc


@case("disk-full-session-save", "session", timeout=200)
def c_disk_full(ctx):
    """XDG_STATE_HOME on a full 1 MiB tmpfs (user+mount namespace): the old session must survive a failed save."""
    if not shutil.which("unshare"):
        return SKIP, "unshare not available"
    probe = subprocess.run(["unshare", "-rm", "sh", "-c", "mount -t tmpfs -o size=64k tmpfs /mnt 2>/dev/null || mount -t tmpfs -o size=64k tmpfs \"$0\"", ARGS.tmp],
                           capture_output=True, timeout=20)
    if probe.returncode != 0:
        return SKIP, "unprivileged user+mount namespaces unavailable, so no tmpfs to fill: %s" % probe.stderr.decode()[:100]
    sb = ctx.sandbox()
    srv = ctx.probe()
    good = session_with(spaces=("default",), tabs=[{"id": i + 1, "url": "https://example.com/keep-%d" % i, "title": "keep %d" % i,
                                                     "workspaceId": "default", "unloaded": True} for i in range(5)])
    src = sb.p("session-src.json")
    with open(src, "w") as f:
        json.dump(good, f)
    out = sb.p("session-after.json")
    state = sb.p("state", "ravel")
    script = ('trap "" TERM INT; mount -t tmpfs -o size=1m tmpfs "$1" || exit 90; cp "$2" "$1/session.json"; '
              'dd if=/dev/zero of="$1/fill" bs=4k 2>/dev/null; shift 3; "$@"; rc=$?; cp "$1/session.json" "$OUT_COPY" 2>/dev/null; '
              'ls -la "$STATE_DIR" > "$OUT_COPY.ls" 2>&1; exit $rc')
    script = script.replace('cp "$1/session.json" "$OUT_COPY"', 'cp "$STATE_DIR/session.json" "$OUT_COPY"')
    argv = ["unshare", "-rm", "sh", "-c", script, "sh", state, src, "x", bin_path("ravel-shell")]
    log = sb.p("shell-ns.log")
    pr = Proc(sb, argv, log, {"OUT_COPY": out, "STATE_DIR": state})
    pr.label = "ravel-shell (full disk)"
    ctx.procs.append(pr)
    if not wait_for(lambda: os.path.exists(sb.sock("shell-handoff.sock")) and ping_ms(sb, "shell-handoff.sock", 3) is not None, 45, 0.25):
        ctx.check_alive(pr, pr.label)
        return FAIL, "harness: shell on a full state dir never opened shell-handoff.sock; %s" % ctx.tail(log)
    for i in range(10):
        with contextlib.suppress(OSError):
            unix_request(sb.sock("shell-handoff.sock"), {"action": "open", "url": srv.url("/?new=%d" % i)}, timeout=5)
    time.sleep(3)
    ctx.check_alive(pr, pr.label)
    # Graceful quit: TERM to the shell only (the namespace's sh ignores it and then copies the file out).
    for pid, comm in descendants(pr.pid):
        if "ravel-shell" in comm or comm.startswith(".ravel-shell"):
            with contextlib.suppress(ProcessLookupError):
                os.kill(pid, signal.SIGTERM)
    with contextlib.suppress(subprocess.TimeoutExpired):
        pr.p.wait(30)
    pr.we_signalled = True
    try:
        after = json.load(open(out))
        n = len(after.get("tabs", []))
    except (OSError, ValueError) as e:
        listing = open(out + ".ls").read() if os.path.exists(out + ".ls") else ""
        ctx.log("state dir after:", listing)
        return FAIL, "after saving on a full disk the session file is unreadable or gone (%s): the 5 saved tabs are lost" % e.__class__.__name__
    ctx.log("tabs in session after full-disk run:", n)
    if n < 5:
        return FAIL, "a save on a full disk truncated the session to %d tabs (had 5)" % n
    return PASS, "session kept its %d tabs when the disk was full" % n


# ------------------------------------------------------------------------------------------------
# I. Many tabs and resources
# ------------------------------------------------------------------------------------------------

@case("many-tabs-fd-limit", "resources", timeout=600)
def c_many_tabs(ctx):
    """Known: the shell runs out of file descriptors at ~25 live tabs under a 1024 soft limit. Measure."""
    N_TABS = 150
    # The agent may keep only 8 tabs per Space and 12 in all (agent_tab_limit), so open the tabs the way
    # another program does: one at a time through the handoff socket (like `ravel-shell URL`).
    sb = ctx.sandbox()
    sb.write_session(session_with())
    sh = ctx.shell(sb, wait_sock="palette.sock")
    hs = sb.sock("shell-handoff.sock")
    srv = ctx.probe()
    try:
        import resource
        soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
    except Exception:
        soft, hard = -1, -1
    opened = 0
    first_fail = None
    fds = []
    child_fds = {}
    for i in range(N_TABS):
        try:
            r, _ = unix_request(hs, {"action": "open", "url": srv.url("/?many=%d" % i)}, timeout=15)
        except OSError as e:
            r = {"error": str(e)}
        if not sh.alive():
            return CRASH, "ravel-shell died at %d tabs (fds %s); %s" % (opened, fds[-1:], ctx.tail(sh.log_path))
        if not (r and r.get("ok")):
            first_fail = first_fail or "tab %d: %s" % (i + 1, json.dumps(r)[:120])
            ctx.log("handoff", i, "->", json.dumps(r)[:200])
            break
        opened += 1
        time.sleep(0.5)
        fds.append(fd_count(sh.pid))
        for pid, comm in sh.children():
            child_fds[comm] = max(child_fds.get(comm, 0), fd_count(pid))
        if i % 10 == 9:
            ctx.log("tabs", opened, "fetched", len(srv.hits_for("/?many=")), "fds", fds[-1],
                    "renderers", len(sh.children(".ladybird-rende")))
        if sh.died_badly() or not sh.alive():
            return CRASH, "ravel-shell died at %d live tabs (fds %s); %s" % (opened, fds[-1:], ctx.tail(sh.log_path))
    time.sleep(5)
    loaded = len(srv.hits_for("/?many="))
    rend = len(sh.children(".ladybird-rende"))
    ctx.log("soft/hard", soft, hard, "opened", opened, "loaded", loaded, "renderers", rend, "fds", fds)
    with open(sh.log_path, errors="replace") as f:
        emfile = [l.strip() for l in f if "Too many open files" in l or "EMFILE" in l]
    ctx.log("EMFILE lines", emfile[:5])
    worst_child = max(child_fds.items(), key=lambda kv: kv[1]) if child_fds else ("-", 0)
    ctx.log("child fds max", child_fds)
    detail = ("limit %s/%s; %d tabs opened, %d pages fetched, %d renderers, shell fds max %s, "
              "helper fds max %d (%s); EMFILE lines %d") % (
        soft, hard, opened, loaded, rend, max(fds) if fds else "?", worst_child[1], worst_child[0], len(emfile))
    if first_fail:
        detail += "; stopped at " + first_fail
    if emfile:
        detail += "; first: " + emfile[0][:120]
    if opened < N_TABS and not emfile:
        return FAIL, "could not open %d tabs: %s" % (N_TABS, detail)
    if loaded < opened or emfile:
        return FAIL, "known fd-limit bug confirmed: " + detail
    return PASS, detail


@case("memory-pressure-many-heavy-tabs", "resources", timeout=400)
def c_memory(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    peak = 0
    for i in range(8):
        open_agent_tab(ctx, sb, srv.url("/membomb?i=%d" % i), wait_loaded=False)
        time.sleep(4)
        total = rss_kb(sh.pid) + sum(rss_kb(p) for p, _ in sh.children())
        peak = max(peak, total)
        ctx.log("tab", i, "total RSS MiB", total // 1024)
        if not sh.alive():
            return CRASH, "ravel-shell died under memory pressure at tab %d; %s" % (i, ctx.tail(sh.log_path))
    ms = ctx.check_responsive(sh, sb, limit_ms=15000)
    return PASS, "8 memory-bomb tabs; peak RSS of the tree %d MiB; shell answers (%.0f ms)" % (peak // 1024, ms)


# ------------------------------------------------------------------------------------------------
# J. Sandboxed Spaces and private data
# ------------------------------------------------------------------------------------------------

@case("sandboxed-space-cookie-isolation", "private-session", timeout=300)
def c_sandbox_cookies(ctx):
    """A cookie set in the Sandboxed Space must never be sent from the shared Spaces or anonymous reads,
    also after the shell is killed and restarted."""
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, r = open_agent_tab(ctx, sb, srv.url("/setcookie?name=sbx&value=SANDBOX-COOKIE-57"), space="Sandbox")
    if tid is None:
        return SKIP, "could not open a tab in the Sandboxed Space: %s" % payload_status(r)
    time.sleep(2)
    auto(sb, {"type": "navigate", "tab_id": tid, "space": "Sandbox", "url": srv.url("/?sandbox-again")})
    time.sleep(2)
    sandbox_sends = [h for h in srv.hits if "sandbox-again" in h[2]]
    tid2, _ = open_agent_tab(ctx, sb, srv.url("/?probe-shared"), space="Automation")
    time.sleep(2)
    leaks = [h for h in srv.hits if "probe-shared" in h[2] and "SANDBOX-COOKIE-57" in h[5]]
    # Kill the shell hard (a crash), restart it, and look again from the shared Space.
    os.killpg(sh.pid, signal.SIGKILL)
    sh.p.wait(10)
    sh.we_signalled = True
    sh2 = ctx.shell(sb)
    tid3, _ = open_agent_tab(ctx, sb, srv.url("/?probe-after-crash"), space="Automation")
    time.sleep(2)
    leaks += [h for h in srv.hits if "probe-after-crash" in h[2] and "SANDBOX-COOKIE-57" in h[5]]
    on_disk = []
    for d in ("data", "state", "cache", "config"):
        for dirpath, _, files in os.walk(sb.p(d)):
            for fn in files:
                with contextlib.suppress(OSError):
                    with open(os.path.join(dirpath, fn), "rb") as f:
                        if b"SANDBOX-COOKIE-57" in f.read(64 << 20):
                            on_disk.append(os.path.relpath(os.path.join(dirpath, fn), sb.root))
    ctx.log("sandbox cookie value found on disk in:", on_disk)
    tid4, _ = open_agent_tab(ctx, sb, srv.url("/?sandbox-after-crash"), space="Sandbox")
    time.sleep(2)
    kept = [h for h in srv.hits if "sandbox-after-crash" in h[2] and "SANDBOX-COOKIE-57" in h[5]]
    ctx.log("cookie headers:", [(h[2], h[5][:60]) for h in srv.hits])
    ctx.check_alive(sh2)
    if leaks:
        return FAIL, "the Sandboxed Space's cookie was sent from a shared Space: %s" % [h[2] for h in leaks]
    if on_disk:
        return FAIL, "the Sandboxed (private) Space's cookie was written to disk: %s" % on_disk[:3]
    if not sandbox_sends or "SANDBOX-COOKIE-57" not in sandbox_sends[0][5]:
        return FAIL, "harness: the Sandboxed tab never sent its own cookie back, so isolation can't be judged"
    return PASS, "sandbox cookie stayed in the Sandboxed Space, also after a crash (kept after restart: %s)" % bool(kept)


@case("session-crash-during-save", "session", timeout=400)
def c_session_crash_save(ctx):
    """SIGKILL the shell at random moments while tab changes force session saves; the file must stay valid."""
    sb = ctx.sandbox()
    srv = ctx.probe()
    tabs = [{"id": i + 1, "url": "https://example.com/seed-%d" % i, "title": "seed %d" % i, "workspaceId": "default", "unloaded": True}
            for i in range(150)]
    sb.write_session(session_with(spaces=("default",), tabs=tabs))
    rnd = random.Random(57)
    bad = []
    counts = []
    for round_ in range(12):
        pr = ctx.shell(sb, wait_sock="palette.sock", timeout=60)
        for i in range(rnd.randint(1, 15)):
            with contextlib.suppress(OSError):
                unix_request(sb.sock("shell-handoff.sock"), {"action": "open", "url": srv.url("/?r%d-%d" % (round_, i))}, timeout=3)
            time.sleep(rnd.choice([0, 0.01, 0.05, 0.2]))
        os.killpg(pr.pid, signal.SIGKILL)
        pr.p.wait(10)
        pr.we_signalled = True
        pr.stop()
        try:
            data = json.load(open(sb.session_path))
            counts.append(len(data.get("tabs", [])))
        except (OSError, ValueError) as e:
            bad.append("round %d: %s" % (round_, e.__class__.__name__))
            counts.append(-1)
    ctx.log("tab counts after each kill:", counts)
    pr = ctx.shell(sb, wait_sock="palette.sock", timeout=60)
    final = len(palette_tabs(sb))
    ctx.check_alive(pr)
    if bad:
        return FAIL, "session.json was left unreadable by a kill during save: %s" % "; ".join(bad[:3])
    if min(counts) < 150:
        return FAIL, "a kill during save lost tabs: counts after each kill %s" % counts
    return PASS, "12 kills during saves; session always valid (tabs %d..%d); %d listed after restart" % (min(counts), max(counts), final)


@case("space-switch-during-freeze", "sleep-freeze", timeout=300)
def c_space_switch_freeze(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tids = [open_agent_tab(ctx, sb, srv.url("/?f%d" % i))[0] for i in range(4)]
    tids = [t for t in tids if t]
    stop = threading.Event()
    errs = []

    def switcher():
        spaces = ["space:automation", "space:default", "space:sandbox", "space:readonly"]
        i = 0
        while not stop.is_set():
            with contextlib.suppress(OSError):
                unix_request(sb.sock("palette.sock"), {"version": 1, "id": i, "command": {"type": "palette_exec", "item_id": spaces[i % 4]}}, timeout=5)
            i += 1
            time.sleep(0.02)

    th = threading.Thread(target=switcher, daemon=True)
    th.start()
    for i in range(60):
        t = tids[i % len(tids)]
        r = auto(sb, {"type": "sleep_tab", "tab_id": t, "space": "Automation"}, timeout=30)
        r2 = auto(sb, {"type": "snapshot", "tab_id": t, "space": "Automation"}, timeout=40)
        if "transport" in payload_status(r) + payload_status(r2):
            errs.append("%s / %s" % (payload_status(r), payload_status(r2)))
        if not sh.alive():
            break
    stop.set()
    th.join(10)
    ctx.check_alive(sh)
    ms = ctx.check_responsive(sh, sb)
    if errs:
        return HANG, "%d unanswered sleep/snapshot pairs while Spaces switched: %s" % (len(errs), errs[0])
    return PASS, "60 sleep+wake cycles while the active Space flipped every 20 ms; ping %.0f ms" % ms


@case("split-view-storm", "agent-bridge", timeout=300)
def c_split_storm(ctx):
    sb, sh = automation_shell(ctx)
    srv = ctx.probe()
    tid, _ = open_agent_tab(ctx, sb, srv.url("/"))
    res = {}
    for i in range(40):
        r = auto(sb, {"type": "split", "space": "Automation", "url": srv.url("/?split%d" % i), "tab_id": tid if i % 2 else None}, timeout=30)
        k = payload_status(r)
        res[k] = res.get(k, 0) + 1
        if r.get("tab_id") and i % 3 == 0:
            auto(sb, {"type": "close_tab", "space": "Automation", "tab_id": r["tab_id"]}, timeout=20)
        ctx.check_alive(sh)
    ms = ctx.check_responsive(sh, sb)
    ctx.log(res)
    if any("transport" in k for k in res):
        return HANG, "split requests went unanswered: %s" % res
    return PASS, "40 splits with closes: %s; ping %.0f ms" % (res, ms)


@case("auth-read-hostile-pages", "agent-bridge", timeout=400)
def c_auth_read_hostile(ctx):
    # Signed-in reads need allow_agent_auth, globally and for the Space.
    sb = ctx.sandbox()
    sb.write_config(AUTOMATION_CONFIG.replace("[automation]\nenabled = true\n", "[automation]\nenabled = true\nallow_agent_auth = true\n", 1)
                    .replace('[automation.spaces.automation]\ntrust = "full-control"\n', '[automation.spaces.automation]\ntrust = "full-control"\nallow_agent_auth = true\n', 1))
    sb.write_session(session_with())
    sh = ctx.shell(sb)
    srv = ctx.probe()
    out = []
    for path in ("/hang", "/loop", "/slow", "/redirect-loop", "/downloads", "/bigdom", "/meta-loop"):
        t0 = time.time()
        r = auto(sb, {"type": "read", "space": "Automation", "url": srv.url(path), "auth": True, "timeout_ms": 8000}, timeout=60)
        took = time.time() - t0
        out.append("%s:%s:%.0fs" % (path, payload_status(r), took))
        ctx.log(out[-1])
        if took > 40:
            return HANG, "signed-in read of %s took %.0f s (bound 8 s + slack)" % (path, took)
        ctx.check_alive(sh)
    ms = ctx.check_responsive(sh, sb)
    return PASS, "; ".join(out)


# ------------------------------------------------------------------------------------------------
# Runner
# ------------------------------------------------------------------------------------------------

def run_case(c):
    ctx = Ctx(c["name"])
    ctx.t0 = time.time()
    box = {}

    def target():
        try:
            box["res"] = c["fn"](ctx)
        except Outcome as o:
            box["res"] = (o.status, o.detail)
        except Exception as e:  # harness bug: say so, never PASS
            ctx.log(traceback.format_exc())
            box["res"] = (FAIL, "harness error: %s: %s" % (e.__class__.__name__, str(e)[:160]))

    th = threading.Thread(target=target, daemon=True)
    th.start()
    th.join(c["timeout"])
    if th.is_alive():
        res = (HANG, "case overran its %d s bound" % c["timeout"])
        for pr in ctx.procs:
            with contextlib.suppress(Exception):
                if pr.alive():
                    ctx.log("still alive at timeout:", pr.label, pr.pid)
        th.join(1)
    else:
        res = box.get("res", (FAIL, "harness error: no result"))
    status, detail = res
    # A Ravel process that died on its own during the case is a crash whatever the case decided.
    for pr in ctx.procs:
        why = pr.died_badly()
        rc = pr.p.poll()
        if why and status in (PASS, FAIL) and rc is not None and rc < 0:
            status, detail = CRASH, "%s %s during the case; %s" % (pr.label, why, detail)
        elif why and status == PASS:
            status, detail = FAIL, "%s %s during the case; %s" % (pr.label, why, detail)
    ctx.finish()
    for pr in ctx.procs:
        marks = getattr(pr, "crash_markers", None)
        if marks is None:
            log_path = pr.log_path if os.path.exists(pr.log_path) else getattr(pr, "saved_log_path", "")
            marks = scan_crash_markers(log_path) if log_path and os.path.exists(log_path) else []
        if marks and status == PASS and not getattr(ctx, "expected_crashes", False):
            status, detail = CRASH, "crash output in %s log: %s" % (pr.label, marks[0][:150])
    return status, detail, time.time() - ctx.t0


def main():
    global ARGS
    ap = argparse.ArgumentParser()
    ap.add_argument("--ravel", help="Ravel package dir (has bin/ravel-shell, bin/ravel, bin/raveld)")
    ap.add_argument("--out", default="/tmp/ravel-chaos")
    ap.add_argument("--tmp", default=None, help="where sandboxes go (default: OUT/sandboxes)")
    ap.add_argument("--only", default=None)
    ap.add_argument("--skip", default=None)
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--keep", action="store_true", help="keep sandboxes")
    ap.add_argument("--budget", type=int, default=0, help="stop starting new cases after this many seconds (0 = none)")
    ap.add_argument("--bus", default=None, help="DBUS_SESSION_BUS_ADDRESS for the shells (default: none)")
    ARGS = ap.parse_args()
    sel = [c for c in CASES if (not ARGS.only or re.search(ARGS.only, c["name"])) and not (ARGS.skip and re.search(ARGS.skip, c["name"]))]
    if ARGS.list:
        for c in sel:
            print("%-45s %s" % (c["name"], c["group"]))
        return 0
    if not ARGS.ravel or not os.path.exists(bin_path("ravel-shell")):
        print("chaos: --ravel must point at a Ravel package with bin/ravel-shell", file=sys.stderr)
        return 2
    os.makedirs(os.path.join(ARGS.out, "logs"), exist_ok=True)
    ARGS.tmp = ARGS.tmp or tempfile.mkdtemp(prefix="rc57-", dir="/tmp")
    os.makedirs(ARGS.tmp, exist_ok=True)
    rows = []
    t_start = time.time()
    for c in sel:
        if ARGS.budget and time.time() - t_start > ARGS.budget:
            rows.append((c["name"], c["group"], SKIP, 0, "time budget of %d s used up" % ARGS.budget))
            print("[chaos] SKIP %s (budget)" % c["name"], flush=True)
            continue
        print("[chaos] run  %s" % c["name"], flush=True)
        status, detail, secs = run_case(c)
        rows.append((c["name"], c["group"], status, secs, detail))
        print("[chaos] %-5s %s (%.0f s) %s" % (status, c["name"], secs, detail[:200]), flush=True)
    counts = {}
    for r in rows:
        counts[r[2]] = counts.get(r[2], 0) + 1
    lines = ["| Case | Group | Result | Time | Detail | Bug |", "| --- | --- | --- | --- | --- | --- |"]
    for name, group, status, secs, detail in rows:
        lines.append("| %s | %s | %s | %ds | %s | %s |" % (name, group, status, secs, detail.replace("|", "/").replace("\n", " ")[:300], KNOWN_BUGS.get(name, "")))
    summary = ", ".join("%s %d" % (k, counts.get(k, 0)) for k in (PASS, FAIL, CRASH, HANG, SKIP))
    table = "\n".join(lines) + "\n\n" + summary + "\n"
    with open(os.path.join(ARGS.out, "results.md"), "w") as f:
        f.write(table)
    with open(os.path.join(ARGS.out, "results.json"), "w") as f:
        json.dump([dict(zip(("case", "group", "result", "seconds", "detail"), r)) for r in rows], f, indent=1)
    print()
    print(table)
    with contextlib.suppress(OSError):
        if not ARGS.keep:
            shutil.rmtree(ARGS.tmp, ignore_errors=True)
    return 0 if all(r[2] in (PASS, SKIP) for r in rows) else 1


if __name__ == "__main__":
    sys.exit(main())
