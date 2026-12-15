#include "lifecycle/SleepPolicy.h"

#include <QRegularExpression>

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
    qint64 fallback = 30 * SleepDefaults::kMinute;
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
        fallback = 30 * SleepDefaults::kMinute;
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
    return finish(SleepSetting::of(SleepLevel::Unload, 30 * SleepDefaults::kMinute), SleepSource::Global);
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

}
