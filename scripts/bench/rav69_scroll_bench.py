#!/usr/bin/env python3
"""RAV-69: Fair interleaved scroll benchmark harness (60 Hz & 165 Hz).

Runs the on-demand test-only `ravel-scroll-bench` binary (build with
`cmake --build build/shell --target ravel-scroll-bench`; never part of shipping `ravel-shell` or
default `ravel-tests` builds) inside a fresh throwaway HOME/XDG sandbox and a private headless
Weston GL compositor (e.g. `nix build nixpkgs#weston -o ~/.cache/ravel/bench/weston`, or pass
`--weston PATH`) configured to 60 Hz or 165 Hz. Never touches Erik's running Ravel, cgroups,
sockets, ~/.config/ravel, or monitors.

Features:
- Interleaved before/after runs (>= 5 rounds per configuration), alternating order per round.
- Per-run provenance: load average (start/end), ladybird-gpu crash count, seccomp violation count,
  CPU-fallback detection, screen refresh rate, and env snapshot.
- Refresh-relative missed-frame metric: missed when inter-frame gap > 1.5 * (1000 / target_hz)
  (> 25.0 ms at 60 Hz; > 9.09 ms at 165 Hz).
- Never drops > 120 ms stalls from inter-frame gaps: compositor restarts and long stalls stay in
  the numbers and are counted explicitly.
"""

from __future__ import annotations

import argparse
import http.server
import json
import math
import os
import re
import shutil
import signal
import statistics
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from pathlib import Path

DEFAULT_WESTON = Path.home() / ".cache" / "ravel" / "bench" / "weston" / "bin" / "weston"
PUBLIC_YOUTUBE_URL = "https://www.youtube.com/@LadybirdBrowser/videos"


