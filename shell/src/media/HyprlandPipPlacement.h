#pragma once

#include "media/PipGeometryStore.h"

#include <QByteArray>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QQmlEngine>
#include <QRect>
#include <QSize>
#include <QString>
#include <QTimer>
#include <QVector>
#include <QWindow>

#include <atomic>
#include <memory>
#include <optional>

namespace Ravel {

// Optional, Ardia-style compositor IPC placement helper for Ravel's native xdg_toplevel
// Picture-in-Picture window on Hyprland (RAV-30).
//
// Dragging and resizing are ALWAYS handled 100% natively by the Wayland compositor via
// QWindow::startSystemMove() / QWindow::startSystemResize() (zero rubber-banding, zero
// bounce, effortless multi-monitor dragging). When running on Hyprland (detected purely
// via $HYPRLAND_INSTANCE_SIGNATURE and local user-owned .socket.sock, zero distro/DE
// hardcoding), this helper adds:
//   1. Atomic on-show placement ([[BATCH]]: setfloating + pin across all workspaces +
//      exact resizewindowpixel + exact movewindowpixel, clamped to connected monitor bounds).
//   2. Exact global (x, y, width, height) capture from j/clients after drag/resize settle
//      and right before hide/close, persisted to PipGeometryStore as "hyprland-global".
//
// On GNOME, KDE, Sway, offscreen, or when RAVEL_DISABLE_HYPRLAND_PIP_IPC=1 is set, this
// class is a clean zero-overhead no-op and PipWindow runs as a pure standard xdg_toplevel.
class HyprlandPipPlacement : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(QWindow* targetWindow READ targetWindow WRITE setTargetWindow NOTIFY targetWindowChanged)
    Q_PROPERTY(Ravel::PipGeometryStore* geometryStore READ geometryStore WRITE setGeometryStore NOTIFY geometryStoreChanged)
    Q_PROPERTY(bool waylandPlatform READ waylandPlatform NOTIFY hyprlandActiveChanged)
    Q_PROPERTY(bool hyprlandActive READ hyprlandActive NOTIFY hyprlandActiveChanged)
    Q_PROPERTY(int maxWidth READ maxWidth NOTIFY screenBoundsChanged)
    Q_PROPERTY(int maxHeight READ maxHeight NOTIFY screenBoundsChanged)
    Q_PROPERTY(bool placementApplied READ placementApplied NOTIFY placementAppliedChanged)
    Q_PROPERTY(QRect placedRect READ placedRect NOTIFY placementAppliedChanged)

public:
    static constexpr char const* kDefaultPipTitle = "Picture-in-Picture \u2014 Ravel";
    static constexpr int kEdgeMargin = 8;
    static constexpr int kDefaultCornerInset = 24;
    static constexpr int kPollIntervalMs = 40;
    static constexpr int kMaxPollDurationMs = 600;
    static constexpr int kSocketTimeoutMs = 150;
    static constexpr int kSyncCaptureTimeoutMs = 80;
    static constexpr int kMinWidth = PipGeometryStore::kMinWidth;
    static constexpr int kMinHeight = PipGeometryStore::kMinHeight;
    static constexpr int kMaxWidthCap = PipGeometryStore::kMaxWidth;
    static constexpr int kMaxHeightCap = PipGeometryStore::kMaxHeight;

    struct HyprMonitor {
        QString name;
        int x { 0 };
        int y { 0 };
        int width { 0 };
        int height { 0 };
        int reservedLeft { 0 };
        int reservedTop { 0 };
        int reservedRight { 0 };
        int reservedBottom { 0 };
        bool focused { false };
        bool disabled { false };

        QRect fullRect() const { return QRect(x, y, width, height); }
        QRect workAreaRect() const
        {
            int const waX = x + reservedLeft;
            int const waY = y + reservedTop;
            int const waW = std::max(1, width - reservedLeft - reservedRight);
            int const waH = std::max(1, height - reservedTop - reservedBottom);
            return QRect(waX, waY, waW, waH);
        }
    };

    struct HyprClient {
        QString address;
        QString title;
        qint64 pid { -1 };
        int x { 0 };
        int y { 0 };
        int width { 0 };
        int height { 0 };
        bool mapped { false };
        bool hidden { false };
        bool floating { false };
        bool pinned { false };
    };

    explicit HyprlandPipPlacement(QObject* parent = nullptr);
    ~HyprlandPipPlacement() override;

    // Pure capability, JSON parsing, monitor clamping & batch command helpers (unit-tested directly).
    static bool isDisabledByEnvironment();
    static bool resolveHyprlandIpcEnabled(
        bool waylandPlatform,
        bool offscreen,
        bool hasValidSocket,
        bool disabledByEnv);
    static QString resolveHyprlandSocketPath();
    static bool isHyprlandAvailable();

