#pragma once

#include <QString>
#include <QVector>
#include <QtGlobal>

#include <optional>

namespace Ravel {

// RAV-48: every tab has a sleep level, which says what Ravel may do to it while it is hidden.
//   AlwaysAwake — nothing.
//   Doze        — keeps running in its own scope at low CPU priority; memory squeezed gently.
//   Freeze      — frozen after the grace period, compressed a minute later, never unloaded
//                 (except as a last resort when memory is critically low, Erik's Q1 answer).
//   Unload      — freezes first, then is unloaded after `unloadAfterMs` hidden.
enum class SleepLevel : int {
    AlwaysAwake = 0,
    Doze = 1,
    Freeze = 2,
    Unload = 3,
};

// Where a tab's effective level came from, most specific first (design §1).
enum class SleepSource : int {
    Tab = 0, // the tab's own right-click menu (session.json)
    Rule = 1, // rules.toml (step 5)
    Folder = 2, // its folder, nearest first (session.json)
    Notifications = 3, // the site may show notifications → Doze automatically
    Essentials = 4, // tab-kind defaults ([lifecycle.essentials|pinned|today])
    Pinned = 5,
    Today = 6,
    Global = 7, // the built-in fallback
};

enum class TabKind : int {
    Essential = 0,
    Pinned = 1, // pinned tabs and tabs in folders
    Today = 2,
};

// A level set somewhere (tab, rule, folder, kind default). `unloadAfterMs` only matters with Unload;
// 0 means "not given here", and the tab kind's time is used.
struct SleepSetting {
    std::optional<SleepLevel> level;
    qint64 unloadAfterMs { 0 };

    bool isSet() const { return level.has_value(); }
    static SleepSetting of(SleepLevel lvl, qint64 unloadMs = 0) { return SleepSetting { lvl, unloadMs }; }
    bool operator==(SleepSetting const&) const = default;
};

struct SleepDefaults {
    static constexpr qint64 kMinute = 60LL * 1000LL;
    static constexpr qint64 kHour = 60LL * kMinute;

    bool notificationsDoze { true };
    // Erik's defaults: Essentials freeze (never unload), pinned & folder tabs unload after 2 h,
    // Today tabs after 15 min (RAV-70).
    SleepSetting essentials { SleepLevel::Freeze, 0 };
    SleepSetting pinned { SleepLevel::Unload, 2 * kHour };
    SleepSetting today { SleepLevel::Unload, 15 * kMinute };
    SleepSetting global { SleepLevel::Unload, 15 * kMinute };

    bool operator==(SleepDefaults const&) const = default;
};

struct SleepFacts {
    TabKind kind { TabKind::Today };
    SleepSetting tab; // the tab's own override
    SleepSetting rule; // first matching rule (step 5; unset until then)
    QVector<SleepSetting> folderChain; // nearest folder first
    QVector<QString> folderNames; // same order, for the source label
    bool mayShowNotifications { false }; // upstream MayShowNotifications (permission Granted)
};

struct ResolvedSleep {
    SleepLevel level { SleepLevel::Unload };
    qint64 unloadAfterMs { 0 }; // > 0 only for Unload
    SleepSource source { SleepSource::Global };
    QString sourceDetail; // folder name for SleepSource::Folder

    bool operator==(ResolvedSleep const&) const = default;
};

// RAV-48 step 4: what the hover meter's right-hand text is computed from (design §2.5).
struct SleepMeterFacts {
    QString state { QStringLiteral("awake") }; // "awake" | "dozing" | "frozen" | "unloaded"
    ResolvedSleep sleep;
    bool lifecycleEnabled { true };
    bool visible { false }; // the active tab, a visible Split View pane, PiP
    bool canFreeze { true }; // the cgroup freezer works here
    qint64 hiddenMs { 0 };
    qint64 freezeAfterMs { 2LL * 60LL * 1000LL }; // 0 = never (freeze_after = "never")
    QString keptAwake; // "playing sound", "camera", ... ("" = none)
    quint32 unloadBlockers { 0 }; // relevant upstream/Ravel blockers that kept an unload back
    double resumeSeconds { -1.0 }; // the media position an unloaded tab resumes at
    bool hasResumePoint { false };
};

class SleepPolicy {
public:
    static constexpr qint64 kMinUnloadAfterMs = 60LL * 1000LL; // 1 minute
    static constexpr qint64 kMaxUnloadAfterMs = 7LL * 24LL * 60LL * 60LL * 1000LL; // 7 days

    static ResolvedSleep resolve(SleepFacts const& facts, SleepDefaults const& defaults);

    // "always-awake" | "doze" | "freeze" | "unload"
    static QString levelToString(SleepLevel level);
    static std::optional<SleepLevel> levelFromString(QString const& text);
    static QString sourceToString(SleepSource source);

    // "<n>m" | "<n>h" | "<n>d", 1 minute to 7 days. Returns -1 when invalid.
    static qint64 parseDuration(QString const& text);
    static QString formatDuration(qint64 ms);

    // A plain setting from session.json / config strings ("" level = unset).
    static SleepSetting settingFromStrings(QString const& level, QString const& unloadAfter);

    // ---- RAV-48 step 4: the words menus, the hover meter and Settings → Performance use ----
    // "Always awake" | "Doze" | "Freeze" | "Unload 30m"
    static QString levelShort(SleepLevel level, qint64 unloadAfterMs);
    // "Never sleeps" | "Doze when hidden" | "Freeze when hidden" | "Unload after 30 min"
    static QString levelLong(SleepLevel level, qint64 unloadAfterMs);
    // Where a level comes from: "this tab" | "rules.toml" | "Work folder" | "notifications" |
    // "Essentials" | "Pinned" | "Today" | "Ravel default"
    static QString sourceLabel(SleepSource source, QString const& detail = {});
    // "Awake" | "Dozing" | "Frozen" | "Unloaded"
    static QString stateWord(QString const& state);
    // A time still to wait, in whole minutes: "1 min" below 90 s, then "2 min", "1 h 12 m".
    static QString formatRemaining(qint64 ms);
    // A span for level text: "30 min", "2 h", "1 h 30 m", "1 d".
    static QString formatSpan(qint64 ms);
    // Why an automatic unload waits: "unsaved text", "a permission prompt", ...
    static QString blockerReason(quint32 blockers);
    // A media position: "12:41", "1:02:03".
    static QString formatMediaTime(double seconds);
    // The meter's right-hand text: what happens next (design §2.5 table).
    static QString meterNextStep(SleepMeterFacts const& facts);

private:
    static qint64 kindUnloadMs(TabKind kind, SleepDefaults const& defaults);
};

}
