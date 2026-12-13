#include "media/PipLayerBridge.h"

#include "engine/GlassBridge.h"
#include "engine/WaylandGpu.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMargins>
#include <QQuickWindow>
#include <QScreen>

#include <algorithm>
#include <cmath>
#include <cstring>

#if defined(RAVEL_HAS_WAYLAND_CLIENT)
#    include <wayland-client.h>
#endif

#if defined(RAVEL_HAS_LAYER_SHELL_QT)
#    include <LayerShellQt/Window>
#endif

namespace Ravel {

namespace {

#if defined(RAVEL_HAS_WAYLAND_CLIENT)

struct LayerShellProbeState {
    wl_display* display { nullptr };
    bool probed { false };
    bool advertised { false };
};

void handle_layer_probe_global(void* data, wl_registry*, uint32_t, char const* interface, uint32_t)
{
    auto& state = *static_cast<LayerShellProbeState*>(data);
    if (interface && std::strcmp(interface, "zwlr_layer_shell_v1") == 0)
        state.advertised = true;
}

void handle_layer_probe_global_remove(void*, wl_registry*, uint32_t)
{
}

wl_registry_listener const s_layer_probe_registry_listener {
    .global = handle_layer_probe_global,
    .global_remove = handle_layer_probe_global_remove,
};

bool probe_wayland_layer_shell_global()
{
    static LayerShellProbeState state;
    auto* waylandApp = wayland_application();
    wl_display* display = waylandApp ? waylandApp->display() : nullptr;
    if (!display)
        return false;
    if (state.probed && state.display == display)
        return state.advertised;

    state.display = display;
    state.probed = true;
    state.advertised = false;

    // Probe on a private event queue so Qt's own Wayland event queue is never polluted.
    wl_event_queue* queue = wl_display_create_queue(display);
    if (!queue)
        return false;

    auto* displayWrapper = static_cast<wl_display*>(wl_proxy_create_wrapper(display));
    if (!displayWrapper) {
        wl_event_queue_destroy(queue);
        return false;
    }
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(displayWrapper), queue);

    wl_registry* registry = wl_display_get_registry(displayWrapper);
    if (registry) {
        wl_registry_add_listener(registry, &s_layer_probe_registry_listener, &state);
        wl_display_roundtrip_queue(display, queue);
        wl_registry_destroy(registry);
    }

    wl_proxy_wrapper_destroy(displayWrapper);
    wl_event_queue_destroy(queue);
    return state.advertised;
}

#endif

}

PipLayerBridge::PipLayerBridge(QObject* parent)
    : QObject(parent)
{
    m_syncFallbackTimer.setSingleShot(true);
    m_syncFallbackTimer.setInterval(16);
    connect(&m_syncFallbackTimer, &QTimer::timeout, this, [this]() {
        if (m_commitInFlight) {
            cancelPendingSync();
            onWaylandSyncDone();
        }
    });
}

PipLayerBridge::~PipLayerBridge()
{
    cancelPendingSync();
}

bool PipLayerBridge::isDisabledByEnvironment()
{
    QByteArray const raw = qgetenv("RAVEL_DISABLE_PIP_LAYER_SHELL").trimmed().toLower();
    if (raw.isEmpty() || raw == "0" || raw == "false" || raw == "no" || raw == "off")
        return false;
    return true;
}

bool PipLayerBridge::isLayerShellPluginAvailable()
{
#if defined(RAVEL_HAS_LAYER_SHELL_QT)
    QStringList searchRoots = QCoreApplication::libraryPaths();
    QString const envPaths = qEnvironmentVariable("QT_PLUGIN_PATH");
    if (!envPaths.isEmpty()) {
        for (QString const& entry : envPaths.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
            if (!searchRoots.contains(entry))
                searchRoots.append(entry);
        }
    }
    for (QString const& root : searchRoots) {
        QDir const dir(QDir(root).filePath(QStringLiteral("wayland-shell-integration")));
        if (!dir.exists())
            continue;
        QStringList const matches = dir.entryList({ QStringLiteral("*layer-shell*") }, QDir::Files | QDir::Readable);
        if (!matches.isEmpty())
            return true;
    }
#endif
    return false;
}

bool PipLayerBridge::compositorAdvertisesLayerShell()
{
#if defined(RAVEL_HAS_WAYLAND_CLIENT)
    if (!GlassBridge::isWaylandPlatform() || GlassBridge::isOffscreenPlatform())
        return false;
    return probe_wayland_layer_shell_global();
#else
    return false;
#endif
}

bool PipLayerBridge::resolveLayerShellEnabled(
    bool compiledIn,
    bool waylandPlatform,
    bool offscreen,
    bool compositorHasLayerShell,
    bool disabledByEnv)
{
    return compiledIn
        && waylandPlatform
        && !offscreen
        && compositorHasLayerShell
        && !disabledByEnv;
}

