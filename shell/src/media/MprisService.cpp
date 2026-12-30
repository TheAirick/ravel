#include "media/MediaSeconds.h"
#include "media/MprisService.h"

#include "config/RavelConfig.h"
#include "media/MediaController.h"

#include <QCoreApplication>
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

namespace {

qlonglong microseconds(double seconds)
{
    return std::llround(boundedMediaSeconds(seconds) * 1'000'000.0);
}

QString singleLine(QString const& value)
{
    QString text = value.left(256);
    for (auto& ch : text) {
        if (ch.category() == QChar::Other_Control || ch.isSpace())
            ch = QLatin1Char(' ');
    }
    if (!text.isEmpty() && text.back().isHighSurrogate())
        text.chop(1);
    return text.simplified();
}

}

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
    // RAV-62: MPRIS follows MediaController's own pick (mprisTabId), not the sidebar's front card.
    m_mediaConns.append(connect(m_media, &MediaController::mprisChanged, this, [this]() {
        int const tabId = m_media ? m_media->mprisTabId() : -1;
        if (tabId != m_lastMprisTabId) {
            // Another item, or none (it may have just become private: an assistant took over its
            // tab, or its Space was made Sandboxed). Say so on the bus now, not after the batch delay.
            m_lastMprisTabId = tabId;
            flushPropertyChangesNow();
            return;
        }
        schedulePropertyBroadcast();
    }));
    m_mediaConns.append(connect(m_media, &MediaController::mprisSeeked, this, [this](double posSec) {
        if (!exposesMedia())
            return;
        qlonglong const posUs = microseconds(posSec);
        emit seekedSignal(posUs);
    }));
}

// RAV-30 review: media from a Sandboxed or Automation Space, a private session or an assistant tab
// never leaves Ravel's window. MPRIS shows no track for it, and no D-Bus client (desktop widgets,
// Dynamic Island, media keys) can play, wake or reload such a tab.
// RAV-62: MediaController::mprisTabId never names private media; the check stays here too, so a
// stale pick can't publish it either.
bool MprisService::exposesMedia() const
{
    if (!m_media)
        return false;
    int const tabId = m_media->mprisTabId();
    return tabId >= 0 && !m_media->isPrivateMediaTab(tabId);
}

MediaController::ItemView MprisService::view() const
{
    MediaController::ItemView v;
    if (exposesMedia())
        m_media->itemView(m_media->mprisTabId(), v);
    return v;
}

int MprisService::controlledTabId() const
{
    return exposesMedia() ? m_media->mprisTabId() : -1;
}

QString MprisService::playbackStatus() const
{
    if (!exposesMedia())
        return QStringLiteral("Stopped");
    return view().isPlaying ? QStringLiteral("Playing") : QStringLiteral("Paused");
}

QString MprisService::currentTrackIdPath() const
{
    if (!exposesMedia())
        return QStringLiteral("/org/mpris/MediaPlayer2/TrackList/NoTrack");
    return QStringLiteral("/org/ravel/track/%1").arg(m_media->mprisTabId());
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

    MediaController::ItemView const v = view();
    if (!v.title.isEmpty())
        map.insert(QStringLiteral("xesam:title"), singleLine(v.title));
    if (!v.artist.isEmpty())
        map.insert(QStringLiteral("xesam:artist"), QStringList { singleLine(v.artist) });
    // ItemView excludes private tabs and carries only validated, inline PNGs.
    if (v.artworkUrl.startsWith(QStringLiteral("data:image/png;base64,")))
        map.insert(QStringLiteral("mpris:artUrl"), v.artworkUrl);
    if (!v.isLiveStream && v.durationSec > 0.0) {
        qlonglong const lenUs = microseconds(v.durationSec);
        map.insert(QStringLiteral("mpris:length"), lenUs);
    }
    return map;
}

double MprisService::volume() const
{
    if (!exposesMedia())
        return 1.0;
    MediaController::ItemView const v = view();
    return v.isMuted ? 0.0 : std::clamp(v.volume, 0.0, 1.0);
}

qlonglong MprisService::positionMicroseconds() const
{
    if (!exposesMedia())
        return 0;
    return microseconds(view().positionSec);
}

bool MprisService::canGoNext() const
{
    return exposesMedia() && view().canGoNext;
}

bool MprisService::canGoPrevious() const
{
    return exposesMedia() && view().canGoPrevious;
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
    return exposesMedia() && view().canSeek;
}

void MprisService::handleRaise()
{
    if (!m_media)
        return;
    if (exposesMedia())
        m_media->focusTab(controlledTabId());
    else
        emit m_media->raiseWindowRequested();
}

void MprisService::handlePlay()
{
    if (exposesMedia())
        m_media->playTab(controlledTabId());
}

void MprisService::handlePause()
{
    if (exposesMedia())
        m_media->pauseTab(controlledTabId());
}

void MprisService::handlePlayPause()
{
    if (exposesMedia())
        m_media->togglePlayPauseTab(controlledTabId());
}

void MprisService::handleStop()
{
    if (exposesMedia())
        m_media->stopTab(controlledTabId());
}

void MprisService::handleNext()
{
    if (exposesMedia())
        m_media->nextTrackTab(controlledTabId());
}

void MprisService::handlePrevious()
{
    if (exposesMedia())
        m_media->previousTrackTab(controlledTabId());
}

void MprisService::handleSeek(qlonglong offsetUs)
{
    if (canSeek())
        m_media->seekByTab(controlledTabId(), static_cast<double>(offsetUs) / 1000000.0);
}

void MprisService::handleSetPosition(QString const& trackIdPath, qlonglong positionUs)
{
    if (!canSeek())
        return;
    if (trackIdPath != currentTrackIdPath())
        return;
    m_media->seekToTab(controlledTabId(), std::max(0.0, static_cast<double>(positionUs) / 1000000.0));
}

void MprisService::handleSetVolume(double vol)
{
    if (!exposesMedia() || !std::isfinite(vol))
        return;
    double const clamped = std::clamp(vol, 0.0, 1.0);
    if (clamped <= 0.0001) {
        m_media->setMutedTab(controlledTabId(), true);
    } else {
        m_media->setVolumeTab(controlledTabId(), clamped);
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
