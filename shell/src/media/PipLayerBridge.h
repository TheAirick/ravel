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
    Q_PROPERTY(bool layerShellAvailable READ layerShellAvailable NOTIFY layerShellActiveChanged)
    Q_PROPERTY(bool layerShellActive READ layerShellActive NOTIFY layerShellActiveChanged)
    Q_PROPERTY(int marginLeft READ marginLeft NOTIFY marginsChanged)
    Q_PROPERTY(int marginTop READ marginTop NOTIFY marginsChanged)
    Q_PROPERTY(int desiredWidth READ desiredWidth NOTIFY desiredSizeChanged)
    Q_PROPERTY(int desiredHeight READ desiredHeight NOTIFY desiredSizeChanged)
    Q_PROPERTY(bool dragging READ dragging NOTIFY interactionChanged)
    Q_PROPERTY(bool resizing READ resizing NOTIFY interactionChanged)

public:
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
        bool pluginAvailable,
        bool disabledByEnv);
    static bool compositorSupportsLayerShell();

    static QSize maxSizeForScreen(QSize const& screenSize);
    static QSize clampSizeForScreen(QSize const& desiredSize, QSize const& screenSize);
    static QPoint clampPositionForScreen(QPoint const& pos, QSize const& pipSize, QSize const& screenSize);
    static QPoint defaultPositionForScreen(QSize const& pipSize, QSize const& screenSize);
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

    bool layerShellAvailable() const;
    bool layerShellActive() const { return m_layerShellActive; }
    int marginLeft() const { return m_marginLeft; }
    int marginTop() const { return m_marginTop; }
    int desiredWidth() const { return m_desiredSize.width(); }
    int desiredHeight() const { return m_desiredSize.height(); }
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

    // Test hook: simulates layerShellActive = true offscreen so QML drag/resize/restore
    // paths can be exercised deterministically in unit tests.
    Q_INVOKABLE void setForceLayerShellForTesting(bool forced, QSize const& fakeScreenSize = QSize());

signals:
    void targetWindowChanged();
    void layerShellActiveChanged();
    void marginsChanged();
    void desiredSizeChanged();
    void interactionChanged();

private:
    QSize currentScreenSize() const;
    QSize currentPipSize() const;
    void setLayerShellActiveInternal(bool active);
    void applyLayerState(QPoint const& margins, QSize const& size, bool applySize, bool paceWithCompositor);
    void requestCommitAndTrackSync(QPoint const& targetMargin, bool paceWithCompositor);
    void onQuickWindowFrameSwapped();
    void attachWaylandSyncCallback();
    void cancelPendingSync();
    void onWaylandSyncDone();

    static void handleWaylandSyncDone(void* data, wl_callback* callback, uint32_t callbackData);

    QPointer<QWindow> m_targetWindow;
    bool m_layerShellActive { false };
    bool m_forceLayerShellForTesting { false };
    QSize m_fakeScreenSize;

    int m_marginLeft { kEdgeMargin };
    int m_marginTop { kEdgeMargin };
    QSize m_desiredSize { PipGeometryStore::kDefaultWidth, PipGeometryStore::kDefaultHeight };
    QSize m_lastCommittedSize { PipGeometryStore::kDefaultWidth, PipGeometryStore::kDefaultHeight };
    bool m_awaitingDesiredConfigure { false };

    // Last margin acknowledged by the Wayland compositor (or applied synchronously off Wayland).
    // Anchoring local-delta math to m_committedMargin prevents overshoot/jitter on high-Hz mice
    // when multiple motion events arrive before the compositor processes the in-flight commit.
    QPoint m_committedMargin { kEdgeMargin, kEdgeMargin };
    QPoint m_inFlightMargin { kEdgeMargin, kEdgeMargin };
    QPoint m_queuedTargetMargin { kEdgeMargin, kEdgeMargin };
    QSize m_queuedTargetSize;
    bool m_commitInFlight { false };
    bool m_waitingForFrameSwap { false };
    bool m_hasQueuedTarget { false };
    bool m_queuedHasSize { false };
    wl_callback* m_syncCallback { nullptr };
    QMetaObject::Connection m_frameSwappedConn;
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
