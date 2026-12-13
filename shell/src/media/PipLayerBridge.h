#pragma once

#include "media/PipGeometryStore.h"

#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QQmlEngine>
#include <QRect>
#include <QSize>
#include <QTimer>
#include <QWindow>

#include <atomic>

struct wl_callback;

namespace Ravel {

// Bridges Ravel's floating PipWindow to standard Wayland zwlr_layer_shell_v1 (via LayerShellQt)
// when advertised by the compositor (Hyprland, Sway, Niri, River, Wayfire, KDE Plasma), with
// clean automatic xdg_toplevel fallback on compositors without layer-shell (GNOME/Mutter) or
// under offscreen / RAVEL_DISABLE_PIP_LAYER_SHELL=1.
//
// Because xdg_toplevel's startSystemMove() / startSystemResize() are no-ops on layer-shell
// surfaces, PipLayerBridge also provides exact, jitter-free client-side dragging and 8-direction
// edge/corner resizing with screen-bounds clamping and exact (marginLeft, marginTop) tracking.
class PipLayerBridge : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(QWindow* targetWindow READ targetWindow WRITE setTargetWindow NOTIFY targetWindowChanged)
    Q_PROPERTY(bool waylandPlatform READ waylandPlatform NOTIFY layerShellActiveChanged)
    Q_PROPERTY(bool layerShellAvailable READ layerShellAvailable NOTIFY layerShellActiveChanged)
    Q_PROPERTY(bool layerShellActive READ layerShellActive NOTIFY layerShellActiveChanged)
    Q_PROPERTY(int marginLeft READ marginLeft NOTIFY marginsChanged)
    Q_PROPERTY(int marginTop READ marginTop NOTIFY marginsChanged)
    Q_PROPERTY(int desiredWidth READ desiredWidth NOTIFY desiredSizeChanged)
    Q_PROPERTY(int desiredHeight READ desiredHeight NOTIFY desiredSizeChanged)
    Q_PROPERTY(int maxWidth READ maxWidth NOTIFY screenBoundsChanged)
    Q_PROPERTY(int maxHeight READ maxHeight NOTIFY screenBoundsChanged)
    Q_PROPERTY(bool dragging READ dragging NOTIFY interactionChanged)
    Q_PROPERTY(bool resizing READ resizing NOTIFY interactionChanged)

public:
    // wlr-layer-shell exclusive_zone = -1: reserves zero tiled layout space while measuring
    // AnchorTop|AnchorLeft margins from the full output origin [0, 0], matching QtWayland's
    // full-output QScreen::size() clamping exactly with zero off-screen clipping on Waybar/panel setups.
    static constexpr int kExclusiveZone = -1;
    static constexpr int kEdgeMargin = 8;
    static constexpr int kDefaultCornerInset = 24;
    static constexpr int kMinWidth = PipGeometryStore::kMinWidth;
    static constexpr int kMinHeight = PipGeometryStore::kMinHeight;
    static constexpr int kMaxWidthCap = PipGeometryStore::kMaxWidth;
    static constexpr int kMaxHeightCap = PipGeometryStore::kMaxHeight;

    explicit PipLayerBridge(QObject* parent = nullptr);
    ~PipLayerBridge() override;

    // Pure capability / math helpers (unit-tested directly without needing a live compositor).
    static bool isDisabledByEnvironment();
    static bool isLayerShellPluginAvailable();
    static bool compositorAdvertisesLayerShell();
    static bool resolveLayerShellEnabled(
        bool compiledIn,
        bool waylandPlatform,
        bool offscreen,
        bool compositorHasLayerShell,
        bool disabledByEnv);
    static bool compositorSupportsLayerShell();

    static QSize maxSizeForScreen(QSize const& screenSize);
    static QSize clampSizeForScreen(QSize const& desiredSize, QSize const& screenSize);
    static QPoint clampPositionForScreen(QPoint const& pos, QSize const& pipSize, QSize const& screenSize);
    static QPoint defaultPositionForScreen(QSize const& pipSize, QSize const& screenSize);
    static QPoint selectBestOriginForMotion(
        QPoint const& prevOrigin,
        QPoint const& currentOrigin,
        QPointF const& localPos,
        QPointF const& lastAbsolutePos);
    static QPoint computeDraggedPosition(
        QPoint const& committedMargin,
        QPointF const& localPos,
        QPointF const& grabLocalPos,
        QSize const& pipSize,
        QSize const& screenSize);
    static QRect computeResizedGeometry(
        QRect const& startRect,
        QPoint const& committedMargin,
        int edges,
        QPointF const& localPos,
        QPointF const& grabLocalPos,
        QSize const& screenSize);

    QWindow* targetWindow() const { return m_targetWindow.data(); }
    void setTargetWindow(QWindow* window);

    bool waylandPlatform() const;
    bool layerShellAvailable() const;
    bool layerShellActive() const { return m_layerShellActive; }
    int marginLeft() const { return m_marginLeft; }
    int marginTop() const { return m_marginTop; }
    int desiredWidth() const { return m_desiredSize.width(); }
    int desiredHeight() const { return m_desiredSize.height(); }
    int maxWidth() const { return maxSizeForScreen(currentScreenSize()).width(); }
    int maxHeight() const { return maxSizeForScreen(currentScreenSize()).height(); }
    bool dragging() const { return m_dragging; }
    bool resizing() const { return m_resizing; }

