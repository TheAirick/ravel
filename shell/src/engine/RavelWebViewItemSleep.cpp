#include "RavelWebViewItem.h"

#include "RavelPageView.h"
#include "lifecycle/DiscardBridge.h"

#include <LibWebCommon/HTML/POSTResource.h>
#include <LibWebView/Application.h>
#include <LibWebView/CanonicalSessionHistoryEntry.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/Process.h>
#include <LibWebView/ProcessManager.h>
#include <LibWebView/WebContentPage.h>

#include <QCoreApplication>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <iostream>

namespace Ravel {

// Which processes a page runs in, and unloading a sleeping tab so it can come back as it was.

void RavelWebViewItem::updateWebContentPid()
{
    qint64 nextPid = 0;
    if (m_pageView) {
        pid_t const raw = m_pageView->web_content_pid();
        if (raw > 1)
            nextPid = static_cast<qint64>(raw);
    }
    if (m_webContentPid != nextPid) {
        m_webContentPid = nextPid;
        emit webContentPidChanged();
        syncHangProbeTimer();
    }
    refreshHostingPids();
}

bool RavelWebViewItem::refreshHostingPids()
{
    QList<qint64> next = collectHostingPids();
    if (next == m_hostingPids)
        return false;
    m_hostingPids = std::move(next);
    emit processSetChanged();
    return true;
}

QList<qint64> RavelWebViewItem::collectHostingPids() const
{
    QList<qint64> next;
    if (m_pageView && m_pageView->has_traversable()) {
        QSet<u64> renderers;
        m_pageView->traversable().for_each_hosting_page([&](WebView::WebContentPage& page) {
            pid_t const pid = page.client().pid();
            renderers.insert(page.client().child_id());
            if (pid > 1 && !next.contains(static_cast<qint64>(pid)))
                next.append(static_cast<qint64>(pid));
        });
        // RAV-48 soak: a renderer's media decoding process (80-100 MB) belongs to the renderer's
        // tabs too, so it sleeps and is counted with them (it shares the renderer's cgroup scope:
        // CgroupFreezer::adoptHelperProcess).
        if (WebView::Application::is_initialized()) {
            WebView::Application::process_manager().for_each_process([&](WebView::Process& process) {
                if ((process.type() != WebView::ProcessType::MediaServer && process.type() != WebView::ProcessType::VideoDecoderServer) || process.pid() <= 1)
                    return;
                auto const owner = process.owner_child_id();
                if (owner.has_value() && renderers.contains(*owner) && !next.contains(static_cast<qint64>(process.pid())))
                    next.append(static_cast<qint64>(process.pid()));
            });
        }
        std::sort(next.begin(), next.end());
    }
    if (next.isEmpty() && m_webContentPid > 1)
        next.append(m_webContentPid);
    return next;
}

bool RavelWebViewItem::showsPostResult() const
{
    if (!m_pageView || !m_pageView->has_traversable())
        return false;
    auto const& entry = m_pageView->traversable().active_session_history_entry();
    return entry && entry->document_state->resource.has<Web::HTML::POSTResource>();
}

quint32 RavelWebViewItem::discardBlockers(DiscardReason reason) const
{
    if (!m_pageView || !m_pageView->has_traversable())
        return DiscardBlocker::NotATab;
    return m_pageView->discard_bridge().blockers(reason)
        | DiscardBlocker::ravelSide(m_filesSelected, showsPostResult(), reason);
}

bool RavelWebViewItem::discardingEndsAProcess() const
{
    if (!m_pageView || !m_pageView->has_traversable())
        return false;
    return m_pageView->discard_bridge().discardingEndsAProcess();
}

void RavelWebViewItem::captureDiscardSnapshot(std::function<void(DiscardSnapshot)> callback, int timeoutMs)
{
    if (!callback)
        return;
    if (!m_pageView || m_privateSession || m_url.isEmpty()) {
        DiscardSnapshot empty;
        empty.url = m_url;
        callback(std::move(empty));
        return;
    }

    auto completed = std::make_shared<bool>(false);
    auto cb = std::make_shared<std::function<void(DiscardSnapshot)>>(std::move(callback));
    QString const capturedUrl = m_url;
    int const clampedTimeout = std::clamp(timeoutMs, 20, 1000);

    QTimer::singleShot(clampedTimeout, this, [completed, cb, capturedUrl, clampedTimeout]() {
        if (*completed)
            return;
        *completed = true;
        std::cerr << "ravel-shell: smart resume: the page didn't answer within " << clampedTimeout << " ms\n";
        DiscardSnapshot fallback;
        fallback.url = capturedUrl;
        fallback.captureTimedOut = true;
        (*cb)(std::move(fallback));
    });

    evaluateJavaScriptIsolated(DiscardSnapshot::buildCaptureScript(), [completed, cb, capturedUrl](QString const& result) {
        if (*completed)
            return;
        *completed = true;
        (*cb)(DiscardSnapshot::fromCapturedJson(result, capturedUrl));
    });
}

void RavelWebViewItem::applyDiscardMediaGuard(DiscardSnapshot const& snapshot, bool allowAutoResumePlaying)
{
    if (!m_pageView || !snapshot.valid)
        return;
    QString const script = DiscardSnapshot::buildEarlyMediaGuardScript(snapshot, allowAutoResumePlaying);
    if (!script.isEmpty())
        runJavaScript(script);
}

void RavelWebViewItem::applyDiscardSnapshot(DiscardSnapshot const& snapshot, bool allowAutoResumePlaying)
{
    if (!m_pageView || !snapshot.valid)
        return;
    runJavaScript(DiscardSnapshot::buildRestoreScript(snapshot, m_userInteractedSinceLoadStart, allowAutoResumePlaying));
}

void RavelWebViewItem::beginDiscard(
    DiscardReason reason,
    std::function<void(DiscardPreparation preparation, DiscardSnapshot snapshot)> callback,
    int timeoutMs)
{
    if (!callback)
        return;
    if (m_discardPhase != DiscardPhase::Idle) {
        // One request at a time; the earlier one ends as declined.
        declineDiscard();
    }
    m_discardCallback = std::move(callback);
    quint64 const generation = ++m_discardGeneration;
    QPointer<RavelWebViewItem> safeThis(this);

    bool const isBlankUrl = m_url.isEmpty()
        || m_url.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) == 0
        || m_url.compare(QStringLiteral("about:srcdoc"), Qt::CaseInsensitive) == 0;
    bool const hasPage = m_pageView && m_pageView->has_traversable() && !isBlankUrl;
    if (!hasPage) {
        // Nothing the user would miss: the tab unloads as it is, without asking upstream.
        m_discardPhase = DiscardPhase::Capturing;
        DiscardSnapshot nothing;
        nothing.url = m_url;
        finishDiscardRequest(DiscardPreparation::NothingToSave, std::move(nothing));
        return;
    }

