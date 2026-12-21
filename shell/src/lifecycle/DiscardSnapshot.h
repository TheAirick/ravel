#pragma once

#include <QJsonObject>
#include <QString>
#include <QVector>

#include <memory>

namespace Ravel {

// What upstream keeps for an unloaded tab (sessionStorage, mute state, session history). Defined
// in DiscardBridge.cpp, the only place that talks to upstream's discard API.
struct KeptDiscardState;

struct CapturedFormField {
    QString tag; // "input" | "textarea" | "select"
    QString type; // lowercase input type (empty for textarea/select)
    QString id;
    QString name;
    int formIndex { -1 };
    int fieldIndex { -1 };
    QString value;
    bool isChecked { false };
    bool hasChecked { false };

    bool operator==(CapturedFormField const& other) const = default;
};

// A <video> or <audio> element of the top document, where the user left it (RAV-48 step 3).
struct CapturedMedia {
    QString tag; // "video" | "audio"
    int index { -1 }; // document order among the page's video and audio elements
    QString src; // currentSrc, memory only (never written to session.json)
    double currentTime { 0.0 };
    double duration { 0.0 }; // 0 when unknown or infinite (live streams)
    bool paused { true };
    double playbackRate { 1.0 };
    double volume { 1.0 };
    bool muted { false };

    bool operator==(CapturedMedia const& other) const = default;
};

// Smart resume (RAV-48 step 3, schema v2): where the user was in a tab that Ravel unloads.
//
// In memory: scroll, non-sensitive form fields (<= 16 KiB) and media positions, plus what upstream
// keeps for the tab (`kept`: sessionStorage, mute state, back/forward history).
// On disk (session.json, Erik's Q4 answer b): only the scroll and media positions of unloaded tabs,
// via toResumeJson(). Form text never goes to disk, and neither do media URLs.
struct DiscardSnapshot {
    static constexpr int kSchemaVersion = 2;
    static constexpr int kMaxSerializedBytes = 16 * 1024;
    static constexpr int kMaxMedia = 16;
    static constexpr int kMaxMediaSrcChars = 2048;
    // A media position under this many seconds isn't worth a resume point or a time URL.
    static constexpr double kMinResumeSeconds = 1.0;

    QString url;
    double scrollX { 0.0 };
    double scrollY { 0.0 };
    QVector<CapturedFormField> fields;
    QVector<CapturedMedia> media;
    // A file input on the page holds chosen or dropped files (an upload not sent yet). Chosen files
    // can't come back, so an automatic unload waits (DiscardBlocker::FileSelected). Memory only.
    // The page didn't answer the capture script in time (this snapshot has the address only).
    bool captureTimedOut { false };
    bool filesPending { false };
    bool valid { false };
    // Set when the snapshot came from session.json after a restart (no fields, no upstream state).
    bool fromDisk { false };
    // RAV-30: Play (mini player, PiP, MPRIS or a media key) woke the unloaded tab. The restore then
    // plays the primary media at its saved time instead of keeping it paused, and reports how that
    // went in the page's window.__ravelPlayResult ({seq, state}). Memory only, never in session.json.
    bool resumePlayback { false };
    quint64 resumePlaybackSeq { 0 };
    std::shared_ptr<KeptDiscardState> kept;

    static bool isSensitiveField(
        QString const& type,
        QString const& autocomplete,
        QString const& name,
        QString const& id);

    static QString normalizeOriginAndPath(QString const& rawUrl);
    bool matchesUrl(QString const& candidateUrl) const;

    // Parses and sanitizes raw JSON returned from buildCaptureScript().
    // Enforces sensitive-field exclusion and the <= 16 KiB payload budget in C++ as well as JS.
    static DiscardSnapshot fromCapturedJson(QString const& rawJson, QString const& pageUrl);

    static QString buildCaptureScript();
    static QString buildEarlyMediaGuardScript(DiscardSnapshot const& snapshot, bool allowAutoResumePlaying = false);
    static QString buildRestoreScript(
        DiscardSnapshot const& snapshot,
        bool userAlreadyActed = false,
        bool allowAutoResumePlaying = false);

    // The media position worth resuming at: the first video at or past kMinResumeSeconds, else the
    // first such audio element. Negative when there is none.
    double primaryMediaSeconds() const;
    // Index into `media` of that element, or -1.
    int primaryMediaIndex() const;
    // Scroll or a media position worth keeping across a restart.
    bool hasResumePoint() const;

    // session.json: {"v":2,"scrollX":..,"scrollY":..,"media":[{"tag","index","time","rate",
    // "volume","muted"}]}. Never form fields, never media URLs. Empty when there's no resume point.
    QJsonObject toResumeJson() const;
    static DiscardSnapshot fromResumeJson(QJsonObject const& obj, QString const& pageUrl);

    // Time-URL fallback: the site's own "start here" parameter, for players that ignore currentTime
    // before they're ready. YouTube (watch?v=…&t=83s, youtu.be/ID?t=83), Vimeo (#t=83s) and Twitch
    // VODs (?t=1m23s). Any other URL, or under kMinResumeSeconds, is returned unchanged.
    static QString urlWithResumeTime(QString const& url, double seconds);
#ifdef RAVEL_MEDIA_WAKE_TEST_HOOK
    // Test-only (compiled only when RAVEL_BUILD_TESTS=ON): treat one loopback host as YouTube in
    // urlWithResumeTime() so offscreen tests can exercise the exact ?t= restore path without network.
    static void setExtraYouTubeHostForTesting(QString const& host);
#endif
    // urlWithResumeTime(url, primaryMediaSeconds()).
    QString resumeUrl() const;
};

}