bool PipLayerBridge::compositorSupportsLayerShell()
{
#if defined(RAVEL_HAS_LAYER_SHELL_QT)
    constexpr bool compiledIn = true;
#else
    constexpr bool compiledIn = false;
#endif
    bool const disabled = isDisabledByEnvironment();
    bool const wayland = GlassBridge::isWaylandPlatform();
    bool const offscreen = GlassBridge::isOffscreenPlatform();
    if (!compiledIn || disabled || !wayland || offscreen)
        return false;
    bool const hasProtocol = compositorAdvertisesLayerShell();
    if (!resolveLayerShellEnabled(compiledIn, wayland, offscreen, hasProtocol, disabled))
        return false;

    // Advisory check only: LayerShellQt::Window::get() is linked directly, so do not hard-fail
    // if a custom/wrapped plugin search path misses the filename scan; log clearly for diagnostics.
    static bool s_warnedPluginMissing = false;
    if (!s_warnedPluginMissing && !isLayerShellPluginAvailable()) {
        s_warnedPluginMissing = true;
        qWarning("ravel-shell: LayerShellQt wayland-shell-integration plugin not found in QT_PLUGIN_PATH; attempting LayerShellQt activation anyway");
    }
    return true;
}

QSize PipLayerBridge::maxSizeForScreen(QSize const& screenSize)
{
    int const maxW = screenSize.width() > 0
        ? std::clamp(qRound(screenSize.width() * 0.75), kMinWidth, kMaxWidthCap)
        : kMaxWidthCap;
    int const maxH = screenSize.height() > 0
        ? std::clamp(qRound(screenSize.height() * 0.75), kMinHeight, kMaxHeightCap)
        : kMaxHeightCap;
    return QSize(maxW, maxH);
}

QSize PipLayerBridge::clampSizeForScreen(QSize const& desiredSize, QSize const& screenSize)
{
    QSize const maxSize = maxSizeForScreen(screenSize);
    int const w = std::clamp(desiredSize.width(), kMinWidth, maxSize.width());
    int const h = std::clamp(desiredSize.height(), kMinHeight, maxSize.height());
    return QSize(w, h);
}

QPoint PipLayerBridge::clampPositionForScreen(QPoint const& pos, QSize const& pipSize, QSize const& screenSize)
{
    int const minX = kEdgeMargin;
    int const minY = kEdgeMargin;
    int const maxX = screenSize.width() > 0
        ? std::max(minX, screenSize.width() - pipSize.width() - kEdgeMargin)
        : std::max(minX, pos.x());
    int const maxY = screenSize.height() > 0
        ? std::max(minY, screenSize.height() - pipSize.height() - kEdgeMargin)
        : std::max(minY, pos.y());
    return QPoint(std::clamp(pos.x(), minX, maxX), std::clamp(pos.y(), minY, maxY));
}

QPoint PipLayerBridge::defaultPositionForScreen(QSize const& pipSize, QSize const& screenSize)
{
    if (screenSize.width() <= 0 || screenSize.height() <= 0)
        return QPoint(kDefaultCornerInset, kDefaultCornerInset);
    QPoint const raw(
        screenSize.width() - pipSize.width() - kDefaultCornerInset,
        screenSize.height() - pipSize.height() - kDefaultCornerInset);
    return clampPositionForScreen(raw, pipSize, screenSize);
}

QPoint PipLayerBridge::selectBestOriginForMotion(
    QPoint const& prevOrigin,
    QPoint const& currentOrigin,
    QPointF const& localPos,
    QPointF const& lastAbsolutePos)
{
    if (prevOrigin == currentOrigin)
        return currentOrigin;
    QPointF const candPrev = QPointF(prevOrigin) + localPos;
    QPointF const candCurr = QPointF(currentOrigin) + localPos;
    QPointF const dPrev = candPrev - lastAbsolutePos;
    QPointF const dCurr = candCurr - lastAbsolutePos;
    qreal const distPrevSq = dPrev.x() * dPrev.x() + dPrev.y() * dPrev.y();
    qreal const distCurrSq = dCurr.x() * dCurr.x() + dCurr.y() * dCurr.y();
    return (distPrevSq < distCurrSq) ? prevOrigin : currentOrigin;
}

QPoint PipLayerBridge::computeDraggedPosition(
    QPoint const& committedMargin,
    QPointF const& localPos,
    QPointF const& grabLocalPos,
    QSize const& pipSize,
    QSize const& screenSize)
{
    int const dx = qRound(localPos.x() - grabLocalPos.x());
    int const dy = qRound(localPos.y() - grabLocalPos.y());
    return clampPositionForScreen(
        QPoint(committedMargin.x() + dx, committedMargin.y() + dy),
        pipSize,
        screenSize);
}