    auto& bridge = m_pageView->discard_bridge();
    bridge.setOnReadyToDiscard([safeThis, generation]() {
        if (safeThis && safeThis->m_discardGeneration == generation)
            safeThis->handleUpstreamReadyToDiscard();
    });
    m_discardPhase = DiscardPhase::WaitingForUpstream;
    // Upstream may answer synchronously (no page to wait for), which moves the phase on.
    if (!bridge.requestDiscard(reason) && m_discardPhase == DiscardPhase::WaitingForUpstream) {
        m_discardPhase = DiscardPhase::Capturing;
        captureDiscardSnapshot([safeThis, generation](DiscardSnapshot snap) {
            if (safeThis && safeThis->m_discardGeneration == generation)
                safeThis->finishDiscardRequest(DiscardPreparation::NotReady, std::move(snap));
        });
        return;
    }

    // Upstream only asks while the tab stays hidden; a tab the user comes back to is never asked
    // about, so Ravel gives up after timeoutMs and keeps it.
    QTimer::singleShot(std::clamp(timeoutMs, 100, 10000), this, [safeThis, generation]() {
        if (!safeThis || safeThis->m_discardGeneration != generation
            || safeThis->m_discardPhase != DiscardPhase::WaitingForUpstream) {
            return;
        }
        if (safeThis->m_pageView)
            safeThis->m_pageView->discard_bridge().declineDiscard();
        safeThis->m_discardPhase = DiscardPhase::Capturing;
        safeThis->captureDiscardSnapshot([safeThis, generation](DiscardSnapshot snap) {
            if (safeThis && safeThis->m_discardGeneration == generation)
                safeThis->finishDiscardRequest(DiscardPreparation::NotReady, std::move(snap));
        }, kDiscardCaptureTimeoutMs);
    });
}

