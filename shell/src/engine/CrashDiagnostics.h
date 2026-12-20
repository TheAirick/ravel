#pragma once

#include <QString>
#include <QStringList>

namespace Ravel::CrashDiagnostics {

// RAV-144: Lightweight in-memory stderr tee for renderer crash diagnostics.
// Forwards every byte written to fd 2 straight through to the original stderr
// while keeping a bounded ring buffer of crash/abort/panic lines (never JS
// console logs, never written to disk) so "Copy details" on the crash card
// includes the exact engine VERIFY / Rust panic / backtrace when one occurred.
void installStderrCapture();

// Records build metadata once from main() so CrashDiagnostics stays decoupled
// from BuildInfo in test targets that link RavelWebViewItem standalone.
void setBuildInfo(QString const& ravelVersionLine, QString const& engineDate, QString const& engineRev);

// Monotonic millisecond clock used to correlate crashes with recent stderr lines.
qint64 nowMonotonicMs();

// Strips userinfo, query parameters, and fragments from a URL before placing it
// into copied crash details so tokens or session parameters are never copied.
QString sanitizeUrlForReport(QString const& rawUrl);

// Feeds one stderr line into the in-memory diagnostic ring buffer.
// Exposed for deterministic unit testing; installStderrCapture() calls this from
// its reader thread.
void recordStderrLine(QString const& rawLine, qint64 monotonicMs = -1);

// Returns recent crash-diagnostic lines near `crashTimestampMs` that match
// `rendererPid` (or carry no process PID), excluding lines explicitly tagged
// with a different renderer PID.
QStringList recentCrashLinesForPid(qint64 rendererPid, qint64 crashTimestampMs, int windowMs = 15000);

// Formats a plain-text, ready-to-paste diagnostic block for the crash card's
// "Copy details" button.
QString formatCrashDetails(
    QString const& reason,
    QString const& failedUrl,
    qint64 rendererPid,
    qint64 crashTimestampMs,
    bool sandboxedSession = false);

// Clears the in-memory ring buffer (tests only).
void resetForTesting();

} // namespace Ravel::CrashDiagnostics