QRect PipLayerBridge::computeResizedGeometry(
    QRect const& startRect,
    QPoint const& committedMargin,
    int edges,
    QPointF const& localPos,
    QPointF const& grabLocalPos,
    QSize const& screenSize)
{
    QSize const maxSize = maxSizeForScreen(screenSize);
    int const screenMaxRight = screenSize.width() > 0 ? (screenSize.width() - kEdgeMargin) : (startRect.x() + maxSize.width());
    int const screenMaxBottom = screenSize.height() > 0 ? (screenSize.height() - kEdgeMargin) : (startRect.y() + maxSize.height());

    int newLeft = startRect.x();
    int newTop = startRect.y();
    int newW = startRect.width();
    int newH = startRect.height();

    int const dx = qRound(localPos.x() - grabLocalPos.x());
    int const dy = qRound(localPos.y() - grabLocalPos.y());

    if (edges & Qt::RightEdge) {
        int const maxAllowedW = std::clamp(screenMaxRight - newLeft, kMinWidth, maxSize.width());
        newW = std::clamp(startRect.width() + dx, kMinWidth, maxAllowedW);
        newW = std::max(kMinWidth, newW & ~1);
    } else if (edges & Qt::LeftEdge) {
        int const fixedRight = startRect.x() + startRect.width();
        int const candidateLeft = committedMargin.x() + dx;
        int const maxAllowedW = std::clamp(fixedRight - kEdgeMargin, kMinWidth, maxSize.width());
        int const desiredW = fixedRight - candidateLeft;
        newW = std::clamp(desiredW, kMinWidth, maxAllowedW);
        newW = std::max(kMinWidth, newW & ~1);
        newLeft = fixedRight - newW;
    }

    if (edges & Qt::BottomEdge) {
        int const maxAllowedH = std::clamp(screenMaxBottom - newTop, kMinHeight, maxSize.height());
        newH = std::clamp(startRect.height() + dy, kMinHeight, maxAllowedH);
        newH = std::max(kMinHeight, newH & ~1);
    } else if (edges & Qt::TopEdge) {
        int const fixedBottom = startRect.y() + startRect.height();
        int const candidateTop = committedMargin.y() + dy;
        int const maxAllowedH = std::clamp(fixedBottom - kEdgeMargin, kMinHeight, maxSize.height());
        int const desiredH = fixedBottom - candidateTop;
        newH = std::clamp(desiredH, kMinHeight, maxAllowedH);
        newH = std::max(kMinHeight, newH & ~1);
        newTop = fixedBottom - newH;
    }

    QSize const finalSize = clampSizeForScreen(QSize(newW, newH), screenSize);
    QPoint const finalPos = clampPositionForScreen(QPoint(newLeft, newTop), finalSize, screenSize);
    return QRect(finalPos, finalSize);
}

void PipLayerBridge::setTargetWindow(QWindow* window)
{
    if (m_targetWindow == window)
        return;
    cancelPendingSync();
    if (m_afterRenderingConn)
        QObject::disconnect(m_afterRenderingConn);
    if (m_frameSwappedDirectConn)
        QObject::disconnect(m_frameSwappedDirectConn);
    if (m_sgInvalidatedConn)
        QObject::disconnect(m_sgInvalidatedConn);
    if (m_frameSwappedConn)
        QObject::disconnect(m_frameSwappedConn);
    if (m_screenChangedConn)
        QObject::disconnect(m_screenChangedConn);
    m_inSwapSection.store(false, std::memory_order_release);
    m_pendingMarginCommitAfterSwap = false;
    m_targetWindow = window;
    if (m_targetWindow) {
        m_screenChangedConn = connect(
            m_targetWindow.data(),
            &QWindow::screenChanged,
            this,
            [this](QScreen*) { emit screenBoundsChanged(); });
    }
    if (auto* quickWin = qobject_cast<QQuickWindow*>(m_targetWindow.data())) {
        // Track only the tiny eglSwapBuffers() window on the render thread so GUI-thread
        // wl_surface_commit calls for margin-only drags never race with buffer swap commits.
        m_afterRenderingConn = connect(
            quickWin,
            &QQuickWindow::afterRendering,
            this,
            [this]() { m_inSwapSection.store(true, std::memory_order_release); },
            Qt::DirectConnection);
        m_frameSwappedDirectConn = connect(
            quickWin,
            &QQuickWindow::frameSwapped,
            this,
            [this]() { m_inSwapSection.store(false, std::memory_order_release); },
            Qt::DirectConnection);
        m_sgInvalidatedConn = connect(
            quickWin,
            &QQuickWindow::sceneGraphInvalidated,
            this,
            [this]() { m_inSwapSection.store(false, std::memory_order_release); },
            Qt::DirectConnection);
        m_frameSwappedConn = connect(
            quickWin,
            &QQuickWindow::frameSwapped,
            this,
            &PipLayerBridge::onQuickWindowFrameSwapped,
            Qt::QueuedConnection);
    }
    setLayerShellActiveInternal(false);
    emit targetWindowChanged();
    emit screenBoundsChanged();
}

