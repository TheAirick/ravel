#include "RavelWebViewItem.h"

#include "CrashDiagnostics.h"
#include "CrashLogStore.h"
#include "RavelPageView.h"
#include "StringUtils.h"
#include "WaylandGpu.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QPointer>
#include <QQuickWindow>
#include <QTimer>

#include <algorithm>
#include <csignal>
#include <iostream>

namespace Ravel {

// Pages in trouble: crashes, pages that stop answering, and getting them back.

void RavelWebViewItem::handleWebContentCrashed(QString const& crashReasonName)
{
    // RAV-471: Advance navigationGeneration immediately on crash so any queued post-adoption
    // external-app delivery or staged promotion for the dead renderer is invalidated before
    // any permission lookup or automatic approval.
    ++m_navigationGeneration;
    cancelPageInteractions();
    m_titleTimer.stop();
    releaseSettledLinkNavigationsSoon();
    clearPopupGestures();
    m_pageClicks.clear();
    releaseCrashDiagnostics();
    m_lastCrashedPid = m_webContentPid;
    m_lastCrashTimestampMs = CrashDiagnostics::nowMonotonicMs();
    if (m_lastCrashedPid > 0) {
        CrashDiagnostics::noteCrashedView(
            m_lastCrashedPid,
            m_lastCrashTimestampMs,
            m_privateSession);
        m_crashDiagnosticsRegistered = true;
        m_crashDiagnosticsRegisteredPrivate = m_privateSession;
    }
    m_lastCrashReason = crashReasonName;
    setStartupNavigationHeld(false);
    if (m_pageView)
        m_pageView->has_committed_document = false;
    m_closeBeforeUnloadInFlight = false;
    m_autoAcceptAgentNavigationBeforeUnload = false;
    m_agentNavBeforeUnloadTimer.stop();
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Crashed);
    cancelPendingJsEvaluations();
    cancelPendingBeforeUnload(false);
    m_autofillFocusProbeTimer.stop();
    clearPendingLateAutofillProbe();
    if (m_editableFieldFocused) {
        m_editableFieldFocused = false;
        emit editableFieldFocusedChanged();
    }
    clearSelectDropdown();
    resetHangProbe();
    updateWebContentPid();
    updateConnectionSecure();
    syncHangProbeTimer();
    if (m_crashed)
        refreshCrashDetails();
}

