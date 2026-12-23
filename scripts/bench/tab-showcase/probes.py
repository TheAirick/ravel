"""RAV-63 tab showcase: the local pages every browser gets, served by the harness itself.

* ``/home``: the tab left on screen while the others sleep. A plain magenta page, so the harness
  can find where each browser draws web content on the screen (the magenta box) and see the moment
  a woken tab paints over it.
* ``/probe``: the "kept your place" check. A tall page with a small fixed panel (a video with Play
  and Pause buttons, and a text box). It reports its own state (scroll position, video time and
  whether it plays, the typed text) to the harness once a second while it runs, so the check is the
  same for every browser and needs no browser-specific way of reading a page. The harness scrolls,
  types, and plays and pauses the video through each browser's own automation; the page never does
  any of that itself. It also carries three decoys that every ad blocker using EasyList, EasyPrivacy and
  the EasyList Cookie list stops (an ad script, a tracking script, a cookie banner) and reports what became
  of them, so each run's raw data shows whether that browser blocked anything.

The probe is served on http://127.0.0.1 (the only plain-http address Ravel's automation accepts);
the home page on its own address (127.0.0.2, reached as home.127.0.0.2.nip.io, a public wildcard
DNS name for it), so the two are different sites and never share a renderer process. Python 3 standard library only.
"""

from __future__ import annotations

import json
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

# Name -> loopback host index (127.0.0.<n>). One host per page: one renderer each.
PAGES = {"home": 2, "probe": 1}
MAGENTA = (255, 0, 255)

_BEACON_JS = """
<script>
(function () {
  var LOAD = %(load)d, NAME = %(name)s, T0 = performance.now();
  function state() {
    var v = document.querySelector('video'), t = document.querySelector('#text');
    return {name: NAME, load: LOAD, since_load_ms: Math.round(performance.now() - T0),
            y: Math.round(window.scrollY || document.documentElement.scrollTop || 0),
            vt: v ? v.currentTime : -1, paused: v ? v.paused : null,
            text: t ? t.value : null, vis: document.visibilityState,
            discarded: !!document.wasDiscarded, decoys: decoys()};
  }
  function decoys() {
    var b = document.getElementById('onetrust-banner-sdk');
    return {ad_script: window.__ad ? 'loaded' : 'blocked', tracker: window.__tracker ? 'loaded' : 'blocked',
            cookie_banner: b && b.offsetHeight > 0 ? 'shown' : 'hidden'};
  }
  function send() {
    try {
      var x = new XMLHttpRequest();
      x.open('POST', '/beacon', true);
      x.setRequestHeader('Content-Type', 'application/json');
      x.send(JSON.stringify(state()));
    } catch (e) {}
  }
  setInterval(send, 1000);
  document.addEventListener('visibilitychange', send);
  window.addEventListener('scroll', function () { clearTimeout(window.__st); window.__st = setTimeout(send, 150); });
  send();
})();
</script>
"""

_STRIPES = "".join(
    f'<section style="height:600px;background:hsl({(i * 37) % 360},60%,{55 + (i % 3) * 10}%);'
    f'font:48px sans-serif;padding:40px">Section {i}: scroll probe. Lorem ipsum dolor sit amet, '
    f'consectetur adipiscing elit, sed do eiusmod tempor incididunt ut labore.</section>'
    for i in range(60))


def page_html(name: str, load: int) -> str:
    beacon = _BEACON_JS % {"load": load, "name": json.dumps(name)}
    if name == "home":
        return ("<!doctype html><html><head><meta charset=utf-8><title>Home</title></head>"
                "<body style='margin:0;background:#ff00ff;height:100vh'></body></html>")
    if name == "probe":
        panel = ("<div id=panel style='position:fixed;top:12px;right:12px;width:340px;padding:10px;"
                 "background:#222;color:#eee;font:16px sans-serif;border-radius:8px'>"
                 "<video id=v src='/video.webm' width=320 height=180 preload=auto muted playsinline></video>"
                 "<div><button id=play onclick=\"document.getElementById('v').play()\">Play</button> "
                 "<button id=pause onclick=\"document.getElementById('v').pause()\">Pause</button></div>"
                 "<textarea id=text rows=4 cols=34 placeholder='Leave a comment'></textarea>"
                 "<div id=onetrust-banner-sdk style='font:10px sans-serif'>Decoy cookie banner</div></div>"
                 "<script src='/pagead/conversion.js'></script><script src='/analytics-tracking.js'></script>")
        return (f"<!doctype html><html><head><meta charset=utf-8><title>Probe: scroll, video, typed text</title></head>"
                f"<body style='margin:0'>{_STRIPES}{panel}{beacon}</body></html>")
    raise KeyError(name)