bool PipLayerBridge::waylandPlatform() const
{
    return m_simulateWaylandForTesting || GlassBridge::isWaylandPlatform();
}

bool PipLayerBridge::layerShellAvailable() const
{
    if (m_forceLayerShellForTesting)
        return !isDisabledByEnvironment();
    return compositorSupportsLayerShell();
}

QSize PipLayerBridge::currentScreenSize() const
{
    if (m_forceLayerShellForTesting && m_fakeScreenSize.isValid() && !m_fakeScreenSize.isEmpty())
        return m_fakeScreenSize;
    // With ExclusiveZone = -1, AnchorTop|AnchorLeft margins are measured from the full output
    // origin [0, 0], so clamp against full output QScreen::size() consistently across all desktops.
    if (m_targetWindow && m_targetWindow->screen()) {
        QSize const full = m_targetWindow->screen()->size();
        if (full.isValid() && !full.isEmpty())
            return full;
    }
    if (auto* primary = QGuiApplication::primaryScreen()) {
        QSize const full = primary->size();
        if (full.isValid() && !full.isEmpty())
            return full;
    }
    return QSize(1920, 1080);
}

QSize PipLayerBridge::currentPipSize() const
{
    if (m_layerShellActive && m_desiredSize.isValid() && !m_desiredSize.isEmpty())
        return m_desiredSize;
    if (m_targetWindow && m_targetWindow->width() > 0 && m_targetWindow->height() > 0)
        return m_targetWindow->size();
    return QSize(PipGeometryStore::kDefaultWidth, PipGeometryStore::kDefaultHeight);
}

void PipLayerBridge::setLayerShellActiveInternal(bool active)
{
    if (m_layerShellActive == active)
        return;
    m_layerShellActive = active;
    emit layerShellActiveChanged();
}

QPoint PipLayerBridge::clampPosition(int left, int top, int width, int height) const
{
    QSize const screenSize = currentScreenSize();
    QSize const clampedSize = clampSizeForScreen(QSize(width, height), screenSize);
    return clampPositionForScreen(QPoint(left, top), clampedSize, screenSize);
}

QPoint PipLayerBridge::defaultPosition(int width, int height) const
{
    QSize const screenSize = currentScreenSize();
    QSize const clampedSize = clampSizeForScreen(QSize(width, height), screenSize);
    return defaultPositionForScreen(clampedSize, screenSize);
}

bool PipLayerBridge::configureForShow(int left, int top, int width, int height)
{
    cancelPendingSync();
    m_pendingMarginCommitAfterSwap = false;
    m_hasQueuedTarget = false;
    m_queuedHasSize = false;

    if (!m_targetWindow) {
        setLayerShellActiveInternal(false);
        return false;
    }

    QSize const screenSize = currentScreenSize();
    QSize const clampedSize = clampSizeForScreen(QSize(width, height), screenSize);
    QPoint const clampedPos = clampPositionForScreen(QPoint(left, top), clampedSize, screenSize);

    if (m_forceLayerShellForTesting) {
        bool const allow = !isDisabledByEnvironment();
        setLayerShellActiveInternal(allow);
        if (!allow)
            return false;
        bool const marginsDiff = (m_marginLeft != clampedPos.x() || m_marginTop != clampedPos.y());
        bool const sizeDiff = (m_desiredSize != clampedSize);
        m_marginLeft = clampedPos.x();
        m_marginTop = clampedPos.y();
        m_desiredSize = clampedSize;
        m_lastCommittedSize = clampedSize;
        m_awaitingDesiredConfigure = false;
        m_prevCommittedMargin = clampedPos;
        m_committedMargin = clampedPos;
        m_inFlightMargin = clampedPos;
        m_targetWindow->resize(clampedSize);
        if (marginsDiff)
            emit marginsChanged();
        if (sizeDiff)
            emit desiredSizeChanged();
        return true;
    }

#if defined(RAVEL_HAS_LAYER_SHELL_QT)
    if (!compositorSupportsLayerShell()) {
        setLayerShellActiveInternal(false);
        return false;
    }

    auto* layerWin = LayerShellQt::Window::get(m_targetWindow.data());
    if (!layerWin) {
        qWarning("ravel-shell: LayerShellQt::Window::get() returned null; falling back to xdg_toplevel for PiP");
        setLayerShellActiveInternal(false);
        return false;
    }

    layerWin->setLayer(LayerShellQt::Window::LayerTop);
    layerWin->setAnchors(LayerShellQt::Window::Anchors(
        LayerShellQt::Window::AnchorTop | LayerShellQt::Window::AnchorLeft));
    layerWin->setExclusiveZone(kExclusiveZone);
    layerWin->setKeyboardInteractivity(LayerShellQt::Window::KeyboardInteractivityNone);
    layerWin->setActivateOnShow(false);
    layerWin->setScope(QStringLiteral("ravel-pip"));
    layerWin->setDesiredSize(clampedSize);
    layerWin->setMargins(QMargins(clampedPos.x(), clampedPos.y(), 0, 0));

    bool const marginsDiff = (m_marginLeft != clampedPos.x() || m_marginTop != clampedPos.y());
    bool const sizeDiff = (m_desiredSize != clampedSize);
    m_marginLeft = clampedPos.x();
    m_marginTop = clampedPos.y();
    m_desiredSize = clampedSize;
    m_lastCommittedSize = clampedSize;
    m_awaitingDesiredConfigure = false;
    m_prevCommittedMargin = clampedPos;
    m_committedMargin = clampedPos;
    m_inFlightMargin = clampedPos;
    setLayerShellActiveInternal(true);
    if (marginsDiff)
        emit marginsChanged();
    if (sizeDiff)
        emit desiredSizeChanged();
    return true;
#else
    Q_UNUSED(clampedPos);
    setLayerShellActiveInternal(false);
    return false;
#endif
}

