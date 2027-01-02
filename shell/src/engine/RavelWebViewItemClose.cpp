#include "RavelWebViewItem.h"

#include "RavelPageView.h"
#include "RavelWebApplication.h"
#include "RavelWebViewItemInternal.h"
#include "vim/VimHintController.h"

#include <LibWebCommon/Page/ViewportIsFullscreen.h>
#include <LibWebView/Application.h>
#include <LibWebView/ViewImplementation.h>

#include <QCoreApplication>
#include <QPointer>
#include <QTimer>

#include <memory>
#include <unordered_map>

namespace Ravel {

// Ending a page: unloading it, closing it cleanly, and the "leave this page?" question.

using namespace RavelWebViewItemInternal;

namespace {

struct DetachedClosingView {
    OwnPtr<RavelPageView> view;
    QPointer<QTimer> timer;
    bool destroying { false };
};

quint64 s_nextDetachedClosingId = 0;

std::unordered_map<quint64, std::unique_ptr<DetachedClosingView>>& detachedClosingViews()
{
    static std::unordered_map<quint64, std::unique_ptr<DetachedClosingView>> s_views;
    return s_views;
}

void releaseDetachedClosingEntry(std::unique_ptr<DetachedClosingView> entry)
{
    if (!entry)
        return;
    if (entry->timer) {
        entry->timer->stop();
        entry->timer->deleteLater();
        entry->timer.clear();
    }
    if (entry->view) {
        entry->view->on_close = nullptr;
        entry->view->on_web_content_crashed = nullptr;
        entry->view->on_request_before_unload = nullptr;
        entry->view.clear();
    }
}

void destroyDetachedClosingViewNow(quint64 id)
{
    auto node = detachedClosingViews().extract(id);
    if (node.empty())
        return;
    releaseDetachedClosingEntry(std::move(node.mapped()));
}

void scheduleDestroyDetachedClosingView(quint64 id)
{
    auto& map = detachedClosingViews();
    auto it = map.find(id);
    if (it == map.end() || !it->second || it->second->destroying)
        return;
    auto& entry = *it->second;
    entry.destroying = true;
    if (entry.timer)
        entry.timer->stop();
    if (entry.view) {
        entry.view->on_close = nullptr;
        entry.view->on_web_content_crashed = nullptr;
        entry.view->on_request_before_unload = nullptr;
    }
    QCoreApplication* app = QCoreApplication::instance();
    if (!app) {
        destroyDetachedClosingViewNow(id);
        return;
    }
    QTimer::singleShot(0, app, [id]() {
        destroyDetachedClosingViewNow(id);
    });
}

void enqueueDetachedCleanClose(OwnPtr<RavelPageView> view, int timeoutMs)
{
    if (!view)
        return;
    clearAllPageViewCallbacks(*view);
    view->detach_owner();

    QCoreApplication* app = QCoreApplication::instance();
    if (!app || !view->has_traversable()) {
        view.clear();
        return;
    }

    quint64 const id = ++s_nextDetachedClosingId;
    auto entry = std::make_unique<DetachedClosingView>();
    entry->view = move(view);

    auto* timer = new QTimer(app);
    timer->setSingleShot(true);
    QObject::connect(timer, &QTimer::timeout, app, [id]() {
        destroyDetachedClosingViewNow(id);
    });
    entry->timer = timer;

    RavelPageView* rawView = entry->view.ptr();
    rawView->on_request_before_unload = [](String const&, Function<void(bool)> on_complete) {
        if (on_complete)
            on_complete(true);
    };
    rawView->on_close = [id]() {
        scheduleDestroyDetachedClosingView(id);
    };
    rawView->on_web_content_crashed = [id](WebView::ViewImplementation::WebContentCrashReason) {
        scheduleDestroyDetachedClosingView(id);
    };

    detachedClosingViews().emplace(id, std::move(entry));
    timer->start((timeoutMs > 0) ? timeoutMs : 3000);

    if (rawView->has_traversable()) {
        auto closeFn = rawView->prepare_for_close_without_prompting();
        if (closeFn)
            closeFn();
    } else {
        scheduleDestroyDetachedClosingView(id);
    }
}

}

void RavelWebViewItem::unloadPageView()
{
    unloadPageViewInternal(nullptr);
}

void RavelWebViewItem::resetPendingPageWorkForTeardown()
{
    cancelPendingJsEvaluations();
    cancelPendingScreenshots();
    m_resizeWatchdogTimer.stop();
    m_dragResizeThrottleTimer.stop();
    m_autofillFocusProbeTimer.stop();
    clearPendingLateAutofillProbe();
    m_agentNavBeforeUnloadTimer.stop();
    m_autoAcceptAgentNavigationBeforeUnload = false;
    m_closeBeforeUnloadInFlight = false;
    if (m_editableFieldFocused) {
        m_editableFieldFocused = false;
        emit editableFieldFocusedChanged();
    }
    m_resizeCoalescer.reset();
}

void RavelWebViewItem::teardownPageViewState()
{
    if (m_navigationListenerId != 0) {
        m_pageView->remove_navigation_listener(m_navigationListenerId);
        m_navigationListenerId = 0;
    }
    m_blockingAboutWebUi = false;
    answerPageDialog(false, {});
    m_middleClick.invalidate();
    m_primarySelectionGesture.invalidate();
    clearAllPageViewCallbacks(*m_pageView);
    cancelPendingPasteConfirmation(false);
    cancelPendingExternalAppPrompt(false);
    cancelPendingBeforeUnload(false);
    m_visibilityBoostedForCloseCheck = false;
    clearSelectDropdown();
    m_consoleCaptureActive = false;
    m_consoleEntries.clear();
    m_lastConsoleOrigin.clear();
    ++m_navigationGeneration;
    if (m_htmlFullscreen) {
        m_htmlFullscreen = false;
        if (m_pageView->has_traversable()) {
            m_pageView->exit_fullscreen();
            m_pageView->set_is_fullscreen(Web::ViewportIsFullscreen::No);
        }
        emit htmlFullscreenChanged();
    }
    if (WebView::Application::is_initialized())
        RavelWebApplication::the().clear_active_view(m_pageView.ptr());
}

void RavelWebViewItem::unloadPageViewInternal(OwnPtr<RavelPageView>* handover)
{
    invalidateConnectionSecure();
    clearPeekLoadStartSwallow();
    resetPendingPageWorkForTeardown();
    m_viewportSyncDeferred = false;
    m_hasAppliedDisplayMetadata = false;
    m_appliedDisplayId = {};
    m_appliedRefreshRate = DisplayMetadataRegistry::kDefaultRefreshRate;
    m_appliedHdrHeadroom = {};
    m_screenRectsDirty = false;
    m_hasDispatchedInitialNavigation = false;
    m_agentOnlyEdits = false;
    m_userInteractedSinceLoadStart = false;
    m_lastLinkGestureTimer.invalidate();
    clearPopupGestures();
    m_pageClicks.clear();
    m_pendingStartupReload = false;
    m_pointerHovered = false;
    m_hasLastHoverPosition = false;
    resetHiddenCursor();
    resetFindState();
    closeActiveFileDialog();

    if (!m_url.isEmpty()) {
        if (m_initialUrl != m_url) {
            m_initialUrl = m_url;
            emit initialUrlChanged();
        }
    }

    if (!m_hoveredUrl.isEmpty()) {
        m_hoveredUrl.clear();
        emit hoveredUrlChanged();
    }
    bool const wasLoading = isLoading();
    m_isLoading = false;
    m_startupNavigationHeld = false;
    m_loadHeldForLookup = false;
    if (wasLoading)
        emit isLoadingChanged();
    setLoadProgress(0.0);
    if (m_isAudible) {
        m_isAudible = false;
        emit isAudibleChanged();
    }
    if (m_hasFrame) {
        m_hasFrame = false;
        emit hasFrameChanged();
    }

    m_overlayUrl.clear();
    m_pendingQtDmaBufFrame = {};
    m_frameImage = {};
    m_frameDirty = true;
    if (m_qtDmaBufLeaseTracker)
        m_qtDmaBufLeaseTracker->clear_pending_store();

    destroyWaylandPageSurface();
    releaseAllRetiredBackingStores();

    if (m_pageView) {
        teardownPageViewState();
        if (handover) {
            m_pageView->detach_owner();
            *handover = move(m_pageView);
        } else {
            m_pageView.clear();
        }
        setOpenRefused(false);
        emit captureChanged();
        emit pageViewUnloaded();
    } else if (m_htmlFullscreen) {
        m_htmlFullscreen = false;
        emit htmlFullscreenChanged();
    }

    clearCrashAndHangState();
    updateWebContentPid();
    updateConnectionSecure();
    setPresentationMode(QStringLiteral("none"));
    update();
}

void RavelWebViewItem::shutdown()
{
    shutdownInternal(/*detachForCleanClose=*/false, 0);
}

void RavelWebViewItem::detachForCleanClose(int timeoutMs)
{
    shutdownInternal(/*detachForCleanClose=*/true, timeoutMs);
}

void RavelWebViewItem::shutdownAllDetachedClosingViews()
{
    auto remaining = std::exchange(detachedClosingViews(), {});
    for (auto& kv : remaining)
        releaseDetachedClosingEntry(std::move(kv.second));
}

void RavelWebViewItem::shutdownInternal(bool detachForCleanClose, int detachedCloseTimeoutMs)
{
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Closed);
    closeActiveFileDialog();
    // RAV-48: a closing tab ends any unload in progress and lets go of what upstream kept for it
    // (its sessionStorage), so the UI process doesn't hold it after the tab is gone.
    if (m_discardPhase != DiscardPhase::Idle)
        declineDiscard();
    setPendingDiscardRestore(nullptr, QString(), QString());
    cancelPendingVimProbe(/*replayKeys=*/false);
    if (VimHintController::instance()->isActiveForView(this))
        VimHintController::instance()->dismiss();
    resetPendingPageWorkForTeardown();
    if (m_screenChangedConnection) {
        QObject::disconnect(m_screenChangedConnection);
        m_screenChangedConnection = {};
    }
    syncScreenConnections(nullptr);
    if (m_windowVisibleConnection) {
        QObject::disconnect(m_windowVisibleConnection);
        m_windowVisibleConnection = {};
    }
    if (m_windowVisibilityConnection) {
        QObject::disconnect(m_windowVisibilityConnection);
        m_windowVisibilityConnection = {};
    }
    if (m_windowActiveConnection) {
        QObject::disconnect(m_windowActiveConnection);
        m_windowActiveConnection = {};
    }
    m_pointerHovered = false;
    m_hasLastHoverPosition = false;
    resetHiddenCursor();
    if (m_beforeSynchronizingConnection) {
        QObject::disconnect(m_beforeSynchronizingConnection);
        m_beforeSynchronizingConnection = {};
    }
    if (m_afterRenderingConnection) {
        QObject::disconnect(m_afterRenderingConnection);
        m_afterRenderingConnection = {};
    }
    if (m_renderFrameSwappedConnection) {
        QObject::disconnect(m_renderFrameSwappedConnection);
        m_renderFrameSwappedConnection = {};
    }
    if (m_frameSwappedConnection) {
        QObject::disconnect(m_frameSwappedConnection);
        m_frameSwappedConnection = {};
    }
    if (m_darkModeConnection) {
        QObject::disconnect(m_darkModeConnection);
        m_darkModeConnection = {};
    }
    if (m_configAccentConnection) {
        QObject::disconnect(m_configAccentConnection);
        m_configAccentConnection = {};
    }
    m_overlayUrl.clear();
    m_pendingQtDmaBufFrame = {};
    if (m_qtDmaBufLeaseTracker)
        m_qtDmaBufLeaseTracker->clear_pending_store();
    if (m_renderState) {
        m_renderState->alive.store(false, std::memory_order_release);
        m_renderState->owner = nullptr;
        m_renderState->window = nullptr;
        std::lock_guard<std::mutex> lock(m_renderState->mutex);
        m_renderState->importer.reset();
    }