void RavelWebViewItem::syncCrashStateFromPageView(bool active)
{
    if (active && !m_crashed) {
        ++m_navigationGeneration;
        cancelPendingExternalAppPrompt(true);
    }
    if (active && m_reloadWhenCrashStateShows) {
        // Reload on a hung page ended its renderer: go straight to the fresh one, no crash card.
        m_reloadWhenCrashStateShows = false;
        setUnresponsive(false);
        QPointer<RavelWebViewItem> safeThis(this);
        QTimer::singleShot(0, this, [safeThis]() {
            if (safeThis)
                safeThis->reload();
        });
        return;
    }
    bool const nextForMemory = active && m_pageView && m_pageView->crash_overlay_is_for_memory_limit();
    QString const nextUrl = (active && m_pageView)
        ? qstring_from_ak_string(m_pageView->crash_overlay_failed_url())
        : QString();
    if (active)
        resetHangProbe();
    if (m_crashed == active && m_crashedForMemory == nextForMemory && m_crashedUrl == nextUrl)
        return;
    bool const wasCrashed = m_crashed;
    m_crashed = active;
    m_crashedForMemory = nextForMemory;
    m_crashedUrl = nextUrl;
    if (active) {
        if (m_lastCrashTimestampMs < 0)
            m_lastCrashTimestampMs = CrashDiagnostics::nowMonotonicMs();
        if (!m_crashDiagnosticsRegistered && m_lastCrashedPid > 0) {
            CrashDiagnostics::noteCrashedView(m_lastCrashedPid, m_lastCrashTimestampMs, m_privateSession);
            m_crashDiagnosticsRegistered = true;
            m_crashDiagnosticsRegisteredPrivate = m_privateSession;
        }
        if (nextForMemory)
            m_lastCrashReason = QStringLiteral("ExceededMemoryLimit");
        else if (m_lastCrashReason.isEmpty())
            m_lastCrashReason = QStringLiteral("ProcessCrash");
        QString const reportUrl = !nextUrl.isEmpty() ? nextUrl : m_url;
        bool const hideSite = m_privateSession || m_essentialTab;
        QStringList const engineLines = CrashDiagnostics::recentCrashLinesForPid(
            m_lastCrashedPid,
            m_lastCrashTimestampMs);
        if (wasCrashed && !m_lastCrashLogId.isEmpty()) {
            CrashLogStore::instance()->updateCrashDetails(
                m_lastCrashLogId,
                m_lastCrashReason,
                engineLines,
                hideSite);
        } else {
            m_lastCrashLogId = CrashLogStore::instance()->recordCrash(
                m_lastCrashReason,
                reportUrl,
                engineLines,
                hideSite,
                -1,
                m_workspaceId,
                m_essentialTab,
                m_privateSession);
        }
        m_crashDetails = CrashDiagnostics::formatCrashDetails(
            m_lastCrashReason,
            reportUrl,
            m_lastCrashedPid,
            m_lastCrashTimestampMs,
            m_privateSession);
        std::cerr << "ravel-shell: tab " << m_tabId << ": page "
                  << (nextForMemory ? "ended for its memory use" : "crashed")
                  << "; showing the crash card\n";
        // Refresh shortly after crash so any stderr lines still flushing from the dying
        // renderer are included in crashDetails even before the user clicks Copy.
        quint64 const serial = ++m_crashDetailsSerial;
        QPointer<RavelWebViewItem> safeThis(this);
        QTimer::singleShot(150, this, [safeThis, serial]() {
            if (safeThis && safeThis->m_crashDetailsSerial == serial && safeThis->m_crashed)
                safeThis->refreshCrashDetails();
        });
    } else {
        ++m_crashDetailsSerial;
        releaseCrashDiagnostics();
        m_crashDetails.clear();
        m_lastCrashReason.clear();
        m_lastCrashLogId.clear();
        m_lastCrashedPid = 0;
        m_lastCrashTimestampMs = -1;
    }
    emit crashStateChanged();
    updateConnectionSecure();
    syncHangProbeTimer();
}

void RavelWebViewItem::releaseCrashDiagnostics()
{
    if (m_crashDiagnosticsRegistered) {
        CrashDiagnostics::releaseCrashedView(
            m_lastCrashedPid,
            m_lastCrashTimestampMs,
            m_crashDiagnosticsRegisteredPrivate || m_privateSession);
        m_crashDiagnosticsRegistered = false;
        m_crashDiagnosticsRegisteredPrivate = false;
    } else if (m_privateSession && m_lastCrashedPid > 0) {
        CrashDiagnostics::releaseCrashedView(m_lastCrashedPid, m_lastCrashTimestampMs, true);
    }
}

void RavelWebViewItem::refreshCrashDetails()
{
    if (!m_crashed)
        return;
    QString const reason = m_lastCrashReason.isEmpty()
        ? (m_crashedForMemory ? QStringLiteral("ExceededMemoryLimit") : QStringLiteral("ProcessCrash"))
        : m_lastCrashReason;
    QString const reportUrl = !m_crashedUrl.isEmpty() ? m_crashedUrl : m_url;
    qint64 const refTs = m_lastCrashTimestampMs >= 0 ? m_lastCrashTimestampMs : CrashDiagnostics::nowMonotonicMs();
    if (!m_lastCrashLogId.isEmpty()) {
        bool const hideSite = m_privateSession || m_essentialTab;
        QStringList const engineLines = CrashDiagnostics::recentCrashLinesForPid(m_lastCrashedPid, refTs);
        CrashLogStore::instance()->updateCrashDetails(m_lastCrashLogId, reason, engineLines, hideSite);
    }
    QString const updated = CrashDiagnostics::formatCrashDetails(
        reason,
        reportUrl,
        m_lastCrashedPid,
        refTs,
        m_privateSession);
    // Keep already-captured engine lines on the live crash card even if the global
    // 30 s retention window has since expired while the card stayed open.
    bool const hadCapturedLines = !m_crashDetails.isEmpty()
        && !m_crashDetails.contains(QStringLiteral("Engine output: (none captured)"));
    bool const updatedEmpty = updated.contains(QStringLiteral("Engine output: (none captured)"));
    if (hadCapturedLines && updatedEmpty)
        return;
    if (updated != m_crashDetails) {
        m_crashDetails = updated;
        emit crashStateChanged();
    }
}

