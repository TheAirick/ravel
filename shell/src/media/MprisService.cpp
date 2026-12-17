#include "media/MprisService.h"

#include "config/RavelConfig.h"
#include "media/MediaController.h"

#include <QCoreApplication>
#include <QUrl>
#include <QStringList>

#if defined(RAVEL_HAS_QT_DBUS)
#    include <QDBusAbstractAdaptor>
#    include <QDBusConnection>
#    include <QDBusMessage>
#    include <QDBusObjectPath>
#endif

#include <algorithm>
#include <cmath>

namespace Ravel {

#if defined(RAVEL_HAS_QT_DBUS)

namespace {

constexpr auto kMprisObjectPath = "/org/mpris/MediaPlayer2";
constexpr auto kMprisBaseService = "org.mpris.MediaPlayer2.ravel";
constexpr auto kMprisPlayerInterface = "org.mpris.MediaPlayer2.Player";
constexpr auto kDBusPropertiesInterface = "org.freedesktop.DBus.Properties";

class MprisRootAdaptor final : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2")

    Q_PROPERTY(bool CanQuit READ canQuit CONSTANT)
    Q_PROPERTY(bool CanRaise READ canRaise CONSTANT)
    Q_PROPERTY(bool HasTrackList READ hasTrackList CONSTANT)
    Q_PROPERTY(QString Identity READ identity CONSTANT)
    Q_PROPERTY(QString DesktopEntry READ desktopEntry CONSTANT)
    Q_PROPERTY(QStringList SupportedUriSchemes READ supportedUriSchemes CONSTANT)
    Q_PROPERTY(QStringList SupportedMimeTypes READ supportedMimeTypes CONSTANT)

public:
    MprisRootAdaptor(QObject* host, MprisService* service)
        : QDBusAbstractAdaptor(host)
        , m_service(service)
    {
    }

    bool canQuit() const { return false; }
    bool canRaise() const { return true; }
    bool hasTrackList() const { return false; }
    QString identity() const { return QStringLiteral("Ravel"); }
    QString desktopEntry() const { return QStringLiteral("com.ravelbrowser.ravel"); }
    QStringList supportedUriSchemes() const
    {
        return { QStringLiteral("http"), QStringLiteral("https") };
    }
    QStringList supportedMimeTypes() const
    {
        return {
            QStringLiteral("audio/mpeg"),
            QStringLiteral("audio/ogg"),
            QStringLiteral("audio/webm"),
            QStringLiteral("audio/flac"),
            QStringLiteral("audio/mp4"),
            QStringLiteral("video/mp4"),
            QStringLiteral("video/webm"),
        };
    }

public slots:
    void Raise()
    {
        if (m_service)
            m_service->handleRaise();
    }
    void Quit() { }

private:
    QPointer<MprisService> m_service;
};

class MprisPlayerAdaptor final : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2.Player")

    Q_PROPERTY(QString PlaybackStatus READ playbackStatus)
    Q_PROPERTY(QString LoopStatus READ loopStatus)
    Q_PROPERTY(double Rate READ rate)
    Q_PROPERTY(bool Shuffle READ shuffle)
    Q_PROPERTY(QVariantMap Metadata READ metadata)
    Q_PROPERTY(double Volume READ volume WRITE setVolume)
    Q_PROPERTY(qlonglong Position READ position)
    Q_PROPERTY(double MinimumRate READ minimumRate CONSTANT)
    Q_PROPERTY(double MaximumRate READ maximumRate CONSTANT)
    Q_PROPERTY(bool CanGoNext READ canGoNext)
    Q_PROPERTY(bool CanGoPrevious READ canGoPrevious)
    Q_PROPERTY(bool CanPlay READ canPlay)
    Q_PROPERTY(bool CanPause READ canPause)
    Q_PROPERTY(bool CanSeek READ canSeek)
    Q_PROPERTY(bool CanControl READ canControl CONSTANT)

public:
    MprisPlayerAdaptor(QObject* host, MprisService* service)
        : QDBusAbstractAdaptor(host)
        , m_service(service)
    {
        if (m_service) {
            connect(m_service, &MprisService::seekedSignal, this, &MprisPlayerAdaptor::Seeked);
        }
    }

