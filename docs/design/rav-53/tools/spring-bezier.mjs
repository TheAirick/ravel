#!/usr/bin/env node
// RAV-53: turn a spring (response in seconds, damping ratio) into a Qt Quick
// `Easing.BezierSpline` list, so a spring can run on an Animator (render
// thread) with an exact shape instead of QML's GUI-thread SpringAnimation.
//
// Usage: node spring-bezier.mjs <response> <dampingRatio> [segments=8] [epsilon=0.002]
// Prints the settle duration in ms and the bezierCurve list for Motion.qml.
//
// Method: sample the analytic step response x(t) (from rest, 0 -> 1) at
// segment ends spaced denser near the start, and write each piece as the
// cubic Hermite curve through its two ends and their slopes. With the
// control points' x at thirds, x(s) is linear in s, so y(x) is exactly that
// Hermite piece. Qt accepts y outside [0, 1] (overshoot).

export function spring(response, zeta) {
  const w0 = (2 * Math.PI) / response;
  if (zeta >= 1) {
    const x = (t) => 1 - Math.exp(-w0 * t) * (1 + w0 * t);
    const v = (t) => w0 * w0 * t * Math.exp(-w0 * t);
    return { x, v, settle: (eps) => { let t = 0; while (Math.abs(1 - x(t)) > eps || Math.abs(v(t)) > eps * w0) t += 0.0005; return t; } };
  }
  const k = zeta * w0, wd = w0 * Math.sqrt(1 - zeta * zeta);
  const x = (t) => 1 - Math.exp(-k * t) * (Math.cos(wd * t) + (k / wd) * Math.sin(wd * t));
  const v = (t) => Math.exp(-k * t) * (w0 * w0 / wd) * Math.sin(wd * t);
  const A = Math.sqrt(1 + (k / wd) ** 2);
  return { x, v, settle: (eps) => Math.log(A / eps) / k };
}

export function toBezier(response, zeta, segments = 8, eps = 0.002) {
  const s = spring(response, zeta);
  const D = s.settle(eps);
  // Segment ends at u = (i/n)^1.6: short pieces where the curve bends fastest.
  const us = Array.from({ length: segments + 1 }, (_, i) => Math.pow(i / segments, 1.6));
  const pts = [];
  let maxErr = 0;
  for (let i = 0; i < segments; i++) {
    const u0 = us[i], u1 = us[i + 1], h = u1 - u0;
    const y0 = s.x(u0 * D), y1 = i === segments - 1 ? 1 : s.x(u1 * D);
    const m0 = s.v(u0 * D) * D, m1 = i === segments - 1 ? 0 : s.v(u1 * D) * D;
    const c1 = [u0 + h / 3, y0 + (m0 * h) / 3], c2 = [u1 - h / 3, y1 - (m1 * h) / 3];
    pts.push(c1, c2, [u1, y1]);
    for (let j = 1; j < 20; j++) {
      const q = j / 20, a = 1 - q;
      const y = a * a * a * y0 + 3 * a * a * q * c1[1] + 3 * a * q * q * c2[1] + q * q * q * y1;
      maxErr = Math.max(maxErr, Math.abs(y - s.x((u0 + h * q) * D)));
    }
  }
  return { durationMs: Math.round(D * 1000), curve: pts.flat().map((n) => +n.toFixed(4)), maxErr };
}

if (import.meta.url === `file://${process.argv[1]}`) {
  const [r, z, n, e] = process.argv.slice(2).map(Number);
  if (!r || !z) { console.error("usage: spring-bezier.mjs <response> <dampingRatio> [segments] [epsilon]"); process.exit(2); }
  const out = toBezier(r, z, n || 8, e || 0.002);
  console.log(`// spring(response ${r}, damping ${z}): settles in ${out.durationMs} ms, max error ${(out.maxErr * 100).toFixed(2)} % of travel`);
  console.log(`[${out.curve.join(", ")}]`);
}