bool RavelWebViewItem::copyCrashDetails()
{
    if (!m_crashed)
        return false;
    refreshCrashDetails();
    if (m_crashDetails.isEmpty())
        return false;
    if (auto* clipboard = QGuiApplication::clipboard()) {
        clipboard->setText(m_crashDetails, QClipboard::Clipboard);
        return true;
    }
    return false;
}

void RavelWebViewItem::scheduleCrashRecoveryRepresent()
{
    // Upstream keeps its crash state (and so the card) until the recovering page presents a
    // frame. After a crash the reload runs in a new renderer that only displays the tab once its
    // document commits; a frame it painted just before that is dropped, and a page that never
    // repaints would keep the card up for good. Ask the compositor to present the page's current
    // frame again (a change to scales-frames-to-fit does that), a few times while the state
    // lasts. The first present after the reload clears it, as upstream intends.
    quint64 const serial = ++m_crashRepresentSerial;
    QPointer<RavelWebViewItem> safeThis(this);
    for (int const delayMs : { 100, 400, 1200, 3000 }) {
        QTimer::singleShot(delayMs, this, [safeThis, serial, delayMs]() {
            if (!safeThis || safeThis->m_crashRepresentSerial != serial || !safeThis->m_pageView
                || !safeThis->m_pageView->crash_overlay_active() || safeThis->m_isLoading)
                return;
            if (debug_graphics_enabled())
                std::cerr << "ravel-shell: tab " << safeThis->m_tabId << ": crash state still up " << delayMs
                          << " ms after the reload finished; asking for the current frame again\n";
            bool const scales = safeThis->m_pageView->scales_frames_to_fit();
            safeThis->m_pageView->set_scales_frames_to_fit(!scales);
            safeThis->m_pageView->set_scales_frames_to_fit(scales);
        });
    }
}

void RavelWebViewItem::clearCrashAndHangState()
{
    m_reloadWhenCrashStateShows = false;
    ++m_crashDetailsSerial;
    releaseCrashDiagnostics();
    if (m_privateSession && m_webContentPid > 1)
        CrashDiagnostics::purgeProcess(m_webContentPid);
    resetHangProbe();
    if (m_crashed || m_crashedForMemory || !m_crashedUrl.isEmpty() || !m_crashDetails.isEmpty() || !m_lastCrashLogId.isEmpty()) {
        m_crashed = false;
        m_crashedForMemory = false;
        m_crashedUrl.clear();
        m_crashDetails.clear();
        m_lastCrashLogId.clear();
        m_lastCrashReason.clear();
        m_lastCrashedPid = 0;
        m_lastCrashTimestampMs = -1;
        emit crashStateChanged();
    }
    updateConnectionSecure();
    syncHangProbeTimer();
}

bool RavelWebViewItem::shouldProbeForHang() const
{
    auto* win = window();
    // Only a page the user can see, in an exposed non-minimised window, with a live renderer
    // that isn't already known to be gone.
    return m_pageView && !m_crashed && !m_reloadWhenCrashStateShows && !m_deferredLoad
        && m_webContentPid > 1 && (isVisible() || m_pipHosted)
        && win && win->isVisible() && win->isExposed()
        && win->visibility() != QWindow::Minimized;
}

