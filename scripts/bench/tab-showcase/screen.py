"""RAV-63 tab showcase: a virtual X display per browser, and reading what it shows.

Every browser runs headful in its own Xvfb (no GPU, the same software path for all three). Xvfb is
started with ``-fbdir``, so its screen is a memory-mapped XWD file the harness can read at any time
without asking the browser anything: the same "camera" for every browser. That is how wake time is
measured (switch tab, then watch the screen until the woken page paints) and how screenshots, the
render check thumbnails and the hero image are taken. Needs numpy (and Pillow for PNG files).
"""

from __future__ import annotations

import mmap
import os
import struct
import subprocess
import time
from pathlib import Path

import numpy as np


class Display:
    def __init__(self, xvfb: Path, num: int, workdir: Path, width: int = 1280, height: int = 800):
        self.xvfb = xvfb
        self.num = num
        self.name = f":{num}"
        self.width, self.height = width, height
        self.fbdir = workdir / f"fb-{num}"
        self.fbdir.mkdir(parents=True, exist_ok=True)
        self.proc: subprocess.Popen | None = None
        self._mm = None
        self._fmt = None

    def start(self) -> None:
        log = open(self.fbdir / "xvfb.log", "ab")  # noqa: SIM115 (handed to Xvfb)
        self.proc = subprocess.Popen(
            [str(self.xvfb), self.name, "-screen", "0", f"{self.width}x{self.height}x24", "-fbdir", str(self.fbdir),
             "-nolisten", "tcp", "-noreset", "-dpi", "96"],
            stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
        log.close()
        sock = Path(f"/tmp/.X11-unix/X{self.num}")
        deadline = time.monotonic() + 20
        while not (sock.exists() and (self.fbdir / "Xvfb_screen0").exists()):
            if self.proc.poll() is not None or time.monotonic() > deadline:
                raise RuntimeError(f"Xvfb {self.name} did not start")
            time.sleep(0.05)
        time.sleep(0.3)
        self._open()

    def _open(self) -> None:
        with open(self.fbdir / "Xvfb_screen0", "rb") as f:
            self._mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        hdr = struct.unpack(">25I", self._mm[:100])
        header_size, ncolors, bpl = hdr[0], hdr[19], hdr[12]
        w, h, bpp = hdr[4], hdr[5], hdr[11]
        if bpp != 32:
            raise RuntimeError(f"unexpected XWD bits per pixel {bpp}")
        self._fmt = (header_size + ncolors * 12, w, h, bpl)

    def frame(self, box: tuple[int, int, int, int] | None = None, step: int = 1) -> np.ndarray:
        """The screen (or box x0, y0, x1, y1) as an H x W x 3 uint8 RGB array (a copy), every
        step-th pixel."""
        off, w, h, bpl = self._fmt
        buf = np.frombuffer(self._mm, dtype=np.uint8, count=bpl * h, offset=off).reshape(h, bpl)
        img = buf[:, : w * 4].reshape(h, w, 4)
        if box:
            x0, y0, x1, y1 = box
            img = img[y0:y1, x0:x1]
        return img[::step, ::step, 2::-1].copy()  # BGRX -> RGB

    def stop(self) -> None:
        if self._mm is not None:
            self._mm.close()
            self._mm = None
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.proc.kill()

    def env(self) -> dict:
        return {"DISPLAY": self.name}


def save_png(img: np.ndarray, path: Path, max_w: int | None = None) -> None:
    from PIL import Image
    im = Image.fromarray(img)
    if max_w and im.width > max_w:
        im = im.resize((max_w, round(im.height * max_w / im.width)), Image.LANCZOS)
    im.save(path, optimize=True)


def find_color_box(img: np.ndarray, rgb=(255, 0, 255), tol: int = 12, min_px: int = 20000):
    """Bounding box (x0, y0, x1, y1) of the largest run of one colour, or None."""
    d = np.abs(img.astype(np.int16) - np.array(rgb, dtype=np.int16)).max(axis=2) <= tol
    if d.sum() < min_px:
        return None
    rows = np.where(d.mean(axis=1) > 0.5)[0]
    cols = np.where(d.mean(axis=0) > 0.5)[0]
    if not len(rows) or not len(cols):
        return None
    return int(cols[0]), int(rows[0]), int(cols[-1]) + 1, int(rows[-1]) + 1


def frac_color(img: np.ndarray, rgb=(255, 0, 255), tol: int = 12) -> float:
    d = np.abs(img.astype(np.int16) - np.array(rgb, dtype=np.int16)).max(axis=2) <= tol
    return float(d.mean())


def is_blank(img: np.ndarray, sub: int = 4) -> bool:
    """Nearly one colour (an empty white or grey page, a background fill)."""
    small = img[::sub, ::sub].reshape(-1, 3)
    if small.size == 0:
        return True
    # Share of pixels within 10 of the most common colour.
    q = (small // 8).astype(np.int32)
    keys = q[:, 0] * 1024 + q[:, 1] * 32 + q[:, 2]
    top = np.bincount(keys).max()
    return top / len(keys) > 0.985


def similarity(a: np.ndarray, b: np.ndarray, block: int = 16) -> float:
    """Share of 16x16 blocks whose mean colour differs by under 12 levels: 1.0 = the same picture."""
    if a.shape != b.shape:
        return 0.0
    h, w = a.shape[0] // block * block, a.shape[1] // block * block
    if not h or not w:
        return 0.0

    def means(x):
        x = x[:h, :w].astype(np.float32).reshape(h // block, block, w // block, block, 3)
        return x.mean(axis=(1, 3))

    d = np.abs(means(a) - means(b)).max(axis=2)
    return float((d < 12).mean())


def _changed(a: np.ndarray, b: np.ndarray) -> float:
    """Share of (sampled) pixels that differ by more than 24 levels."""
    return float((np.abs(a.astype(np.int16) - b.astype(np.int16)).max(axis=2) > 24).mean())


def watch_paint(disp: Display, box, before: np.ndarray, t_send: float, timeout: float = 30.0,
                settle_s: float = 1.5, step: int = 4) -> dict:
    """After a tab switch sent at t_send (monotonic): when the box first changed, first showed
    content (not one flat colour and not the home page's magenta), and settled (under 1% of it
    changing for settle_s). Times in ms from t_send; None if never within timeout. Reads every
    step-th pixel, so one look at the screen takes about a millisecond."""
    out = {"first_change_ms": None, "first_content_ms": None, "settled_ms": None, "frames": 0}
    before_s = before[::step, ::step]
    prev = before_s
    last_change = None
    deadline = t_send + timeout
    while time.monotonic() < deadline:
        img = disp.frame(box, step=step)
        t = (time.monotonic() - t_send) * 1000
        out["frames"] += 1
        if out["first_change_ms"] is None and _changed(img, before_s) > 0.02:
            out["first_change_ms"] = round(t, 1)
        if out["first_change_ms"] is not None:
            if out["first_content_ms"] is None and frac_color(img) < 0.5 and not is_blank(img, sub=1):
                out["first_content_ms"] = round(t, 1)
            if _changed(img, prev) > 0.01:
                last_change = t
            elif out["first_content_ms"] is not None and t - (last_change or 0) >= settle_s * 1000:
                out["settled_ms"] = round(last_change if last_change is not None else out["first_content_ms"], 1)
                break
        prev = img
        time.sleep(0.002)
    return out


def x_window_ready(display: str, timeout: float = 60.0) -> bool:  # pragma: no cover - helper
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if os.path.exists(f"/tmp/.X11-unix/X{display.lstrip(':')}"):
            return True
        time.sleep(0.2)
    return False
