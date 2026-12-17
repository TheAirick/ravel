#pragma once

#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QTimer>
#include <QVariantMap>

#include "media/MediaController.h"

Q_MOC_INCLUDE("config/RavelConfig.h")
Q_MOC_INCLUDE("media/MediaController.h")

namespace Ravel {

class MediaController;
class RavelConfig;

// Standard Linux MPRIS v2 D-Bus service (org.mpris.MediaPlayer2.ravel) wired two-way
// to MediaController. Automatically integrates with RunicOS Dynamic Island, playerctl,
// Waybar, Hyprpanel, GNOME, and KDE with zero desktop-specific hardcoding.
// Disables cleanly with zero errors/hangs when media.mpris = false, RAVEL_DISABLE_MPRIS=1,
// or when no D-Bus session bus is reachable (e.g. offscreen CI).
class MprisService : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(Ravel::MediaController* mediaController READ mediaController WRITE setMediaController NOTIFY mediaControllerChanged)
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)
    Q_PROPERTY(QString serviceName READ serviceName NOTIFY activeChanged)
    Q_PROPERTY(QString playbackStatus READ playbackStatus NOTIFY stateSynced)
    Q_PROPERTY(QVariantMap metadata READ metadata NOTIFY stateSynced)

public:
    explicit MprisService(QObject* parent = nullptr);
    ~MprisService() override;

    static bool isDisabledByEnvironment();

    MediaController* mediaController() const;
    void setMediaController(MediaController* controller);

    RavelConfig* effectiveConfig() const;
    Q_INVOKABLE void setConfigForTesting(Ravel::RavelConfig* cfg);

    bool active() const { return m_active; }
    QString serviceName() const { return m_serviceName; }

    // Pure snapshot helpers (also used by QDBusAbstractAdaptor & unit tests)
    QString playbackStatus() const;
    QVariantMap metadata() const;
    QString currentTrackIdPath() const;
    double volume() const;
    qlonglong positionMicroseconds() const;
    bool canGoNext() const;
    bool canGoPrevious() const;
    bool canPlay() const;
    bool canPause() const;
    bool canSeek() const;
    bool canControl() const { return true; }

    // Invoked by D-Bus adaptors
    // RAV-62: MPRIS shows MediaController::mprisTabId (the audible item across Spaces, never
    // private media). False while there is none.
    bool exposesMedia() const;
    // The tab media keys and D-Bus commands control (-1: none).
    int controlledTabId() const;

    void handleRaise();
    void handlePlay();
    void handlePause();
    void handlePlayPause();
    void handleStop();
    void handleNext();
    void handlePrevious();
    void handleSeek(qlonglong offsetUs);
    void handleSetPosition(QString const& trackIdPath, qlonglong positionUs);
    void handleSetVolume(double vol);

    Q_INVOKABLE void syncRegistration();
    Q_INVOKABLE void flushPropertyChangesNow();

signals:
    void mediaControllerChanged();
    void activeChanged();
    void stateSynced();
    void seekedSignal(qlonglong positionUs);

private:
    void connectConfigSignals();
    void connectMediaSignals();
    void registerOnBus();
    void unregisterFromBus();
    void schedulePropertyBroadcast();
    void broadcastChangedProperties();
    QVariantMap collectPlayerProperties() const;
    MediaController::ItemView view() const;

    QPointer<MediaController> m_media;
    QPointer<RavelConfig> m_configOverride;
    QMetaObject::Connection m_configConn;
    QVector<QMetaObject::Connection> m_mediaConns;

    QObject* m_dbusHost { nullptr };
    bool m_active { false };
    QString m_serviceName;
    QTimer m_broadcastTimer;
    QVariantMap m_lastBroadcastProps;
    int m_lastMprisTabId { -1 };
};

}