void RavelWebViewItem::scheduleNextHangProbe()
{
    if (!shouldProbeForHang()) {
        m_hangProbeTimer.stop();
        return;
    }

    qint64 const now = m_hangClock.elapsed();
    qint64 nextDueMs = -1;

    if (m_hangPingsOutstanding == 0) {
        if (m_hangLastReplyMs < 0) {
            // Confirm liveness quickly right after renderer start or becoming visible/exposed.
            nextDueMs = now + kHangInitialPingMs;
        } else {
            // Single-shot ping after kHangHealthyPingMs (5 s) of silence from the renderer.
            nextDueMs = m_hangLastReplyMs + kHangHealthyPingMs;
        }
    } else {
        if (m_hangPingsOutstanding < 4 && m_hangLastPingSentMs >= 0)
            nextDueMs = m_hangLastPingSentMs + kHangRetryPingMs;
        if (m_hangHeardSinceRendererStart && !m_unresponsive && m_hangUnansweredSinceMs >= 0) {
            // Count the 15 s threshold from the first unanswered ping so a 5 s silent interval
            // never shows the notice early.
            qint64 thresholdDueMs = m_hangUnansweredSinceMs + kHangThresholdMs;
            if (m_hangWaitUntilMs >= 0)
                thresholdDueMs = std::max(thresholdDueMs, m_hangWaitUntilMs);
            nextDueMs = (nextDueMs < 0) ? thresholdDueMs : std::min(nextDueMs, thresholdDueMs);
        }
    }

    if (nextDueMs < 0) {
        // All retries sent and either already showing the notice (waiting for Wait/Reload or
        // renderer recovery) or the renderer has never answered yet (slow first load).
        m_hangProbeTimer.stop();
        return;
    }

    int const delayMs = static_cast<int>(std::max<qint64>(0, nextDueMs - now));
    m_hangProbeTimer.start(delayMs);
}

void RavelWebViewItem::noteHangRendererMessage()
{
    // Only a renderer that has already answered a console probe (proving a document exists)
    // and is not awaiting its initial post-show confirmation ping counts general renderer IPC
    // messages as proof of life.
    if (!m_hangHeardSinceRendererStart || m_hangLastReplyMs < 0)
        return;
    m_hangPingsOutstanding = 0;
    m_hangUnansweredSinceMs = -1;
    m_hangLastPingSentMs = -1;
    m_hangLastReplyMs = m_hangClock.elapsed();
    m_hangWaitUntilMs = -1;
    setUnresponsive(false);
    if (shouldProbeForHang())
        scheduleNextHangProbe();
}

void RavelWebViewItem::syncHangProbeTimer()
{
    if (!shouldProbeForHang()) {
        m_hangProbeTimer.stop();
        bool const rendererGone = !m_pageView || m_webContentPid <= 1 || m_deferredLoad;
        if (m_hangPingsOutstanding > 0 || m_hangUnansweredSinceMs >= 0 || m_hangLastReplyMs >= 0
            || m_hangWaitUntilMs >= 0 || m_unresponsive || rendererGone) {
            resetHangProbe(/*rendererChanged=*/rendererGone);
        }
        return;
    }
    scheduleNextHangProbe();
}

void RavelWebViewItem::resetHangProbe(bool rendererChanged)
{
    // A page that has answered once since its renderer started can hang later, even while hidden.
    // Only a new renderer (crash, cross-site process change, unload) forgets that it answered.
    m_hangProbeTimer.stop();
    if (rendererChanged)
        m_hangHeardSinceRendererStart = false;
    m_hangPingsOutstanding = 0;
    m_hangUnansweredSinceMs = -1;
    m_hangLastPingSentMs = -1;
    m_hangLastReplyMs = -1;
    m_hangWaitUntilMs = -1;
    setUnresponsive(false);
}

void RavelWebViewItem::setUnresponsive(bool unresponsive)
{
    if (m_unresponsive == unresponsive)
        return;
    m_unresponsive = unresponsive;
    if (unresponsive)
        std::cerr << "ravel-shell: tab " << m_tabId << ": page is not responding; showing the notice\n";
    emit unresponsiveChanged();
}

