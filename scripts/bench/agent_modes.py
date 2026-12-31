#!/usr/bin/env python3
"""Local 12-page comparison. Run inside scripts/run-offscreen.sh in the dev shell.

Supply the raveld unit-test executable from cargo test -p raveld --lib --no-run
and the tests-on ravel-shell. No user profile, public DNS or remote fixtures.
"""
import argparse
import base64
import http.server
import json
import os
from pathlib import Path
import subprocess
import threading
import time


class Site(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        index = self.path.split("?")[0][1:]
        if index == "hydrate":
            body = (b'<main id="app"></main><script>document.getElementById("app").textContent="Ready";'
                    b'fetch("/data")</script><img src="/image">')
            mime = "text/html"
        elif index.isdecimal() and int(index) < 12:
            body = (
                f'<!DOCTYPE html><html lang="en"><head><title>Route {index}</title></head>'
                f'<body><main><h1>Route {index}</h1><p>Departure 09:24</p>'
                '<a href="/lake">Lake</a> <a href="/mountain">Mountain</a>'
                '</main><script>fetch("/script")</script><img src="/image"></body></html>'
            ).encode()
            mime = "text/html"
        elif index == "image":
            # A 1 by 1 PNG. Server counters include the exact headers and bodies.
            body = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=")
            mime = "image/png"
        elif index in ("script", "data"):
            body, mime = b"OK", "text/plain"
        else:
            body, mime = b"", "text/plain"
        self.send_response(200)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(body)))
        headers = sum(map(len, self._headers_buffer)) + 2
        self.end_headers()
        self.server.requests.append((index, len(body), headers))
        self.wfile.write(body)

    def log_message(self, *args):
        pass


def sample(pid):
    """Sum private resident KiB, process and waited-child CPU in clock ticks."""
    memory = cpu = unreadable = 0
    visited = set()
    queue = [pid]
    while queue:
        current = queue.pop()
        if current in visited:
            continue
        visited.add(current)
        root = Path("/proc") / str(current)
        try:
            stat = (root / "stat").read_text().rsplit(")", 1)[1].split()
            cpu += sum(map(int, stat[11:15]))
            for task in (root / "task").iterdir():
                queue.extend(map(int, (task / "children").read_text().split()))
            for line in (root / "smaps_rollup").read_text().splitlines():
                if line.startswith(("Private_Clean:", "Private_Dirty:")):
                    memory += int(line.split()[1])
        except PermissionError:
            unreadable += 1
        except (ProcessLookupError, FileNotFoundError):
            continue
    return memory, cpu, unreadable


def marker(proc, expected):
    for line in proc.stdout:
        if expected in line:
            return
        if "FAILED" in line:
            break
    raise RuntimeError(f"missing {expected}")


def run(site, name, command):
    with subprocess.Popen(command, env=dict(os.environ, RAVEL_BENCH_PORT=str(site.server_port)),
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as proc:
        marker(proc, "BENCH ready")
        for phase in ("cold", "warm"):
            site.requests.clear()
            baseline, start_cpu, skipped = sample(proc.pid)
            samples = [(baseline, start_cpu, skipped)]
            stop = threading.Event()

            def measure():
                while not stop.wait(0.002):
                    samples.append(sample(proc.pid))

            sampling = threading.Thread(target=measure, daemon=True)
            sampling.start()
            start = time.perf_counter_ns()
            print("go", file=proc.stdin, flush=True)
            try:
                marker(proc, "BENCH done")
            except RuntimeError:
                print(f"Requests before failure: {site.requests}", flush=True)
                raise
            finally:
                stop.set()
            elapsed = time.perf_counter_ns() - start
            sampling.join()
            retained, end_cpu, missing = sample(proc.pid)
            samples.append((retained, end_cpu, missing))
            paths = [path for path, _, _ in site.requests]
            assert sorted(int(p) for p in paths if p.isdecimal()) == list(range(12)), paths
            if name == "lightweight":
                assert len(paths) == 12, paths
            else:
                assert paths.count("script") == paths.count("image") == 12, paths
            print(json.dumps(dict(mode=name, phase=phase, wall_ms=elapsed / 1e6,
                                  cpu_ms=(end_cpu - start_cpu) * 1000 / os.sysconf("SC_CLK_TCK"),
                                  baseline_kib=baseline, peak_kib=max(s[0] for s in samples),
                                  max_unreadable=max(s[2] for s in samples), retained_unreadable=missing,
                                  retained_kib=retained, requests=len(paths),
                                  script=paths.count("script"), images=paths.count("image"),
                                  favicon=paths.count("favicon.ico"),
                                  response_bytes=sum(size + headers for _, size, headers in site.requests),
                                  body_bytes=sum(size for _, size, _ in site.requests))), flush=True)
        print("stop", file=proc.stdin, flush=True)
        if proc.wait(timeout=20) != 0:
            raise RuntimeError(f"{name} benchmark failed")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("reader")
    parser.add_argument("shell")
    args = parser.parse_args()
    if os.getenv("DBUS_SESSION_BUS_ADDRESS") != "disabled:" or os.getenv("QT_QPA_PLATFORM") != "offscreen":
        parser.error("run with scripts/run-offscreen.sh")
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Site) as server:
        server.requests = []
        threading.Thread(target=server.serve_forever, daemon=True).start()
        run(server, "lightweight", [args.reader, "--ignored", "--nocapture", "lightweight::tests::twelve_pages"])
        run(server, "live", [args.shell, "--verify-private-session"])
        # Separate from both timed phases. The isolated Interactive worker
        # must run the script and allow data, while keeping images off the wire.
        server.requests.clear()
        reply = subprocess.run(
            [args.shell, "--headless-read", f"http://127.0.0.1:{server.server_port}/hydrate",
             "--profile-path", os.path.join(os.environ["TMPDIR"], "ladybird-profile")],
            env=dict(os.environ, RAVEL_BENCH_PORT=str(server.server_port)),
            timeout=15, text=True, stdout=subprocess.PIPE, check=True)
        result = json.loads(reply.stdout)
        paths = [path for path, _, _ in server.requests]
        assert result["interactive"] and result["http_status"] == 200 and result["visible_text"] == "Ready", result
        assert paths.count("hydrate") == paths.count("data") == 1 and "image" not in paths, paths
        print("Interactive hydration probe passed", flush=True)
        server.shutdown()


if __name__ == "__main__":
    main()