    Q_INVOKABLE QPoint clampPosition(int left, int top, int width, int height) const;
    Q_INVOKABLE QPoint defaultPosition(int width, int height) const;

    // Must be called immediately before QWindow::setVisible(true) so LayerShellQt hooks
    // zwlr_layer_surface_v1 creation before QtWayland falls back to xdg_toplevel.
    Q_INVOKABLE bool configureForShow(int left, int top, int width, int height);

    Q_INVOKABLE void setPosition(int left, int top);
    Q_INVOKABLE void setGeometry(int left, int top, int width, int height);
    Q_INVOKABLE void syncWindowSize(int width, int height);

    Q_INVOKABLE void beginDrag(qreal localX, qreal localY);
    Q_INVOKABLE bool updateDrag(qreal localX, qreal localY);
    Q_INVOKABLE bool endDrag();

    Q_INVOKABLE void beginResize(int edges, qreal localX, qreal localY);
    Q_INVOKABLE bool updateResize(qreal localX, qreal localY);
    Q_INVOKABLE bool endResize();

    // Test hooks: simulate layerShellActive=true or xdg-Wayland offscreen so QML drag, resize,
    // restore, and xdg-Wayland no-fake-coords paths can be exercised deterministically in tests.
    Q_INVOKABLE void setForceLayerShellForTesting(bool forced, QSize const& fakeScreenSize = QSize());
    Q_INVOKABLE void setSimulateWaylandForTesting(bool simulated);
    bool waitingForFrameSwapForTesting() const { return m_waitingForFrameSwap; }
    bool commitInFlightForTesting() const { return m_commitInFlight; }
    int dragCommitCountForTesting() const { return m_dragCommitCountForTesting; }

signals:
    void targetWindowChanged();
    void layerShellActiveChanged();
    void marginsChanged();
    void userPositionChanged();
    void desiredSizeChanged();
    void screenBoundsChanged();
    void interactionChanged();

private:
    QSize currentScreenSize() const;
    QSize currentPipSize() const;
    void setLayerShellActiveInternal(bool active);
    void applyLayerState(QPoint const& margins, QSize const& size, bool applySize, bool paceWithCompositor);
    void requestCommitAndTrackSync(QPoint const& targetMargin, bool applySize, bool paceWithCompositor);
    void onQuickWindowFrameSwapped();
    void attachWaylandSyncCallback();
    void cancelPendingSync();
    void onWaylandSyncDone();

    static void handleWaylandSyncDone(void* data, wl_callback* callback, uint32_t callbackData);

    QPointer<QWindow> m_targetWindow;
    bool m_layerShellActive { false };
    bool m_forceLayerShellForTesting { false };
    bool m_simulateWaylandForTesting { false };
    QSize m_fakeScreenSize;

    int m_marginLeft { kEdgeMargin };
    int m_marginTop { kEdgeMargin };
    QSize m_desiredSize { PipGeometryStore::kDefaultWidth, PipGeometryStore::kDefaultHeight };
    QSize m_lastCommittedSize { PipGeometryStore::kDefaultWidth, PipGeometryStore::kDefaultHeight };
    bool m_awaitingDesiredConfigure { false };

    // Previous and current margins acknowledged by the Wayland compositor (or applied
    // synchronously off Wayland). Keeping both origins plus m_lastAbsolutePointerPos lets
    // selectBestOriginForMotion() disambiguate pre-commit vs post-commit high-Hz motion events
    // so rapid drags never shimmer or overshoot by 1 frame.
    QPoint m_prevCommittedMargin { kEdgeMargin, kEdgeMargin };
    QPoint m_committedMargin { kEdgeMargin, kEdgeMargin };
    QPoint m_inFlightMargin { kEdgeMargin, kEdgeMargin };
    QPointF m_lastAbsolutePointerPos;
    bool m_hasLastAbsolutePointerPos { false };
    QPoint m_queuedTargetMargin { kEdgeMargin, kEdgeMargin };
    QSize m_queuedTargetSize;
    bool m_commitInFlight { false };
    bool m_waitingForFrameSwap { false };
    bool m_pendingMarginCommitAfterSwap { false };
    std::atomic<bool> m_inSwapSection { false };
    bool m_hasQueuedTarget { false };
    bool m_queuedHasSize { false };
    int m_dragCommitCountForTesting { 0 };
    wl_callback* m_syncCallback { nullptr };
    QMetaObject::Connection m_afterRenderingConn;
    QMetaObject::Connection m_frameSwappedDirectConn;
    QMetaObject::Connection m_sgInvalidatedConn;
    QMetaObject::Connection m_frameSwappedConn;
    QMetaObject::Connection m_screenChangedConn;
    QTimer m_syncFallbackTimer;

    bool m_dragging { false };
    bool m_dragMoved { false };
    QPointF m_grabLocalPos;

    bool m_resizing { false };
    bool m_resizeMoved { false };
    int m_resizeEdges { 0 };
    QRect m_resizeStartRect;
};

}
