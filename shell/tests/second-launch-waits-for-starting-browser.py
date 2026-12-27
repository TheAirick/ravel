#!/usr/bin/env python3
"""RAV-252: opening Ravel a second time while the first one is still starting, or busy, waits for it
and opens the link exactly once. Never two browsers on one profile, and a first Ravel that is truly
stuck ends the wait with a clear message, without the link turning up later. RAV-258: that message is
also shown on the desktop, once, naming the site and never the full address.

Usage: second-launch-waits-for-starting-browser.py /path/to/ravel-shell [case ...]
  exit 0 = pass, 1 = fail, 2 = could not run the check

The cases run side by side, each on its own throwaway profile. What happens next always follows from
what the launch under test did (it said that it waits, it ended, it asked again), never from a guess
at how long something takes; the time limits only end a run that is going nowhere.

Safety: every HOME/XDG directory is a fresh temporary one, D-Bus/Wayland/X are unset and Qt runs
offscreen, so nothing touches the user's real browser, profile, sockets or cgroups. Pages come from a
server in this script. The desktop message goes to a stand-in on a private D-Bus that can't start any
real service, never to the user's desktop.
"""
import concurrent.futures
import fcntl
import http.server
import json
import os
import select
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time

WAITING = "waiting for it"
LIMIT = 90  # seconds: far beyond anything below, only for a run that hangs


class Failure(Exception):
    pass


class CannotRun(Exception):
    pass


class Pages:
    """Counts how often each page is asked for."""

    def __init__(self):
        self.hits = []
        self.changed = threading.Condition()
        pages = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                with pages.changed:
                    pages.hits.append(self.path)
                    pages.changed.notify_all()
                body = b"<!DOCTYPE html><title>page</title><p>page</p>"
                self.send_response(200)
                self.send_header("Content-Type", "text/html")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *args):
                pass

        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.server.daemon_threads = True
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def url(self, path):
        return "http://127.0.0.1:%d%s" % (self.server.server_address[1], path)

    def count(self, path):
        with self.changed:
            return self.hits.count(path)

    def wait_for(self, path):
        with self.changed:
            return self.changed.wait_for(lambda: path in self.hits, LIMIT)


class PretendDesktop:
    """A private D-Bus with a stand-in notification service, and a log of what it is asked to show."""

    CONFIG = """<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig><type>session</type><listen>unix:path=%s</listen><auth>EXTERNAL</auth>
<policy context="default"><allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/>
<allow own="*"/></policy></busconfig>"""

    def __init__(self, directory, until):
        tools = [shutil.which(t) for t in ("dbus-daemon", "dbus-monitor", "dbus-test-tool")]
        if not all(tools):
            raise CannotRun("dbus-daemon, dbus-monitor and dbus-test-tool are needed")
        daemon, monitor, test_tool = tools
        self.running = []
        self.log = os.path.join(directory, "bus.log")
        bus = os.path.join(directory, "bus")
        config = os.path.join(directory, "bus.conf")
        with open(config, "w") as f:
            f.write(self.CONFIG % bus)
        self.address = "unix:path=" + bus
        env = {"PATH": os.environ.get("PATH", ""), "DBUS_SESSION_BUS_ADDRESS": self.address}
        with open(self.log, "wb") as log:
            self.start([daemon, "--nofork", "--nopidfile", "--config-file=" + config], env, subprocess.DEVNULL)
            until("the private D-Bus is up", lambda: os.path.exists(bus))
            self.start([monitor, "--address", self.address, "interface='org.freedesktop.Notifications'",
                        "member='NameOwnerChanged'"], env, log)
        until("the private D-Bus is being watched", lambda: os.path.getsize(self.log) > 0)
        self.start([test_tool, "echo", "--session", "--name=org.freedesktop.Notifications"], env, subprocess.DEVNULL)
        until("the stand-in notification service is up", lambda: "org.freedesktop.Notifications" in self.read())

    def start(self, command, env, out):
        self.running.append(subprocess.Popen(command, env=env, stdin=subprocess.DEVNULL, stdout=out,
                                             stderr=subprocess.DEVNULL))

    def read(self):
        with open(self.log, errors="replace") as f:
            return f.read()

    def messages(self):
        return self.read().split("member=Notify\n")[1:]

    def close(self):
        for p in reversed(self.running):
            p.kill()
            p.wait()