    QString playbackStatus() const { return m_service ? m_service->playbackStatus() : QStringLiteral("Stopped"); }
    QString loopStatus() const { return QStringLiteral("None"); }
    double rate() const { return 1.0; }
    bool shuffle() const { return false; }
    QVariantMap metadata() const { return m_service ? m_service->metadata() : QVariantMap {}; }
    double volume() const { return m_service ? m_service->volume() : 1.0; }
    void setVolume(double v)
    {
        if (m_service)
            m_service->handleSetVolume(v);
    }
    qlonglong position() const { return m_service ? m_service->positionMicroseconds() : 0; }
    double minimumRate() const { return 1.0; }
    double maximumRate() const { return 1.0; }
    bool canGoNext() const { return m_service && m_service->canGoNext(); }
    bool canGoPrevious() const { return m_service && m_service->canGoPrevious(); }
    bool canPlay() const { return m_service && m_service->canPlay(); }
    bool canPause() const { return m_service && m_service->canPause(); }
    bool canSeek() const { return m_service && m_service->canSeek(); }
    bool canControl() const { return true; }

public slots:
    void Next()
    {
        if (m_service)
            m_service->handleNext();
    }
    void Previous()
    {
        if (m_service)
            m_service->handlePrevious();
    }
    void Pause()
    {
        if (m_service)
            m_service->handlePause();
    }
    void PlayPause()
    {
        if (m_service)
            m_service->handlePlayPause();
    }
    void Stop()
    {
        if (m_service)
            m_service->handleStop();
    }
    void Play()
    {
        if (m_service)
            m_service->handlePlay();
    }
    void Seek(qlonglong offset)
    {
        if (m_service)
            m_service->handleSeek(offset);
    }
    void SetPosition(QDBusObjectPath const& trackId, qlonglong position)
    {
        if (m_service)
            m_service->handleSetPosition(trackId.path(), position);
    }
    void OpenUri(QString const&) { }

signals:
    void Seeked(qlonglong Position);

private:
    QPointer<MprisService> m_service;
};

}

#endif

MprisService::MprisService(QObject* parent)
    : QObject(parent)
{
    m_broadcastTimer.setSingleShot(true);
    m_broadcastTimer.setInterval(100);
    connect(&m_broadcastTimer, &QTimer::timeout, this, &MprisService::broadcastChangedProperties);
    connectConfigSignals();
}

MprisService::~MprisService()
{
    m_broadcastTimer.stop();
    unregisterFromBus();
    for (auto const& c : m_mediaConns)
        disconnect(c);
    if (m_configConn)
        disconnect(m_configConn);
}

bool MprisService::isDisabledByEnvironment()
{
    if (!qEnvironmentVariableIsSet("RAVEL_DISABLE_MPRIS"))
        return false;
    QString const raw = qEnvironmentVariable("RAVEL_DISABLE_MPRIS").trimmed().toLower();
    return !raw.isEmpty() && raw != QStringLiteral("0") && raw != QStringLiteral("false");
}

RavelConfig* MprisService::effectiveConfig() const
{
    return m_configOverride ? m_configOverride.data() : RavelConfig::instance();
}

void MprisService::setConfigForTesting(RavelConfig* cfg)
{
    m_configOverride = cfg;
    connectConfigSignals();
    syncRegistration();
}

void MprisService::connectConfigSignals()
{
    if (m_configConn) {
        disconnect(m_configConn);
        m_configConn = {};
    }
    if (auto* cfg = effectiveConfig()) {
        m_configConn = connect(cfg, &RavelConfig::configChanged, this, &MprisService::syncRegistration);
    }
}

MediaController* MprisService::mediaController() const
{
    return m_media.data();
}

void MprisService::setMediaController(MediaController* controller)
{
    if (m_media == controller)
        return;
    for (auto const& c : m_mediaConns)
        disconnect(c);
    m_mediaConns.clear();
    m_media = controller;
    connectMediaSignals();
    emit mediaControllerChanged();
    syncRegistration();
    schedulePropertyBroadcast();
}

void MprisService::connectMediaSignals()
{
    if (!m_media)
        return;
    m_mediaConns.append(connect(m_media, &MediaController::playbackStateChanged, this, &MprisService::schedulePropertyBroadcast));
    m_mediaConns.append(connect(m_media, &MediaController::metadataChanged, this, &MprisService::schedulePropertyBroadcast));
    m_mediaConns.append(connect(m_media, &MediaController::volumeChanged, this, &MprisService::schedulePropertyBroadcast));
    m_mediaConns.append(connect(m_media, &MediaController::mediaChanged, this, &MprisService::schedulePropertyBroadcast));
    m_mediaConns.append(connect(m_media, &MediaController::seeked, this, [this](double posSec) {
        if (!exposesMedia())
            return;
        qlonglong const posUs = std::max<qlonglong>(0, static_cast<qlonglong>(std::llround(posSec * 1000000.0)));
        emit seekedSignal(posUs);
    }));
}

