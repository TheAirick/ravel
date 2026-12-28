#pragma once

#include "media/PipOptions.h"

#include <QAbstractListModel>
#include <QJsonObject>
#include <QColor>
#include <QElapsedTimer>
#include <QHash>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <QVector>

#include <functional>

Q_MOC_INCLUDE("config/RavelConfig.h")
Q_MOC_INCLUDE("model/TabManager.h")

namespace Ravel {

class RavelConfig;
class RavelWebViewItem;
class TabManager;

// RAV-62: one row of the sidebar player's stack (MediaController::visibleItems).
struct MediaItemRow {
    int tabId { -1 };
    QString title;
    QString artist;
    QString artworkUrl;
    QString faviconSource;
    bool isPlaying { false };
    // Playing, or paused less than MediaController::kPauseHoldMs ago (a seek or a track change).
    bool playingHeld { false };
    int state { 0 }; // MediaController::ItemState
    double positionSec { 0.0 };
    double durationSec { 0.0 };
    bool isLiveStream { false };
    bool hasVideo { false };
    bool isInPip { false };
    QString workspaceId; // "" for an Essential whose origin Space is unknown or private
    bool isEssential { false };
    bool fromOtherSpace { false };
    QString spaceName;
    QColor spaceAccent;
    QString spaceIcon;
    QString resumeHint;

    bool operator==(MediaItemRow const&) const = default;
};

// RAV-62: the items the window's sidebar player shows in the current Space, front card first
// (§5.2-5.4 of docs/design/rav-62/options.md). Rows move, insert and remove in place so the stack
// can animate; a value change is a dataChanged on that row only.
class MediaItemsModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
    enum Roles {
        TabIdRole = Qt::UserRole + 1,
        TitleRole,
        ArtistRole,
        ArtworkUrlRole,
        FaviconSourceRole,
        IsPlayingRole,
        PlayingHeldRole,
        StateRole,
        PositionSecRole,
        DurationSecRole,
        IsLiveStreamRole,
        HasVideoRole,
        IsInPipRole,
        WorkspaceIdRole,
        IsEssentialRole,
        FromOtherSpaceRole,
        SpaceNameRole,
        SpaceAccentRole,
        SpaceIconRole,
        ResumeHintRole,
    };

    explicit MediaItemsModel(QObject* parent = nullptr);

    int rowCount(QModelIndex const& parent = QModelIndex()) const override;
    QVariant data(QModelIndex const& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return static_cast<int>(m_rows.size()); }
    QVector<MediaItemRow> const& rows() const { return m_rows; }
    Q_INVOKABLE QVariantMap get(int row) const;
    void setRows(QVector<MediaItemRow> const& rows);

signals:
    void countChanged();

private:
    QVector<MediaItemRow> m_rows;
};

