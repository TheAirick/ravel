"""RAV-48 cloud soak: the probe pages and their beacon log, served on 127.0.0.1.

A probe page is an ordinary web page (a tall page with a video) that reports its own state to this
server once a second: which load of the page it is, where it is scrolled to, and where its video is.
That lets the soak check smart resume from outside the browser, without synthetic input and without
running script in the page from outside.

On a probe's first load the server tells the page where to put itself (scroll to a set place, seek
the video and play or pause it). On every later load (the reload after an unload) it tells it
nothing, so wherever the page ends up is what Ravel's smart resume restored.
"""

from __future__ import annotations

import json
import os
import re
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

PAGE = """<!doctype html>
<html><head><meta charset="utf-8"><title>Probe {name}</title>
<style>body{{font:16px sans-serif;margin:0}} .row{{height:200px;border-bottom:1px solid #ccc;padding:8px}}
video{{position:sticky;top:0;background:#000}}</style></head>
<body>
<video id="v" src="/video.webm" preload="auto" muted playsinline width="320" height="180"></video>
<div id="rows"></div>
<script>
const NAME = {name_js}, LOAD = {load}, SCROLL_TO = {scroll_to}, SEEK_TO = {seek_to}, PLAY = {play};
const rows = document.getElementById('rows');
for (let i = 0; i < 60; i++) {{ const d = document.createElement('div'); d.className = 'row'; d.textContent = 'Row ' + i; rows.appendChild(d); }}
const v = document.getElementById('v');
const t0 = Date.now();
function setup() {{
  if (SCROLL_TO > 0) window.scrollTo(0, SCROLL_TO);
  if (SEEK_TO >= 0) {{
    const go = () => {{ v.currentTime = SEEK_TO; if (PLAY) v.play().catch(() => {{}}); else v.pause(); }};
    if (v.readyState >= 1) go(); else v.addEventListener('loadedmetadata', go, {{ once: true }});
  }}
}}
function beacon() {{
  const s = {{ name: NAME, load: LOAD, since_load_ms: Date.now() - t0, y: Math.round(window.scrollY || 0),
              vt: v ? v.currentTime : -1, paused: v ? v.paused : null, rs: v ? v.readyState : -1,
              hidden: document.hidden, url: location.href }};
  fetch('/beacon', {{ method: 'POST', body: JSON.stringify(s), keepalive: true }}).catch(() => {{}});
}}
if (document.readyState === 'complete') setup(); else window.addEventListener('load', setup);
setInterval(beacon, 1000);
beacon();
</script></body></html>
"""

# Where each probe kind puts itself on its first load.
FIRST_LOAD = {
    "scroll": {"scroll_to": 4321, "seek_to": -1, "play": False},
    "video-playing": {"scroll_to": 1234, "seek_to": 30.0, "play": True},
    "video-paused": {"scroll_to": 2345, "seek_to": 421.0, "play": False},
}


class ProbeState:
    def __init__(self, log_path: Path):
        self.lock = threading.Lock()
        self.loads: dict[str, int] = {}
        self.kind: dict[str, str] = {}
        self.last: dict[str, dict] = {}       # name -> latest beacon (any load)
        self.by_load: dict[tuple[str, int], list[dict]] = {}
        self.log = open(log_path, "a", buffering=1)

    def next_load(self, name: str, kind: str) -> int:
        with self.lock:
            n = self.loads.get(name, 0) + 1
            self.loads[name] = n
            self.kind[name] = kind
            return n

    def record(self, beacon: dict) -> None:
        beacon["recv"] = time.time()
        name = str(beacon.get("name", ""))
        with self.lock:
            self.last[name] = beacon
            lst = self.by_load.setdefault((name, int(beacon.get("load", 0))), [])
            lst.append(beacon)
            if len(lst) > 4000:
                del lst[:2000]
        self.log.write(json.dumps(beacon) + "\n")

    def beacons(self, name: str, load: int) -> list[dict]:
        with self.lock:
            return list(self.by_load.get((name, load), []))

    def current_load(self, name: str) -> int:
        with self.lock:
            return self.loads.get(name, 0)


def make_handler(state: ProbeState, video_path: Path):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *args):  # quiet
            pass

        def _send(self, code: int, ctype: str, body: bytes, extra: dict | None = None):
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            for k, v in (extra or {}).items():
                self.send_header(k, v)
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(body)

        def do_HEAD(self):
            self.do_GET()

        def do_GET(self):
            u = urlparse(self.path)
            m = re.fullmatch(r"/probe/([a-z0-9-]+)", u.path)
            if m:
                name = m.group(1)
                kind = parse_qs(u.query).get("kind", ["scroll"])[0]
                load = state.next_load(name, kind)
                first = FIRST_LOAD.get(kind, FIRST_LOAD["scroll"]) if load == 1 else \
                    {"scroll_to": 0, "seek_to": -1, "play": False}
                body = PAGE.format(name=name, name_js=json.dumps(name), load=load,
                                   scroll_to=first["scroll_to"], seek_to=first["seek_to"],
                                   play="true" if first["play"] else "false").encode()
                self._send(200, "text/html; charset=utf-8", body)
                return
            if u.path == "/video.webm":
                self._video()
                return
            self._send(404, "text/plain", b"not found")

        def _video(self):
            size = os.path.getsize(video_path)
            rng = self.headers.get("Range")
            start, end = 0, size - 1
            partial = False
            if rng:
                m = re.fullmatch(r"bytes=(\d*)-(\d*)", rng.strip())
                if m:
                    if m.group(1):
                        start = int(m.group(1))
                        # An open-ended range gets a 2 MB slice; the page asks for more as it plays.
                        end = min(int(m.group(2)), size - 1) if m.group(2) else min(start + (2 << 20) - 1, size - 1)
                    elif m.group(2):
                        start = max(0, size - int(m.group(2)))
                    partial = True
            if start > end or start >= size:
                self._send(416, "text/plain", b"", {"Content-Range": f"bytes */{size}"})
                return
            with open(video_path, "rb") as f:
                f.seek(start)
                body = f.read(end - start + 1)
            extra = {"Accept-Ranges": "bytes"}
            if partial:
                extra["Content-Range"] = f"bytes {start}-{end}/{size}"
            self._send(206 if partial else 200, "video/webm", body, extra)

        def do_POST(self):
            n = int(self.headers.get("Content-Length") or 0)
            raw = self.rfile.read(min(n, 65536)) if n > 0 else b""
            if urlparse(self.path).path == "/beacon":
                try:
                    state.record(json.loads(raw.decode() or "{}"))
                except (ValueError, TypeError):
                    pass
                self._send(204, "text/plain", b"")
                return
            self._send(404, "text/plain", b"not found")

    return Handler


def start(log_path: Path, video_path: Path, hosts: int = 4) -> tuple[list[ThreadingHTTPServer], ProbeState, list[str]]:
    """One listener per probe on its own loopback address (127.0.0.2, .3, ...), all sharing one
    state: a different address is a different site, so each probe gets its own renderer and its
    own sleep state instead of sharing one process with the other probes."""
    state = ProbeState(log_path)

    class QuietServer(ThreadingHTTPServer):
        def handle_error(self, request, client_address):  # a page that went away mid-request
            pass

    servers, bases = [], []
    port = 0
    for i in range(hosts):
        server = QuietServer((f"127.0.0.{i + 2}", port), make_handler(state, video_path))
        server.daemon_threads = True
        port = server.server_address[1]
        threading.Thread(target=server.serve_forever, daemon=True).start()
        servers.append(server)
        bases.append(f"http://127.0.0.{i + 2}:{port}")
    return servers, state, bases
