#!/usr/bin/env python3
"""RAV-205: start and quit a built ravel-shell many times and count crashes, hangs and quit times.

    nix develop --command python3 scripts/repeat-quit-check.py build/shell/ravel-shell
    ... --modes immediate,normal --runs 300 --jobs 4

Every run gets its own throwaway HOME and XDG directories, no desktop, no session bus and only a page
served from this script, so nothing reaches the user's own Ravel, its crash log or the network.

Modes:
  immediate  a malformed flag: the program exits as soon as it has read its command line
  normal     open a local page, wait until it has loaded, then quit
  busy       the same while another process keeps writing crash lines to the shell's stderr, as an
             engine helper can
  startup    SIGTERM at a random moment of the first second

The shell is asked to quit with SIGTERM, which runs the same event loop exit and teardown as closing
the window. Exits 1 if any run crashed, hung, exited with an unexpected code or never loaded its page.
"""

import argparse
import collections
import concurrent.futures
import http.server
import os
import random
import resource
import select
import shutil
import signal
import statistics
import subprocess
import sys
import tempfile
import threading
import time

PAGE = "<!doctype html><title>quit</title><p>quit check</p><script>addEventListener('load', () => fetch('/loaded/%s'));</script>"
NOISE = b"ladybird-render(12): VERIFICATION FAILED: x at https://user@example.com/a?b=c\nprog: file.c:1: f: Assertion `x' failed.\n" * 8
loaded = collections.defaultdict(threading.Event)


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        kind, _, run = self.path.strip("/").partition("/")
        if kind == "loaded":
            loaded[run].set()
        body = (PAGE % run).encode() if kind == "page" else b""
        self.send_response(200 if kind in ("page", "loaded") else 404)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


def write_noise(pid):
    """Writes to the shell's stderr pipe until the shell, its only reader, is gone."""
    try:
        with open(f"/proc/{pid}/fd/2", "wb", buffering=0) as pipe:
            while True:
                pipe.write(NOISE)
    except OSError:
        pass


def one_run(shell, mode, index, port, timeout):
    """Returns (result, seconds the quit took or None)."""
    run = f"{mode}-{index}"
    box = tempfile.mkdtemp(prefix="rq-")
    env = {k: v for k, v in os.environ.items()
           if k not in ("DISPLAY", "WAYLAND_DISPLAY", "HYPRLAND_INSTANCE_SIGNATURE") and not k.startswith("RAVEL_")}
    for name, sub in (("HOME", "home"), ("XDG_CONFIG_HOME", "config"), ("XDG_DATA_HOME", "data"), ("XDG_STATE_HOME", "state"),
                      ("XDG_CACHE_HOME", "cache"), ("XDG_RUNTIME_DIR", "run"), ("TMPDIR", "tmp")):
        env[name] = os.path.join(box, sub)
        os.mkdir(env[name], 0o700)
    env.update(QT_QPA_PLATFORM="offscreen", DBUS_SESSION_BUS_ADDRESS="disabled:",
               RAVEL_DISABLE_MPRIS="1", RAVEL_DISABLE_HYPRLAND_PIP_IPC="1")
    args = [shell, "--verify-"] if mode == "immediate" else [shell, f"http://127.0.0.1:{port}/page/{run}"]
    # stderr is a pipe that is read all the time, as under a journal or a terminal.
    proc = subprocess.Popen(args, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                            preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_CORE, (0, 0)))
    pidfd = os.pidfd_open(proc.pid)
    tail = collections.deque(maxlen=30)
    reader = threading.Thread(target=lambda: tail.extend(proc.stderr), daemon=True)
    reader.start()
    try:
        began = time.monotonic()
        if mode in ("normal", "busy"):
            while not loaded[run].wait(0.02):
                if proc.poll() is not None:
                    return f"ended before the page loaded ({proc.returncode})", None
                if time.monotonic() - began > timeout:
                    return "page never loaded", None
            if mode == "busy":
                threading.Thread(target=write_noise, args=(proc.pid,), daemon=True).start()
            time.sleep(0.2)
        elif mode == "startup":
            time.sleep(random.random())
        if mode != "immediate":
            began = time.monotonic()
            proc.send_signal(signal.SIGTERM)
        # Not proc.wait(timeout), which only looks every 50 ms.
        if not select.select([pidfd], [], [], timeout)[0]:
            return "HANG", None
        took = time.monotonic() - began
        code = proc.wait()
        # Before Ravel handles SIGTERM itself (start-up), the signal simply ends it.
        ok = {"immediate": (1,), "startup": (0, -signal.SIGTERM)}.get(mode, (0,))
        if code in ok:
            return "ok", took
        reader.join(1)
        last = [line.decode(errors="replace").strip()[:200] for line in tail if line not in NOISE.splitlines(True)][-3:]
        sys.stderr.write("\n    ".join([f"--- {run}: exit {code}", *last]) + "\n")
        return (f"CRASH {signal.Signals(-code).name}" if code < 0 else f"exit code {code}"), took
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(pidfd)
        shutil.rmtree(box, ignore_errors=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("shell")
    parser.add_argument("--modes", default="immediate,normal,busy,startup")
    parser.add_argument("--runs", type=int, default=40, help="runs of each mode (default 40)")
    parser.add_argument("--jobs", type=int, default=4, help="runs at the same time (default 4)")
    parser.add_argument("--timeout", type=float, default=30, help="seconds before a load or a quit counts as hung")
    opts = parser.parse_args()
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    bad = 0
    for mode in opts.modes.split(","):
        with concurrent.futures.ThreadPoolExecutor(opts.jobs) as pool:
            results = list(pool.map(lambda i: one_run(os.path.abspath(opts.shell), mode, i, server.server_port, opts.timeout), range(opts.runs)))
        counts = collections.Counter(result for result, _ in results)
        times = sorted(t * 1000 for result, t in results if result == "ok" and t is not None)
        bad += opts.runs - counts["ok"]
        line = f"{'PASS' if counts['ok'] == opts.runs else 'FAIL'} {mode}: {dict(counts)}"
        if times:
            line += f"; {'whole run' if mode == 'immediate' else 'quit'} median {statistics.median(times):.0f} ms, p95 {times[int(len(times) * 0.95)]:.0f} ms, max {times[-1]:.0f} ms"
        print(line, flush=True)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