// Engine-agnostic multi-tab media playback controller & Auto-PiP coordinator.
// Observes audio/media activity across live tabs in TabManager without forking LibWeb:
// listens to Ladybird's PlayingAudio tab indicator and runs lightweight JSON media probes
// ONLY on tabs with active or recent media (zero overhead on idle or unloaded tabs).
class MediaController : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(Ravel::TabManager* tabManager READ tabManager WRITE setTabManager NOTIFY tabManagerChanged)
    Q_PROPERTY(bool hasMedia READ hasMedia NOTIFY mediaChanged)
    Q_PROPERTY(bool visibleInTray READ visibleInTray NOTIFY visibleInTrayChanged)
    Q_PROPERTY(int mediaTabId READ mediaTabId NOTIFY mediaChanged)
    Q_PROPERTY(QString title READ title NOTIFY metadataChanged)
    Q_PROPERTY(QString artist READ artist NOTIFY metadataChanged)
    Q_PROPERTY(QString artworkUrl READ artworkUrl NOTIFY metadataChanged)
    Q_PROPERTY(QString faviconSource READ faviconSource NOTIFY metadataChanged)
    Q_PROPERTY(bool isPlaying READ isPlaying NOTIFY playbackStateChanged)
    Q_PROPERTY(bool isMuted READ isMuted NOTIFY volumeChanged)
    Q_PROPERTY(qreal volume READ volume NOTIFY volumeChanged)
    Q_PROPERTY(qreal positionSec READ positionSec NOTIFY positionChanged)
    Q_PROPERTY(qreal durationSec READ durationSec NOTIFY metadataChanged)
    Q_PROPERTY(bool isLiveStream READ isLiveStream NOTIFY metadataChanged)
    Q_PROPERTY(bool hasVideo READ hasVideo NOTIFY mediaChanged)
    Q_PROPERTY(bool canSeek READ canSeek NOTIFY mediaChanged)
    Q_PROPERTY(int videoWidth READ videoWidth NOTIFY mediaChanged)
    Q_PROPERTY(int videoHeight READ videoHeight NOTIFY mediaChanged)
    Q_PROPERTY(bool canGoNext READ canGoNext NOTIFY mediaChanged)
    Q_PROPERTY(bool canGoPrevious READ canGoPrevious NOTIFY mediaChanged)
    Q_PROPERTY(bool dismissed READ dismissed NOTIFY visibleInTrayChanged)
    // RAV-30: whether the media's tab is asleep and what Play does about it, in plain words.
    // "" (awake) | "asleep" (frozen or unloaded: Play wakes it where it is) | "waking" |
    // "tap-to-resume" (the page wouldn't start without a click: Play takes you to the tab).
    Q_PROPERTY(QString resumeState READ resumeState NOTIFY mediaChanged)
    Q_PROPERTY(QString resumeHint READ resumeHint NOTIFY mediaChanged)
    // RAV-30 review: the media shown comes from a Sandboxed or Automation Space, a private session or
    // an assistant tab. It stays in Ravel's own window; MPRIS (and so the desktop's media widgets,
    // Dynamic Island and media keys over D-Bus) sees no track and can't control it.
    Q_PROPERTY(bool primaryIsPrivate READ primaryIsPrivate NOTIFY mediaChanged)

    // RAV-62: media across Spaces. The single-item properties above describe the primary item:
    // the sidebar's front card when the player shows (visibleInTray), otherwise the most relevant
    // item of this window (playing first, then the most recent). visibleItems is the stack, front
    // card first; mprisTabId is what MPRIS and media keys control (never private media).
    Q_PROPERTY(QAbstractItemModel* visibleItems READ visibleItems CONSTANT)
    Q_PROPERTY(int itemCount READ itemCount NOTIFY itemsChanged)
    Q_PROPERTY(QString frontWorkspaceId READ frontWorkspaceId NOTIFY frontChanged)
    Q_PROPERTY(bool frontFromOtherSpace READ frontFromOtherSpace NOTIFY frontChanged)
    Q_PROPERTY(bool frontIsEssential READ frontIsEssential NOTIFY frontChanged)
    Q_PROPERTY(bool frontPlayingHeld READ frontPlayingHeld NOTIFY frontChanged)
    Q_PROPERTY(QString frontSpaceName READ frontSpaceName NOTIFY frontChanged)
    Q_PROPERTY(QColor frontSpaceAccent READ frontSpaceAccent NOTIFY frontChanged)
    Q_PROPERTY(int frontState READ frontState NOTIFY frontChanged)
    Q_PROPERTY(bool frontIsInPip READ frontIsInPip NOTIFY frontChanged)
    // Space ids with something playing in this window, from every item (whatever the Playing media
    // setting), never Sandboxed or Automation Spaces, assistant tabs or private sessions. Essentials
    // tint the Space they were started (or last played) from, if known and public.
    // A pause shorter than kPauseHoldMs doesn't change it.
    Q_PROPERTY(QStringList playingWorkspaceIds READ playingWorkspaceIds NOTIFY playingWorkspaceIdsChanged)
    Q_PROPERTY(int mprisTabId READ mprisTabId NOTIFY mprisChanged)
    // While the stack is open (hovered) or the scrubber is dragged, nothing reorders (§5.4).
    Q_PROPERTY(bool orderFrozen READ orderFrozen WRITE setOrderFrozen NOTIFY orderFrozenChanged)

    // Picture-in-Picture & Auto-PiP state
    Q_PROPERTY(bool pipExternallyDocked READ pipExternallyDocked NOTIFY pipStateChanged)
    Q_PROPERTY(bool pipNoFocus READ pipNoFocus NOTIFY pipStateChanged)
    Q_PROPERTY(bool pipHasExternalRect READ pipHasExternalRect NOTIFY pipStateChanged)
    Q_PROPERTY(QRect pipExternalRect READ pipExternalRect NOTIFY pipStateChanged)
    Q_PROPERTY(bool pipActive READ pipActive NOTIFY pipStateChanged)
    Q_PROPERTY(int pipTabId READ pipTabId NOTIFY pipStateChanged)
    Q_PROPERTY(QString pipTitle READ pipTitle NOTIFY pipStateChanged)
    Q_PROPERTY(QString pipArtist READ pipArtist NOTIFY pipStateChanged)
    Q_PROPERTY(bool pipIsPlaying READ pipIsPlaying NOTIFY pipStateChanged)
    Q_PROPERTY(bool pipIsMuted READ pipIsMuted NOTIFY pipStateChanged)
    Q_PROPERTY(qreal pipPositionSec READ pipPositionSec NOTIFY pipStateChanged)
    Q_PROPERTY(qreal pipDurationSec READ pipDurationSec NOTIFY pipStateChanged)
    Q_PROPERTY(bool pipIsLiveStream READ pipIsLiveStream NOTIFY pipStateChanged)
    Q_PROPERTY(bool pipCanSeek READ pipCanSeek NOTIFY pipStateChanged)
    Q_PROPERTY(qreal pipVideoAspectRatio READ pipVideoAspectRatio NOTIFY pipStateChanged)
    Q_PROPERTY(QString pipResumeState READ pipResumeState NOTIFY pipStateChanged)
    Q_PROPERTY(QString pipResumeHint READ pipResumeHint NOTIFY pipStateChanged)
    Q_PROPERTY(bool autoPipEnabled READ autoPipEnabled WRITE setAutoPipEnabled NOTIFY autoPipEnabledChanged)
    Q_PROPERTY(bool deferPipCssRestore READ deferPipCssRestore WRITE setDeferPipCssRestore NOTIFY deferPipCssRestoreChanged)