    destroyWaylandPageSurface();
    releaseAllRetiredBackingStores();

    OwnPtr<RavelPageView> detachedPageView;
    if (m_pageView) {
        teardownPageViewState();
        if (detachForCleanClose && m_pageView->has_traversable() && WebView::Application::is_initialized()) {
            detachedPageView = move(m_pageView);
        } else {
            m_pageView->detach_owner();
            m_pageView.clear();
        }
    } else if (m_htmlFullscreen) {
        m_htmlFullscreen = false;
        emit htmlFullscreenChanged();
    }
    clearCrashAndHangState();
    updateWebContentPid();
    if (detachedPageView)
        enqueueDetachedCleanClose(move(detachedPageView), detachedCloseTimeoutMs);
}

bool RavelWebViewItem::hasLivePage() const
{
    if (!m_pageView || !m_pageView->has_traversable() || m_crashed || m_deferredLoad)
        return false;
    QString const trimmed = m_url.trimmed();
    return !trimmed.isEmpty()
        && trimmed.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) != 0
        && trimmed.compare(QStringLiteral("about:srcdoc"), Qt::CaseInsensitive) != 0;
}

bool RavelWebViewItem::needsBeforeUnloadCheck() const
{
    return hasLivePage() && m_pageView->has_committed_document && m_pageView->needs_beforeunload_check();
}