class Profile:
    """One throwaway profile and the launches on it."""

    def __init__(self, name, shell, pages):
        self.name = name
        self.shell = shell
        self.pages = pages
        self.dir = tempfile.mkdtemp(prefix="ravel-wait-%s-" % name)
        self.launched = []
        self.desktop = None
        self.env = {k: v for k, v in os.environ.items()
                    if k not in ("RAVEL_NO_SESSION", "DBUS_SESSION_BUS_ADDRESS", "WAYLAND_DISPLAY", "DISPLAY")}
        self.env.update(QT_QPA_PLATFORM="offscreen", RAVEL_DISABLE_MPRIS="1")
        for var, sub in (("HOME", "home"), ("XDG_CONFIG_HOME", "config"), ("XDG_DATA_HOME", "data"),
                         ("XDG_STATE_HOME", "state"), ("XDG_CACHE_HOME", "cache"), ("XDG_RUNTIME_DIR", "run")):
            path = os.path.join(self.dir, sub)
            os.mkdir(path, 0o700)
            self.env[var] = path
        # Every link gets a tab of its own: in Mini Ravel the next link would take the place of one that
        # is still loading, and the count of opened links would depend on how fast that goes.
        os.mkdir(os.path.join(self.dir, "config", "ravel"), 0o700)
        with open(os.path.join(self.dir, "config", "ravel", "config.toml"), "w") as f:
            f.write("[peek]\nopen_external_links_in_peek = false\n")
        self.ipc = os.path.join(self.dir, "run", "ravel")
        self.socket = os.path.join(self.ipc, "shell-handoff.sock")
        self.lock = os.path.join(self.ipc, "shell.lock")

    def start_desktop(self):
        """From here on, launches find a desktop that shows notifications."""
        self.desktop = PretendDesktop(self.dir, self.until)
        self.env["DBUS_SESSION_BUS_ADDRESS"] = self.desktop.address

    def launch(self, *args):
        log = os.path.join(self.dir, "launch%d.log" % len(self.launched))
        with open(log, "wb") as out:
            p = subprocess.Popen([self.shell, *args], env=self.env, stdin=subprocess.DEVNULL, stdout=out,
                                 stderr=subprocess.STDOUT)
        p.log = log
        self.launched.append(p)
        return p

    def page(self, name):
        return "/%s/%s" % (self.name, name)

    def said(self, p, text):
        with open(p.log, errors="replace") as f:
            return text in f.read()

    def until(self, what, ok):
        end = time.monotonic() + LIMIT
        while not ok():
            if time.monotonic() > end:
                raise Failure("never happened: " + what)
            time.sleep(0.05)

    def wait_until_it_waits(self, p):
        """True once `p` says that it waits; False if it ended without waiting."""
        self.until("the second launch waits or ends", lambda: self.said(p, WAITING) or p.poll() is not None)
        return self.said(p, WAITING)

    def end_of(self, p):
        try:
            return p.wait(LIMIT)
        except subprocess.TimeoutExpired:
            raise Failure("the second launch never ended") from None

    def lock_is_taken(self):
        """From the kernel's list: taking the lock to find out could take it from the browser."""
        try:
            inode = os.stat(self.lock).st_ino
        except FileNotFoundError:
            return False
        with open("/proc/locks") as f:
            return any(line.split()[1] == "FLOCK" and line.split()[-3].endswith(":%d" % inode)
                       for line in f if "->" not in line)

    def start_browser(self, ready):
        p = self.launch()
        self.until("the first Ravel is up", lambda: ready() or p.poll() is not None)
        if p.poll() is not None:
            raise CannotRun("the first Ravel ended early")
        return p

    def opened(self, name):
        """How often the page was opened, once a page asked for afterwards has been opened too."""
        after = self.launch(self.pages.url(self.page("afterwards")))
        if self.end_of(after) != 0 or not self.pages.wait_for(self.page("afterwards")):
            raise Failure("the browser doesn't open links any more")
        return self.pages.count(self.page(name))

    def close(self):
        for p in self.launched:
            if p.poll() is None:
                p.send_signal(signal.SIGCONT)
                p.terminate()
        for p in self.launched:
            try:
                p.wait(20)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
        if self.desktop:
            self.desktop.close()
        shutil.rmtree(self.dir, ignore_errors=True)


def expect(ok, message):
    if not ok:
        raise Failure(message)


def held_lock(profile):
    os.mkdir(profile.ipc, 0o700)
    f = open(profile.lock, "w")
    fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
    return f