class ProbeState:
    """Load counts and beacons, per page."""

    def __init__(self, log_path: Path):
        self.lock = threading.Lock()
        self.loads: dict[str, int] = {}
        self.beacons: dict[str, list[dict]] = {}
        self.log = open(log_path, "a", buffering=1)  # noqa: SIM115 (open for the whole run)

    def new_load(self, name: str) -> int:
        with self.lock:
            self.loads[name] = self.loads.get(name, 0) + 1
            return self.loads[name]

    def add_beacon(self, b: dict) -> None:
        b["recv"] = time.time()
        with self.lock:
            self.beacons.setdefault(str(b.get("name")), []).append(b)
        self.log.write(json.dumps(b) + "\n")

    def current_load(self, name: str) -> int:
        with self.lock:
            return self.loads.get(name, 0)

    def last(self, name: str, load: int | None = None, since: float = 0.0) -> dict | None:
        with self.lock:
            bs = [b for b in self.beacons.get(name, []) if (load is None or b.get("load") == load)
                  and b["recv"] >= since]
        return bs[-1] if bs else None

    def after(self, name: str, since: float) -> list[dict]:
        with self.lock:
            return [b for b in self.beacons.get(name, []) if b["recv"] >= since]


def _handler(state: ProbeState, video: Path, name: str):
    class H(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *a):  # quiet
            pass

        def _send(self, code: int, body: bytes, ctype: str, extra: dict | None = None) -> None:
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            for k, v in (extra or {}).items():
                self.send_header(k, v)
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(body)

        def do_GET(self):
            path = urlparse(self.path).path
            if path in ("/", f"/{name}"):
                load = state.new_load(name)
                self._send(200, page_html(name, load).encode(), "text/html; charset=utf-8")
            elif path == "/video.webm" and video.exists():
                self._send_video()
            elif path == "/pagead/conversion.js":
                self._send(200, b"window.__ad = true;", "application/javascript")
            elif path == "/analytics-tracking.js":
                self._send(200, b"window.__tracker = true;", "application/javascript")
            elif path == "/favicon.ico":
                self._send(404, b"", "text/plain")
            else:
                self._send(404, b"not found", "text/plain")

        do_HEAD = do_GET

        def handle(self):
            try:
                super().handle()
            except (BrokenPipeError, ConnectionResetError):
                pass  # a browser that stops reading the video early

        def _send_video(self):
            size = video.stat().st_size
            rng = self.headers.get("Range", "")
            start, end = 0, size - 1
            if rng.startswith("bytes="):
                a, _, b = rng[6:].partition("-")
                start = int(a) if a else 0
                end = int(b) if b else size - 1
                end = min(end, size - 1)
            with open(video, "rb") as f:
                f.seek(start)
                body = f.read(end - start + 1)
            code = 206 if rng else 200
            extra = {"Accept-Ranges": "bytes"}
            if rng:
                extra["Content-Range"] = f"bytes {start}-{end}/{size}"
            self.send_response(code)
            self.send_header("Content-Type", "video/webm")
            self.send_header("Content-Length", str(len(body)))
            for k, v in extra.items():
                self.send_header(k, v)
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(body)

        def do_POST(self):
            n = int(self.headers.get("Content-Length", "0") or 0)
            raw = self.rfile.read(n) if n else b""
            if urlparse(self.path).path == "/beacon":
                try:
                    b = json.loads(raw.decode() or "{}")
                    if isinstance(b, dict):
                        state.add_beacon(b)
                except ValueError:
                    pass
            self._send(204, b"", "text/plain")

        def do_OPTIONS(self):
            self._send(204, b"", "text/plain")

        def parse_qs(self):  # pragma: no cover - kept for symmetry
            return parse_qs(urlparse(self.path).query)

    return H


def start(log_path: Path, video: Path, port: int = 8763) -> tuple[list[ThreadingHTTPServer], ProbeState, dict[str, str]]:
    """Serve every page on its own loopback host; returns (servers, state, name -> URL)."""
    state = ProbeState(log_path)
    servers, urls = [], {}
    for name, idx in PAGES.items():
        host = f"127.0.0.{idx}"
        srv = ThreadingHTTPServer((host, port), _handler(state, video, name))
        srv.daemon_threads = True
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        servers.append(srv)
        # Home: a public wildcard DNS name for its loopback address (nip.io answers
        # home.127.0.0.2.nip.io with 127.0.0.2). Every browser loads the very same URLs.
        urls[name] = f"http://{host}:{port}/probe" if name == "probe" else f"http://{name}.{host}.nip.io:{port}/{name}"
    return servers, state, urls