void RavelWebViewItem::requestClose()
{
    if (!hasLivePage())
        return;
    bool const needsCheck = needsBeforeUnloadCheck();
    m_closeBeforeUnloadInFlight = needsCheck;
    if (needsCheck && !isVisible() && !m_pipHosted && !m_agentLive) {
        m_visibilityBoostedForCloseCheck = true;
        m_pageView->set_system_visibility_state(Web::HTML::VisibilityState::Visible);
    }
    m_pageView->request_close();
}

void RavelWebViewItem::requestCloseWithoutPrompting()
{
    if (!hasLivePage())
        return;
    m_closeBeforeUnloadInFlight = false;
    auto closeFn = m_pageView->prepare_for_close_without_prompting();
    if (closeFn)
        closeFn();
}

void RavelWebViewItem::requestClosePreflight(std::function<void(bool)> onComplete)
{
    if (!hasLivePage()) {
        if (onComplete)
            onComplete(true);
        return;
    }
    m_closeBeforeUnloadInFlight = true;
    if (!isVisible() && !m_pipHosted && !m_agentLive) {
        m_visibilityBoostedForCloseCheck = true;
        m_pageView->set_system_visibility_state(Web::HTML::VisibilityState::Visible);
    }
    struct ClosePreflightState {
        QPointer<RavelWebViewItem> safeThis;
        std::function<void(bool)> onComplete;
    };
    auto state = std::make_shared<ClosePreflightState>(ClosePreflightState {
        QPointer<RavelWebViewItem>(this),
        std::move(onComplete),
    });
    m_pageView->request_close_preflight([state = std::move(state)](bool approved) {
        if (!state || !state->safeThis)
            return;
        state->safeThis->m_closeBeforeUnloadInFlight = false;
        state->safeThis->restoreVisibilityAfterCloseCheck();
        if (auto cb = std::move(state->onComplete))
            cb(approved);
    });
}

