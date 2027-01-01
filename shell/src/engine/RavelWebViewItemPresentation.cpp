#include "RavelWebViewItem.h"

#include "HoverOverlayRenderer.h"
#include "RavelPageView.h"
#include "RavelWebViewItemInternal.h"
#include "RoundedWebViewNode.h"
#include "WaylandGpu.h"
#include "WaylandPageSurface.h"

#include <LibGfx/SharedImageBuffer.h>
#include <LibGfx/VulkanImage.h>
#include <LibWebView/Application.h>

#include <QCoreApplication>
#include <QMetaObject>
#include <QPointer>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSGSimpleRectNode>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <sys/stat.h>
#ifdef RAVEL_SCROLL_BENCH
#include <iomanip>
#endif

namespace Ravel {

// Putting the page's frames on screen: Wayland surfaces, shared GPU buffers, and the software fallback.

using namespace RavelWebViewItemInternal;

void RavelWebViewItem::postQtDmaBufReleasesToGui(
    std::shared_ptr<RenderSideState> state,
    Vector<BackingStoreId> completed,
    bool requestWindowUpdate)
{
    if (!state || !state->alive.load(std::memory_order_acquire))
        return;
    if (completed.is_empty() && !requestWindowUpdate)
        return;
    if (auto* app = QCoreApplication::instance()) {
        QMetaObject::invokeMethod(
            app,
            [state = std::move(state), completed = move(completed), requestWindowUpdate]() {
                if (!state->owner)
                    return;
                if (!completed.is_empty())
                    state->owner->releaseCompletedQtDmaBufStores(completed);
                if (requestWindowUpdate && state->owner->isVisible() && state->window
                    && state->window->isVisible() && state->window->isExposed())
                    state->window->update();
            },
            Qt::QueuedConnection);
    }
}

class RavelWebViewRootNode final : public QSGNode {
public:
    RavelWebViewRootNode(
        std::shared_ptr<QtDmaBufLeaseTracker> leaseTracker,
        std::shared_ptr<RavelWebViewItem::RenderSideState> renderState)
        : m_leaseTracker(std::move(leaseTracker))
        , m_renderState(std::move(renderState))
    {
    }

    ~RavelWebViewRootNode() override
    {
        retireQtDmaBufImporter();
    }

    std::shared_ptr<DmaBufTextureImporter> ensureImporter()
    {
        if (!importer)
            importer = std::make_shared<DmaBufTextureImporter>(m_leaseTracker);
        return importer;
    }

    void retireQtDmaBufImporter()
    {
        hasLastDmaBufPresentation = false;
        if (roundedNode && !roundedNode->ownsTexture())
            roundedNode->setTexture(nullptr, false);
        if (!importer)
            return;

        auto oldImporter = std::move(importer);
        auto released = oldImporter->destroy_all_resources();
        if (m_renderState) {
            {
                std::lock_guard<std::mutex> lock(m_renderState->mutex);
                if (m_renderState->importer.lock() == oldImporter)
                    m_renderState->importer.reset();
            }
            RavelWebViewItem::postQtDmaBufReleasesToGui(m_renderState, move(released), false);
        }
    }

    void clearRoundedNode()
    {
        hasLastDmaBufPresentation = false;
        if (!roundedNode)
            return;
        if (!roundedNode->ownsTexture())
            roundedNode->setTexture(nullptr, false);
        removeChildNode(roundedNode);
        delete roundedNode;
        roundedNode = nullptr;
    }

    void clearSoftwareNodes()
    {
        if (softwareTexNode) {
            if (softwareBgNode)
                softwareBgNode->removeChildNode(softwareTexNode);
            else
                removeChildNode(softwareTexNode);
            delete softwareTexNode;
            softwareTexNode = nullptr;
        }
        if (softwareBgNode) {
            removeChildNode(softwareBgNode);
            delete softwareBgNode;
            softwareBgNode = nullptr;
        }
    }

    void setSoftwareBackgroundOnly(QRectF const& rect, QColor const& color)
    {
        if (softwareTexNode) {
            if (softwareBgNode)
                softwareBgNode->removeChildNode(softwareTexNode);
            delete softwareTexNode;
            softwareTexNode = nullptr;
        }
        if (!softwareBgNode) {
            softwareBgNode = new QSGSimpleRectNode();
            appendChildNode(softwareBgNode);
        }
        softwareBgNode->setRect(rect);
        softwareBgNode->setColor(color);
    }

