#include "lifecycle/SleepPolicy.h"

#include "lifecycle/DiscardBlockers.h"

#include <QRegularExpression>

#include <cmath>

#include <algorithm>

namespace Ravel {

namespace {

qint64 clampUnload(qint64 ms)
{
    return std::clamp(ms, SleepPolicy::kMinUnloadAfterMs, SleepPolicy::kMaxUnloadAfterMs);
}

}

qint64 SleepPolicy::kindUnloadMs(TabKind kind, SleepDefaults const& defaults)
{
    SleepSetting const* own = nullptr;
    qint64 fallback = 15 * SleepDefaults::kMinute;
    switch (kind) {
    case TabKind::Essential:
        own = &defaults.essentials;
        fallback = defaults.pinned.unloadAfterMs > 0 ? defaults.pinned.unloadAfterMs : 2 * SleepDefaults::kHour;
        break;
    case TabKind::Pinned:
        own = &defaults.pinned;
        fallback = 2 * SleepDefaults::kHour;
        break;
    case TabKind::Today:
        own = &defaults.today;
        fallback = 15 * SleepDefaults::kMinute;
        break;
    }
    if (own && own->unloadAfterMs > 0)
        return clampUnload(own->unloadAfterMs);
    return clampUnload(fallback);
}

ResolvedSleep SleepPolicy::resolve(SleepFacts const& facts, SleepDefaults const& defaults)
{
    qint64 const kindMs = kindUnloadMs(facts.kind, defaults);
    auto finish = [&](SleepSetting const& setting, SleepSource source, QString detail = {}) {
        ResolvedSleep out;
        out.level = *setting.level;
        out.source = source;
        out.sourceDetail = std::move(detail);
        if (out.level == SleepLevel::Unload)
            out.unloadAfterMs = setting.unloadAfterMs > 0 ? clampUnload(setting.unloadAfterMs) : kindMs;
        return out;
    };

    // 1. The tab itself.
    if (facts.tab.isSet())
        return finish(facts.tab, SleepSource::Tab);
    // 2. The rules file.
    if (facts.rule.isSet())
        return finish(facts.rule, SleepSource::Rule);
    // 3. Its folder; the nearest folder wins for nested folders.
    for (qsizetype i = 0; i < facts.folderChain.size(); ++i) {
        if (facts.folderChain.at(i).isSet())
            return finish(facts.folderChain.at(i), SleepSource::Folder, facts.folderNames.value(i));
    }
    // 4. Sites that may show notifications doze automatically (Erik's Q2 answer: above the tab-kind
    //    defaults, below anything set on the tab, in a rule, or on its folder).
    if (defaults.notificationsDoze && facts.mayShowNotifications)
        return finish(SleepSetting::of(SleepLevel::Doze), SleepSource::Notifications);
    // 5. What kind of tab it is.
    switch (facts.kind) {
    case TabKind::Essential:
        if (defaults.essentials.isSet())
            return finish(defaults.essentials, SleepSource::Essentials);
        break;
    case TabKind::Pinned:
        if (defaults.pinned.isSet())
            return finish(defaults.pinned, SleepSource::Pinned);
        break;
    case TabKind::Today:
        if (defaults.today.isSet())
            return finish(defaults.today, SleepSource::Today);
        break;
    }
    // 6. The global default.
    if (defaults.global.isSet())
        return finish(defaults.global, SleepSource::Global);
    return finish(SleepSetting::of(SleepLevel::Unload, 15 * SleepDefaults::kMinute), SleepSource::Global);
}

QString SleepPolicy::levelToString(SleepLevel level)
{
    switch (level) {
    case SleepLevel::AlwaysAwake:
        return QStringLiteral("always-awake");
    case SleepLevel::Doze:
        return QStringLiteral("doze");
    case SleepLevel::Freeze:
        return QStringLiteral("freeze");
    case SleepLevel::Unload:
        return QStringLiteral("unload");
    }
    return QStringLiteral("unload");
}

std::optional<SleepLevel> SleepPolicy::levelFromString(QString const& text)
{
    QString const v = text.trimmed().toLower();
    if (v == QLatin1String("always-awake"))
        return SleepLevel::AlwaysAwake;
    if (v == QLatin1String("doze"))
        return SleepLevel::Doze;
    if (v == QLatin1String("freeze"))
        return SleepLevel::Freeze;
    if (v == QLatin1String("unload"))
        return SleepLevel::Unload;
    return std::nullopt;
}

QString SleepPolicy::sourceToString(SleepSource source)
{
    switch (source) {
    case SleepSource::Tab:
        return QStringLiteral("tab");
    case SleepSource::Rule:
        return QStringLiteral("rule");
    case SleepSource::Folder:
        return QStringLiteral("folder");
    case SleepSource::Notifications:
        return QStringLiteral("notifications");
    case SleepSource::Essentials:
        return QStringLiteral("essentials");
    case SleepSource::Pinned:
        return QStringLiteral("pinned");
    case SleepSource::Today:
        return QStringLiteral("today");
    case SleepSource::Global:
        return QStringLiteral("default");
    }
    return QStringLiteral("default");
}

qint64 SleepPolicy::parseDuration(QString const& text)
{
    // The one grammar shared with config.toml (RavelConfig::isValidSleepDuration) and Rust
    // (ravel_ipc::parse_sleep_duration_minutes): 1 to 6 digits, then m, h or d. No spaces.
    static QRegularExpression const re(QStringLiteral("^([0-9]{1,6})([mhd])$"));
    QRegularExpressionMatch const m = re.match(text);
    if (!m.hasMatch())
        return -1;
    bool ok = false;
    qint64 const n = m.captured(1).toLongLong(&ok);
    if (!ok || n <= 0)
        return -1;
    QChar const unit = m.captured(2).at(0);
    qint64 ms = n;
    if (unit == QLatin1Char('m'))
        ms *= 60LL * 1000LL;
    else if (unit == QLatin1Char('h'))
        ms *= 60LL * 60LL * 1000LL;
    else
        ms *= 24LL * 60LL * 60LL * 1000LL;
    if (ms < kMinUnloadAfterMs || ms > kMaxUnloadAfterMs)
        return -1;
    return ms;
}

QString SleepPolicy::formatDuration(qint64 ms)
{
    if (ms <= 0)
        return {};
    qint64 const minutes = ms / (60LL * 1000LL);
    if (minutes > 0 && minutes % (24 * 60) == 0)
        return QStringLiteral("%1d").arg(minutes / (24 * 60));
    if (minutes > 0 && minutes % 60 == 0)
        return QStringLiteral("%1h").arg(minutes / 60);
    return QStringLiteral("%1m").arg(std::max<qint64>(1, minutes));
}

SleepSetting SleepPolicy::settingFromStrings(QString const& level, QString const& unloadAfter)
{
    SleepSetting out;
    out.level = levelFromString(level);
    if (!out.level)
        return {};
    if (*out.level == SleepLevel::Unload) {
        qint64 const ms = parseDuration(unloadAfter);
        out.unloadAfterMs = ms > 0 ? ms : 0;
    }
    return out;
}

QString SleepPolicy::levelShort(SleepLevel level, qint64 unloadAfterMs)
{
    switch (level) {
    case SleepLevel::AlwaysAwake:
        return QStringLiteral("Always awake");
    case SleepLevel::Doze:
        return QStringLiteral("Doze");
    case SleepLevel::Freeze:
        return QStringLiteral("Freeze");
    case SleepLevel::Unload:
        break;
    }
    QString const span = formatDuration(unloadAfterMs);
    return span.isEmpty() ? QStringLiteral("Unload") : QStringLiteral("Unload %1").arg(span);
}

QString SleepPolicy::levelLong(SleepLevel level, qint64 unloadAfterMs)
{
    switch (level) {
    case SleepLevel::AlwaysAwake:
        return QStringLiteral("Never sleeps");
    case SleepLevel::Doze:
        return QStringLiteral("Doze when hidden");
    case SleepLevel::Freeze:
        return QStringLiteral("Freeze when hidden");
    case SleepLevel::Unload:
        break;
    }
    return QStringLiteral("Unload after %1").arg(formatSpan(unloadAfterMs));
}

QString SleepPolicy::sourceLabel(SleepSource source, QString const& detail)
{
    switch (source) {
    case SleepSource::Tab:
        return QStringLiteral("this tab");
    case SleepSource::Rule:
        // The detail names the winning rule and where it is: rule "Chat apps" (rules.toml:12).
        return detail.isEmpty() ? QStringLiteral("rules.toml") : detail;
    case SleepSource::Folder:
        return detail.trimmed().isEmpty() ? QStringLiteral("folder") : QStringLiteral("%1 folder").arg(detail.trimmed());
    case SleepSource::Notifications:
        return QStringLiteral("notifications");
    case SleepSource::Essentials:
        return QStringLiteral("Essentials");
    case SleepSource::Pinned:
        return QStringLiteral("Pinned");
    case SleepSource::Today:
        return QStringLiteral("Today");
    case SleepSource::Global:
        return QStringLiteral("Ravel default");
    }
    return QStringLiteral("Ravel default");
}

QString SleepPolicy::stateWord(QString const& state)
{
    if (state == QLatin1String("dozing"))
        return QStringLiteral("Dozing");
    if (state == QLatin1String("frozen"))
        return QStringLiteral("Frozen");
    if (state == QLatin1String("discarded") || state == QLatin1String("unloaded"))
        return QStringLiteral("Unloaded");
    return QStringLiteral("Awake");
}

QString SleepPolicy::formatRemaining(qint64 ms)
{
    // Whole minutes only, so the text changes at most once a minute (design §2.5).
    if (ms < 90LL * 1000LL)
        return QStringLiteral("1 min");
    qint64 const minutes = (ms + 30LL * 1000LL) / (60LL * 1000LL);
    if (minutes < 60)
        return QStringLiteral("%1 min").arg(minutes);
    qint64 const h = minutes / 60;
    qint64 const m = minutes % 60;
    return m == 0 ? QStringLiteral("%1 h").arg(h) : QStringLiteral("%1 h %2 m").arg(h).arg(m);
}

QString SleepPolicy::formatSpan(qint64 ms)
{
    qint64 const minutes = std::max<qint64>(1, ms / (60LL * 1000LL));
    if (minutes % (24 * 60) == 0)
        return QStringLiteral("%1 d").arg(minutes / (24 * 60));
    if (minutes < 60)
        return QStringLiteral("%1 min").arg(minutes);
    qint64 const h = minutes / 60;
    qint64 const m = minutes % 60;
    return m == 0 ? QStringLiteral("%1 h").arg(h) : QStringLiteral("%1 h %2 m").arg(h).arg(m);
}

QString SleepPolicy::blockerReason(quint32 blockers)
{
    // Most telling first; one reason is enough for one quiet line.
    static constexpr struct {
        quint32 bit;
        char const* words;
    } kReasons[] = {
        { DiscardBlocker::UserEdits, "unsaved text" },
        { DiscardBlocker::FileSelected, "files to upload" },
        { DiscardBlocker::PostResult, "form result" },
        { DiscardBlocker::AwaitingPermissionPrompt, "permission prompt" },
        { DiscardBlocker::PlayingAudio, "playing sound" },
        { DiscardBlocker::RecentlyPlayedAudio, "recent sound" },
        { DiscardBlocker::CapturingAudio, "microphone" },
        { DiscardBlocker::CapturingVideo, "camera" },
        { DiscardBlocker::SharingDisplay, "sharing your screen" },
        { DiscardBlocker::UsingLocation, "location" },
        { DiscardBlocker::OwnsAView, "Picture-in-Picture" },
        { DiscardBlocker::DevToolsConnected, "developer tools" },
        { DiscardBlocker::StateNotKept, "spot not saved" },
        { DiscardBlocker::Loading, "still loading" },
    };
    for (auto const& r : kReasons) {
        if (blockers & r.bit)
            return QString::fromLatin1(r.words);
    }
    return blockers ? QStringLiteral("page is busy") : QString();
}

QString SleepPolicy::formatMediaTime(double seconds)
{
    if (!(seconds >= 0.0) || !std::isfinite(seconds))
        return {};
    qint64 const total = static_cast<qint64>(std::floor(seconds));
    qint64 const h = total / 3600;
    qint64 const m = (total % 3600) / 60;
    qint64 const s = total % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3").arg(h).arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(m).arg(s, 2, 10, QLatin1Char('0'));
}

QString SleepPolicy::meterNextStep(SleepMeterFacts const& f)
{
    SleepLevel const level = f.sleep.level;
    qint64 const unloadMs = f.sleep.unloadAfterMs;

    if (f.state == QLatin1String("discarded") || f.state == QLatin1String("unloaded")) {
        if (f.resumeSeconds >= 1.0) // DiscardSnapshot::kMinResumeSeconds
            return QStringLiteral("Resumes at %1").arg(formatMediaTime(f.resumeSeconds));
        if (f.hasResumePoint)
            return QStringLiteral("Your spot is saved");
        return {};
    }
    if (!f.lifecycleEnabled)
        return QStringLiteral("Sleeping is off");

    if (f.state == QLatin1String("dozing")) {
        if (f.sleep.source == SleepSource::Notifications)
            return QStringLiteral("Notifications on");
        return QStringLiteral("Never unloads");
    }

    if (f.state == QLatin1String("frozen")) {
        if (level != SleepLevel::Unload)
            return QStringLiteral("Never unloads");
        qint64 const left = unloadMs - f.hiddenMs;
        if (f.unloadBlockers != 0 && left <= 0)
            return QStringLiteral("Kept loaded: %1").arg(blockerReason(f.unloadBlockers));
        if (left <= 0)
            return QStringLiteral("Unloads soon");
        return QStringLiteral("Unloads in %1").arg(formatRemaining(left));
    }

    // Awake.
    if (f.visible)
        return levelLong(level, unloadMs);
    if (level == SleepLevel::AlwaysAwake)
        return QStringLiteral("Never sleeps");
    if (!f.keptAwake.isEmpty())
        return QStringLiteral("Kept awake: %1").arg(f.keptAwake);

    bool const sleepsInPlace = f.canFreeze && f.freezeAfterMs > 0;
    if (sleepsInPlace) {
        qint64 const left = f.freezeAfterMs - f.hiddenMs;
        if (left > 0) {
            QString const verb = level == SleepLevel::Doze ? QStringLiteral("Dozes") : QStringLiteral("Freezes");
            return QStringLiteral("%1 in %2").arg(verb, formatRemaining(left));
        }
    }
    if (level == SleepLevel::Unload) {
        qint64 const left = unloadMs - f.hiddenMs;
        if (f.unloadBlockers != 0 && left <= 0)
            return QStringLiteral("Kept loaded: %1").arg(blockerReason(f.unloadBlockers));
        if (left > 0)
            return QStringLiteral("Unloads in %1").arg(formatRemaining(left));
        return QStringLiteral("Unloads soon");
    }
    // Hidden past the grace period but not asleep yet (the sweep runs every 15 s).
    return level == SleepLevel::Doze ? QStringLiteral("Dozes soon") : QStringLiteral("Freezes soon");
}

}