void RavelWebViewItem::restoreVisibilityAfterCloseCheck()
{
    if (!m_visibilityBoostedForCloseCheck)
        return;
    m_visibilityBoostedForCloseCheck = false;
    if (m_pageView && !isVisible() && !m_pipHosted && !m_agentLive)
        m_pageView->set_system_visibility_state(Web::HTML::VisibilityState::Hidden);
}

void RavelWebViewItem::answerBeforeUnload(bool leave)
{
    auto callback = move(m_pendingBeforeUnloadCallback);
    m_pendingBeforeUnloadCallback = nullptr;
    bool const wasPending = m_beforeUnloadPending;
    m_beforeUnloadPending = false;
    m_closeBeforeUnloadInFlight = false;
    if (wasPending)
        emit beforeUnloadChanged();
    if (!leave)
        restoreVisibilityAfterCloseCheck();
    emit beforeUnloadAnswered(leave);
    if (callback)
        callback(leave);
}

void RavelWebViewItem::cancelPendingBeforeUnload(bool sendAnswer, bool answerLeave, bool notifyDismissed)
{
    auto callback = move(m_pendingBeforeUnloadCallback);
    m_pendingBeforeUnloadCallback = nullptr;
    bool const wasPending = m_beforeUnloadPending;
    m_beforeUnloadPending = false;
    m_closeBeforeUnloadInFlight = false;
    if (wasPending)
        emit beforeUnloadChanged();
    restoreVisibilityAfterCloseCheck();
    if (wasPending && notifyDismissed)
        emit beforeUnloadDismissed();
    if (sendAnswer && callback)
        callback(answerLeave);
}

} // namespace Ravel