public:
    // RAV-62 (RAV-30 review follow-up): what a media item is doing, for the stack's cards.
    enum class ItemState {
        Playing,
        Paused,
        Asleep, // frozen or unloaded: Play wakes it where it is
        Waking,
        TapToResume,
    };
    Q_ENUM(ItemState)

    // A pause has to last this long before the funnel retracts, the chip comes back and the
    // Space's dot loses its media colour (Motion.mediaFunnelPauseHold).
    static constexpr qint64 kPauseHoldMs = 300;
    static constexpr qint64 kKeepPausedHourMs = 60LL * 60 * 1000;
    static constexpr qint64 kKeepPausedDayMs = 24LL * 60 * 60 * 1000;
    // After × on a playing item, its own late "still playing" reports don't bring it back.
    static constexpr qint64 kDismissSettleMs = 1500;
    // RAV-62: cumulative audible play time required before non-user-paused media qualifies for the player.
    static constexpr qint64 kMinPlayedMs = 10'000;
    // RAV-62: on-screen sounds under 5 s (Chromium IsControllable floor) never hide paused cards.
    static constexpr double kMinOnScreenDurationSec = 5.0;
    static constexpr qint64 kMinOnScreenMs = 5'000;
    // RAV-62 Rule 7: ended media stays for 2.5 s in case a playlist/autoplay starts the next item.
    static constexpr qint64 kEndedGraceMs = 2500;

    // What MPRIS needs to know about one item.
    struct ItemView {
        int tabId { -1 };
        QString title;
        QString artist;
        QString artworkUrl;
        bool isPlaying { false };
        bool isMuted { false };
        double volume { 1.0 };
        double positionSec { 0.0 };
        double durationSec { 0.0 };
        bool isLiveStream { false };
        bool canSeek { false };
        bool canGoNext { false };
        bool canGoPrevious { false };
        bool operator==(ItemView const&) const = default;
    };

    explicit MediaController(QObject* parent = nullptr);
    ~MediaController() override;

    TabManager* tabManager() const;
    void setTabManager(TabManager* manager);

    RavelConfig* effectiveConfig() const;
    Q_INVOKABLE void setConfigForTesting(Ravel::RavelConfig* cfg);

    bool hasMedia() const { return m_hasMedia; }
    bool visibleInTray() const;
    int mediaTabId() const { return m_mediaTabId; }
    QString title() const { return m_title; }
    QString artist() const { return m_artist; }
    QString artworkUrl() const { return m_artworkUrl; }
    QString faviconSource() const { return m_faviconSource; }
    bool isPlaying() const { return m_isPlaying; }
    bool isMuted() const { return m_isMuted; }
    qreal volume() const { return m_volume; }
    qreal positionSec() const { return m_positionSec; }
    qreal durationSec() const { return m_durationSec; }
    bool isLiveStream() const { return m_isLiveStream; }
    bool hasVideo() const { return m_hasVideo; }
    bool canSeek() const { return m_canSeek; }
    int videoWidth() const { return m_videoWidth; }
    int videoHeight() const { return m_videoHeight; }
    bool canGoNext() const { return m_canGoNext; }
    bool canGoPrevious() const { return m_canGoPrevious; }
    bool dismissed() const { return m_dismissed; }
    QString resumeState() const { return m_resumeState; }
    QString resumeHint() const { return m_resumeHint; }
    bool primaryIsPrivate() const { return m_hasMedia && isPrivateMediaTab(m_mediaTabId); }

    // RAV-62
    QAbstractItemModel* visibleItems() const { return m_items; }
    MediaItemsModel* itemsModel() const { return m_items; }
    int itemCount() const { return m_items->count(); }
    QString frontWorkspaceId() const { return m_front.workspaceId; }
    bool frontFromOtherSpace() const { return m_front.fromOtherSpace; }
    bool frontIsEssential() const { return m_front.isEssential; }
    bool frontPlayingHeld() const { return m_front.playingHeld; }
    QString frontSpaceName() const { return m_front.spaceName; }
    QColor frontSpaceAccent() const { return m_front.spaceAccent; }
    int frontState() const { return m_front.state; }
    bool frontIsInPip() const { return m_front.isInPip; }
    QStringList playingWorkspaceIds() const { return m_playingWorkspaceIds; }
    int mprisTabId() const { return m_mprisTabId; }
    bool orderFrozen() const { return m_orderFrozen; }
    void setOrderFrozen(bool frozen);
    // The front-to-back tab ids of the stack.
    QVector<int> visibleTabIds() const;
    // Whether this tab's media is playing (or waking to play), whichever card or Space it is in.
    Q_INVOKABLE bool isTabPlaying(int tabId) const;
    // MPRIS's view of a tab's media; false if the controller doesn't know it.
    bool itemView(int tabId, ItemView& out) const;
    // Media in this tab never leaves Ravel's window (see primaryIsPrivate).
    Q_INVOKABLE bool isPrivateMediaTab(int tabId) const;

    bool pipExternallyDocked() const { return m_pipOptions.externallyDocked; }
    bool pipNoFocus() const { return m_pipOptions.noFocus; }
    bool pipHasExternalRect() const { return m_pipOptions.rect.isValid(); }
    QRect pipExternalRect() const { return m_pipOptions.rect; }
    bool hasPipCandidate() const { return pipCandidate() >= 0; }
    QJsonObject pipStateJson() const;
    QJsonObject handlePipRequest(QString const& action, PipOptions const& options = {});
    bool pipActive() const { return m_pipActive; }
    int pipTabId() const { return m_pipTabId; }
    QString pipTitle() const;
    QString pipArtist() const;
    bool pipIsPlaying() const;
    bool pipIsMuted() const;
    qreal pipPositionSec() const;
    qreal pipDurationSec() const;
    bool pipIsLiveStream() const;
    bool pipCanSeek() const;
    qreal pipVideoAspectRatio() const;
    QString pipResumeState() const;
    QString pipResumeHint() const;
    bool autoPipEnabled() const;
    void setAutoPipEnabled(bool enabled);
    bool deferPipCssRestore() const { return m_deferPipCssRestore; }
    void setDeferPipCssRestore(bool defer);
    bool hasPendingPipCssRestoreForTesting() const { return m_pendingCssRestoreTabId >= 0; }

    // Primary media transport controls (Mini Media Player + MPRIS)
    Q_INVOKABLE void togglePlayPause();
    Q_INVOKABLE void play();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void seekBy(double deltaSec);
    Q_INVOKABLE void seekTo(double positionSec);
    Q_INVOKABLE void toggleMute();
    Q_INVOKABLE void setMuted(bool muted);
    Q_INVOKABLE void setVolume(double vol);
    Q_INVOKABLE void focusMediaTab();
    // × on the front card: dismissItem(front card).
    Q_INVOKABLE void dismissMiniPlayer();

    // RAV-62: one item of the stack. × pauses and hides playing media and only hides paused media;
    // a dismissed item comes back only when it starts playing again.
    Q_INVOKABLE void dismissItem(int tabId);
    // Clicking an upper card swaps it with the front card; it stays in front until another card
    // is picked, it is dismissed or its tab closes.
    Q_INVOKABLE void bringForward(int tabId);
    Q_INVOKABLE void togglePlayPauseItem(int tabId);

    // Transport for one tab, whichever card it is (MPRIS uses these for mprisTabId).
    Q_INVOKABLE void playTab(int tabId) { playOnTab(tabId); }
    Q_INVOKABLE void pauseTab(int tabId) { pauseOnTab(tabId, false); }
    Q_INVOKABLE void togglePlayPauseTab(int tabId) { togglePlayPauseOnTab(tabId, false); }
    Q_INVOKABLE void stopTab(int tabId);
    Q_INVOKABLE void seekByTab(int tabId, double deltaSec) { seekByOnTab(tabId, deltaSec); }
    Q_INVOKABLE void seekToTab(int tabId, double positionSec) { seekToOnTab(tabId, positionSec); }
    Q_INVOKABLE void setVolumeTab(int tabId, double vol);
    Q_INVOKABLE void setMutedTab(int tabId, bool muted) { setMutedOnTab(tabId, muted); }
    Q_INVOKABLE void previousTrackTab(int tabId);
    Q_INVOKABLE void nextTrackTab(int tabId);
    Q_INVOKABLE void focusTab(int tabId);

    // Picture-in-Picture controls
    Q_INVOKABLE bool enterPip(int tabId = -1);
    Q_INVOKABLE void exitPip(bool focusSourceTab = false);
    Q_INVOKABLE void finishPipExitCssRestore();
    Q_INVOKABLE bool togglePip();
    Q_INVOKABLE void dismissPipManually();
    Q_INVOKABLE void returnToPipTab();
    Q_INVOKABLE void pipTogglePlayPause();
    Q_INVOKABLE void pipSeekBy(double deltaSec);
    Q_INVOKABLE void pipSeekTo(double positionSec);
    Q_INVOKABLE void pipToggleMute();

    // RAV-30: the tab was woken by Play or PiP (mini player, PiP, MPRIS, media keys) and is waking or
    // playing: the lifecycle keeps it awake. Once it is paused again, normal sleep rules apply.
    Q_INVOKABLE bool keepsTabAwake(int tabId) const;
    // How long a wake may take before the player says "Tap to resume" instead.
    static constexpr qint64 kThawWakeTimeoutMs = 8000;
    static constexpr qint64 kReloadWakeTimeoutMs = 25000;
    // After a woken tab's page has loaded, how long smart resume gets to start playback before the
    // controller sends its own play command (the restore didn't run, e.g. the address changed).
    static constexpr qint64 kReloadWakeFallbackMs = 4000;

    // Explicit probe & test hooks
    using ProbeTransportForTesting = std::function<void(int tabId, quint64 probeSeq, std::function<void(QString const&)> callback)>;
    void setProbeTransportForTesting(ProbeTransportForTesting transport);
    // Media commands (play, pause, seek, ...) go here instead of the page when set.
    using CommandTransportForTesting = std::function<void(int tabId, QString const& js)>;
    void setCommandTransportForTesting(CommandTransportForTesting transport) { m_commandTransportForTesting = std::move(transport); }
    void runWakeTickForTesting() { onWakeTimerTick(); }
    // RAV-62: the pause hold and Keep paused media timers run on the injected clock too.
    void runHoldTickForTesting() { recomputePrimaryMedia(); }
    bool holdTimerActiveForTesting() const { return m_holdTimer.isActive(); }
    bool wakeTimerActiveForTesting() const { return m_wakeTimer.isActive(); }
    // A woken tab's page finished loading (the web view's loadFinished, for tests without views).
    void notifyWakeLoadFinishedForTesting(int tabId, QString const& loadedUrl = QString()) { handleTabLoadFinished(tabId, loadedUrl); }
    quint64 lastPlaySeqForTesting(int tabId) const
    {
        auto it = m_tabStates.constFind(tabId);
        return it != m_tabStates.constEnd() ? it->playSeq : 0;
    }
    bool hasPendingAutoPipForTesting() const { return m_pendingAutoPipTabId >= 0; }
    int pendingAutoPipTabIdForTesting() const { return m_pendingAutoPipTabId; }
    bool isProbeInFlightForTesting(int tabId) const
    {
        auto it = m_tabStates.constFind(tabId);
        return it != m_tabStates.constEnd() && it->probeInFlight;
    }
    bool autoPipEligibleForTesting(int tabId) const
    {
        auto it = m_tabStates.constFind(tabId);
        return it != m_tabStates.constEnd() && it->autoPipEligible;
    }
    bool pipOpenedByAutoForTesting() const { return m_pipOpenedByAuto; }
    Q_INVOKABLE void simulateAudioPlayStateForTesting(int tabId, bool audible);
    // RAV-55 finding 8: the poll only probes tabs that are playing, recently played or were
    // just controlled, the PiP tab, and never a frozen or unloaded tab. Test hooks:
    void setPollTreatsTabsAsLiveForTesting(bool live) { m_pollTreatsTabsAsLiveForTesting = live; }
    void advanceClockForTesting(qint64 ms) { m_clockOffsetForTesting += ms; }
    bool pollTimerActiveForTesting() const { return m_pollTimer.isActive(); }
    int pollIntervalForTesting() const { return m_pollTimer.interval(); }
    QVector<int> pollTargetsForTesting() const;
    void runPollTickForTesting() { onPollTimerTick(); }
    // Probes the poll has started (not counting probes from audio events or commands).
    Q_INVOKABLE quint64 pollProbeCount() const { return m_pollProbeCount; }
    Q_INVOKABLE void probeTabNow(int tabId);
    Q_INVOKABLE void setMediaStateForTesting(int tabId, QVariantMap const& state);
    Q_INVOKABLE void clearMediaStateForTesting();
    qint64 playedMsForTesting(int tabId) const
    {
        auto it = m_tabStates.constFind(tabId);
        return it != m_tabStates.constEnd() ? it->playedMs : 0;
    }
    bool isQualifiedForTesting(int tabId) const
    {
        auto it = m_tabStates.constFind(tabId);
        return it != m_tabStates.constEnd() && it->qualified;
    }
    bool isEndedForTesting(int tabId) const
    {
        auto it = m_tabStates.constFind(tabId);
        return it != m_tabStates.constEnd() && it->ended;
    }

    // Pure helpers for MiniMediaPlayer, thumbnail resolution & tests
    Q_INVOKABLE static QString formatDuration(double seconds);
    Q_INVOKABLE static QString youtubeVideoIdForUrl(QString const& url);
    Q_INVOKABLE static QString youtubeThumbnailUrlForUrl(QString const& url);
    Q_INVOKABLE static QString normalizeArtworkUrl(QString const& artworkUrl, QString const& pageUrl);
    static bool isSameMediaPage(QString const& urlA, QString const& urlB);