// RAV-30 review: media from a Sandboxed or Automation Space, a private session or an assistant tab
// never leaves Ravel's window. MPRIS shows no track for it, and no D-Bus client (desktop widgets,
// Dynamic Island, media keys) can play, wake or reload such a tab.
bool MprisService::exposesMedia() const
{
    return m_media && m_media->hasMedia() && !m_media->primaryIsPrivate();
}

QString MprisService::playbackStatus() const
{
    if (!exposesMedia())
        return QStringLiteral("Stopped");
    return m_media->isPlaying() ? QStringLiteral("Playing") : QStringLiteral("Paused");
}

QString MprisService::currentTrackIdPath() const
{
    if (!exposesMedia() || m_media->mediaTabId() < 0)
        return QStringLiteral("/org/mpris/MediaPlayer2/TrackList/NoTrack");
    return QStringLiteral("/org/ravel/track/%1").arg(m_media->mediaTabId());
}

QVariantMap MprisService::metadata() const
{
    QVariantMap map;
#if defined(RAVEL_HAS_QT_DBUS)
    map.insert(QStringLiteral("mpris:trackid"), QVariant::fromValue(QDBusObjectPath(currentTrackIdPath())));
#else
    map.insert(QStringLiteral("mpris:trackid"), currentTrackIdPath());
#endif
    if (!exposesMedia())
        return map;

    if (!m_media->title().isEmpty())
        map.insert(QStringLiteral("xesam:title"), m_media->title());
    if (!m_media->artist().isEmpty())
        map.insert(QStringLiteral("xesam:artist"), QStringList { m_media->artist() });
    QString const art = m_media->artworkUrl().trimmed();
    if (!art.isEmpty()) {
        QUrl const artUrl(art);
        QString const scheme = artUrl.scheme().toLower();
        if (artUrl.isValid() && !artUrl.isRelative() && !artUrl.host().isEmpty()
            && (scheme == QStringLiteral("https") || scheme == QStringLiteral("http"))) {
            map.insert(QStringLiteral("mpris:artUrl"), art);
        }
    }
    if (!m_media->isLiveStream() && m_media->durationSec() > 0.0) {
        qlonglong const lenUs = static_cast<qlonglong>(std::llround(m_media->durationSec() * 1000000.0));
        map.insert(QStringLiteral("mpris:length"), lenUs);
    }
    return map;
}

double MprisService::volume() const
{
    if (!m_media || m_media->primaryIsPrivate())
        return 1.0;
    return m_media->isMuted() ? 0.0 : std::clamp(static_cast<double>(m_media->volume()), 0.0, 1.0);
}

qlonglong MprisService::positionMicroseconds() const
{
    if (!exposesMedia())
        return 0;
    return std::max<qlonglong>(0, static_cast<qlonglong>(std::llround(m_media->positionSec() * 1000000.0)));
}

bool MprisService::canGoNext() const
{
    return exposesMedia() && m_media->canGoNext();
}

bool MprisService::canGoPrevious() const
{
    return exposesMedia() && m_media->canGoPrevious();
}

bool MprisService::canPlay() const
{
    return exposesMedia();
}

bool MprisService::canPause() const
{
    return exposesMedia();
}

bool MprisService::canSeek() const
{
    return exposesMedia() && m_media->canSeek();
}

void MprisService::handleRaise()
{
    if (!m_media)
        return;
    if (exposesMedia())
        m_media->focusMediaTab();
    else
        emit m_media->raiseWindowRequested();
}

void MprisService::handlePlay()
{
    if (exposesMedia())
        m_media->play();
}

void MprisService::handlePause()
{
    if (exposesMedia())
        m_media->pause();
}

void MprisService::handlePlayPause()
{
    if (exposesMedia())
        m_media->togglePlayPause();
}

void MprisService::handleStop()
{
    if (exposesMedia())
        m_media->stop();
}

void MprisService::handleNext()
{
    if (exposesMedia())
        m_media->nextTrack();
}

void MprisService::handlePrevious()
{
    if (exposesMedia())
        m_media->previousTrack();
}

void MprisService::handleSeek(qlonglong offsetUs)
{
    if (exposesMedia())
        m_media->seekBy(static_cast<double>(offsetUs) / 1000000.0);
}

void MprisService::handleSetPosition(QString const& trackIdPath, qlonglong positionUs)
{
    if (!exposesMedia())
        return;
    if (trackIdPath != currentTrackIdPath())
        return;
    m_media->seekTo(std::max(0.0, static_cast<double>(positionUs) / 1000000.0));
}