def asks_once(p):
    """The first Ravel's socket appears late and its answer comes later still: one request in all."""
    with held_lock(p):
        second = p.launch(p.pages.url(p.page("link")))
        # A launch that doesn't say so has had its time to look and find nothing.
        end = time.monotonic() + 5
        while not p.said(second, WAITING) and second.poll() is None and time.monotonic() < end:
            time.sleep(0.05)
        expect(second.poll() is None, "the second launch gave up while the first was starting")
        with socket.socket(socket.AF_UNIX) as server:
            server.bind(p.socket)
            os.chmod(p.socket, 0o600)
            server.listen(16)
            server.settimeout(LIMIT)
            requests = []
            first, _ = server.accept()
            requests.append(first.makefile("rb").readline())
            # Slow to answer: does it ask a second time? (Waiting longer can't make a good one fail.)
            server.settimeout(4)
            try:
                again, _ = server.accept()
                requests.append(again.makefile("rb").readline())
                again.sendall(b'{"ok":true}\n')
            except socket.timeout:
                pass
            try:
                first.sendall(b'{"ok":true}\n')
            except OSError:
                pass
            rc = p.end_of(second)
    expect(len(requests) == 1, "the link was sent %d times: a slow first Ravel would open it %d times"
           % (len(requests), len(requests)))
    expect(json.loads(requests[0])["url"] == p.pages.url(p.page("link")), "sent %r" % requests[0])
    expect(rc == 0, "the second launch ended with %d" % rc)
    expect(p.pages.count(p.page("link")) == 0, "the second launch opened the link itself")


def waits_for(ready):
    def case(p):
        first = p.start_browser(lambda: ready(p))
        first.send_signal(signal.SIGSTOP)  # as slow as can be
        second = p.launch(p.pages.url(p.page("link")))
        waited = p.wait_until_it_waits(second)
        first.send_signal(signal.SIGCONT)
        rc = p.end_of(second)
        expect(rc == 0, "the second launch ended with %d instead of waiting" % rc)
        expect(waited, "the second launch didn't say that it waits")
        expect(p.pages.wait_for(p.page("link")), "the link was never opened")
        n = p.opened("link")
        expect(n == 1, "the link was opened %d times" % n)
        expect(first.poll() is None, "the first Ravel ended")
    return case


def gives_up(p):
    """Truly stuck: a clear message in reasonable time, and the link doesn't turn up afterwards."""
    first = p.start_browser(lambda: os.path.exists(p.socket))
    first.send_signal(signal.SIGSTOP)
    p.start_desktop()
    plain = p.launch()
    second = p.launch(p.pages.url(p.page("link")) + "#only-for-me")
    rc = p.end_of(second)
    expect(p.end_of(plain) == 1 and p.said(plain, "its window was not brought forward"),
           "the plain launch didn't explain why it gave up")
    first.send_signal(signal.SIGCONT)
    expect(rc == 1, "the second launch ended with %d" % rc)
    n = p.opened("link")
    expect(not p.said(first, "a second launch raised"), "a plain launch raised the window after giving up")
    expect(n == 0, "the second launch said it gave up, and then the link was opened %d times" % n)
    expect(p.said(second, "the link was not opened") and p.said(second, "close it and try again"), "no clear message")
    p.until("the desktop is asked to show a message", p.desktop.messages)
    shown = p.desktop.messages()
    expect(len(shown) == 1, "the desktop showed %d messages" % len(shown))
    expect("Ravel isn't responding" in shown[0], "unclear message: " + shown[0])
    expect("Your link to 127.0.0.1 was not opened." in shown[0], "the message doesn't name the site: " + shown[0])
    expect(p.page("link") not in p.desktop.read() and "only-for-me" not in p.desktop.read(),
           "the message gives the full address away: " + shown[0])


def starts_itself(p):
    """The first one ends while the second waits: the second is the browser then."""
    lock = held_lock(p)
    second = p.launch(p.pages.url(p.page("link")))
    p.wait_until_it_waits(second)
    lock.close()
    p.until("the second launch is up", lambda: os.path.exists(p.socket) or second.poll() is not None)
    expect(second.poll() is None, "the second launch ended with %s" % second.poll())
    expect(p.pages.wait_for(p.page("link")), "the link was never opened")
    n = p.opened("link")
    expect(n == 1, "the link was opened %d times" % n)


