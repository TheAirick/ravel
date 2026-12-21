#pragma once

#include <QString>
#include <QStringList>

namespace Ravel::CrashDiagnostics {

// RAV-144: Lightweight in-memory stderr tee for renderer crash diagnostics.
// Forwards every byte written to fd 2 straight through to the original stderr
// (including draining the pipe in an async-signal-safe handler if the shell
// itself aborts/crashes), while keeping a bounded, per-process, expiring ring
// buffer of crash/abort/panic lines (never JS console logs, never LibWebView
// cross-tab "Last page loaded" banners, never written to disk).
void installStderrCapture();

// Snapshot of build metadata recorded via setBuildInfo().
struct BuildSnapshot {
    QString ravelVersion;
    QString ravelBuildRev;
    QString engineDate;
    QString engineRev;
};

// Records build metadata once from main() so CrashDiagnostics stays decoupled
// from BuildInfo in test targets that link RavelWebViewItem standalone.
void setBuildInfo(
    QString const& ravelVersionLine,
    QString const& ravelBuildRev,
    QString const& engineDate,
    QString const& engineRev);

// Returns the currently recorded build metadata snapshot.
BuildSnapshot currentBuildSnapshot();

// Monotonic millisecond clock used to correlate crashes with recent stderr lines.
qint64 nowMonotonicMs();

// Reduces a URL to its origin (scheme://host[:port]) so paths, conversation IDs,
// queries, fragments, userinfo, and local file paths are never copied.
QString sanitizeUrlForReport(QString const& rawUrl);

// Replaces every URL in a diagnostic line with its origin only.
QString sanitizeUrlsInLine(QString const& line);

// Replaces every URL in a diagnostic line with "[private]" so private/Essential
// crash records never leak a site origin through engine error text.
QString redactUrlsInLine(QString const& line);

// Feeds one stderr line into the in-memory diagnostic store.
// Exposed for deterministic unit testing; installStderrCapture() calls this from
// its reader thread.
void recordStderrLine(QString const& rawLine, qint64 monotonicMs = -1);

// Associates a crashed view with `rendererPid` and claims any recent untagged
// engine abort/VERIFY lines from around `crashTimestampMs` into that PID's bucket
// so they cannot bleed into another tab's crash copy.
void noteCrashedView(qint64 rendererPid, qint64 crashTimestampMs, bool sandboxedSession);

// Releases a crashed view's reference to `rendererPid`. When the last view for
// that PID recovers or closes, its per-PID lines are purged immediately. For
// Sandboxed/private views, any untagged lines in its crash window are also purged.
void releaseCrashedView(qint64 rendererPid, qint64 crashTimestampMs, bool sandboxedSession);

// Purges any lines tagged with `rendererPid` (e.g., when a Sandboxed tab closes
// even if it did not crash).
void purgeProcess(qint64 rendererPid);

// Expires stored entries older than the retention window (30 s).
void expireOldEntries(qint64 nowMs = -1);

// Returns recent crash-diagnostic lines for `rendererPid` near `crashTimestampMs`.
// Pass `rendererPid == 0` to inspect currently unclaimed untagged lines (tests).
QStringList recentCrashLinesForPid(qint64 rendererPid, qint64 crashTimestampMs, int windowMs = 15000);

// Formats a plain-text, ready-to-paste diagnostic block for the crash card's
// "Copy details" button.
QString formatCrashDetails(
    QString const& reason,
    QString const& failedUrl,
    qint64 rendererPid,
    qint64 crashTimestampMs,
    bool sandboxedSession = false);

// Clears all in-memory diagnostic state (tests only).
void resetForTesting();

} // namespace Ravel::CrashDiagnostics