void PipLayerBridge::applyLayerState(QPoint const& margins, QSize const& size, bool applySize, bool paceWithCompositor)
{
    bool const marginsDiff = (m_marginLeft != margins.x() || m_marginTop != margins.y());
    bool const sizeDiff = applySize && (m_desiredSize != size);
    m_marginLeft = margins.x();
    m_marginTop = margins.y();
    if (applySize) {
        if (size != m_desiredSize)
            m_awaitingDesiredConfigure = true;
        m_desiredSize = size;
    }

    if (m_targetWindow) {
#if defined(RAVEL_HAS_LAYER_SHELL_QT)
        if (m_layerShellActive && !m_forceLayerShellForTesting) {
            if (auto* layerWin = LayerShellQt::Window::get(m_targetWindow.data())) {
                layerWin->setMargins(QMargins(m_marginLeft, m_marginTop, 0, 0));
                if (applySize)
                    layerWin->setDesiredSize(size);
            }
        }
#endif
        if (applySize && m_targetWindow->size() != size)
            m_targetWindow->resize(size);
    }

    if (marginsDiff)
        emit marginsChanged();
    if (sizeDiff)
        emit desiredSizeChanged();

    requestCommitAndTrackSync(margins, applySize, paceWithCompositor);
}

void PipLayerBridge::requestCommitAndTrackSync(QPoint const& targetMargin, bool applySize, bool paceWithCompositor)
{
    if (!m_targetWindow || !m_layerShellActive || m_forceLayerShellForTesting) {
        if (!applySize && m_dragging)
            ++m_dragCommitCountForTesting;
        m_commitInFlight = false;
        m_waitingForFrameSwap = false;
        m_pendingMarginCommitAfterSwap = false;
        m_prevCommittedMargin = m_committedMargin;
        m_committedMargin = targetMargin;
        m_inFlightMargin = targetMargin;
        return;
    }

    // Moving a zwlr_layer_surface_v1 only changes its margins — no pixels change!
    // Never stall margin-only drags behind Qt Quick's render thread (m_waitingForFrameSwap /
    // eglSwapBuffers). Commit wl_surface directly when the render thread is outside its brief
    // eglSwapBuffers() section, and pace high-Hz drags with a lightweight ~0.1ms wl_display_sync
    // roundtrip so pointer moves track 1:1 with zero floaty lag and zero double-counting.
    auto* quickWin = qobject_cast<QQuickWindow*>(m_targetWindow.data());
#if defined(RAVEL_HAS_WAYLAND_CLIENT)
    wl_surface* surface = wayland_surface_for_window(*m_targetWindow);
    auto* waylandApp = wayland_application();
    wl_display* display = waylandApp ? waylandApp->display() : nullptr;

    if (!applySize) {
        if (surface) {
            if (!m_inSwapSection.load(std::memory_order_acquire) || !m_targetWindow->isExposed()) {
                m_pendingMarginCommitAfterSwap = false;
                wl_surface_commit(surface);
                if (m_dragging)
                    ++m_dragCommitCountForTesting;
            } else {
                // Render thread is inside eglSwapBuffers() right now and will commit immediately;
                // also flush after swap in case margins updated just after swap's commit.
                m_pendingMarginCommitAfterSwap = true;
            }
        }
        if (display)
            wl_display_flush(display);

        if (paceWithCompositor && display && m_targetWindow->isVisible()) {
            cancelPendingSync();
            m_commitInFlight = true;
            m_waitingForFrameSwap = false;
            m_inFlightMargin = targetMargin;
            m_syncFallbackTimer.start();
            attachWaylandSyncCallback();
            return;
        }
    } else {
        // Resize changes surface geometry: commit new desired size/margins immediately when safe
        // so the compositor sends zwlr_layer_surface_v1.configure without waiting a full frame,
        // and schedule a Qt Quick repaint to render the resized buffer.
        if (surface && (!m_targetWindow->isExposed() || !m_inSwapSection.load(std::memory_order_acquire)))
            wl_surface_commit(surface);
        if (quickWin) {
            quickWin->update();
        } else {
            m_targetWindow->requestUpdate();
        }
        if (display)
            wl_display_flush(display);

        if (paceWithCompositor && display && m_targetWindow->isVisible()) {
            cancelPendingSync();
            m_commitInFlight = true;
            m_waitingForFrameSwap = false;
            m_inFlightMargin = targetMargin;
            m_syncFallbackTimer.start();
            attachWaylandSyncCallback();
            return;
        }
    }
#else
    if (applySize) {
        if (quickWin) {
            quickWin->update();
        } else {
            m_targetWindow->requestUpdate();
        }
    }
    Q_UNUSED(paceWithCompositor);
#endif

    m_commitInFlight = false;
    m_waitingForFrameSwap = false;
    m_prevCommittedMargin = m_committedMargin;
    m_committedMargin = targetMargin;
    m_inFlightMargin = targetMargin;
}