void RavelWebViewItem::hangProbeTick()
{
    if (!shouldProbeForHang()) {
        syncHangProbeTimer();
        return;
    }
    qint64 const now = m_hangClock.elapsed();
    // Not responding: an unanswered probe has waited kHangThresholdMs (15 s) with no reply from
    // the page. A healthy page answers in milliseconds, so only a page whose event loop is
    // blocked gets here. A page that has never answered since its renderer started (a slow or
    // failing first load has no document to answer yet) is never "not responding".
    if (m_hangPingsOutstanding > 0 && m_hangHeardSinceRendererStart && m_hangUnansweredSinceMs >= 0
        && now - m_hangUnansweredSinceMs >= kHangThresholdMs
        && (m_hangWaitUntilMs < 0 || now >= m_hangWaitUntilMs))
        setUnresponsive(true);
    // A visible exposed page is asked after kHangHealthyPingMs (5 s) of silence; while a
    // question is unanswered, ask again every kHangRetryPingMs (a probe lost in a navigation must
    // not look like a hang), at most 4 at a time.
    bool const due = (m_hangPingsOutstanding == 0)
        ? (m_hangLastReplyMs < 0 || now - m_hangLastReplyMs >= kHangHealthyPingMs)
        : (m_hangPingsOutstanding < 4 && now - m_hangLastPingSentMs >= kHangRetryPingMs);
    if (due) {
        auto script = AK::String::formatted("\"\\u001eRAVEL_PING:{}\"", m_nextHangPingId++);
        if (!script.is_error()) {
            m_pageView->run_script(script.release_value());
            ++m_hangPingsOutstanding;
            m_hangLastPingSentMs = now;
            if (m_hangUnansweredSinceMs < 0)
                m_hangUnansweredSinceMs = now;
        }
    }
    scheduleNextHangProbe();
}

void RavelWebViewItem::setOpenRefused(bool refused)
{
    if (m_openRefused == refused)
        return;
    m_openRefused = refused;
    emit openRefusedChanged();
}

void RavelWebViewItem::reloadAfterProblem()
{
    clearPeekLoadStartSwallow();
    if (!m_pageView)
        return;
    if (m_openRefused) {
        QString const target = m_url;
        emit refusedPageWanted();
        loadUrlFromPerson(target);
        return;
    }
    if (m_unresponsive && !m_crashed) {
        // The stuck renderer can't run a reload: end it (upstream replaces it like after a crash),
        // then reload the page in the new one.
        pid_t const pid = m_pageView->web_content_pid();
        if (pid > 1) {
            m_reloadWhenCrashStateShows = true;
            std::cerr << "ravel-shell: tab " << m_tabId << ": ending the page's stuck renderer (pid " << pid << ") to reload it\n";
            if (::kill(pid, SIGKILL) == 0) {
                // If no crash state follows (the renderer didn't come back), don't leave hang
                // probing off and a later real crash reloading silently: give up after 5 s.
                quint64 const serial = ++m_reloadKillSerial;
                QPointer<RavelWebViewItem> safeThis(this);
                QTimer::singleShot(5000, this, [safeThis, serial]() {
                    if (!safeThis || safeThis->m_reloadKillSerial != serial || !safeThis->m_reloadWhenCrashStateShows)
                        return;
                    safeThis->m_reloadWhenCrashStateShows = false;
                    safeThis->syncHangProbeTimer();
                    safeThis->reload();
                });
                return;
            }
            m_reloadWhenCrashStateShows = false;
        }
    }
    reload();
}

void RavelWebViewItem::setCrashStateForTesting(bool crashed, bool forMemory)
{
    m_crashed = crashed;
    m_crashedForMemory = crashed && forMemory;
    if (crashed) {
        m_lastCrashReason = forMemory ? QStringLiteral("ExceededMemoryLimit") : QStringLiteral("ProcessCrash");
        if (m_lastCrashTimestampMs < 0)
            m_lastCrashTimestampMs = CrashDiagnostics::nowMonotonicMs();
        QString const reportUrl = !m_crashedUrl.isEmpty() ? m_crashedUrl : m_url;
        m_crashDetails = CrashDiagnostics::formatCrashDetails(
            m_lastCrashReason,
            reportUrl,
            m_lastCrashedPid,
            m_lastCrashTimestampMs,
            m_privateSession);
    } else {
        m_crashDetails.clear();
        m_lastCrashReason.clear();
        m_lastCrashedPid = 0;
        m_lastCrashTimestampMs = -1;
    }
    emit crashStateChanged();
    updateConnectionSecure();
}

void RavelWebViewItem::waitForUnresponsivePage()
{
    if (!m_unresponsive)
        return;
    // Hide the notice and give the page twice as long again before asking.
    m_hangWaitUntilMs = m_hangClock.elapsed() + 2 * kHangThresholdMs;
    setUnresponsive(false);
    syncHangProbeTimer();
}

} // namespace Ravel