    static QSize maxSizeForScreen(QSize const& screenSize);
    static QSize clampSizeForScreen(QSize const& desiredSize, QSize const& screenSize);
    static QVector<HyprMonitor> parseMonitorsJson(QByteArray const& jsonBytes);
    static std::optional<HyprClient> findPipClientInJson(
        QByteArray const& jsonBytes,
        qint64 expectedPid,
        QString const& expectedTitle);
    static QPoint resolveTargetPosition(
        QVector<HyprMonitor> const& monitors,
        QSize const& pipSize,
        bool hasSavedHyprlandGlobal,
        QPoint const& savedPos);
    static bool isValidHyprlandAddress(QString const& address);
    static QByteArray buildPlacementBatchCommand(
        HyprClient const& client,
        QPoint const& targetPos,
        QSize const& targetSize);
    static QByteArray buildPlacementLuaEvalCommand(
        HyprClient const& client,
        QPoint const& targetPos,
        QSize const& targetSize);
    static bool responseRequiresLuaDispatch(QByteArray const& response);
    static bool isPlacementCommandAccepted(QByteArray const& response, bool isLuaEval);
    static bool clientMatchesTarget(
        HyprClient const& client,
        QString const& expectedAddress,
        QRect const& expectedRect);

    // Local Unix-domain socket IPC helper with strict non-blocking connect/read/write timeout.
    static QByteArray sendIpcCommand(
        QString const& socketPath,
        QByteArray const& command,
        int timeoutMs = kSocketTimeoutMs);

    QWindow* targetWindow() const { return m_targetWindow.data(); }
    void setTargetWindow(QWindow* window);

    PipGeometryStore* geometryStore() const { return m_geometryStore.data(); }
    void setGeometryStore(PipGeometryStore* store);

    bool waylandPlatform() const;
    bool hyprlandActive() const;
    int maxWidth() const { return maxSizeForScreen(currentScreenSize()).width(); }
    int maxHeight() const { return maxSizeForScreen(currentScreenSize()).height(); }
    bool placementApplied() const { return m_placementApplied; }
    QRect placedRect() const { return m_placedRect; }

    Q_INVOKABLE void onPipShown(
        int desiredWidth,
        int desiredHeight,
        bool hasSavedGlobalPos,
        int savedX,
        int savedY,
        bool externallyDocked,
        QRect const& externalRect);
    Q_INVOKABLE void onPipHidden();
    Q_INVOKABLE void notifyUserInteractionStarted();
    Q_INVOKABLE void scheduleGeometryCapture();
    Q_INVOKABLE bool captureGeometryBeforeHide(bool saveImmediately);

    // Deterministic test hooks
    Q_INVOKABLE void setSocketPathOverrideForTesting(QString const& socketPath);
    Q_INVOKABLE void setSimulateWaylandForTesting(bool simulated);
    Q_INVOKABLE void setExpectedPidForTesting(qint64 pid);
    bool pollActiveForTesting() const { return m_pollTimer.isActive() || m_pollQueryInFlight || m_placementDispatchInFlight; }

signals:
    void targetWindowChanged();
    void geometryStoreChanged();
    void hyprlandActiveChanged();
    void screenBoundsChanged();
    void placementAppliedChanged();

private:
    QString effectiveSocketPath() const;
    QString expectedWindowTitle() const;
    qint64 expectedPid() const;
    QSize currentScreenSize() const;
    void invalidateCurrentShow();
    void pollOnce();
    void handlePollResponse(
        quint64 generation,
        QByteArray const& clientsJson,
        QByteArray const& monitorsJson);
    void handlePlacementApplied(quint64 generation, bool ok, QRect const& appliedRect);
    void captureGeometryAsync();
    void applyCapturedClient(HyprClient const& client, bool saveImmediately);

    QPointer<QWindow> m_targetWindow;
    QPointer<PipGeometryStore> m_geometryStore;
    QMetaObject::Connection m_screenChangedConn;

    QString m_socketPathOverride;
    bool m_simulateWaylandForTesting { false };
    qint64 m_expectedPidOverride { -1 };

    std::shared_ptr<std::atomic<bool>> m_alive { std::make_shared<std::atomic<bool>>(true) };
    std::shared_ptr<std::atomic<bool>> m_showToken;
    quint64 m_showGeneration { 0 };
    bool m_cancelledByUserInteraction { false };
    bool m_pollQueryInFlight { false };
    bool m_placementDispatchInFlight { false };
    bool m_captureInFlight { false };
    int m_pollElapsedMs { 0 };

    bool m_externallyDocked { false };
    QSize m_pendingDesiredSize { PipGeometryStore::kDefaultWidth, PipGeometryStore::kDefaultHeight };
    bool m_pendingHasSavedGlobal { false };
    QPoint m_pendingSavedPos;

    bool m_placementApplied { false };
    bool m_hadSavedGlobalOnShow { false };
    QRect m_placedRect;

    QTimer m_pollTimer;
    QTimer m_captureDebounceTimer;
};

}