void PipLayerBridge::onQuickWindowFrameSwapped()
{
    if (m_pendingMarginCommitAfterSwap) {
        m_pendingMarginCommitAfterSwap = false;
#if defined(RAVEL_HAS_WAYLAND_CLIENT)
        if (m_targetWindow && m_layerShellActive && !m_forceLayerShellForTesting
            && !m_inSwapSection.load(std::memory_order_acquire)) {
            if (wl_surface* surface = wayland_surface_for_window(*m_targetWindow))
                wl_surface_commit(surface);
            if (auto* waylandApp = wayland_application(); waylandApp && waylandApp->display())
                wl_display_flush(waylandApp->display());
            if (m_dragging)
                ++m_dragCommitCountForTesting;
        }
#endif
    }
    if (!m_waitingForFrameSwap)
        return;
    m_waitingForFrameSwap = false;
    attachWaylandSyncCallback();
}

void PipLayerBridge::attachWaylandSyncCallback()
{
#if defined(RAVEL_HAS_WAYLAND_CLIENT)
    auto* waylandApp = wayland_application();
    wl_display* display = waylandApp ? waylandApp->display() : nullptr;
    if (display && m_targetWindow && m_targetWindow->isVisible()) {
        static wl_callback_listener const syncListener {
            .done = &PipLayerBridge::handleWaylandSyncDone,
        };
        if (m_syncCallback) {
            wl_callback_destroy(m_syncCallback);
            m_syncCallback = nullptr;
        }
        m_syncCallback = wl_display_sync(display);
        if (m_syncCallback) {
            wl_callback_add_listener(m_syncCallback, &syncListener, this);
            wl_display_flush(display);
            return;
        }
    }
#endif
    onWaylandSyncDone();
}

void PipLayerBridge::cancelPendingSync()
{
    m_syncFallbackTimer.stop();
    m_commitInFlight = false;
    m_waitingForFrameSwap = false;
#if defined(RAVEL_HAS_WAYLAND_CLIENT)
    if (m_syncCallback) {
        wl_callback_destroy(m_syncCallback);
        m_syncCallback = nullptr;
    }
#endif
}

void PipLayerBridge::handleWaylandSyncDone(void* data, wl_callback* callback, uint32_t)
{
    auto* self = static_cast<PipLayerBridge*>(data);
#if defined(RAVEL_HAS_WAYLAND_CLIENT)
    if (!self || self->m_syncCallback != callback) {
        if (callback)
            wl_callback_destroy(callback);
        return;
    }
    wl_callback_destroy(callback);
    self->m_syncCallback = nullptr;
#else
    Q_UNUSED(callback);
    if (!self)
        return;
#endif
    self->onWaylandSyncDone();
}

void PipLayerBridge::onWaylandSyncDone()
{
    m_syncFallbackTimer.stop();
    m_commitInFlight = false;
    m_waitingForFrameSwap = false;
    m_prevCommittedMargin = m_committedMargin;
    m_committedMargin = m_inFlightMargin;
    if (!m_hasQueuedTarget)
        return;

    QPoint const nextMargin = m_queuedTargetMargin;
    QSize const nextSize = m_queuedTargetSize;
    bool const hasSize = m_queuedHasSize;
    m_hasQueuedTarget = false;
    m_queuedHasSize = false;

    bool const marginChanged = (nextMargin != m_committedMargin);
    bool const sizeChanged = hasSize && m_targetWindow && m_targetWindow->size() != nextSize;
    if (marginChanged || sizeChanged)
        applyLayerState(nextMargin, nextSize, hasSize, m_dragging || m_resizing);
}

