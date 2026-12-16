// RAV-53 mockup motion kit. Every mockup is a pure function of time,
// render(t) with t in ms inside one loop, so the browser preview and the
// headless frame renderer (tools/render.mjs) show exactly the same frames.
// Curves and springs mirror the tokens proposed in rav-53-motion-audit.md.
(function () {
  "use strict";

  function bez(x1, y1, x2, y2) {
    const cx = 3 * x1, bx = 3 * (x2 - x1) - cx, ax = 1 - cx - bx;
    const cy = 3 * y1, by = 3 * (y2 - y1) - cy, ay = 1 - cy - by;
    const X = (s) => ((ax * s + bx) * s + cx) * s;
    const Y = (s) => ((ay * s + by) * s + cy) * s;
    const dX = (s) => (3 * ax * s + 2 * bx) * s + cx;
    return function (u) {
      if (u <= 0) return 0;
      if (u >= 1) return 1;
      let s = u;
      for (let i = 0; i < 8; i++) {
        const e = X(s) - u, d = dX(s);
        if (Math.abs(e) < 1e-7 || Math.abs(d) < 1e-6) break;
        s -= e / d;
      }
      if (s < 0 || s > 1 || Math.abs(X(s) - u) > 1e-5) {
        let lo = 0, hi = 1;
        for (let i = 0; i < 40; i++) { s = (lo + hi) / 2; if (X(s) < u) lo = s; else hi = s; }
      }
      return Y(s);
    };
  }

  // Analytic spring step response (from rest, 0 -> 1). response in seconds.
  function spring(response, zeta) {
    const w0 = (2 * Math.PI) / response;
    if (zeta >= 1) return (sec) => (sec <= 0 ? 0 : 1 - Math.exp(-w0 * sec) * (1 + w0 * sec));
    const k = zeta * w0, wd = w0 * Math.sqrt(1 - zeta * zeta);
    return (sec) => (sec <= 0 ? 0 : 1 - Math.exp(-k * sec) * (Math.cos(wd * sec) + (k / wd) * Math.sin(wd * sec)));
  }

  const ease = {
    linear: (u) => Math.max(0, Math.min(1, u)),
    emil: bez(0.22, 1, 0.36, 1),        // Motion.emilEaseOut (existing)
    easeInOut: bez(0.4, 0, 0.2, 1),     // Motion.easeInOutCurve (existing)
    easeIn: bez(0.55, 0, 1, 0.45),      // Motion.easeInCurve (existing)
    pop: bez(0.34, 1.56, 0.64, 1),      // Motion.popCurve (existing)
    snappy: bez(0.2, 0.9, 0.25, 1),     // proposed Motion.snappyCurve
    slide: bez(0.25, 1, 0.5, 1),        // proposed Motion.slideCurve
    hide: bez(0.14, 0, 0.53, 1),        // proposed Motion.hideCurve
    drawer: bez(0.32, 0.72, 0, 1),      // proposed Motion.drawerCurve
    leave: bez(0, 0, 0.58, 1),          // proposed Motion.leaveCurve
    outCubic: bez(0.215, 0.61, 0.355, 1),
    peekClose: bez(0.25, 0.25, 0.5, 1), // Arc's near-linear way back (Cra PeekLayout.Curve.close)
    sine: (u) => 0.5 - 0.5 * Math.cos(Math.PI * Math.max(0, Math.min(1, u))),
  };

  const springs = {
    press: spring(0.12, 1.0),      // Motion.springPress
    release: spring(0.28, 0.55),   // Motion.springRelease
    pop: spring(0.32, 0.7),        // Motion.springPop
    reveal: spring(0.2, 0.8),      // Motion.springReveal
    space: spring(0.23, 1.0),      // Motion.springSpace (critically damped)
  };

  const params = new URLSearchParams(location.search);
  const reduced = params.get("reduced") === "1";

  // Progress of a tween that starts at t0 and lasts dur ms.
  function p(t, t0, dur, curve) {
    if (dur <= 0) return t >= t0 ? 1 : 0;
    return (curve || ease.linear)(Math.max(0, Math.min(1, (t - t0) / dur)));
  }
  // Progress of a spring started at t0 (ms).
  function sp(t, t0, sprFn) { return t <= t0 ? 0 : sprFn((t - t0) / 1000); }
  function lerp(a, b, u) { return a + (b - a) * u; }
  function clamp(v, a, b) { return Math.max(a, Math.min(b, v)); }
  // Piecewise "which step are we in" helper: steps = [[t0, value], ...] sorted.
  function step(t, steps) { let v = steps[0][1]; for (const [t0, val] of steps) if (t >= t0) v = val; return v; }

  window.RM = { bez, spring, ease, springs, p, sp, lerp, clamp, step, reduced };
})();