def make_thumbnail_png(idx: int, w: int = 320, h: int = 180) -> bytes:
    """Generate a unique RGB PNG thumbnail (gradients + geometric overlay)."""
    r0 = (idx * 53 + 29) % 200 + 30
    g0 = (idx * 97 + 41) % 200 + 30
    b0 = (idx * 137 + 19) % 200 + 30
    rows = []
    for y in range(h):
        band = (y // 18) % 3
        row = bytearray(1 + w * 3)
        row[0] = 0
        ry = (r0 + (y * 90) // h) & 255
        gy = (g0 + ((h - y) * 80) // h) & 255
        by = (b0 + (band * 40)) & 255
        for x in range(0, w, 4):
            rx = (ry + (x * 70) // w) & 255
            gx = (gy + ((x ^ y) & 31)) & 255
            bx = by
            if abs(((x + idx * 17) % w) - y * 2) < 12:
                rx, gx, bx = 240, 220, 90
            off = 1 + x * 3
            row[off:off + 12] = bytes((rx, gx, bx)) * 4
        rows.append(bytes(row))
    raw = b"".join(rows)

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(raw, level=1))
        + chunk(b"IEND", b"")
    )


BENCH_JS = r"""
<script>
(function() {
  const state = {
    started: false,
    t0: 0,
    raf: [],
    scrolls: [],
    wheels: [],
    domNodes: 0,
    maxScrollY: 0
  };
  let rafId = 0;

  function onRaf() {
    if (!state.started) return;
    state.raf.push([+(performance.now() - state.t0).toFixed(2), Math.round(window.scrollY * 10) / 10]);
    rafId = requestAnimationFrame(onRaf);
  }

  window.addEventListener('scroll', function() {
    if (!state.started) return;
    state.scrolls.push([+(performance.now() - state.t0).toFixed(2), Math.round(window.scrollY * 10) / 10]);
  }, { passive: true });

  window.addEventListener('wheel', function(e) {
    if (!state.started) return;
    state.wheels.push([+(performance.now() - state.t0).toFixed(2), Math.round(e.deltaY * 10) / 10, e.deltaMode]);
  }, { passive: true });

  window.__scrollBenchStart = function() {
    state.started = true;
    state.t0 = performance.now();
    state.raf = [[0, Math.round(window.scrollY * 10) / 10]];
    state.scrolls = [];
    state.wheels = [];
    state.domNodes = document.querySelectorAll('*').length;
    state.maxScrollY = Math.max(0, document.documentElement.scrollHeight - window.innerHeight);
    rafId = requestAnimationFrame(onRaf);
  };

  window.__scrollBenchReport = function() {
    state.started = false;
    if (rafId) cancelAnimationFrame(rafId);
    return {
      finalScrollY: Math.round(window.scrollY * 10) / 10,
      maxScrollY: state.maxScrollY,
      domNodes: state.domNodes,
      rafCount: state.raf.length,
      scrollEventCount: state.scrolls.length,
      wheelEventCount: state.wheels.length,
      raf: state.raf,
      scrolls: state.scrolls,
      wheels: state.wheels
    };
  };
})();
</script>
"""


def build_article_html() -> bytes:
    para = (
        "Ravel scrolling performance benchmark plain article paragraph. "
        "Clean long-form reading text with sticky header, minimal layout complexity, "
        "no heavy images, and no main-thread JavaScript work during scrolling. " * 3
    )
    body = "".join(f"<p><strong>Section {i + 1}.</strong> {para}</p>\n" for i in range(220))
    html = f"""<!doctype html>
<html><head><meta charset=utf-8><title>RAV-69 Plain Article</title>
<style>
  body {{ margin: 0; font: 16px/1.65 system-ui, sans-serif; background: #14161a; color: #e6eaf2; }}
  header {{ position: sticky; top: 0; height: 52px; background: rgba(20,22,26,0.92); border-bottom: 1px solid #2b303a; display: flex; align-items: center; padding: 0 24px; font-weight: 600; }}
  main {{ max-width: 760px; margin: 24px auto; padding: 0 24px 120px; }}
  p {{ margin: 0 0 18px; }}
</style></head>
<body>
  <header>RAV-69 Plain Article</header>
  <main><h1>Long-form plain article</h1>{body}</main>
  {BENCH_JS}
</body></html>"""
    return html.encode()


def build_yt_grid_html() -> bytes:
    cards = []
    for i in range(96):
        mins = (i * 7) % 54 + 3
        secs = (i * 19) % 60
        views = (i * 37 + 12) % 980 + 15
        cards.append(f"""
        <article class="card" data-idx="{i}">
          <div class="thumb-wrap">
            <img src="/thumb/{i % 24}.png" width="320" height="180" alt="thumb {i}">
            <span class="dur">{mins}:{secs:02d}</span>
          </div>
          <div class="meta">
            <div class="avatar" style="background: hsl({(i * 37) % 360}, 65%, 52%)">C{i % 10}</div>
            <div class="info">
              <div class="title">Deep Dive #{i + 1}: Building Smooth High-Refresh Compositors on Linux</div>
              <div class="sub">Channel Studio {(i % 12) + 1} · {views}K views · {(i % 11) + 1} days ago</div>
            </div>
          </div>
        </article>""")
    html = f"""<!doctype html>
<html><head><meta charset=utf-8><title>RAV-69 Heavy YouTube-Like Feed</title>
<style>
  * {{ box-sizing: border-box; }}
  body {{ margin: 0; font: 14px/1.4 system-ui, sans-serif; background: #0f0f0f; color: #f1f1f1; }}
  .topbar {{ position: sticky; top: 0; z-index: 20; height: 56px; background: rgba(15,15,15,0.95); border-bottom: 1px solid #272727; display: flex; align-items: center; justify-content: space-between; padding: 0 20px; }}
  .search {{ width: 420px; height: 36px; border-radius: 18px; border: 1px solid #303030; background: #121212; padding: 0 16px; color: #aaa; display: flex; align-items: center; }}
  .chips {{ position: sticky; top: 56px; z-index: 15; background: #0f0f0f; padding: 10px 20px; display: flex; gap: 10px; overflow: hidden; border-bottom: 1px solid #1f1f1f; }}
  .chip {{ background: #272727; border-radius: 8px; padding: 6px 12px; font-size: 13px; white-space: nowrap; }}
  .layout {{ display: flex; }}
  .rail {{ width: 200px; flex-shrink: 0; padding: 12px; border-right: 1px solid #1f1f1f; }}
  .rail-item {{ padding: 10px 12px; border-radius: 10px; margin-bottom: 4px; background: #181818; }}
  .grid {{ flex: 1; display: grid; grid-template-columns: repeat(3, minmax(0, 1fr)); gap: 20px 16px; padding: 20px; }}
  .card {{ background: #161616; border-radius: 14px; overflow: hidden; box-shadow: 0 4px 14px rgba(0,0,0,0.35); }}
  .thumb-wrap {{ position: relative; aspect-ratio: 16 / 9; background: #222; overflow: hidden; }}
  .thumb-wrap img {{ width: 100%; height: 100%; object-fit: cover; display: block; }}
  .dur {{ position: absolute; right: 8px; bottom: 8px; background: rgba(0,0,0,0.82); color: #fff; font-size: 12px; font-weight: 600; padding: 2px 6px; border-radius: 4px; }}
  .meta {{ display: flex; gap: 12px; padding: 12px; }}
  .avatar {{ width: 36px; height: 36px; border-radius: 50%; flex-shrink: 0; display: flex; align-items: center; justify-content: center; font-weight: 700; font-size: 12px; color: #fff; }}
  .title {{ font-weight: 600; font-size: 14px; line-height: 1.35; margin-bottom: 4px; }}
  .sub {{ color: #aaa; font-size: 12px; }}
</style></head>
<body>
  <div class="topbar"><strong>TubeStandIn</strong><div class="search">Search videos...</div><div>Profile</div></div>
  <div class="chips"><span class="chip">All</span><span class="chip">Linux</span><span class="chip">Graphics</span><span class="chip">Rust</span><span class="chip">Wayland</span><span class="chip">Browsers</span><span class="chip">Compilers</span></div>
  <div class="layout">
    <aside class="rail">
      <div class="rail-item">Home</div><div class="rail-item">Subscriptions</div><div class="rail-item">History</div>
      <div class="rail-item">Watch Later</div><div class="rail-item">Liked Videos</div>
    </aside>
    <section class="grid">{"".join(cards)}</section>
  </div>
  <script>
  const seen = new Set();
  if (typeof IntersectionObserver !== 'undefined') {{
    const io = new IntersectionObserver((entries) => {{
      for (const e of entries) {{
        if (e.isIntersecting) seen.add(e.target.dataset.idx);
      }}
    }});
    document.querySelectorAll('.card').forEach(el => io.observe(el));
  }}
  </script>
  {BENCH_JS}
</body></html>"""
    return html.encode()


def build_yt_watch_media_html() -> bytes:
    """Heavy YouTube-like watch page (~7,200 DOM nodes + 30 shadow roots + light-DOM <video> + WebGL canvas)."""
    comments = []
    for i in range(250):
        replies = "".join(
            f'<div class="reply"><span class="author">@user{i}_{r}</span><span class="txt">Reply {r} on comment {i} discussing frame pacing and rendering latency.</span><div class="actions"><button>Like</button><button>Reply</button></div></div>'
            for r in range(3)
        )
        comments.append(
            f'<div class="comment"><div class="c-head"><span class="author">@commenter{i}</span><span class="time">{i % 24}h ago</span></div>'
            f'<p class="c-body">Comment #{i}: Watching a video while scrolling the comment section and recommended videos.</p>'
            f'<div class="c-actions"><button>Like</button><button>Dislike</button><button>Reply</button></div>'
            f'<div class="replies">{replies}</div></div>'
        )
    recs = "".join(
        f'<div class="rec"><img src="/thumb/{i % 24}.png" width="168" height="94"><div class="rec-info"><div class="rec-t">Recommended Video #{i + 1}</div><div class="rec-s">Channel {i % 9} · 120K views</div></div></div>'
        for i in range(40)
    )
    html = f"""<!doctype html>
<html><head><meta charset=utf-8><title>RAV-69 Heavy YouTube Watch Stand-In</title>
<style>
  body {{ margin: 0; font: 14px/1.4 system-ui, sans-serif; background: #0f0f0f; color: #f1f1f1; }}
  .wrap {{ display: flex; gap: 24px; padding: 20px; max-width: 1260px; margin: 0 auto; }}
  .primary {{ flex: 1; }}
  .player {{ width: 100%; aspect-ratio: 16/9; background: #000; border-radius: 12px; display: flex; align-items: center; justify-content: center; margin-bottom: 16px; position: relative; }}
  .comment {{ padding: 12px 0; border-bottom: 1px solid #222; }}
  .reply {{ padding: 6px 0 6px 24px; color: #ccc; font-size: 13px; }}
  .side {{ width: 340px; flex-shrink: 0; }}
  .rec {{ display: flex; gap: 8px; margin-bottom: 10px; }}
  .rec img {{ border-radius: 8px; flex-shrink: 0; }}
  button {{ background: #222; color: #ddd; border: none; border-radius: 12px; padding: 3px 10px; margin-right: 6px; font-size: 12px; }}
</style></head>
<body>
  <div class="wrap">
    <div class="primary">
      <div class="player">
        <video id="vid" width="640" height="360" muted playsinline></video>
        <canvas id="gl" width="32" height="32" style="position:absolute;right:8px;bottom:8px"></canvas>
      </div>
      <h2>YouTube Watch Stand-In (~7,200 DOM nodes + shadow roots + WebGL)</h2>
      <div id="shadow-hosts"></div>
      <div id="comments">{"".join(comments)}</div>
    </div>
    <aside class="side">{recs}</aside>
  </div>
  <script>
  const hosts = document.getElementById('shadow-hosts');
  for (let i = 0; i < 30; ++i) {{
    const h = document.createElement('div');
    const sr = h.attachShadow({{ mode: 'open' }});
    sr.innerHTML = '<div class="ytd-chip"><span>Badge ' + i + '</span><span>Meta ' + i + '</span></div>';
    hosts.appendChild(h);
  }}
  // Exercise a WebGL context like YouTube's ambient/renderer probe does.
  try {{
    const gl = document.getElementById('gl').getContext('webgl');
    if (gl) {{ gl.clearColor(0.1, 0.2, 0.3, 1.0); gl.clear(gl.COLOR_BUFFER_BIT); }}
  }} catch (_) {{}}
  </script>
  {BENCH_JS}
</body></html>"""
    return html.encode()


class BenchSite:
    def __init__(self) -> None:
        self.thumbs = [make_thumbnail_png(i) for i in range(24)]
        self.pages = {
            "/article": build_article_html(),
            "/yt_grid": build_yt_grid_html(),
            "/yt_watch_media": build_yt_watch_media_html(),
        }
        site = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *a):
                pass

            def do_GET(self):
                path = self.path.split("?", 1)[0]
                if path in site.pages:
                    self._send(200, "text/html; charset=utf-8", site.pages[path])
                    return
                m = re.fullmatch(r"/thumb/(\d+)\.png", path)
                if m:
                    idx = int(m.group(1)) % len(site.thumbs)
                    self._send(200, "image/png", site.thumbs[idx])
                    return
                self._send(404, "text/plain", b"not found")

            def _send(self, code: int, ctype: str, body: bytes):
                self.send_response(code)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Cache-Control", "max-age=3600")
                self.end_headers()
                self.wfile.write(body)

        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self.httpd.server_address[1]
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def url(self, path: str) -> str:
        return f"http://127.0.0.1:{self.port}{path}"

    def close(self) -> None:
        self.httpd.shutdown()


TRACE_RE = re.compile(r"SCROLL_TRACE\s+(\S+)\s+([0-9]+(?:\.[0-9]+)?)\s*(.*)")


def parse_kv(rest: str) -> dict[str, str]:
    out = {}
    for tok in rest.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def percentile(vals: list[float], p: float) -> float:
    if not vals:
        return 0.0
    s = sorted(vals)
    idx = (len(s) - 1) * (p / 100.0)
    lo = int(math.floor(idx))
    hi = int(math.ceil(idx))
    if lo == hi:
        return s[lo]
    return s[lo] + (s[hi] - s[lo]) * (idx - lo)


def summarize_single_run(
    result: dict,
    stderr_lines: list[str],
    *,
    target_hz: int,
    loadavg_start: list[float],
    loadavg_end: list[float],
    recorded_env: dict[str, str],
) -> dict:
    period_ms = 1000.0 / float(target_hz)
    miss_threshold_ms = 1.5 * period_ms

    t_in_start = result.get("input_start_ms", 0.0)
    t_in_end = result.get("input_end_ms", 0.0)
    mode = result.get("mode", "")

    # Active scroll window: do NOT drop > 120 ms stalls; only cut off trailing idle wait after scroll ends.
    tail_window_ms = 700.0 if mode == "touchpad_swipe" else 300.0
    t_window_end = (t_in_end + tail_window_ms) if t_in_end > 0.0 else float("inf")

    traces: list[tuple[str, float, dict[str, str]]] = []
    gpu_crashes = 0
    seccomp_violations = 0
    cpu_fallback = False

    for line in stderr_lines:
        if "Compositor process died" in line:
            gpu_crashes += 1
        if "Sandbox violation" in line:
            seccomp_violations += 1
        if "painting on the CPU instead" in line:
            cpu_fallback = True
        m = TRACE_RE.search(line)
        if m:
            try:
                ts = float(m.group(2))
            except ValueError:
                continue
            traces.append((m.group(1), ts, parse_kv(m.group(3))))

    active_frames = [
        t for (kind, t, _) in traces
        if kind == "frame_ready" and (t_in_start - 1.0) <= t <= t_window_end
    ]
    # Fallback to engine_frames array if SCROLL_TRACE wasn't emitted.
    if not active_frames:
        active_frames = [
            f["t_ms"] for f in result.get("engine_frames", [])
            if (t_in_start - 1.0) <= f["t_ms"] <= t_window_end
        ]

    wheel_ins = [t for (kind, t, _) in traces if kind == "wheel_in" and t >= t_in_start - 1.0]
    swaps = [t for t in result.get("qt_swaps", []) if (t_in_start - 1.0) <= t <= t_window_end]

    deferred_at: dict[str, float] = {}
    hold_ms: list[float] = []
    deferred_count = 0
    immediate_release_count = 0
    for kind, t, kv in traces:
        if t < t_in_start - 5.0:
            continue
        if kind == "defer_release":
            deferred_count += 1
            deferred_at[kv.get("bmp", "")] = t
        elif kind == "release_sent":
            bmp = kv.get("bmp", "")
            if kv.get("deferred") == "1" and bmp in deferred_at:
                hold_ms.append(t - deferred_at.pop(bmp))
            elif kv.get("deferred") == "0":
                immediate_release_count += 1

    # Compute ALL consecutive gaps inside the active window (never dropping > 120 ms stalls!).
    active_deltas = [b - a for a, b in zip(active_frames, active_frames[1:])]
    swap_deltas = [b - a for a, b in zip(swaps, swaps[1:])]

    missed_engine = sum(1 for x in active_deltas if x > miss_threshold_ms)
    stalls_gt_120 = sum(1 for x in active_deltas if x > 120.0)
    missed_swaps = sum(1 for x in swap_deltas if x > miss_threshold_ms)

    first_frame_latency_ms = (active_frames[0] - wheel_ins[0]) if (active_frames and wheel_ins) else None

    pr = result.get("page_report", {})
    raf_pts = pr.get("raf", [])
    input_events = result.get("input_events", [])
    scroll_at_end = None
    if raf_pts and input_events:
        approx_end_t = (t_in_end - t_in_start) + 100.0
        for pt in raf_pts:
            if pt[0] <= approx_end_t:
                scroll_at_end = pt[1]

    final_scroll_y = pr.get("finalScrollY")
    if final_scroll_y is None:
        final_scroll_y = pr.get("scrollY")
    post_end_scroll_px = (
        round(float(final_scroll_y) - float(scroll_at_end), 1)
        if (final_scroll_y is not None and scroll_at_end is not None)
        else None
    )

    injected_probes = [float(x) for x in result.get("injected_media_probe_ms", []) if float(x) >= 0.0]

    return {
        "ok": bool(result.get("ok", False)),
        "error": result.get("error", ""),
        "mode": mode,
        "target_hz": target_hz,
        "refresh_period_ms": round(period_ms, 3),
        "miss_threshold_ms": round(miss_threshold_ms, 3),
        "screen_refresh_hz": result.get("screen_refresh_hz"),
        "presentation_mode": result.get("presentation_mode"),
        "loadavg_start": [round(x, 2) for x in loadavg_start],
        "loadavg_end": [round(x, 2) for x in loadavg_end],
        "env": recorded_env,
        "gpu_crashes": gpu_crashes,
        "seccomp_violations": seccomp_violations,
        "cpu_fallback": cpu_fallback,
        "input_event_count": len(input_events),
        "engine_frame_count": len(active_frames),
        "first_frame_latency_ms": round(first_frame_latency_ms, 2) if first_frame_latency_ms is not None else None,
        "engine_dt_ms": {
            "count": len(active_deltas),
            "p50": round(percentile(active_deltas, 50), 2),
            "p95": round(percentile(active_deltas, 95), 2),
            "max": round(max(active_deltas), 2) if active_deltas else 0.0,
            "mean": round(statistics.mean(active_deltas), 2) if active_deltas else 0.0,
            "eff_fps": round(1000.0 / statistics.mean(active_deltas), 1) if active_deltas else 0.0,
            "missed_count": missed_engine,
            "missed_pct": round(100.0 * missed_engine / len(active_deltas), 1) if active_deltas else 0.0,
            "stalls_gt_120ms": stalls_gt_120,
        },
        "qt_swap_dt_ms": {
            "count": len(swap_deltas),
            "p50": round(percentile(swap_deltas, 50), 2),
            "p95": round(percentile(swap_deltas, 95), 2),
            "max": round(max(swap_deltas), 2) if swap_deltas else 0.0,
            "missed_pct": round(100.0 * missed_swaps / len(swap_deltas), 1) if swap_deltas else 0.0,
        },
        "backing_store_hold_ms": {
            "deferred_count": deferred_count,
            "immediate_count": immediate_release_count,
            "p50": round(percentile(hold_ms, 50), 2),
            "p95": round(percentile(hold_ms, 95), 2),
            "max": round(max(hold_ms), 2) if hold_ms else 0.0,
        },
        "page": {
            "finalScrollY": final_scroll_y,
            "post_end_scroll_px": post_end_scroll_px,
            "wheelEventCount": pr.get("wheelEventCount"),
            "injected_media_probe_ms": injected_probes,
        },
    }


def run_one(
    binary: str,
    url: str,
    mode: str,
    *,
    weston_bin: Path,
    target_hz: int = 60,
    backend: str = "wayland-qt-dmabuf",
    extra_env: dict[str, str] | None = None,
    spec_overrides: dict | None = None,
) -> dict:
    sb = Path(tempfile.mkdtemp(prefix="rav69-fair-"))
    for d in ("home", "config", "data", "state", "cache", "run", "tmp"):
        (sb / d).mkdir(parents=True)
    os.chmod(sb / "run", 0o700)

    env = {
        k: v
        for k, v in os.environ.items()
        if k in ("PATH", "LANG", "TZ", "XDG_DATA_DIRS", "LIBVA_DRIVERS_PATH", "__EGL_VENDOR_LIBRARY_DIRS", "__EGL_EXTERNAL_PLATFORM_CONFIG_DIRS")
        or k.startswith("LC_")
    }
    env.update(
        HOME=str(sb / "home"),
        XDG_CONFIG_HOME=str(sb / "config"),
        XDG_DATA_HOME=str(sb / "data"),
        XDG_STATE_HOME=str(sb / "state"),
        XDG_CACHE_HOME=str(sb / "cache"),
        XDG_RUNTIME_DIR=str(sb / "run"),
        TMPDIR=str(sb / "tmp"),
        DBUS_SESSION_BUS_ADDRESS="disabled:",
        RAVEL_DISABLE_MPRIS="1",
        RAVEL_DISABLE_HYPRLAND_PIP_IPC="1",
        QT_FORCE_STDERR_LOGGING="1",
        QT_LOGGING_TO_CONSOLE="1",
    )
    if backend == "wayland-subsurface":
        env["RAVEL_FORCE_WAYLAND_SUBSURFACE"] = "1"
    if extra_env:
        env.update(extra_env)

    recorded_env = {
        "QT_QPA_PLATFORM": "wayland",
        "backend": backend,
        "weston_refresh_mhz": str(target_hz * 1000),
    }
    if backend == "wayland-subsurface":
        recorded_env["RAVEL_FORCE_WAYLAND_SUBSURFACE"] = "1"
    if extra_env:
        recorded_env.update(extra_env)

    weston = None
    loadavg_start = list(os.getloadavg())
    try:
        wlog = sb / "weston.log"
        sock_name = f"wl-rav69-{os.getpid()}"
        weston = subprocess.Popen(
            [
                str(weston_bin),
                "--backend=headless",
                "--renderer=gl",
                "--width=1280",
                "--height=800",
                f"--refresh-rate={target_hz * 1000}",
                "--shell=kiosk",
                f"--socket={sock_name}",
                "--idle-time=0",
                f"--log={wlog}",
            ],
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            start_new_session=True,
        )
        sock = sb / "run" / sock_name
        deadline = time.monotonic() + 10.0
        while not sock.exists():
            if weston.poll() is not None or time.monotonic() > deadline:
                raise RuntimeError(f"weston failed to start at {target_hz} Hz")
            time.sleep(0.02)
        env["WAYLAND_DISPLAY"] = sock_name
        env["QT_QPA_PLATFORM"] = "wayland"

        res_path = sb / "result.json"
        spec = {
            "url": url,
            "mode": mode,
            "out": str(res_path),
            "width": 1280,
            "height": 800,
            "wait_after_load_ms": 900,
            "load_timeout_ms": 30000,
            "notches": 12,
            "notch_interval_ms": 65,
            "tail_ms": 600,
            "touchpad_steps": 30,
            "touchpad_interval_ms": 8,
            "touchpad_pixel_delta_y": -10,
            "touchpad_angle_delta_y": -30,
            "media_probe_interval_ms": 0,
        }
        if spec_overrides:
            spec.update(spec_overrides)
        spec_path = sb / "spec.json"
        spec_path.write_text(json.dumps(spec))

        proc = subprocess.run(
            [binary, f"--spec={spec_path}"],
            env=env,
            capture_output=True,
            text=True,
            timeout=45,
        )
        stderr_lines = proc.stderr.splitlines()
        if res_path.exists():
            raw = json.loads(res_path.read_text())
        else:
            raw = {"ok": False, "error": f"no result.json (rc={proc.returncode}): " + "\n".join(stderr_lines[-8:])}
        loadavg_end = list(os.getloadavg())
        return summarize_single_run(
            raw,
            stderr_lines,
            target_hz=target_hz,
            loadavg_start=loadavg_start,
            loadavg_end=loadavg_end,
            recorded_env=recorded_env,
        )
    finally:
        if weston and weston.poll() is None:
            try:
                os.killpg(weston.pid, signal.SIGTERM)
                weston.wait(timeout=5)
            except Exception:
                try:
                    os.killpg(weston.pid, signal.SIGKILL)
                except Exception:
                    pass
        shutil.rmtree(sb, ignore_errors=True)


def fmt_med_spread(vals: list[float], suffix: str = "") -> str:
    if not vals:
        return "—"
    med = statistics.median(vals)
    lo, hi = min(vals), max(vals)
    return f"{med:.1f}{suffix} ({lo:.1f}–{hi:.1f})"


def render_markdown_summary(data: dict) -> str:
    lines: list[str] = []
    lines.append("| Hz | Scenario | Config | Runs (ok) | Eff FPS med (min–max) | Missed (>1.5×T) med (min–max) | dt p50 / p95 / max med (ms) | Hold p50 / max med (ms) | GPU crashes (total) | Load1 med | Extra |")
    lines.append("| ---: | --- | --- | :---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |")
    for hz_str in sorted(data["results"].keys(), key=lambda x: int(x)):
        hz_block = data["results"][hz_str]
        for sc_name, cfg_block in hz_block.items():
            for cfg_name in ("before", "after"):
                runs = cfg_block.get(cfg_name, [])
                if not runs:
                    continue
                ok_runs = [r for r in runs if r.get("ok")]
                use = ok_runs if ok_runs else runs
                fps = [r["engine_dt_ms"]["eff_fps"] for r in use if r["engine_dt_ms"]["count"] > 0]
                missed = [r["engine_dt_ms"]["missed_pct"] for r in use if r["engine_dt_ms"]["count"] > 0]
                p50s = [r["engine_dt_ms"]["p50"] for r in use if r["engine_dt_ms"]["count"] > 0]
                p95s = [r["engine_dt_ms"]["p95"] for r in use if r["engine_dt_ms"]["count"] > 0]
                maxs = [r["engine_dt_ms"]["max"] for r in use if r["engine_dt_ms"]["count"] > 0]
                hp50 = [r["backing_store_hold_ms"]["p50"] for r in use]
                hmax = [r["backing_store_hold_ms"]["max"] for r in use]
                crashes = sum(r.get("gpu_crashes", 0) for r in runs)
                seccomp = sum(r.get("seccomp_violations", 0) for r in runs)
                loads = [r["loadavg_start"][0] for r in runs if r.get("loadavg_start")]
                extra_parts = []
                post_ends = [r["page"]["post_end_scroll_px"] for r in use if r["page"].get("post_end_scroll_px") is not None]
                if "touchpad" in sc_name and post_ends:
                    extra_parts.append(f"coast {fmt_med_spread(post_ends, ' px')}")
                probes = [p for r in use for p in r["page"].get("injected_media_probe_ms", [])]
                if probes:
                    extra_parts.append(f"probe med {statistics.median(probes):.2f} ms (max {max(probes):.2f})")
                stalls = sum(r["engine_dt_ms"]["stalls_gt_120ms"] for r in use)
                if stalls:
                    extra_parts.append(f">120ms stalls: {stalls}")
                if seccomp:
                    extra_parts.append(f"SIGSYS: {seccomp}")
                dt_str = (
                    f"{statistics.median(p50s):.1f} / {statistics.median(p95s):.1f} / {statistics.median(maxs):.1f}"
                    if p50s else "—"
                )
                hold_str = (
                    f"{statistics.median(hp50):.1f} / {statistics.median(hmax):.1f}"
                    if hp50 else "—"
                )
                load_str = f"{statistics.median(loads):.1f}" if loads else "—"
                lines.append(
                    f"| {hz_str} | `{sc_name}` | {cfg_name} | {len(ok_runs)}/{len(runs)} "
                    f"| {fmt_med_spread(fps)} | {fmt_med_spread(missed, '%')} "
                    f"| {dt_str} | {hold_str} | {crashes} | {load_str} | {'; '.join(extra_parts) or '—'} |"
                )
    return "\n".join(lines)


def main() -> int:
    ap = argparse.ArgumentParser(description="RAV-69 fair interleaved scroll benchmark (60 Hz & 165 Hz)")
    ap.add_argument("--before", help="Path to baseline (main) ravel-scroll-bench binary")
    ap.add_argument("--after", help="Path to patched (fixes-1) ravel-scroll-bench binary")
    ap.add_argument("--before-env", action="append", default=[], help="Extra KEY=VAL env for before binary")
    ap.add_argument("--after-env", action="append", default=[], help="Extra KEY=VAL env for after binary")
    ap.add_argument("--weston", default=str(DEFAULT_WESTON), help="Path to weston binary")
    ap.add_argument("--rounds", type=int, default=5, help="Interleaved rounds per configuration (min 5)")
    ap.add_argument("--hz", default="60,165", help="Comma-separated refresh rates in Hz")
    ap.add_argument("--out", help="Output raw JSON path")
    ap.add_argument("--skip-youtube", action="store_true", help="Skip live signed-out public YouTube page")
    ap.add_argument("--summarize", help="Read existing raw JSON and print Markdown summary table")
    args = ap.parse_args()

    if args.summarize:
        data = json.loads(Path(args.summarize).read_text())
        print(render_markdown_summary(data))
        return 0

    if not args.before or not args.after or not args.out:
        ap.error("--before, --after, and --out are required unless --summarize is given")

    weston_bin = Path(args.weston)
    if not weston_bin.is_file():
        print(f"error: weston binary not found at {weston_bin}", file=sys.stderr)
        return 2

    def parse_env_list(items: list[str]) -> dict[str, str]:
        d: dict[str, str] = {}
        for it in items:
            k, v = it.split("=", 1)
            d[k] = v
        return d

    before_env = parse_env_list(args.before_env)
    after_env = parse_env_list(args.after_env)
    hz_list = [int(x.strip()) for x in args.hz.split(",") if x.strip()]

    site = BenchSite()
    try:
        scenarios = []
        if not args.skip_youtube:
            scenarios.append((
                "yt_public_channel_wheel",
                PUBLIC_YOUTUBE_URL,
                "wheel_burst",
                "wayland-qt-dmabuf",
                {"wait_after_load_ms": 1800, "load_timeout_ms": 35000, "notches": 12, "notch_interval_ms": 75},
            ))
        scenarios.extend([
            ("yt_watch_media_wheel", site.url("/yt_watch_media"), "wheel_burst", "wayland-qt-dmabuf", {
                "notches": 16,
                "notch_interval_ms": 80,
                "media_probe_interval_ms": 500,
            }),
            ("yt_grid_wheel", site.url("/yt_grid"), "wheel_burst", "wayland-qt-dmabuf", {}),
            ("yt_grid_subsurface_wheel", site.url("/yt_grid"), "wheel_burst", "wayland-subsurface", {}),
            ("article_wheel", site.url("/article"), "wheel_burst", "wayland-qt-dmabuf", {}),
            ("yt_grid_touchpad", site.url("/yt_grid"), "touchpad_swipe", "wayland-qt-dmabuf", {"tail_ms": 700}),
            ("article_touchpad", site.url("/article"), "touchpad_swipe", "wayland-qt-dmabuf", {"tail_ms": 700}),
        ])

        payload = {
            "meta": {
                "rounds": args.rounds,
                "hz_list": hz_list,
                "before_bin": args.before,
                "after_bin": args.after,
                "public_youtube_url": PUBLIC_YOUTUBE_URL,
                "timestamp_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            },
            "results": {},
        }

        out_path = Path(args.out)
        out_path.parent.mkdir(parents=True, exist_ok=True)

        for hz in hz_list:
            hz_key = str(hz)
            payload["results"][hz_key] = {}
            for sc_name, url, mode, backend, overrides in scenarios:
                payload["results"][hz_key][sc_name] = {"before": [], "after": []}
                print(f"[rav69] === {hz} Hz | {sc_name} ({args.rounds} interleaved rounds) ===", file=sys.stderr, flush=True)
                for rnd in range(args.rounds):
                    order = ("before", "after") if (rnd % 2 == 0) else ("after", "before")
                    for cfg in order:
                        binary = args.before if cfg == "before" else args.after
                        extra = before_env if cfg == "before" else after_env
                        res = run_one(
                            binary,
                            url,
                            mode,
                            weston_bin=weston_bin,
                            target_hz=hz,
                            backend=backend,
                            extra_env=extra,
                            spec_overrides=overrides,
                        )
                        res["round"] = rnd + 1
                        res["config"] = cfg
                        payload["results"][hz_key][sc_name][cfg].append(res)
                        dt = res["engine_dt_ms"]
                        hold = res["backing_store_hold_ms"]
                        print(
                            f"  r{rnd + 1} {cfg:6s}: ok={res['ok']} hz={res['screen_refresh_hz']} "
                            f"mode={res['presentation_mode']} fps={dt['eff_fps']} "
                            f"missed={dt['missed_pct']}% (>{res['miss_threshold_ms']}ms) "
                            f"dt={dt['p50']}/{dt['p95']}/{dt['max']}ms "
                            f"hold={hold['p50']}/{hold['max']}ms "
                            f"crashes={res['gpu_crashes']} sigsys={res['seccomp_violations']} "
                            f"load={res['loadavg_start'][0]} coast={res['page']['post_end_scroll_px']}",
                            file=sys.stderr,
                            flush=True,
                        )
                # Checkpoint after every scenario so partial data is never lost.
                out_path.write_text(json.dumps(payload, indent=2))

        print("\n" + render_markdown_summary(payload))
        return 0
    finally:
        site.close()


if __name__ == "__main__":
    raise SystemExit(main())