void PipLayerBridge::setPosition(int left, int top)
{
    QSize const screenSize = currentScreenSize();
    QSize const pipSize = currentPipSize();
    QPoint const clamped = clampPositionForScreen(QPoint(left, top), pipSize, screenSize);

    m_hasQueuedTarget = false;
    m_queuedHasSize = false;
    applyLayerState(clamped, pipSize, false, false);
    if (m_layerShellActive)
        emit userPositionChanged();
}

void PipLayerBridge::setGeometry(int left, int top, int width, int height)
{
    QSize const screenSize = currentScreenSize();
    QSize const clampedSize = clampSizeForScreen(QSize(width, height), screenSize);
    QPoint const clampedPos = clampPositionForScreen(QPoint(left, top), clampedSize, screenSize);

    m_hasQueuedTarget = false;
    m_queuedHasSize = false;
    applyLayerState(clampedPos, clampedSize, true, false);
    if (m_layerShellActive)
        emit userPositionChanged();
}

void PipLayerBridge::syncWindowSize(int width, int height)
{
    if (!m_layerShellActive || m_resizing)
        return;
    QSize const screenSize = currentScreenSize();
    QSize const clampedSize = clampSizeForScreen(QSize(width, height), screenSize);
    if (clampedSize == m_desiredSize) {
        m_awaitingDesiredConfigure = false;
        m_lastCommittedSize = m_desiredSize;
        return;
    }
    // Ignore stale compositor zwlr_layer_surface_v1.configure callbacks echoing the previous
    // committed size while our newer desired size is still in flight to the compositor.
    if (m_awaitingDesiredConfigure && clampedSize == m_lastCommittedSize)
        return;
    QPoint const clampedPos = clampPositionForScreen(QPoint(m_marginLeft, m_marginTop), clampedSize, screenSize);
    // Note: syncWindowSize deliberately does NOT emit userPositionChanged() so compositor-size
    // re-clamps never falsely mark PiP as userPositioned.
    applyLayerState(clampedPos, clampedSize, true, false);
}

void PipLayerBridge::beginDrag(qreal localX, qreal localY)
{
    if (!m_layerShellActive)
        return;
    cancelPendingSync();
    m_hasQueuedTarget = false;
    m_queuedHasSize = false;
    m_prevCommittedMargin = QPoint(m_marginLeft, m_marginTop);
    m_committedMargin = m_prevCommittedMargin;
    m_inFlightMargin = m_committedMargin;
    m_grabLocalPos = QPointF(localX, localY);
    m_lastAbsolutePointerPos = QPointF(m_marginLeft + localX, m_marginTop + localY);
    m_hasLastAbsolutePointerPos = true;
    m_dragMoved = false;
    if (!m_dragging) {
        m_dragging = true;
        emit interactionChanged();
    }
}

bool PipLayerBridge::updateDrag(qreal localX, qreal localY)
{
    if (!m_dragging || !m_layerShellActive)
        return false;

    QSize const screenSize = currentScreenSize();
    QSize const pipSize = currentPipSize();
    QPointF const localPos(localX, localY);
    QPoint const origin = m_hasLastAbsolutePointerPos
        ? selectBestOriginForMotion(m_prevCommittedMargin, m_committedMargin, localPos, m_lastAbsolutePointerPos)
        : m_committedMargin;
    m_lastAbsolutePointerPos = QPointF(origin) + localPos;
    m_hasLastAbsolutePointerPos = true;

    QPoint const target = computeDraggedPosition(
        origin,
        localPos,
        m_grabLocalPos,
        pipSize,
        screenSize);

    if (target.x() == m_marginLeft && target.y() == m_marginTop && !m_hasQueuedTarget)
        return false;

    m_dragMoved = true;
    if (m_commitInFlight) {
        m_queuedTargetMargin = target;
        m_queuedHasSize = false;
        m_hasQueuedTarget = true;
        return true;
    }

    applyLayerState(target, pipSize, false, true);
    emit userPositionChanged();
    return true;
}