def plain_replies(p):
    """A plain launch needs only the runtime folder. Exercise the protocol before any profile setup."""
    p.env["XDG_STATE_HOME"] = os.path.join(p.dir, "not-created")
    p.env["RAVEL_NO_SESSION"] = "false"
    with held_lock(p), socket.socket(socket.AF_UNIX) as server:
        server.bind(p.socket)
        os.chmod(p.socket, 0o600)
        server.listen()

        def exchange(action, reply):
            expect(select.select([server], [], [], LIMIT)[0], "never received " + action)
            with server.accept()[0] as peer:
                peer.settimeout(LIMIT)
                with peer.makefile("rb") as stream:
                    request = json.loads(stream.readline())
                expect(request == {"action": action, "url": ""}, "unexpected request: %r" % request)
                if reply is not None:
                    peer.sendall(reply + b"\n")

        ok = b'{"ok":true}'
        refused = b'{"ok":false,"error":"unsupported handoff action"}'
        second = p.launch()
        expect(p.wait_until_it_waits(second), "gave up instead of waiting for the reply")
        exchange("raise", ok)
        expect(p.end_of(second) == 0, "slow raise failed")
        second = p.launch()
        exchange("raise", None)  # disconnected before accepting
        exchange("raise", ok)
        expect(p.end_of(second) == 0, "didn't recover from a dropped connection")
        second = p.launch()
        exchange("raise", refused)
        exchange("open", ok)
        expect(p.end_of(second) == 0, "didn't raise an older Ravel")
        second = p.launch()
        exchange("raise", refused)
        exchange("open", b"bad reply")
        expect(p.end_of(second) == 1 and p.said(second, "handoff rejected: invalid response"),
               "didn't report the failed handoff")
        expect(not select.select([server], [], [], 0)[0], "sent an extra request")
        expect(not os.path.exists(p.env["XDG_STATE_HOME"]), "a plain handoff set up the profile")

        second = p.launch("--peek")
        exchange("peek", ok)
        expect(p.end_of(second) == 0, "empty --peek didn't reach Mini Ravel")

        # A socket behind a symlink must not receive a request. While we hold the
        # lock, the launch must wait for a real socket to appear at the right path.
        other = p.socket + ".other"
        os.rename(p.socket, other)
        os.symlink(other, p.socket)
        second = p.launch()
        expect(p.wait_until_it_waits(second), "didn't wait for a real socket")
        expect(not select.select([server], [], [], 0)[0], "followed a handoff socket symlink")
        os.replace(other, p.socket)
        exchange("raise", ok)
        expect(p.end_of(second) == 0, "didn't recover when the socket appeared")


def plain_stale(p):
    """A dead socket and a departing lock owner: become the browser and keep the lock."""
    with held_lock(p), socket.socket(socket.AF_UNIX) as stale:
        stale.bind(p.socket)
        browser = p.launch()
        expect(p.wait_until_it_waits(browser), "ignored a starting browser's lock")
    p.until("the new browser takes the lock", p.lock_is_taken)
    second = p.launch()
    expect(p.end_of(second) == 0 and browser.poll() is None, "didn't recover the stale socket")
    p.until("the new browser receives a raise", lambda: p.said(browser, "a second launch raised"))


def plain_exclusions(p):
    """Private launches start separately. A reset needs the profile to itself."""
    with held_lock(p), socket.socket(socket.AF_UNIX) as server:
        server.bind(p.socket)
        server.listen()
        reset = p.launch("--reset-session")
        expect(p.end_of(reset) == 1 and p.said(reset, "close it first"), "reset acted like a plain launch")
        p.env["RAVEL_DEBUG_GRAPHICS"] = "1"
        for args, disabled in [(("--temporary-profile",), "0"), ((), "1")]:
            p.env["RAVEL_NO_SESSION"] = disabled
            browser = p.launch(*args)
            p.until("a private browser starts", lambda: browser.poll() is not None
                    or p.said(browser, "presentation source=") or select.select([server], [], [], 0)[0])
            expect(not select.select([server], [], [], 0)[0], "private launch contacted the normal profile")
            expect(browser.poll() is None, "private launch exited early")
            browser.terminate()
            p.end_of(browser)


CASES = {
    "asks-once": asks_once,
    "first-still-starting": waits_for(lambda p: p.lock_is_taken()),
    "first-busy": waits_for(lambda p: os.path.exists(p.socket)),
    "first-stuck": gives_up,
    "first-ends": starts_itself,
    "plain-replies": plain_replies,
    "plain-stale": plain_stale,
    "plain-exclusions": plain_exclusions,
}


def run(name, shell, pages):
    p = Profile(name, shell, pages)
    try:
        CASES[name](p)
        return 0, "PASS: %s" % name
    except (Failure, CannotRun) as e:
        logs = ""
        for launched in p.launched:
            with open(launched.log, errors="replace") as f:
                logs += "--- %s:\n%s" % (os.path.basename(launched.log), "".join(f.readlines()[-8:]))
        kind = "FAIL" if isinstance(e, Failure) else "CANNOT RUN"
        return (1 if isinstance(e, Failure) else 2), "%s: %s: %s\n%s" % (kind, name, e, logs)
    finally:
        p.close()


def main():
    if len(sys.argv) < 2 or any(c not in CASES for c in sys.argv[2:]):
        print(__doc__)
        return 2
    pages = Pages()
    # Limit the number of full browsers running alongside the stuck browser.
    with concurrent.futures.ThreadPoolExecutor(5) as pool:
        results = list(pool.map(lambda c: run(c, os.path.abspath(sys.argv[1]), pages), sys.argv[2:] or CASES))
    for _, text in results:
        print(text)
    return max((rc for rc, _ in results), key=lambda rc: {0: 0, 2: 1, 1: 2}[rc])


sys.exit(main())