signals:
    void tabManagerChanged();
    void mediaChanged();
    void playbackStateChanged();
    void metadataChanged();
    void volumeChanged();
    void positionChanged();
    void seeked(double positionSec);
    void visibleInTrayChanged();
    void pipStateChanged();
    void autoPipEnabledChanged();
    void deferPipCssRestoreChanged();
    void raiseWindowRequested();
    // keepsTabAwake() changed for some tab.
    void keepAwakeChanged();
    // RAV-62
    void itemsChanged();
    void frontChanged();
    void playingWorkspaceIdsChanged();
    void mprisChanged();
    void mprisSeeked(double positionSec);
    void orderFrozenChanged();
    // isTabPlaying() changed for some tab.
    void playingTabsChanged();

private:
    struct TabMediaState {
        int tabId { -1 };
        bool hasMediaElement { false };
        bool isPlaying { false };
        bool isAudible { false };
        bool isMuted { false };
        double volume { 1.0 };
        double positionSec { 0.0 };
        double durationSec { 0.0 };
        bool isLiveStream { false };
        bool hasVideo { false };
        bool autoPipEligible { false };
        bool hadAudibleVideo { false };
        bool hadAudibleAudio { false };
        bool suppressedAdOnly { false };
        bool canSeek { false };
        int videoWidth { 0 };
        int videoHeight { 0 };
        bool canGoNext { false };
        bool canGoPrevious { false };
        QString mediaTitle;
        QString mediaArtist;
        QString mediaArtworkUrl;
        qint64 lastActiveStamp { 0 };
        bool probeInFlight { false };
        bool reprobeRequested { false };
        bool injectedForTesting { false };
        // RAV-55: keep polling until this time (ms on m_clock) even when paused: set while the
        // tab plays, on audio-state changes, on commands, on activation and on PiP changes.
        qint64 pollUntilMs { 0 };
        // RAV-30 media wake. Play or PiP on a frozen or unloaded tab wakes it where it is.
        bool wakePending { false }; // waking; Play was pressed and playback hasn't started yet
        bool wakeReloads { false }; // the wake reloads an unloaded tab (else it thaws a frozen one)
        bool wokenForPlayback { false }; // woken this way and playing: kept awake until paused
        bool needsTap { false }; // the page didn't start: "Tap to resume" (Play opens the tab)
        bool needsTapRefused { false }; // ... because it wants a click before it plays sound
        bool volumeSetWhileUnloaded { false };
        bool wakeFallbackSent { false };
        quint64 playSeq { 0 }; // the last play request, matched against window.__ravelPlayResult
        qint64 wakeStartedMs { 0 };
        qint64 wakeLoadedMs { 0 };
        double wakeResumeSec { -1.0 };
        QString wakeUrl; // the unloaded tab's address when Play reloaded it
        bool wakeUrlMoved { false }; // the reload landed somewhere else (no snapshot, no fallback seek)
        // RAV-62 media items
        bool dismissed { false };
        qint64 dismissedAtMs { 0 };
        bool lastSeenPlaying { false };
        qint64 pausedAtMs { -1 }; // when it last went from playing to paused (m_clock); -1: not paused
        qint64 lastPlayedMs { -1 }; // the last time it was seen playing (or first seen); -1: never seen
        QString pausedHereSpaceId; // paused from the player while in this Space (§5.2 "paused here")
        // RAV-62: "Only media you actually played counts."
        qint64 playedMs { 0 };
        qint64 playingSinceMs { -1 };
        bool userPaused { false };
        bool qualified { false };
        bool hadAudiblePlayback { false };
        bool unloadedForResume { false };
        QString sessionUrl;
        bool dismissedWhilePlaying { false };
        bool leftPaused { false }; // Q1: switched away from this tab while paused
        bool pausedBySpaceSwitch { false }; // paused automatically by "Playing media: Pauses"
        bool pendingLeftPausedCheck { false }; // left tab while it still appeared playing; waiting on fresh probe
        bool leftWhilePlaying { false }; // left tab while it appeared playing; scopes late userPaused probes to that leave
        int pipClosedUnderOnScreenTabId { -1 }; // S9: card parked from PiP stays visible beside the on-screen video that was already playing
        quint64 leftCheckMinProbeSeq { 0 }; // fresh probe seq required to confirm whether left tab was paused
        quint64 ignorePlayingProbeBeforeSeq { 0 }; // probes started before pauseOnTab/leaving paused cannot revive playing/clear leftPaused
        bool ended { false }; // Rule 7: HTMLMediaElement.ended
        qint64 endedAtMs { -1 };
        qint64 pausedOrderStamp { 0 }; // Rule 8: latest pause in front among paused cards
        // RAV-62: Space the user was on when an Essential's media started (or was last played from).
        QString startedWorkspaceId;
    };

    enum class TabSleep {
        Awake,
        Frozen,
        Unloaded,
        Gone,
    };

    void connectConfigSignals();
    void connectTabManagerSignals();
    void attachToWebView(int tabId, RavelWebViewItem* view);
    void handleTabAudioPlayingChanged(int tabId, bool audible, bool muted);
    void handleActiveTabChanged();
    void handleTabClosed(int tabId);
    void handleTabUnloaded(int tabId);
    void handleTabDataChanged(QModelIndex const& topLeft, QModelIndex const& bottomRight, QList<int> const& roles);
    void onPollTimerTick();
    void onWakeTimerTick();
    TabSleep tabSleep(int tabId) const;
    bool keepWhileUnloaded(int tabId) const;
    void keepUnloadedState(int tabId);
    void startWake(int tabId, TabSleep sleep);
    void finishWake(TabMediaState& st, bool playing);
    void failWake(TabMediaState& st, bool refused);
    void cancelWake(TabMediaState& st);
    void sendPlayCommand(int tabId, double resumeAtSec = -1.0);
    static quint64 newPlaySeq();
    void handleTabLoadFinished(int tabId, QString const& loadedUrl);
    void handleWakeLoadFinished(int tabId, QString const& loadedUrl);
    void openTabForTap(int tabId);
    void updateWakeTimer();
    QString resumeStateFor(TabMediaState const& st) const;
    QString resumeHintFor(TabMediaState const& st) const;
    void updatePollTimer();
    qint64 nowMs() const;
    void keepPolling(TabMediaState& st);
    void keepPolling(int tabId);
    bool isPollable(int tabId, TabMediaState const& st, qint64 now, bool* playingOut = nullptr) const;
    void cancelPendingAutoPip(int onlyForTabId = -1);
    void requestDeferredAutoPipProbe(int tabId, bool requireFreshProbe = false);
    int pipCandidate() const;
    bool enterPipInternal(int tabId, bool openedByAuto, PipOptions const& options = {});
    void probeTab(int tabId, bool openPipIfVideoFound = false, bool urgent = false);
    void applyProbeResult(int tabId, QString const& jsonStr, quint64 probeSeq, bool openPipIfVideoFound);
    void removeTabState(int tabId);
    void recomputePrimaryMedia();
    void applyPipVideoCss(int tabId, bool enable);
    void executeMediaCommandOnTab(int tabId, QString const& jsBody);
    void togglePlayPauseOnTab(int tabId, bool fromPlayer);
    void playOnTab(int tabId);
    // noHold: the pause isn't a seek or a track change (a Space switch under "Playing media:
    // Pauses"), so the item is paused at once, with no 300 ms hold.
    void pauseOnTab(int tabId, bool fromPlayer, bool noHold = false, bool userInitiated = true);
    void seekByOnTab(int tabId, double deltaSec);
    void seekToOnTab(int tabId, double positionSec);
    void setMutedOnTab(int tabId, bool muted);
    bool tabsShareSplitGroup(int tabA, int tabB) const;
    QString resolvedTitleForState(TabMediaState const& st) const;
    QString resolvedArtistForState(TabMediaState const& st) const;
    QString resolvedArtworkForState(TabMediaState const& st) const;
    QString resolvedFaviconForTab(int tabId) const;
    // RAV-62
    bool isValidMediaState(TabMediaState const& st) const;
    bool isAudiblePlaying(TabMediaState const& st) const;
    bool isQualifiedForPlayer(TabMediaState const& st) const;
    bool isActiveTabPlayingOnScreen(qint64 now) const;
    bool isListedItem(TabMediaState const& st) const;
    bool holdActive(TabMediaState const& st, qint64 now) const;
    bool playingHeld(TabMediaState const& st, qint64 now) const;
    bool endGraceActive(TabMediaState const& st, qint64 now) const;
    bool endedExpired(TabMediaState const& st, qint64 now) const;
    void notePlayStart(TabMediaState& st, bool wasPlaying);
    bool shownInCurrentSpace(TabMediaState const& st, qint64 now, bool ignoreHideAndDismiss) const;
    QVector<int> computeVisibleOrder(qint64 now) const;
    int computeFallbackPrimary() const;
    int computeMprisTabId(qint64 now, int frontTabId) const;
    MediaItemRow rowFor(TabMediaState const& st, qint64 now) const;
    ItemState itemStateFor(TabMediaState const& st) const;
    QString currentWorkspaceId() const;
    bool isValidEssentialFunnelSpace(QString const& workspaceId) const;
    QString resolvedMediaWorkspaceId(TabMediaState const& st) const;
    void recordEssentialPlaySpace(TabMediaState& st, bool wasPlaying);
    void trackPlayEdges(qint64 now);
    void scheduleHoldTimer(qint64 now);
    void handleWorkspaceSwitched();
    void markPlayStarted(TabMediaState& st);

    QPointer<TabManager> m_tabManager;
    QPointer<RavelConfig> m_configOverride;
    QMetaObject::Connection m_configConn;
    QVector<QMetaObject::Connection> m_tabManagerConns;
    QHash<int, QVector<QMetaObject::Connection>> m_webViewConns;

    QHash<int, TabMediaState> m_tabStates;
    QTimer m_pollTimer;
    QElapsedTimer m_clock;
    qint64 m_clockOffsetForTesting { 0 };
    bool m_pollTreatsTabsAsLiveForTesting { false };
    bool m_debugPoll { false };
    quint64 m_pollProbeCount { 0 };
    quint64 m_nextProbeSeq { 1 };
    qint64 m_monotonicStamp { 1 };
    int m_previousActiveTabId { -1 };

    // Primary Mini Media Player / MPRIS snapshot
    bool m_hasMedia { false };
    int m_mediaTabId { -1 };
    QString m_title;
    QString m_artist;
    QString m_artworkUrl;
    QString m_faviconSource;
    bool m_isPlaying { false };
    bool m_isMuted { false };
    qreal m_volume { 1.0 };
    qreal m_positionSec { 0.0 };
    qreal m_durationSec { 0.0 };
    bool m_isLiveStream { false };
    bool m_hasVideo { false };
    bool m_canSeek { false };
    int m_videoWidth { 0 };
    int m_videoHeight { 0 };
    bool m_canGoNext { false };
    bool m_canGoPrevious { false };
    bool m_dismissed { false };
    bool m_lastVisibleInTray { false };

    // RAV-62 media items
    MediaItemsModel* m_items { nullptr };
    MediaItemRow m_front; // row 0 of m_items (or empty)
    int m_frontTabId { -1 };
    QVector<int> m_lastVisibleOrder;
    bool m_orderFrozen { false };
    int m_broughtForwardTabId { -1 };
    int m_onScreenPlayedTabId { -1 };
    QStringList m_playingWorkspaceIds;
    QSet<int> m_playingTabIds;
    int m_mprisTabId { -1 };
    ItemView m_mprisView;
    QString m_lastWorkspaceId;
    // RAV-62: last Space where each Essential tab was active on screen, so an async audio/probe
    // start right after leaving the Essential still credits the Space the user left.
    QHash<int, QString> m_lastEssentialActiveSpace;
    QTimer m_holdTimer;

    // Picture-in-Picture state
    PipOptions m_pipOptions;
    bool m_pipActive { false };
    int m_pipTabId { -1 };
    bool m_pipOpenedByAuto { false };
    int m_autoPipSuppressedTabId { -1 };
    int m_pendingAutoPipTabId { -1 };
    quint64 m_pendingAutoPipMinSeq { 0 };
    bool m_pendingAutoPipRequireFreshProbe { false };
    bool m_deferPipCssRestore { false };
    int m_pendingCssRestoreTabId { -1 };
    QTimer m_pipCssRestoreFallbackTimer;
    ProbeTransportForTesting m_probeTransportForTesting;
    CommandTransportForTesting m_commandTransportForTesting;

    // RAV-30 media wake
    QTimer m_wakeTimer;
    QString m_resumeState;
    QString m_resumeHint;
    bool m_primaryIsPrivate { false };
};

}
