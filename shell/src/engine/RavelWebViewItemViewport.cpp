#include "RavelWebViewItem.h"

#include "HoverOverlayRenderer.h"
#include "RavelPageView.h"
#include "RavelWebViewItemInternal.h"
#include "WaylandGpu.h"
#include "WaylandPageSurface.h"
#include "vim/VimHintController.h"

#include <QMetaObject>
#include <QOpenGLContext>
#include <QPointer>
#include <QQuickWindow>
#include <QScreen>

#include <algorithm>
#include <cmath>
#include <iostream>
#ifdef RAVEL_SCROLL_BENCH
#include <iomanip>
#endif

namespace Ravel {

// The page's size, scale, screen and window.

using namespace RavelWebViewItemInternal;

void RavelWebViewItem::setViewportLocked(bool locked)
{
    if (m_viewportLocked == locked)
        return;
    m_viewportLocked = locked;
    emit viewportLockedChanged();
    auto pending = m_resizeCoalescer.setLocked(locked);
    if (!m_viewportLocked) {
        if (pending.has_value()) {
            m_viewportSyncDeferred = false;
            dispatchViewportResize(*pending);
        } else if (m_viewportSyncDeferred) {
            m_viewportSyncDeferred = false;
            syncViewportGeometry();
        }
        if ((m_pageSurface && m_pageSurface->is_showing()) || m_presentationMode == QStringLiteral("qt-dmabuf"))
            presentCurrentFrame(false);
    }
}

void RavelWebViewItem::setResizeThrottleActive(bool active)
{
    if (m_resizeThrottleActive == active)
        return;
    m_resizeThrottleActive = active;
    emit resizeThrottleActiveChanged();
    if (!m_resizeThrottleActive) {
        m_dragResizeThrottleTimer.stop();
        syncViewportGeometry();
    }
}

void RavelWebViewItem::syncViewportToSize(qreal logicalWidth, qreal logicalHeight)
{
    if (!m_pageView || logicalWidth < 2.0 || logicalHeight < 2.0)
        return;
    double const dpr = window() ? window()->effectiveDevicePixelRatio() : 1.0;
    int const pixel_w = std::max(1, static_cast<int>(std::lround(logicalWidth * dpr)));
    int const pixel_h = std::max(1, static_cast<int>(std::lround(logicalHeight * dpr)));
    if (auto req = m_resizeCoalescer.requestResize({ pixel_w, pixel_h }, dpr, /*forceImmediate=*/true))
        dispatchViewportResize(*req);
}

void RavelWebViewItem::dispatchViewportResize(ViewportResizeCoalescer::DispatchRequest const& request)
{
    if (!m_pageView)
        return;
    if (debug_graphics_enabled()) {
        std::cerr << "ravel-shell: dispatchViewportResize tab=" << m_tabId
                  << " size=" << request.pixelSize.width() << "x" << request.pixelSize.height()
                  << " dpr=" << request.dpr << " visible=" << (isVisible() ? 1 : 0)
                  << " heldLeases=" << (m_qtDmaBufLeaseTracker ? m_qtDmaBufLeaseTracker->all_held_stores().size() : 0)
                  << " waitingReleases=" << m_backingStoresWaitingForRelease.size() << '\n';
    }
    m_pageView->update_viewport({ request.pixelSize.width(), request.pixelSize.height() }, request.dpr);
    m_resizeWatchdogTimer.start();
}

void RavelWebViewItem::flushPendingViewportResizeAfterFrame(QSize presentedPixelSize)
{
    auto const next = m_resizeCoalescer.onFrameReady(presentedPixelSize);
    if (next.has_value()) {
        dispatchViewportResize(*next);
    } else if (!m_resizeCoalescer.isInFlight()) {
        m_resizeWatchdogTimer.stop();
    }
}

void RavelWebViewItem::syncViewportGeometry()
{
    if (!m_pageView)
        return;
    if (width() < 2.0 || height() < 2.0)
        return;

    double const dpr = effectiveDisplayDpr();
    int const pixel_w = std::max(1, static_cast<int>(std::lround(width() * dpr)));
    int const pixel_h = std::max(1, static_cast<int>(std::lround(height() * dpr)));

    if (m_viewportLocked) {
        m_viewportSyncDeferred = true;
        (void)m_resizeCoalescer.requestResize({ pixel_w, pixel_h }, dpr, false);
        return;
    }

    if (m_resizeThrottleActive && m_dragResizeThrottleTimer.isActive()) {
        if (m_resizeCoalescer.isInFlight())
            (void)m_resizeCoalescer.requestResize({ pixel_w, pixel_h }, dpr, false);
        return;
    }

    if (auto req = m_resizeCoalescer.requestResize({ pixel_w, pixel_h }, dpr, false)) {
        dispatchViewportResize(*req);
        if (m_resizeThrottleActive)
            m_dragResizeThrottleTimer.start();
    }
}

double RavelWebViewItem::effectiveDisplayDpr() const
{
    if (auto sim = DisplayMetadataRegistry::instance().simulated_screen_for_window(window()); sim.has_value())
        return sim->device_pixel_ratio;
    return window()
        ? DisplayMetadataRegistry::sanitize_device_pixel_ratio(window()->effectiveDevicePixelRatio())
        : 1.0;
}

bool RavelWebViewItem::isActiveForDisplaySync() const
{
    return isVisible() || m_pipHosted || m_agentLive;
}

void RavelWebViewItem::syncScreenConnections(QScreen* screen)
{
    if (m_observedScreen == screen && (!screen || m_screenRefreshRateConnection))
        return;

    if (m_screenRefreshRateConnection) {
        QObject::disconnect(m_screenRefreshRateConnection);
        m_screenRefreshRateConnection = {};
    }
    if (m_screenDpiConnection) {
        QObject::disconnect(m_screenDpiConnection);
        m_screenDpiConnection = {};
    }
    if (m_screenGeometryConnection) {
        QObject::disconnect(m_screenGeometryConnection);
        m_screenGeometryConnection = {};
    }
    if (m_screenDestroyedConnection) {
        QObject::disconnect(m_screenDestroyedConnection);
        m_screenDestroyedConnection = {};
    }

    m_observedScreen = screen;
    if (!screen)
        return;

    m_screenRefreshRateConnection = QObject::connect(screen, &QScreen::refreshRateChanged, this, [this](qreal) {
        syncDisplayMetadata();
    });
    m_screenDpiConnection = QObject::connect(screen, &QScreen::logicalDotsPerInchChanged, this, [this](qreal) {
        handleScreenScaleChanged();
    });
    m_screenGeometryConnection = QObject::connect(screen, &QScreen::geometryChanged, this, [this](QRect const&) {
        handleScreenGeometryChanged();
    });
    m_screenDestroyedConnection = QObject::connect(screen, &QObject::destroyed, this, [this]() {
        m_observedScreen = nullptr;
    });
}

void RavelWebViewItem::syncDisplayMetadata(bool force)
{
    // Sleeping/frozen/hidden tabs (and unloaded deferred views) must not receive display-metadata
    // IPC or wake up on monitor/mode changes. Their metadata is brought up to date as soon as they
    // become visible, PiP-hosted, or agent-live.
    if (!m_pageView || !isActiveForDisplaySync())
        return;

    auto const snapshot = DisplayMetadataRegistry::instance().snapshot_for_window(
        window(),
        window() ? static_cast<double>(window()->effectiveDevicePixelRatio()) : 0.0);
    if (!force
        && m_hasAppliedDisplayMetadata
        && m_appliedDisplayId == snapshot.display_id
        && m_appliedRefreshRate == snapshot.refresh_rate
        && m_appliedHdrHeadroom == snapshot.high_dynamic_range_headroom) {
        return;
    }

    m_hasAppliedDisplayMetadata = true;
    m_appliedDisplayId = snapshot.display_id;
    m_appliedRefreshRate = snapshot.refresh_rate;
    m_appliedHdrHeadroom = snapshot.high_dynamic_range_headroom;
    ++m_displayMetadataSyncCount;
    m_pageView->set_display_metadata(
        snapshot.display_id,
        snapshot.refresh_rate,
        snapshot.high_dynamic_range_headroom);
}

void RavelWebViewItem::flushDirtyScreenRects()
{
    if (!m_screenRectsDirty || !m_pageView || !isActiveForDisplaySync())
        return;
    m_screenRectsDirty = false;
    m_pageView->update_screen_rects();
}

void RavelWebViewItem::handleScreenChange(QScreen* screen)
{
    syncScreenConnections(screen);
    if (!isActiveForDisplaySync()) {
        m_screenRectsDirty = true;
        return;
    }
    syncDisplayMetadata();
    syncViewportGeometry();
    if (m_pageView) {
        m_screenRectsDirty = false;
        m_pageView->update_screen_rects();
    }
    syncHoverOverlay();
}

void RavelWebViewItem::handleScreenScaleChanged()
{
    if (!isActiveForDisplaySync()) {
        m_screenRectsDirty = true;
        return;
    }
    syncViewportGeometry();
    if (m_pageView) {
        m_screenRectsDirty = false;
        m_pageView->update_screen_rects();
    }
    syncHoverOverlay();
}

void RavelWebViewItem::handleScreenGeometryChanged()
{
    if (!isActiveForDisplaySync()) {
        m_screenRectsDirty = true;
        return;
    }
    if (m_pageView) {
        m_screenRectsDirty = false;
        m_pageView->update_screen_rects();
    }
}

void RavelWebViewItem::notifyScreenChangedForTesting()
{
    handleScreenChange(window() ? window()->screen() : nullptr);
}

void RavelWebViewItem::notifyRefreshRateChangedForTesting()
{
    syncDisplayMetadata();
}

void RavelWebViewItem::notifyScreenScaleChangedForTesting()
{
    handleScreenScaleChanged();
}

namespace {

// RAV-103: one event filter per QQuickWindow (shared by all RavelWebViewItems in that window)
// so Expose state changes stop/start hang probing without attaching N filters to the window.
class WindowExposeWatcher final : public QObject {
public:
    explicit WindowExposeWatcher(QQuickWindow* win)
        : QObject(win)
        , m_window(win)
    {
        if (win)
            win->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == m_window && event && event->type() == QEvent::Expose) {
            QList<QPointer<RavelWebViewItem>> targets;
            for (auto* view : RavelWebViewRegistry::instance()->views()) {
                if (view && view->window() == m_window
                    && (view->isVisible() || view->pipHosted() || view->hangProbeTimerActiveForTesting())) {
                    targets.append(view);
                }
            }
            for (auto const& view : targets) {
                if (view)
                    view->syncFromWindowExpose();
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QQuickWindow* m_window { nullptr };
};

void ensureWindowExposeWatcherInstalled(QQuickWindow* win)
{
    if (!win)
        return;
    static char const* kPropName = "_ravelWindowExposeWatcherInstalled";
    if (win->property(kPropName).toBool())
        return;
    win->setProperty(kPropName, true);
    new WindowExposeWatcher(win);
}

}

void RavelWebViewItem::syncFromWindowExpose()
{
    syncHangProbeTimer();
    if (!m_backingStoresWaitingForRelease.is_empty() || m_pendingQtDmaBufFrame.valid)
        retryDmaBufReleases(true);
}

void RavelWebViewItem::syncWindowConnections(QQuickWindow* win)
{
    m_dmaBufReleaseTimer.stop();
    if (m_screenChangedConnection) {
        QObject::disconnect(m_screenChangedConnection);
        m_screenChangedConnection = {};
    }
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

    if (m_renderState)
        m_renderState->window = win;

    syncScreenConnections(win ? win->screen() : nullptr);

    if (win) {
        if (m_pipHosted || win->objectName() == QStringLiteral("pipWindow"))
            win->setPersistentSceneGraph(false);
        m_screenChangedConnection = QObject::connect(win, &QWindow::screenChanged, this, [this](QScreen* screen) {
            handleScreenChange(screen);
        });
        // Single window-level Expose event filter shared across all views in this window.
        ensureWindowExposeWatcherInstalled(win);
        m_windowVisibilityConnection = QObject::connect(win, &QWindow::visibilityChanged, this, [this](QWindow::Visibility) {
            syncHangProbeTimer();
        });
        m_windowVisibleConnection = QObject::connect(win, &QWindow::visibleChanged, this, [this, win](bool visible) {
            if (!visible || !isVisible()) {
                discardPendingDmaBufFrame();
                m_pointerHovered = false;
                m_hasLastHoverPosition = false;
                resetHiddenCursor();
                hideWaylandPageSurface();
            } else if (m_pageView) {
                syncScreenConnections(win->screen());
                syncDisplayMetadata();
                flushDirtyScreenRects();
                syncViewportGeometry();
                presentCurrentFrame(false);
            }
            syncHangProbeTimer();
        });
        m_windowActiveConnection = QObject::connect(win, &QWindow::activeChanged, this, [this, win]() {
            if (!win->isActive()) {
                cancelPendingVimProbe(/*replayKeys=*/false);
                if (VimHintController::instance()->isActiveForView(this))
                    VimHintController::instance()->dismiss();
                m_pointerHovered = false;
                m_hasLastHoverPosition = false;
                resetHiddenCursor();
            }
            syncSystemFocus();
        });
        // Check ancestor scene-origin moves (e.g. animated sidebars or split panes) during
        // scene-graph sync even when RavelWebViewItem itself is not dirtied, keeping both
        // the page and hover-overlay Wayland subsurfaces aligned cleanly.
        m_beforeSynchronizingConnection = QObject::connect(
            win,
            &QQuickWindow::beforeSynchronizing,
            this,
            [this]() {
                if (!m_waylandDmaBufActive.load(std::memory_order_acquire))
                    return;
                QPointF const sceneOrigin = mapToScene(QPointF(0.0, 0.0));
                QPoint const roundedSceneOrigin(
                    static_cast<int>(std::lround(sceneOrigin.x())),
                    static_cast<int>(std::lround(sceneOrigin.y())));
                if (roundedSceneOrigin == m_lastSyncedSceneOrigin)
                    return;
                if (m_sceneOriginResyncPending.exchange(true, std::memory_order_acq_rel))
                    return;
                QMetaObject::invokeMethod(
                    this,
                    [this]() {
                        m_sceneOriginResyncPending.store(false, std::memory_order_release);
                        if (m_pageSurface && m_pageSurface->is_showing()) {
                            presentCurrentFrame(false);
                            syncHoverOverlay();
                        }
                    },
                    Qt::QueuedConnection);
            },
            Qt::DirectConnection);
        auto pollQtDmaBufFences = [state = m_renderState](bool isFrameSwapped) {
            if (!state || !state->alive.load(std::memory_order_acquire))
                return;
            std::shared_ptr<DmaBufTextureImporter> importer;
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                importer = state->importer.lock();
            }
            if (!importer)
                return;
            if (!QOpenGLContext::currentContext()) {
                if (importer->has_in_flight_releases())
                    RavelWebViewItem::postQtDmaBufReleasesToGui(state, {}, true);
                return;
            }

            if (importer->has_in_flight_releases()) {
                // Always poll non-blockingly (0 ns timeout); flush on frameSwapped and retry on
                // the next frame via window->update() if any fence is still in flight.
                auto completed = importer->poll_completed_releases(/*flush_commands=*/isFrameSwapped);
                bool const stillPending = isFrameSwapped && importer->has_in_flight_releases();
#ifdef RAVEL_SCROLL_BENCH
                std::cerr << "SCROLL_TRACE poll_fence " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms()
                          << " swapped=" << (isFrameSwapped ? 1 : 0)
                          << " done=" << completed.size()
                          << " pending=" << (stillPending ? 1 : 0) << '\n';
#endif
                RavelWebViewItem::postQtDmaBufReleasesToGui(state, move(completed), stillPending);
            }

            // Record the draw fence on frameSwapped (after QRhiGles2::endFrame() has executed
            // the recorded GL command buffer for this frame, never on afterRendering).
            if (isFrameSwapped)
                importer->record_active_draw_fence();
        };

        m_afterRenderingConnection = QObject::connect(
            win,
            &QQuickWindow::afterRendering,
            this,
            [pollQtDmaBufFences]() { pollQtDmaBufFences(false); },
            Qt::DirectConnection);

        m_renderFrameSwappedConnection = QObject::connect(
            win,
            &QQuickWindow::frameSwapped,
            this,
            [pollQtDmaBufFences]() { pollQtDmaBufFences(true); },
            Qt::DirectConnection);

        // Desynchronize only after QQuickWindow::frameSwapped so the parent Wayland buffer
        // has actually committed the matching subsurface position/visibility state.
        m_frameSwappedConnection = QObject::connect(
            win,
            &QQuickWindow::frameSwapped,
            this,
            [this]() { handleParentWindowCommitted(); },
            Qt::QueuedConnection);
        if (isActiveForDisplaySync()) {
            syncDisplayMetadata();
            flushDirtyScreenRects();
        }
        syncViewportGeometry();
        if (m_pageView && isVisible())
            presentCurrentFrame(false);
        else
            hideWaylandPageSurface();
    } else {
        hideWaylandPageSurface();
    }
    syncHangProbeTimer();
}

void RavelWebViewItem::geometryChange(QRectF const& newGeometry, QRectF const& oldGeometry)
{
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    // The list of an open <select> hangs from where the select was; once the view moves or
    // resizes, it would hang in the wrong place, so it closes (as other browsers do).
    if (newGeometry != oldGeometry && selectDropdownOpen())
        dismissSelectDropdown();
    if (newGeometry.size() != oldGeometry.size()) {
        syncViewportGeometry();
        if ((m_pageSurface && m_pageSurface->is_showing())
            || (m_qtDmaBufEnabled && (oldGeometry.width() < 2.0 || oldGeometry.height() < 2.0)))
            presentCurrentFrame(false);
        syncHoverOverlay();
        update();
    } else if (newGeometry.topLeft() != oldGeometry.topLeft()) {
        if (m_pageSurface && m_pageSurface->is_showing())
            presentCurrentFrame(false);
        syncHoverOverlay();
    }
}

void RavelWebViewItem::itemChange(ItemChange change, ItemChangeData const& value)
{
    QQuickItem::itemChange(change, value);
    if (change == ItemSceneChange) {
        QPointer<QQuickWindow> prevWin = m_lastWindow;
        m_lastWindow = value.window;
        if (prevWin && prevWin != value.window) {
            // Ensure the departing window immediately destroys our detached QSGNode and
            // retires its EGL/GL dma-buf textures & backing-store leases on its own render
            // thread even when the departing window (e.g. PipWindow) has just hidden.
            QMetaObject::invokeMethod(
                prevWin,
                [prevWin]() {
                    if (!prevWin)
                        return;
                    if (prevWin->isVisible())
                        prevWin->update();
                    else
                        prevWin->releaseResources();
                },
                Qt::QueuedConnection);
        }
        if (!m_frameImage.isNull())
            m_frameDirty = true;
        syncWindowConnections(value.window);
        syncSystemFocus();
        update();
    } else if (change == ItemDevicePixelRatioHasChanged) {
        if (isActiveForDisplaySync()) {
            syncViewportGeometry();
            syncHoverOverlay();
        }
    } else if (change == ItemVisibleHasChanged) {
        syncHangProbeTimer();
        if (!value.boolValue)
            ++m_contextMenuRequestGeneration;
        // A hidden tab can't show its select's box; answering keeps the page's other selects working.
        if (!value.boolValue && !m_pipHosted && selectDropdownOpen())
            dismissSelectDropdown();
    }
}

} // namespace Ravel