void MprisService::handleSetVolume(double vol)
{
    if (!exposesMedia() || !std::isfinite(vol))
        return;
    double const clamped = std::clamp(vol, 0.0, 1.0);
    if (clamped <= 0.0001) {
        m_media->setMuted(true);
    } else {
        m_media->setVolume(clamped);
    }
}

void MprisService::syncRegistration()
{
    auto* cfg = effectiveConfig();
    bool const wantMpris = m_media != nullptr
        && (!cfg || cfg->mediaMpris())
        && !isDisabledByEnvironment();

    if (wantMpris) {
        if (!m_active)
            registerOnBus();
    } else {
        if (m_active)
            unregisterFromBus();
    }
}

void MprisService::registerOnBus()
{
#if defined(RAVEL_HAS_QT_DBUS)
    if (m_active)
        return;

    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return;

    if (!m_dbusHost) {
        m_dbusHost = new QObject(this);
        new MprisRootAdaptor(m_dbusHost, this);
        new MprisPlayerAdaptor(m_dbusHost, this);
    }

    if (!bus.registerObject(QString::fromLatin1(kMprisObjectPath), m_dbusHost)) {
        return;
    }

    QString registeredName = QString::fromLatin1(kMprisBaseService);
    if (!bus.registerService(registeredName)) {
        registeredName = QStringLiteral("%1.instance%2")
                             .arg(QString::fromLatin1(kMprisBaseService))
                             .arg(QCoreApplication::applicationPid());
        if (!bus.registerService(registeredName)) {
            bus.unregisterObject(QString::fromLatin1(kMprisObjectPath));
            return;
        }
    }

    m_serviceName = registeredName;
    m_active = true;
    m_lastBroadcastProps = collectPlayerProperties();
    emit activeChanged();
    emit stateSynced();
#endif
}

void MprisService::unregisterFromBus()
{
#if defined(RAVEL_HAS_QT_DBUS)
    if (!m_active)
        return;

    QDBusConnection bus = QDBusConnection::sessionBus();
    if (bus.isConnected()) {
        if (!m_serviceName.isEmpty())
            bus.unregisterService(m_serviceName);
        bus.unregisterObject(QString::fromLatin1(kMprisObjectPath));
    }
    m_serviceName.clear();
    m_active = false;
    m_lastBroadcastProps.clear();
    emit activeChanged();
#endif
}

QVariantMap MprisService::collectPlayerProperties() const
{
    QVariantMap props;
    props.insert(QStringLiteral("PlaybackStatus"), playbackStatus());
    props.insert(QStringLiteral("Metadata"), metadata());
    props.insert(QStringLiteral("Volume"), volume());
    props.insert(QStringLiteral("CanGoNext"), canGoNext());
    props.insert(QStringLiteral("CanGoPrevious"), canGoPrevious());
    props.insert(QStringLiteral("CanPlay"), canPlay());
    props.insert(QStringLiteral("CanPause"), canPause());
    props.insert(QStringLiteral("CanSeek"), canSeek());
    return props;
}

void MprisService::schedulePropertyBroadcast()
{
    emit stateSynced();
    if (!m_active)
        return;
    if (!m_broadcastTimer.isActive())
        m_broadcastTimer.start();
}

void MprisService::flushPropertyChangesNow()
{
    m_broadcastTimer.stop();
    broadcastChangedProperties();
}

void MprisService::broadcastChangedProperties()
{
#if defined(RAVEL_HAS_QT_DBUS)
    if (!m_active)
        return;

    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return;

    QVariantMap const current = collectPlayerProperties();
    QVariantMap changed;
    for (auto it = current.constBegin(); it != current.constEnd(); ++it) {
        auto prevIt = m_lastBroadcastProps.constFind(it.key());
        if (prevIt == m_lastBroadcastProps.constEnd() || prevIt.value() != it.value())
            changed.insert(it.key(), it.value());
    }
    if (changed.isEmpty())
        return;

    m_lastBroadcastProps = current;

    QDBusMessage signal = QDBusMessage::createSignal(
        QString::fromLatin1(kMprisObjectPath),
        QString::fromLatin1(kDBusPropertiesInterface),
        QStringLiteral("PropertiesChanged"));
    signal << QString::fromLatin1(kMprisPlayerInterface) << changed << QStringList {};
    bus.send(signal);
#endif
}

}

#if defined(RAVEL_HAS_QT_DBUS)
#    include "MprisService.moc"
#endif
