#pragma once

#include <QString>
#include <QStringList>

class QQuickWindow;

namespace Ravel::MotionHarness {

// RAV-53 §5.2 / §5.3: deterministic motion clips and the 2 ms GUI-thread budget.
//
// Both run inside the real shell (offscreen, sandboxed like the --verify-* modes) and drive it
// through the same objects the other verify modes use. They need the basic render loop
// (QSG_RENDER_LOOP=basic, set by main() before the application starts) so animations tick on
// the harness's clock.

// Scenarios --record-motion accepts.
QStringList scenarioNames();

// --record-motion <scenario> --out <dir>: steps the animation clock exactly 1000/120 ms per frame,
// writes <dir>/frames/NNNNN.png and <dir>/trace.json, runs the curve checks, and encodes
// <dir>/<scenario>.mp4, -slow.mp4 and .gif when ffmpeg is on PATH. Returns the exit code.
int recordMotion(QQuickWindow* window, QString const& scenario, QString const& outDir);

// --verify-motion: motion tokens and Bounce sets, live switching, Reduced/Off/System behaviour,
// curve checks at every Bounce level, then every scenario 5 times on the real clock (default
// session and a 200-tab Space): fails if p95 > 2.0 ms or any frame > 4.0 ms. Returns the exit code.
int verifyMotion(QQuickWindow* window);

}