    std::shared_ptr<QtDmaBufLeaseTracker> m_leaseTracker;
    std::shared_ptr<RavelWebViewItem::RenderSideState> m_renderState;
    std::shared_ptr<DmaBufTextureImporter> importer;
    RoundedWebViewNode* roundedNode { nullptr };
    QSizeF lastDmaBufContentSize;
    QRectF lastDmaBufUvRect { 0.0, 0.0, 1.0, 1.0 };
    bool hasLastDmaBufPresentation { false };
    QSGSimpleRectNode* softwareBgNode { nullptr };
    QSGSimpleTextureNode* softwareTexNode { nullptr };
};

bool RavelWebViewItem::installHeldDmaBufNodeForTesting(QSGNode* node, QSGTexture* texture, QSizeF contentSize)
{
    auto* rootNode = static_cast<RavelWebViewRootNode*>(node);
    if (!rootNode || !texture)
        return false;
    rootNode->ensureImporter();
    rootNode->clearSoftwareNodes();
    if (!rootNode->roundedNode) {
        rootNode->roundedNode = new RoundedWebViewNode();
        rootNode->appendChildNode(rootNode->roundedNode);
    }
    rootNode->roundedNode->setTexture(texture, /*ownsTexture=*/false);
    rootNode->roundedNode->setPresentation(
        boundingRect(),
        m_pipHosted ? boundingRect().size() : contentSize,
        QRectF(0.0, 0.0, 1.0, 1.0),
        effectiveBackgroundColor(),
        static_cast<float>(m_cornerRadius),
        /*forceOpaque=*/true);
    rootNode->lastDmaBufContentSize = contentSize;
    rootNode->lastDmaBufUvRect = QRectF(0.0, 0.0, 1.0, 1.0);
    rootNode->hasLastDmaBufPresentation = true;
    return true;
}

bool RavelWebViewItem::hasHeldDmaBufNodeForTesting(QSGNode* node, QSGTexture* expectedTexture, QSizeF* contentSizeOut) const
{
    auto const* rootNode = static_cast<RavelWebViewRootNode const*>(node);
    if (!rootNode || !rootNode->roundedNode || !rootNode->roundedNode->texture())
        return false;
    if (expectedTexture && rootNode->roundedNode->texture() != expectedTexture)
        return false;
    if (contentSizeOut) {
        auto const* mat = static_cast<RoundedWebViewMaterial const*>(rootNode->roundedNode->material());
        *contentSizeOut = mat ? mat->contentSize() : QSizeF();
    }
    return true;
}

DmaBufTextureImporter* RavelWebViewItem::ensureImporterForTesting(QSGNode* node)
{
    auto* rootNode = static_cast<RavelWebViewRootNode*>(node);
    return rootNode ? rootNode->ensureImporter().get() : nullptr;
}

u64 RavelWebViewItem::qtDmaBufImportCount() const
{
    return m_qtDmaBufLeaseTracker ? m_qtDmaBufLeaseTracker->import_count.load(std::memory_order_relaxed) : 0;
}

u64 RavelWebViewItem::qtDmaBufCacheHitCount() const
{
    return m_qtDmaBufLeaseTracker ? m_qtDmaBufLeaseTracker->cache_hit_count.load(std::memory_order_relaxed) : 0;
}

void RavelWebViewItem::setHoveredUrl(QString const& url)
{
    if (m_hoveredUrl == url)
        return;
    m_hoveredUrl = url;
    emit hoveredUrlChanged();
    syncHoverOverlay();
}

bool RavelWebViewItem::isWaylandOverlayShowing() const
{
    return m_pageSurface && m_pageSurface->is_overlay_showing();
}

u64 RavelWebViewItem::waylandOverlayCommitCount() const
{
    return m_pageSurface ? m_pageSurface->overlay_commit_count() : 0;
}

void RavelWebViewItem::setOverlayCovered(bool covered)
{
    if (m_overlayCovered == covered)
        return;
    m_overlayCovered = covered;
    emit overlayCoveredChanged();

    // In qt-dmabuf mode, Qt Quick composites QML overlays natively above the web canvas
    // with zero GPU<->CPU readback or subsurface toggling.
    if (m_qtDmaBufEnabled && !m_qtDmaBufFailed)
        return;

    // Always hide the Wayland subsurface immediately when covered, even if displayed_frame()
    // is currently empty.
    if (m_overlayCovered)
        hideWaylandPageSurface();

    if (!m_pageView)
        return;

    if (m_pageSurface && !m_waylandSurfaceFailed) {
        m_pageView->set_presents_from_cpu_memory(m_overlayCovered);
        presentCurrentFrame(false);
    }
}

QImage RavelWebViewItem::captureDisplayedFrameImage() const
{
#if RAVEL_BUILD_TESTS
    if (m_forceNullDisplayedFrameForTesting)
        return {};
#endif
    if (isVisible() && !m_frameImage.isNull())
        return m_frameImage;
    if (m_pageView)
        return m_pageView->capture_frame_for_diagnostics();
    return {};
}

void RavelWebViewItem::captureScreenshotAsync(std::function<void(QImage)> callback)
{
    if (!callback)
        return;
    if (!m_pageView || !m_pageView->has_traversable()) {
        callback({});
        return;
    }
    bool const shouldTrigger = m_pendingScreenshots.empty();
    m_pendingScreenshots.push_back(std::move(callback));
    if (shouldTrigger) {
        QPointer<RavelWebViewItem> safeThis(this);
        auto const reqId = m_pageView->request_document_screenshot(
            [safeThis](QImage img) {
                if (!safeThis)
                    return;
                safeThis->m_activeScreenshotRequestId = 0;
                safeThis->handleScreenshotBitmap(img);
            });
        m_activeScreenshotRequestId = reqId.value();
    }
}

void RavelWebViewItem::handleScreenshotBitmap(QImage const& image)
{
    auto pending = std::move(m_pendingScreenshots);
    m_pendingScreenshots.clear();
    for (auto& cb : pending) {
        if (cb)
            cb(image);
    }
}

void RavelWebViewItem::cancelPendingScreenshots()
{
    if (m_activeScreenshotRequestId != 0 && WebView::Application::is_initialized()) {
        WebView::Application::the().cancel_screenshot(
            Compositing::ScreenshotRequestId { m_activeScreenshotRequestId });
        m_activeScreenshotRequestId = 0;
    }
    auto pending = std::move(m_pendingScreenshots);
    m_pendingScreenshots.clear();
    for (auto& cb : pending) {
        if (cb)
            cb({});
    }
}

void RavelWebViewItem::initWaylandPageSurface()
{
    if (m_pageSurface || m_waylandSurfaceFailed || !WaylandPageSurface::is_supported())
        return;

    m_pageSurface = WaylandPageSurface::create();
    if (!m_pageSurface)
        return;

    m_pageSurface->on_backing_store_released = [this](u64 pageId, i32 bitmapId) {
        auto index = m_backingStoresWaitingForRelease.find_first_index_if([&](auto const& entry) {
            return entry.page_id == pageId && entry.bitmap_id == bitmapId;
        });
        if (!index.has_value())
            return;
        auto entry = m_backingStoresWaitingForRelease.take(*index);
        syncDmaBufReleaseTimer();
#ifdef RAVEL_SCROLL_BENCH
        std::cerr << "SCROLL_TRACE release_sent " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms()
                  << " bmp=" << entry.bitmap_id << " deferred=1\n";
#endif
        releaseBackingStoreEntry(entry);
    };

    m_pageSurface->on_ready_to_present = [this]() {
        bool const hasNew = m_waylandPendingNewContent;
        m_waylandPendingNewContent = false;
        presentCurrentFrame(hasNew);
    };
    updateUsesWaylandSubsurface();
}

void RavelWebViewItem::destroyWaylandPageSurface()
{
    if (m_pageSurface) {
        m_pageSurface->retire_buffers([this](WaylandPageSurface::HeldBackingStore const& held) -> Function<void()> {
            bool viewFinishedReading = false;
            u64 contextId = 0;
            if (auto index = m_backingStoresWaitingForRelease.find_first_index_if([&](auto const& entry) {
                    return entry.page_id == held.page_id && entry.bitmap_id == held.bitmap_id;
                });
                index.has_value()) {
                auto entry = m_backingStoresWaitingForRelease.take(*index);
                contextId = entry.compositor_context_id;
                viewFinishedReading = true;
            } else if (m_pageView && m_pageView->current_page_id() == held.page_id) {
                contextId = m_pageView->current_compositor_context_id();
            }

            if (held.bitmap_id < 0 || contextId == 0)
                return {};

            auto release = make_ref_counted<BackingStoreRelease>([contextId, bitmapId = held.bitmap_id]() {
                if (WebView::Application::is_initialized()) {
                    WebView::Application::the().notify_compositor_presented_bitmap_ready_to_paint(
                        Web::CompositorContextId { contextId }, bitmapId);
                }
            });
            if (viewFinishedReading) {
                release->view_finished_reading();
            } else {
                m_retiredBackingStores.append({
                    .page_id = held.page_id,
                    .bitmap_id = held.bitmap_id,
                    .device = static_cast<u64>(held.device),
                    .inode = static_cast<u64>(held.inode),
                    .release = release,
                });
            }
            return [release = move(release)]() { release->compositor_finished_reading(); };
        });
        m_pageSurface.clear();
    }
    updateUsesWaylandSubsurface();

    m_dmaBufReleaseTimer.stop();
    // Unheld pending releases do not need to wait for a Wayland wl_buffer.release event.
    for (auto const& entry : exchange(m_backingStoresWaitingForRelease, {}))
        releaseBackingStoreEntry(entry);

    releaseRetiredBackingStoresNoLongerPainted();
}

void RavelWebViewItem::releaseBackingStoreEntry(PendingBackingStoreRelease const& entry)
{
    if (m_pageView && m_pageView->current_page_id() == entry.page_id) {
        m_pageView->release_backing_store_now(entry.bitmap_id);
    } else if (WebView::Application::is_initialized() && entry.compositor_context_id != 0) {
        WebView::Application::the().notify_compositor_presented_bitmap_ready_to_paint(
            Web::CompositorContextId { entry.compositor_context_id }, entry.bitmap_id);
    }
}

void RavelWebViewItem::flushUnheldBackingStoreReleases()
{
    for (size_t i = m_backingStoresWaitingForRelease.size(); i-- > 0;) {
        auto const& entry = m_backingStoresWaitingForRelease[i];
        bool const stillHeld = (m_qtDmaBufLeaseTracker && m_qtDmaBufLeaseTracker->holds(entry.page_id, entry.bitmap_id))
            || (m_pageSurface && m_pageSurface->holds_backing_store(entry.page_id, entry.bitmap_id));
        if (stillHeld)
            continue;
        auto taken = m_backingStoresWaitingForRelease.take(i);
        releaseBackingStoreEntry(taken);
    }
    syncDmaBufReleaseTimer();
}

void RavelWebViewItem::syncDmaBufReleaseTimer()
{
    // wl_buffer.release has its own callback. Only Qt's GL fences need a redraw to poll.
    auto* win = window();
    if (!m_backingStoresWaitingForRelease.contains([](auto const& entry) { return entry.qtDmaBuf; })
        || !isVisible() || !win || !win->isVisible() || !win->isExposed()
        || !m_renderState->alive.load(std::memory_order_acquire)) {
        m_dmaBufReleaseTimer.stop();
    } else if (!m_dmaBufReleaseTimer.isActive()) {
        m_dmaBufReleaseTimer.start();
    }
}

void RavelWebViewItem::retryDmaBufReleases(bool fromExpose)
{
    flushUnheldBackingStoreReleases();
    auto* win = window();
    if (!isVisible() || !win || !win->isVisible() || !win->isExposed()
        || !m_renderState->alive.load(std::memory_order_acquire))
        return;

    auto oldest = m_backingStoresWaitingForRelease.find_first_index_if([](auto const& entry) { return entry.qtDmaBuf; });
    bool const pending = m_pendingQtDmaBufFrame.valid && m_qtDmaBufLeaseTracker->has_pending_store();
    if (!oldest.has_value() && !pending)
        return;

    bool resync = fromExpose || pending;
    if (oldest.has_value()) {
        auto& entry = m_backingStoresWaitingForRelease[*oldest];
        if (!entry.stallReported && std::chrono::steady_clock::now() - entry.queuedAt > std::chrono::milliseconds(250)) {
            entry.stallReported = true;
            if (debug_graphics_enabled())
                std::cerr << "ravel-shell: qt-dmabuf release pending over 250 ms, requesting redraw\n";
            resync = true;
        }
    }
    if (resync)
        update();
    win->update();
}

void RavelWebViewItem::discardPendingDmaBufFrame()
{
    m_pendingQtDmaBufFrame = {};
    m_qtDmaBufLeaseTracker->clear_pending_store();
    flushUnheldBackingStoreReleases();
}

void RavelWebViewItem::retireDmaBufStores(u64 pageId, ReadonlySpan<i32> ids, bool all)
{
    // Retired IDs no longer name compositor stores. Leave actual GL resources and
    // bound/in-flight leases with their render-thread owner until safe to destroy.
    m_backingStoresWaitingForRelease.remove_all_matching([&](auto const& entry) {
        return entry.qtDmaBuf && entry.page_id == pageId && (all || ids.contains_slow(entry.bitmap_id));
    });
    if (m_pendingQtDmaBufFrame.valid && m_pendingQtDmaBufFrame.page_id == pageId
        && (all || ids.contains_slow(m_pendingQtDmaBufFrame.bitmap_id))) {
        m_pendingQtDmaBufFrame = {};
        m_qtDmaBufLeaseTracker->clear_pending_store();
    }
    syncDmaBufReleaseTimer();
}

void RavelWebViewItem::releaseRetiredBackingStoresNoLongerPainted()
{
    m_retiredBackingStores.remove_all_matching([](auto const& store) { return store.release->is_released(); });
    if (m_retiredBackingStores.is_empty())
        return;

    auto const displayed = m_pageView ? m_pageView->backing_stores().displayed_frame() : Optional<WebView::PageBackingStores::Frame> {};
    auto const* dmabuf = (displayed.has_value() && displayed->shared_image_buffer)
        ? displayed->shared_image_buffer->linux_dmabuf_handle()
        : nullptr;
    struct stat object_stat {};
    bool const hasIdentity = dmabuf && !dmabuf->objects.is_empty() && fstat(dmabuf->objects.first().fd(), &object_stat) == 0;
    if (dmabuf && !hasIdentity)
        return;

    for (size_t i = m_retiredBackingStores.size(); i-- > 0;) {
        auto const& store = m_retiredBackingStores[i];
        if (hasIdentity && store.device == static_cast<u64>(object_stat.st_dev) && store.inode == static_cast<u64>(object_stat.st_ino))
            continue;
        store.release->view_finished_reading();
        if (store.release->is_released())
            m_retiredBackingStores.remove(i);
    }
}

void RavelWebViewItem::releaseAllRetiredBackingStores()
{
    for (auto const& store : exchange(m_retiredBackingStores, {}))
        store.release->view_finished_reading();
}

void RavelWebViewItem::hideWaylandPageSurface()
{
    if (!m_pageSurface)
        return;
    bool changed = false;
    if (m_pageSurface->is_overlay_showing()) {
        m_pageSurface->hide_overlay();
        m_overlayUrl.clear();
        changed = true;
    }
    if (m_pageSurface->is_showing()) {
        m_pageSurface->set_synchronized(true);
        m_pageSurface->hide();
        m_synchronizedCommitCount = m_pageSurface->commit_count();
        changed = true;
    }
    if (changed) {
        update();
        if (auto* win = window())
            win->update();
    }
}

void RavelWebViewItem::syncHoverOverlay()
{
    auto* win = window();
    bool const canShowOverlay = m_pageSurface
        && !m_waylandSurfaceFailed
        && !m_overlayCovered
        && m_presentationMode == QStringLiteral("wayland-dmabuf")
        && isVisible()
        && win
        && win->isVisible()
        && !m_hoveredUrl.isEmpty();

    if (!canShowOverlay) {
        if (m_pageSurface && m_pageSurface->is_overlay_showing()) {
            m_pageSurface->hide_overlay();
            m_overlayUrl.clear();
            update();
            if (win)
                win->update();
        }
        return;
    }

    int const viewW = static_cast<int>(std::lround(width()));
    int const viewH = static_cast<int>(std::lround(height()));
    if (viewW < HoverOverlayMetrics::min_logical_width + 2 * HoverOverlayMetrics::margin
        || viewH < HoverOverlayMetrics::height) {
        if (m_pageSurface->is_overlay_showing()) {
            m_pageSurface->hide_overlay();
            m_overlayUrl.clear();
            update();
            win->update();
        }
        return;
    }

    QPointF const sceneOrigin = mapToScene(QPointF(0.0, 0.0));
    QPoint const roundedSceneOrigin(
        static_cast<int>(std::lround(sceneOrigin.x())),
        static_cast<int>(std::lround(sceneOrigin.y())));
    QMargins const frameMargins = win->frameMargins();
    QPoint const surfaceOrigin(
        roundedSceneOrigin.x() + frameMargins.left(),
        roundedSceneOrigin.y() + frameMargins.top());
    QSize const viewSize(viewW, viewH);
    double const dpr = win->effectiveDevicePixelRatio() > 0.0 ? win->effectiveDevicePixelRatio() : 1.0;

    if (m_pageSurface->is_overlay_showing()
        && m_overlayUrl == m_hoveredUrl
        && m_overlaySurfaceOrigin == surfaceOrigin
        && m_overlayViewSize == viewSize
        && std::abs(m_overlayDpr - dpr) < 0.001) {
        return;
    }

    int const maxPillWidth = viewW - 2 * HoverOverlayMetrics::margin;

    // Fast path: when only the subsurface origin/height changed (e.g. sidebar animation or
    // vertical window resize) and the rendered pill image is unchanged, reposition the
    // existing wl_subsurface without re-rasterizing or reallocating wl_shm.
    if (m_pageSurface->is_overlay_showing()
        && m_overlayUrl == m_hoveredUrl
        && m_overlayMaxPillWidth == maxPillWidth
        && !m_overlayPillSize.isEmpty()
        && std::abs(m_overlayDpr - dpr) < 0.001) {
        QPoint const overlayPos = hover_preview_pill_position(surfaceOrigin, viewSize, m_overlayPillSize);
        if (m_pageSurface->move_overlay(overlayPos)) {
            m_overlaySurfaceOrigin = surfaceOrigin;
            m_overlayViewSize = viewSize;
            update();
            win->update();
        }
        return;
    }

    QImage const pillImage = render_hover_preview_pill(m_hoveredUrl, maxPillWidth, dpr);
    if (pillImage.isNull()) {
        if (m_pageSurface->is_overlay_showing()) {
            m_pageSurface->hide_overlay();
            m_overlayUrl.clear();
            m_overlayPillSize = {};
            m_overlayMaxPillWidth = 0;
            update();
            win->update();
        }
        return;
    }

    QSize const pillLogicalSize(
        static_cast<int>(std::lround(pillImage.deviceIndependentSize().width())),
        static_cast<int>(std::lround(pillImage.deviceIndependentSize().height())));
    QPoint const overlayPos = hover_preview_pill_position(surfaceOrigin, viewSize, pillLogicalSize);

    if (m_pageSurface->show_overlay(*win, pillImage, overlayPos)) {
        m_overlayUrl = m_hoveredUrl;
        m_overlaySurfaceOrigin = surfaceOrigin;
        m_overlayViewSize = viewSize;
        m_overlayPillSize = pillLogicalSize;
        m_overlayMaxPillWidth = maxPillWidth;
        m_overlayDpr = dpr;
        update();
        win->update();
    }
}

void RavelWebViewItem::updateUsesWaylandSubsurface()
{
    if (m_usesWaylandSubsurfaceOverride)
        return;
    bool const next = (m_pageSurface != nullptr)
        && !m_waylandSurfaceFailed
        && (!m_qtDmaBufEnabled || m_qtDmaBufFailed);
    if (m_usesWaylandSubsurface == next)
        return;
    m_usesWaylandSubsurface = next;
    emit usesWaylandSubsurfaceChanged();
}

void RavelWebViewItem::setUsesWaylandSubsurfaceForTesting(bool uses)
{
    m_usesWaylandSubsurfaceOverride = true;
    if (m_usesWaylandSubsurface == uses)
        return;
    m_usesWaylandSubsurface = uses;
    emit usesWaylandSubsurfaceChanged();
}

void RavelWebViewItem::fallbackFromQtDmaBuf(QString const& reason)
{
    if (m_qtDmaBufFailed)
        return;
    m_qtDmaBufFailed = true;
    m_qtDmaBufEnabled = false;
    m_pendingQtDmaBufFrame = {};
    if (m_qtDmaBufLeaseTracker)
        m_qtDmaBufLeaseTracker->clear_pending_store();

    if (debug_graphics_enabled()) {
        std::cerr << "ravel-shell: qt-dmabuf EGL import unavailable ("
                  << reason.toStdString()
                  << "), falling back to wayland-dmabuf / qsg-texture\n";
    }

    // Release any pending backing store leases no longer held by the render thread.
    flushUnheldBackingStoreReleases();

    initWaylandPageSurface();
    updateUsesWaylandSubsurface();
    if (!m_pageSurface || m_waylandSurfaceFailed || m_overlayCovered) {
        if (m_pageView)
            m_pageView->set_presents_from_cpu_memory(true);
    }

    presentCurrentFrame(true);
    update();
}

void RavelWebViewItem::releaseCompletedQtDmaBufStores(Vector<BackingStoreId> const& completed)
{
    for (auto const& id : completed) {
        if (m_qtDmaBufLeaseTracker && m_qtDmaBufLeaseTracker->holds(id.page_id, id.bitmap_id))
            continue;
        if (m_pageSurface && m_pageSurface->holds_backing_store(id.page_id, id.bitmap_id))
            continue;
        auto index = m_backingStoresWaitingForRelease.find_first_index_if([&](auto const& entry) {
            return entry.page_id == id.page_id && entry.bitmap_id == id.bitmap_id;
        });
        if (!index.has_value())
            continue;
        auto entry = m_backingStoresWaitingForRelease.take(*index);
#ifdef RAVEL_SCROLL_BENCH
        std::cerr << "SCROLL_TRACE release_sent " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms()
                  << " bmp=" << entry.bitmap_id << " deferred=1\n";
#endif
        releaseBackingStoreEntry(entry);
    }
    syncDmaBufReleaseTimer();
}

void RavelWebViewItem::fallbackFromWaylandSurface(char const* reason)
{
    if (m_waylandSurfaceFailed)
        return;
    m_waylandSurfaceFailed = true;
    updateUsesWaylandSubsurface();

    if (debug_graphics_enabled())
        std::cerr << "ravel-shell: Wayland dma-buf presentation unavailable (" << reason << "), falling back to qsg-texture\n";

    hideWaylandPageSurface();
    if (m_pageView)
        m_pageView->set_presents_from_cpu_memory(true);

    // Defer destroying m_pageSurface so any active Wayland listener callback on the stack returns safely.
    QTimer::singleShot(0, this, [this]() {
        destroyWaylandPageSurface();
        presentCurrentFrame(true);
    });
}

void RavelWebViewItem::setPresentationMode(QString const& mode)
{
    if (m_presentationMode == mode)
        return;
    m_presentationMode = mode;
    m_waylandDmaBufActive.store(mode == QStringLiteral("wayland-dmabuf"), std::memory_order_release);
    if (debug_graphics_enabled())
        std::cerr << "ravel-shell: presentationMode=" << mode.toStdString() << '\n';
    emit presentationModeChanged();
}

bool RavelWebViewItem::deferBackingStoreReleaseIfHeld(u64 pageId, u64 compositorContextId, i32 bitmapId)
{
    if (auto index = m_retiredBackingStores.find_first_index_if([&](auto const& store) {
            return store.page_id == pageId && store.bitmap_id == bitmapId;
        });
        index.has_value()) {
        auto& release = *m_retiredBackingStores[*index].release;
        bool const handled = release.view_finished_reading();
        if (release.is_released())
            m_retiredBackingStores.remove(*index);
        if (handled)
            return true;
    }

    bool const heldByWayland = m_pageSurface && m_pageSurface->holds_backing_store(pageId, bitmapId);
    bool const heldByQtDmaBuf = m_qtDmaBufLeaseTracker && m_qtDmaBufLeaseTracker->holds(pageId, bitmapId);
    if (!heldByWayland && !heldByQtDmaBuf) {
#ifdef RAVEL_SCROLL_BENCH
        std::cerr << "SCROLL_TRACE release_sent " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms()
                  << " bmp=" << bitmapId << " deferred=0\n";
#endif
        return false;
    }

#ifdef RAVEL_SCROLL_BENCH
    std::cerr << "SCROLL_TRACE defer_release " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms()
              << " bmp=" << bitmapId << " qt=" << (heldByQtDmaBuf ? 1 : 0) << " wl=" << (heldByWayland ? 1 : 0) << '\n';
#endif

    if (!m_backingStoresWaitingForRelease.contains([&](auto const& entry) {
            return entry.page_id == pageId && entry.bitmap_id == bitmapId;
        })) {
        m_backingStoresWaitingForRelease.append({
            .page_id = pageId,
            .compositor_context_id = compositorContextId,
            .bitmap_id = bitmapId,
            .qtDmaBuf = heldByQtDmaBuf,
        });
        syncDmaBufReleaseTimer();
    }
    return true;
}

void RavelWebViewItem::handleParentWindowCommitted()
{
    if (m_pageSurface && m_pageSurface->is_synchronized() && m_pageSurface->commit_count() == m_synchronizedCommitCount)
        m_pageSurface->set_synchronized(false);
}

void RavelWebViewItem::handleFrameReady()
{
#ifdef RAVEL_SCROLL_BENCH
    std::cerr << "SCROLL_TRACE frame_ready " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms() << '\n';
#endif
    if (m_pageView)
        m_pageView->clear_readback_cache();
    QSize const presentedSize = presentCurrentFrame(true);
    if (debug_graphics_enabled()) {
        std::cerr << "ravel-shell: handleFrameReady tab=" << m_tabId
                  << " presented=" << presentedSize.width() << "x" << presentedSize.height()
                  << " itemSize=" << width() << "x" << height()
                  << " visible=" << (isVisible() ? 1 : 0)
                  << " inFlight=" << (m_resizeCoalescer.isInFlight() ? 1 : 0)
                  << " hasPending=" << (m_resizeCoalescer.hasPending() ? 1 : 0) << '\n';
    }
    if (presentedSize.isValid())
        flushPendingViewportResizeAfterFrame(presentedSize);
}

QSize RavelWebViewItem::presentCurrentFrame(bool hasNewContent)
{
    // Clear superseded pending leases before every early return. Render-thread
    // leases still protect bound textures and draws in flight.
    discardPendingDmaBufFrame();
    if (!m_pageView)
        return {};

    // Inactive background tabs must never keep a Wayland subsurface mapped or present
    // frames over the active tab.
    if (!isVisible()) {
        hideWaylandPageSurface();
        if (m_agentLive) {
            releaseRetiredBackingStoresNoLongerPainted();
            emit agentFrameReady();
        }
        return {};
    }

    auto const displayed = m_pageView->backing_stores().displayed_frame();
    if (!displayed.has_value() || !displayed->shared_image_buffer)
        return {};

    auto const* dmabuf = displayed->shared_image_buffer->linux_dmabuf_handle();

    // Validate each plane against its own backing object before either import path.
    struct stat object_stat {};
    if (dmabuf) {
        bool valid = !dmabuf->planes.is_empty() && dmabuf->planes.size() <= 4;
        for (auto const& plane : dmabuf->planes) {
            struct stat info {};
            if (!valid || plane.object_index >= dmabuf->objects.size()
                || fstat(dmabuf->objects[plane.object_index].fd(), &info) < 0 || info.st_size < 0
                || !valid_dma_buf_plane(dmabuf->size.width(), dmabuf->size.height(), dmabuf->drm_format,
                    plane.pitch, plane.offset, static_cast<u64>(info.st_size))) {
                valid = false;
                break;
            }
            if (plane.object_index == 0)
                object_stat = info;
        }
        if (!valid || !object_stat.st_size) {
            hideWaylandPageSurface();
            if (m_qtDmaBufEnabled && !m_qtDmaBufFailed)
                fallbackFromQtDmaBuf(QStringLiteral("invalid dma-buf layout"));
            else if (m_pageSurface && !m_waylandSurfaceFailed)
                fallbackFromWaylandSurface("invalid dma-buf layout");
            return {};
        }
    }

    // Tier 1 (Primary on Wayland OpenGL/EGL): Zero-copy EGL dma-buf import into Qt Quick's
    // scene graph + SDF rounded-rectangle shader. QML overlays composite natively above.
    if (dmabuf && m_qtDmaBufEnabled && !m_qtDmaBufFailed) {
        auto* win = window();
        if (!win || !win->isVisible() || width() < 2.0 || height() < 2.0)
            return {};

        double const dpr = displayed->device_pixel_ratio > 0.0
            ? displayed->device_pixel_ratio
            : (win->effectiveDevicePixelRatio() > 0.0 ? win->effectiveDevicePixelRatio() : 1.0);
        int const bufW = dmabuf->size.width();
        int const bufH = dmabuf->size.height();
        int const frameW = std::clamp(
            displayed->size.width() > 0 ? displayed->size.width() : bufW,
            1,
            std::max(1, bufW));
        int const frameH = std::clamp(
            displayed->size.height() > 0 ? displayed->size.height() : bufH,
            1,
            std::max(1, bufH));

        hideWaylandPageSurface();

        u64 const pageId = m_pageView->current_page_id();
        i32 const bitmapId = displayed->bitmap_id.value_or(-1);
        m_pendingQtDmaBufFrame = PendingQtDmaBufFrame {
            .shared_image_buffer = displayed->shared_image_buffer,
            .page_id = pageId,
            .compositor_context_id = m_pageView->current_compositor_context_id(),
            .bitmap_id = bitmapId,
            .device = static_cast<u64>(object_stat.st_dev),
            .inode = static_cast<u64>(object_stat.st_ino),
            .buf_w = bufW,
            .buf_h = bufH,
            .frame_w = frameW,
            .frame_h = frameH,
            .drm_format = dmabuf->drm_format,
            .modifier = dmabuf->modifier,
            .dpr = dpr,
            .valid = true,
        };
        if (m_qtDmaBufLeaseTracker)
            m_qtDmaBufLeaseTracker->set_pending_store({ pageId, bitmapId });

        if (!m_frameImage.isNull()) {
            m_frameImage = {};
            m_frameDirty = false;
        }

        bool const switchedMode = m_presentationMode != QStringLiteral("qt-dmabuf");
        setPresentationMode(QStringLiteral("qt-dmabuf"));

        if (!m_hasFrame) {
            m_hasFrame = true;
            emit hasFrameChanged();
        }
        if (hasNewContent || switchedMode)
            emit framePainted(frameW, frameH);

        update();
        releaseRetiredBackingStoresNoLongerPainted();
        return QSize(frameW, frameH);
    }

    // Tier 2 (Fallback when EGL dma-buf import is unavailable or subsurface is forced):
    // Wayland zwp_linux_dmabuf_v1 wl_subsurface + wl_shm hover overlay.
    if (dmabuf && m_pageSurface && !m_waylandSurfaceFailed && !m_overlayCovered) {
        auto* win = window();
        if (!isVisible() || !win || !win->isVisible() || width() < 2.0 || height() < 2.0) {
            hideWaylandPageSurface();
            return {};
        }

        auto const importableModifiers = presentation_drm_format_modifiers();
        auto const modifier = wayland_modifier_for_layout(dmabuf->modifier, importableModifiers.span());
        if (!modifier.has_value()) {
            fallbackFromWaylandSurface("incompatible DRM format modifier");
            return {};
        }

        double const dpr = displayed->device_pixel_ratio > 0.0
            ? displayed->device_pixel_ratio
            : win->effectiveDevicePixelRatio();
        int const frameW = displayed->size.width() > 0 ? displayed->size.width() : dmabuf->size.width();
        int const frameH = displayed->size.height() > 0 ? displayed->size.height() : dmabuf->size.height();
        int const viewPxW = std::max(1, static_cast<int>(std::lround(width() * dpr)));
        int const viewPxH = std::max(1, static_cast<int>(std::lround(height() * dpr)));
        int const srcW = m_pipHosted
            ? std::min(frameW, dmabuf->size.width())
            : std::min({ frameW, dmabuf->size.width(), viewPxW });
        int const srcH = m_pipHosted
            ? std::min(frameH, dmabuf->size.height())
            : std::min({ frameH, dmabuf->size.height(), viewPxH });
        if (srcW <= 0 || srcH <= 0) {
            hideWaylandPageSurface();
            return {};
        }

        QPointF const sceneOrigin = mapToScene(QPointF(0.0, 0.0));
        QPoint const roundedSceneOrigin(
            static_cast<int>(std::lround(sceneOrigin.x())),
            static_cast<int>(std::lround(sceneOrigin.y())));
        m_lastSyncedSceneOrigin = roundedSceneOrigin;
        QMargins const frameMargins = win->frameMargins();
        QPoint const surfacePos(
            roundedSceneOrigin.x() + frameMargins.left(),
            roundedSceneOrigin.y() + frameMargins.top());
        QSize const dstSize = m_pipHosted
            ? QSize(
                std::max(1, static_cast<int>(std::lround(width()))),
                std::max(1, static_cast<int>(std::lround(height()))))
            : QSize(
                std::max(1, static_cast<int>(std::lround(srcW / dpr))),
                std::max(1, static_cast<int>(std::lround(srcH / dpr))));

        WaylandPageSurface::Frame frame {
            .shared_image_buffer = *displayed->shared_image_buffer,
            .dmabuf = *dmabuf,
            .modifier = *modifier,
            .page_id = m_pageView->current_page_id(),
            .bitmap_id = displayed->bitmap_id.value_or(-1),
            .source = QRect(0, 0, srcW, srcH),
            .position = surfacePos,
            .destination = dstSize,
            .has_new_content = hasNewContent,
        };

        if (!m_pageSurface->is_showing() || m_pageSurface->would_change_placement(frame))
            m_pageSurface->set_synchronized(true);

        m_pageSurface->forget_buffers_except(m_pageView->backing_stores().shared_image_buffers().span());

        auto const result = m_pageSurface->present(*win, frame);
        if (result == WaylandPageSurface::PresentResult::Failed) {
            fallbackFromWaylandSurface("zwp_linux_dmabuf_v1 import failed");
            return {};
        }
        if (result == WaylandPageSurface::PresentResult::Pending) {
            m_waylandPendingNewContent = m_waylandPendingNewContent || hasNewContent;
            return {};
        }

        bool const switchedMode = m_presentationMode != QStringLiteral("wayland-dmabuf");
        if (!m_frameImage.isNull()) {
            m_frameImage = {};
            m_frameDirty = false;
        }
        setPresentationMode(QStringLiteral("wayland-dmabuf"));
        syncHoverOverlay();

        if (!m_hasFrame) {
            m_hasFrame = true;
            emit hasFrameChanged();
        }
        if (hasNewContent || switchedMode)
            emit framePainted(srcW, srcH);

        if (m_pageSurface->needs_parent_commit() || switchedMode) {
            m_synchronizedCommitCount = m_pageSurface->commit_count();
            update();
            win->update();
        }
        releaseRetiredBackingStoresNoLongerPainted();
        return QSize(frameW, frameH);
    }

    // Seamless fallback to Qt Quick QSGSimpleTextureNode path (offscreen, X11, CPU frames,
    // QML overlays covering the page, or Wayland fallback).
    hideWaylandPageSurface();

    auto snapshot = m_overlayCovered
        ? m_pageView->capture_frame_for_cpu_paint()
        : m_pageView->capture_cpu_frame();
    if (!snapshot.has_value() || snapshot->image.isNull())
        return {};

    m_frameImage = snapshot->image;
    m_frameDevicePixelRatio = snapshot->device_pixel_ratio;
    m_frameDirty = true;

    setPresentationMode(QStringLiteral("qsg-texture"));

    if (!m_hasFrame) {
        m_hasFrame = true;
        emit hasFrameChanged();
    }

    emit framePainted(m_frameImage.width(), m_frameImage.height());
    update();
    releaseRetiredBackingStoresNoLongerPainted();
    return m_frameImage.size();
}

QSGNode* RavelWebViewItem::updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*)
{
    auto* rootNode = static_cast<RavelWebViewRootNode*>(oldNode);
    if (!rootNode)
        rootNode = new RavelWebViewRootNode(m_qtDmaBufLeaseTracker, m_renderState);

    auto* win = window();
    auto const graphicsApi = (win && win->rendererInterface())
        ? win->rendererInterface()->graphicsApi()
        : QSGRendererInterface::Software;
    bool const isSoftware = (graphicsApi == QSGRendererInterface::Software || graphicsApi == QSGRendererInterface::Unknown);
    bool const isOpenGL = (graphicsApi == QSGRendererInterface::OpenGL);

    // Whenever presentation leaves qt-dmabuf (fallback or CPU mode), retire the active
    // EGL dma-buf binding and forward all released backing stores back to the GUI thread.
    if (m_presentationMode != QStringLiteral("qt-dmabuf") && rootNode->importer)
        rootNode->retireQtDmaBufImporter();

    if (m_presentationMode == QStringLiteral("wayland-dmabuf")) {
        rootNode->clearRoundedNode();
        if (m_cornerRadius > 0.0) {
            rootNode->clearSoftwareNodes();
        } else {
            rootNode->setSoftwareBackgroundOnly(boundingRect(), effectiveBackgroundColor());
        }
        return rootNode;
    }

    // Tier 1: Zero-copy EGL dma-buf texture rendered via SDF rounded-rect QSGMaterial.
    if (m_presentationMode == QStringLiteral("qt-dmabuf") && m_pendingQtDmaBufFrame.valid && win) {
        auto postFallback = [state = m_renderState](QString reason) {
            if (auto* app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [state = std::move(state), reason = std::move(reason)]() {
                        if (state && state->owner)
                            state->owner->fallbackFromQtDmaBuf(reason);
                    },
                    Qt::QueuedConnection);
            }
        };

        auto const displayed = m_pageView ? m_pageView->backing_stores().displayed_frame() : Optional<WebView::PageBackingStores::Frame> {};
        auto const* dmabuf = (displayed.has_value()
                                 && displayed->shared_image_buffer
                                 && displayed->bitmap_id.value_or(-1) == m_pendingQtDmaBufFrame.bitmap_id
                                 && m_pageView->current_page_id() == m_pendingQtDmaBufFrame.page_id
                                 && displayed->shared_image_buffer == m_pendingQtDmaBufFrame.shared_image_buffer)
            ? displayed->shared_image_buffer->linux_dmabuf_handle()
            : nullptr;

        if (dmabuf && !isOpenGL) {
            rootNode->retireQtDmaBufImporter();
            postFallback(QStringLiteral("Qt Quick graphics API is not OpenGL"));
            return rootNode;
        }

        if (dmabuf && !dmabuf->objects.is_empty() && !dmabuf->planes.is_empty() && dmabuf->planes.size() <= 4) {
            Vector<DmaBufPlaneSpec, 4> planes;
            bool planesOk = true;
            for (auto const& p : dmabuf->planes) {
                if (p.object_index >= dmabuf->objects.size()) {
                    planesOk = false;
                    break;
                }
                planes.append({
                    .fd = dmabuf->objects[p.object_index].fd(),
                    .offset = p.offset,
                    .pitch = p.pitch,
                });
            }

            if (planesOk) {
                auto importer = rootNode->ensureImporter();
                if (m_renderState) {
                    std::lock_guard<std::mutex> lock(m_renderState->mutex);
                    m_renderState->importer = importer;
                }

                DmaBufCacheKey const key {
                    .shared_image_buffer = m_pendingQtDmaBufFrame.shared_image_buffer,
                    .device = m_pendingQtDmaBufFrame.device,
                    .inode = m_pendingQtDmaBufFrame.inode,
                    .width = m_pendingQtDmaBufFrame.buf_w,
                    .height = m_pendingQtDmaBufFrame.buf_h,
                    .drm_format = m_pendingQtDmaBufFrame.drm_format,
                    .modifier = m_pendingQtDmaBufFrame.modifier,
                };

                auto const importResult = importer->import_or_get(*win, key, planes.span());
                if (!importResult.texture) {
                    QString const err = importResult.error;
                    rootNode->retireQtDmaBufImporter();
                    postFallback(err);
                    return rootNode;
                }

                auto immediateReleases = importer->set_active_binding(
                    importResult.texture,
                    { m_pendingQtDmaBufFrame.page_id, m_pendingQtDmaBufFrame.bitmap_id });
                if (!immediateReleases.is_empty())
                    RavelWebViewItem::postQtDmaBufReleasesToGui(m_renderState, move(immediateReleases), false);
#ifdef RAVEL_SCROLL_BENCH
                std::cerr << "SCROLL_TRACE paint_node " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms()
                          << " mode=qt-dmabuf bmp=" << m_pendingQtDmaBufFrame.bitmap_id
                          << " hit=" << (importResult.cache_hit ? 1 : 0) << '\n';
#endif

                auto const liveBuffers = m_pageView->backing_stores().shared_image_buffers();
                Vector<void const*> livePtrs;
                livePtrs.ensure_capacity(liveBuffers.size());
                for (auto const* ptr : liveBuffers)
                    livePtrs.append(ptr);
                importer->prune_except(livePtrs.span());

                auto completed = importer->poll_completed_releases(false);
                if (!completed.is_empty())
                    RavelWebViewItem::postQtDmaBufReleasesToGui(m_renderState, move(completed), false);

                rootNode->clearSoftwareNodes();
                if (!rootNode->roundedNode) {
                    rootNode->roundedNode = new RoundedWebViewNode();
                    rootNode->appendChildNode(rootNode->roundedNode);
                }

                double const dpr = m_pendingQtDmaBufFrame.dpr > 0.0 ? m_pendingQtDmaBufFrame.dpr : 1.0;
                QSizeF const naturalContentSize(
                    static_cast<qreal>(m_pendingQtDmaBufFrame.frame_w) / dpr,
                    static_cast<qreal>(m_pendingQtDmaBufFrame.frame_h) / dpr);
                QSizeF const contentSize = m_pipHosted ? boundingRect().size() : naturalContentSize;
                QRectF const uvRect = m_pipHosted
                    ? compute_pip_overscan_uv_rect(
                        m_pendingQtDmaBufFrame.frame_w,
                        m_pendingQtDmaBufFrame.frame_h,
                        m_pendingQtDmaBufFrame.buf_w,
                        m_pendingQtDmaBufFrame.buf_h)
                    : QRectF(
                        0.0,
                        0.0,
                        static_cast<qreal>(m_pendingQtDmaBufFrame.frame_w) / static_cast<qreal>(std::max(1, m_pendingQtDmaBufFrame.buf_w)),
                        static_cast<qreal>(m_pendingQtDmaBufFrame.frame_h) / static_cast<qreal>(std::max(1, m_pendingQtDmaBufFrame.buf_h)));

                rootNode->roundedNode->setTexture(importResult.texture, /*ownsTexture=*/false);
                rootNode->roundedNode->setPresentation(
                    boundingRect(),
                    contentSize,
                    uvRect,
                    effectiveBackgroundColor(),
                    static_cast<float>(m_cornerRadius),
                    /*forceOpaque=*/true);
                rootNode->lastDmaBufContentSize = naturalContentSize;
                rootNode->lastDmaBufUvRect = uvRect;
                rootNode->hasLastDmaBufPresentation = true;
                return rootNode;
            }
        }
        if (rootNode->importer && rootNode->roundedNode && rootNode->roundedNode->texture()
            && rootNode->hasLastDmaBufPresentation) {
            QSizeF const heldContentSize = m_pipHosted ? boundingRect().size() : rootNode->lastDmaBufContentSize;
            rootNode->roundedNode->setPresentation(
                boundingRect(),
                heldContentSize,
                rootNode->lastDmaBufUvRect,
                effectiveBackgroundColor(),
                static_cast<float>(m_cornerRadius),
                /*forceOpaque=*/true);
        }
        // The front buffer changed between GUI presentation and scene graph sync.
        // Re-read it on the GUI thread, without touching the old texture here.
        QMetaObject::invokeMethod(this, [this]() {
            if (m_renderState->alive.load(std::memory_order_acquire) && m_presentationMode == QStringLiteral("qt-dmabuf"))
                presentCurrentFrame(false);
        }, Qt::QueuedConnection);
        return rootNode;
    }

    // RAV-491: Keep the last bound qt-dmabuf texture alive while backing stores reallocate
    // across viewport resizes (entering/exiting PiP, resizing PipWindow, external dock moves).
    // DmaBufTextureImporter keeps m_active_texture pinned until the next frame binds or teardown,
    // so preserving roundedNode avoids a 1-3 frame black flash with zero extra copies.
    if (m_presentationMode == QStringLiteral("qt-dmabuf")
        && m_hasFrame && win
        && rootNode->importer && rootNode->roundedNode && rootNode->roundedNode->texture()
        && rootNode->hasLastDmaBufPresentation) {
        QSizeF const heldContentSize = m_pipHosted ? boundingRect().size() : rootNode->lastDmaBufContentSize;
        rootNode->roundedNode->setPresentation(
            boundingRect(),
            heldContentSize,
            rootNode->lastDmaBufUvRect,
            effectiveBackgroundColor(),
            static_cast<float>(m_cornerRadius),
            /*forceOpaque=*/true);
        return rootNode;
    }

    // Tier 3: CPU QImage texture upload (offscreen, X11, or fallback).
    if (!m_frameImage.isNull() && win) {
        double const dpr = m_frameDevicePixelRatio > 0.0 ? m_frameDevicePixelRatio : 1.0;
        QSizeF const contentSize(
            static_cast<qreal>(m_frameImage.width()) / dpr,
            static_cast<qreal>(m_frameImage.height()) / dpr);

        if (isSoftware) {
            // Qt's software backend only renders QSGSimpleTextureNode, not custom QSGMaterial shaders.
            rootNode->clearRoundedNode();
            if (!rootNode->softwareBgNode) {
                rootNode->softwareBgNode = new QSGSimpleRectNode();
                rootNode->appendChildNode(rootNode->softwareBgNode);
            }
            rootNode->softwareBgNode->setRect(boundingRect());
            rootNode->softwareBgNode->setColor(effectiveBackgroundColor());

            QRectF const targetRect = m_pipHosted
                ? boundingRect()
                : QRectF(0.0, 0.0, contentSize.width(), contentSize.height());
            if (!rootNode->softwareTexNode) {
                if (auto* texture = win->createTextureFromImage(m_frameImage, QQuickWindow::TextureIsOpaque)) {
                    rootNode->softwareTexNode = new QSGSimpleTextureNode();
                    rootNode->softwareTexNode->setOwnsTexture(true);
                    rootNode->softwareTexNode->setFiltering(QSGTexture::Linear);
                    rootNode->softwareTexNode->setTexture(texture);
                    rootNode->softwareTexNode->setRect(targetRect);
                    rootNode->softwareBgNode->appendChildNode(rootNode->softwareTexNode);
                    m_frameDirty = false;
                }
            } else {
                if (m_frameDirty || !rootNode->softwareTexNode->texture()) {
                    if (auto* texture = win->createTextureFromImage(m_frameImage, QQuickWindow::TextureIsOpaque)) {
                        rootNode->softwareTexNode->setTexture(texture);
                        m_frameDirty = false;
                    }
                }
                if (rootNode->softwareTexNode->texture())
                    rootNode->softwareTexNode->setRect(targetRect);
            }
            return rootNode;
        }

        // GPU RHI backend: render CPU QImage using the same SDF rounded-rect QSGMaterial!
        rootNode->clearSoftwareNodes();
        if (!rootNode->roundedNode) {
            rootNode->roundedNode = new RoundedWebViewNode();
            rootNode->appendChildNode(rootNode->roundedNode);
        }
        if (m_frameDirty || !rootNode->roundedNode->texture() || !rootNode->roundedNode->ownsTexture()) {
            if (auto* texture = win->createTextureFromImage(m_frameImage, QQuickWindow::TextureIsOpaque)) {
                texture->setFiltering(QSGTexture::Linear);
                rootNode->roundedNode->setTexture(texture, /*ownsTexture=*/true);
                m_frameDirty = false;
            }
        }
        if (rootNode->roundedNode->texture()) {
            QRectF const uvRect = m_pipHosted
                ? compute_pip_overscan_uv_rect(
                    m_frameImage.width(),
                    m_frameImage.height(),
                    m_frameImage.width(),
                    m_frameImage.height())
                : QRectF(0.0, 0.0, 1.0, 1.0);
            QSizeF const effectiveContentSize = m_pipHosted ? boundingRect().size() : contentSize;
            rootNode->roundedNode->setPresentation(
                boundingRect(),
                effectiveContentSize,
                uvRect,
                effectiveBackgroundColor(),
                static_cast<float>(m_cornerRadius),
                /*forceOpaque=*/true);
        }
        return rootNode;
    }

    // No frame yet: on software or sharp-corner mode paint background; with rounded corners on GPU
    // let WebCanvasFrame's rounded Rectangle backdrop show cleanly through with zero sharp edges.
    rootNode->clearRoundedNode();
    if (isSoftware || m_cornerRadius <= 0.0) {
        rootNode->setSoftwareBackgroundOnly(boundingRect(), effectiveBackgroundColor());
    } else {
        rootNode->clearSoftwareNodes();
    }
    return rootNode;
}

} // namespace Ravel