bool PipLayerBridge::endDrag()
{
    bool const moved = m_dragMoved;
    if (m_hasQueuedTarget && !m_queuedHasSize) {
        QPoint const finalTarget = m_queuedTargetMargin;
        m_hasQueuedTarget = false;
        cancelPendingSync();
        applyLayerState(finalTarget, currentPipSize(), false, false);
        emit userPositionChanged();
    } else {
        cancelPendingSync();
    }
    m_prevCommittedMargin = QPoint(m_marginLeft, m_marginTop);
    m_committedMargin = m_prevCommittedMargin;
    m_inFlightMargin = m_committedMargin;
    m_hasLastAbsolutePointerPos = false;
    m_dragMoved = false;
    if (m_dragging) {
        m_dragging = false;
        emit interactionChanged();
    }
    return moved;
}

void PipLayerBridge::beginResize(int edges, qreal localX, qreal localY)
{
    if (!m_layerShellActive || edges == 0)
        return;
    cancelPendingSync();
    m_hasQueuedTarget = false;
    m_queuedHasSize = false;
    m_prevCommittedMargin = QPoint(m_marginLeft, m_marginTop);
    m_committedMargin = m_prevCommittedMargin;
    m_inFlightMargin = m_committedMargin;
    m_resizeEdges = edges;
    m_grabLocalPos = QPointF(localX, localY);
    m_lastAbsolutePointerPos = QPointF(m_marginLeft + localX, m_marginTop + localY);
    m_hasLastAbsolutePointerPos = true;
    m_resizeStartRect = QRect(QPoint(m_marginLeft, m_marginTop), currentPipSize());
    m_resizeMoved = false;
    if (!m_resizing) {
        m_resizing = true;
        emit interactionChanged();
    }
}

bool PipLayerBridge::updateResize(qreal localX, qreal localY)
{
    if (!m_resizing || !m_layerShellActive || m_resizeEdges == 0)
        return false;

    QSize const screenSize = currentScreenSize();
    QPointF const localPos(localX, localY);
    QPoint const origin = m_hasLastAbsolutePointerPos
        ? selectBestOriginForMotion(m_prevCommittedMargin, m_committedMargin, localPos, m_lastAbsolutePointerPos)
        : m_committedMargin;
    m_lastAbsolutePointerPos = QPointF(origin) + localPos;
    m_hasLastAbsolutePointerPos = true;

    QRect const nextRect = computeResizedGeometry(
        m_resizeStartRect,
        origin,
        m_resizeEdges,
        localPos,
        m_grabLocalPos,
        screenSize);

    QSize const curSize = currentPipSize();
    if (nextRect.x() == m_marginLeft
        && nextRect.y() == m_marginTop
        && nextRect.size() == curSize
        && !m_hasQueuedTarget) {
        return false;
    }

    m_resizeMoved = true;
    if (m_commitInFlight) {
        m_queuedTargetMargin = nextRect.topLeft();
        m_queuedTargetSize = nextRect.size();
        m_queuedHasSize = true;
        m_hasQueuedTarget = true;
        return true;
    }

    bool const movedOrigin = (m_resizeEdges & (Qt::LeftEdge | Qt::TopEdge)) != 0
        && (nextRect.x() != m_marginLeft || nextRect.y() != m_marginTop);
    applyLayerState(nextRect.topLeft(), nextRect.size(), true, true);
    if (movedOrigin)
        emit userPositionChanged();
    return true;
}

bool PipLayerBridge::endResize()
{
    bool const moved = m_resizeMoved;
    bool const originEdges = (m_resizeEdges & (Qt::LeftEdge | Qt::TopEdge)) != 0;
    if (m_hasQueuedTarget && m_queuedHasSize) {
        QPoint const finalMargin = m_queuedTargetMargin;
        QSize const finalSize = m_queuedTargetSize;
        m_hasQueuedTarget = false;
        m_queuedHasSize = false;
        cancelPendingSync();
        bool const movedOrigin = originEdges && (finalMargin.x() != m_marginLeft || finalMargin.y() != m_marginTop);
        applyLayerState(finalMargin, finalSize, true, false);
        if (movedOrigin)
            emit userPositionChanged();
    } else {
        cancelPendingSync();
    }
    m_prevCommittedMargin = QPoint(m_marginLeft, m_marginTop);
    m_committedMargin = m_prevCommittedMargin;
    m_inFlightMargin = m_committedMargin;
    m_hasLastAbsolutePointerPos = false;
    m_resizeEdges = 0;
    m_resizeMoved = false;
    if (m_resizing) {
        m_resizing = false;
        emit interactionChanged();
    }
    return moved;
}

void PipLayerBridge::setForceLayerShellForTesting(bool forced, QSize const& fakeScreenSize)
{
    m_forceLayerShellForTesting = forced;
    m_fakeScreenSize = fakeScreenSize;
    emit layerShellActiveChanged();
    emit screenBoundsChanged();
}

void PipLayerBridge::setSimulateWaylandForTesting(bool simulated)
{
    if (m_simulateWaylandForTesting == simulated)
        return;
    m_simulateWaylandForTesting = simulated;
    emit layerShellActiveChanged();
}

}