void RavelWebViewItem::handleUpstreamReadyToDiscard()
{
    if (m_discardPhase != DiscardPhase::WaitingForUpstream)
        return;
    m_discardPhase = DiscardPhase::Capturing;
    quint64 const generation = m_discardGeneration;
    QPointer<RavelWebViewItem> safeThis(this);
    // Called from inside upstream's did_request_discard(): the capture script (and the caller's
    // decision, which may drop this view) run on later event-loop turns.
    captureDiscardSnapshot([safeThis, generation](DiscardSnapshot snap) {
        if (safeThis && safeThis->m_discardGeneration == generation) {
            DiscardPreparation const preparation = snap.captureTimedOut ? DiscardPreparation::CaptureTimedOut : DiscardPreparation::Ready;
            safeThis->finishDiscardRequest(preparation, std::move(snap));
        }
    }, kDiscardCaptureTimeoutMs);
}

void RavelWebViewItem::finishDiscardRequest(DiscardPreparation preparation, DiscardSnapshot snapshot)
{
    if (m_discardPhase != DiscardPhase::Capturing)
        return;
    bool const upstreamSaidGo = preparation == DiscardPreparation::Ready || preparation == DiscardPreparation::CaptureTimedOut;
    bool const stillPending = upstreamSaidGo && m_pageView && m_pageView->discard_bridge().requestPending();
    // Upstream's go-ahead lapsed meanwhile (the tab was shown): it counts as never given.
    if (upstreamSaidGo && !stillPending)
        preparation = DiscardPreparation::NotReady;
    m_discardPhase = stillPending ? DiscardPhase::AwaitingDecision : DiscardPhase::Idle;
    auto callback = std::move(m_discardCallback);
    m_discardCallback = nullptr;
    if (!callback)
        return;
    // Never let the caller tear this view down from inside a LibWebView callback.
    QTimer::singleShot(0, QCoreApplication::instance(), [callback = std::move(callback), preparation, snapshot = std::move(snapshot)]() mutable {
        callback(preparation, std::move(snapshot));
    });
}

bool RavelWebViewItem::keepDiscardState(DiscardSnapshot& snapshot)
{
    if (m_discardPhase != DiscardPhase::AwaitingDecision || !m_pageView) {
        m_discardPhase = DiscardPhase::Idle;
        return false;
    }
    m_discardPhase = DiscardPhase::Idle;
    bool const refuse = std::exchange(m_refuseNextKeepStateForTesting, false);
    // A POST result is reloaded by URL, never from its history entry (which could send the form again).
    return m_pageView->discard_bridge().keepState(snapshot, /*keepHistory=*/!showsPostResult(), refuse);
}

void RavelWebViewItem::declineDiscard()
{
    ++m_discardGeneration;
    m_discardPhase = DiscardPhase::Idle;
    m_discardCallback = nullptr;
    if (m_pageView)
        m_pageView->discard_bridge().declineDiscard();
}

void RavelWebViewItem::setPendingDiscardRestore(std::shared_ptr<KeptDiscardState> kept, QString const& pageUrl, QString const& resumeUrl)
{
    m_pendingRestore = std::move(kept);
    m_pendingRestorePageUrl = m_pendingRestore ? pageUrl : QString();
    m_pendingRestoreResumeUrl = m_pendingRestore ? resumeUrl : QString();
}

} // namespace Ravel
