#include "config/RavelConfig.h"

#include "config/TomlLite.h"

#include <QFile>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace Ravel {

// The Performance page: when tabs sleep and how much memory they may use.

bool RavelConfig::isValidSleepLevel(QString const& level)
{
    // Exact, like the Rust parser (serde kebab-case).
    QString const& v = level;
    return v == QStringLiteral("always-awake") || v == QStringLiteral("doze") || v == QStringLiteral("freeze")
        || v == QStringLiteral("unload");
}

bool RavelConfig::isValidSleepDuration(QString const& value)
{
    // Exact, like ravel_ipc::parse_sleep_duration_minutes and SleepPolicy::parseDuration:
    // 1 to 6 digits, then m, h or d, from 1 minute to 7 days. No spaces.
    static QRegularExpression const re(QStringLiteral("^([0-9]{1,6})([mhd])$"));
    QRegularExpressionMatch const m = re.match(value);
    if (!m.hasMatch())
        return false;
    qlonglong minutes = m.captured(1).toLongLong();
    QChar const unit = m.captured(2).at(0);
    if (unit == QLatin1Char('h'))
        minutes *= 60;
    else if (unit == QLatin1Char('d'))
        minutes *= 24 * 60;
    return minutes >= 1 && minutes <= 7 * 24 * 60;
}

std::optional<quint64> RavelConfig::parseMemoryBudgetMib(QString const& value)
{
    // Exact, like ravel_ipc::parse_memory_budget_mib: 1 to 6 ASCII digits, then "mb" or "gb",
    // from 512 MiB to 128 GiB. No spaces.
    static QRegularExpression const re(QStringLiteral("^([0-9]{1,6})(mb|gb)$"));
    QRegularExpressionMatch const m = re.match(value);
    if (!m.hasMatch())
        return std::nullopt;
    bool ok = false;
    quint64 const n = m.captured(1).toULongLong(&ok);
    if (!ok)
        return std::nullopt;
    quint64 const mult = (m.captured(2) == QStringLiteral("gb")) ? 1024ULL : 1ULL;
    if (n > (128ULL * 1024ULL) / mult)
        return std::nullopt;
    quint64 const mib = n * mult;
    if (mib < 512ULL || mib > 128ULL * 1024ULL)
        return std::nullopt;
    return mib;
}

bool RavelConfig::isValidMemoryBudget(QString const& value)
{
    return value == QStringLiteral("auto") || value == QStringLiteral("off")
        || parseMemoryBudgetMib(value).has_value();
}

quint64 RavelConfig::autoMemoryBudgetBytes(quint64 memTotalBytes)
{
    constexpr quint64 kMin = 2ULL * 1024ULL * 1024ULL * 1024ULL;
    constexpr quint64 kMax = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    constexpr quint64 kFallback = 3ULL * 1024ULL * 1024ULL * 1024ULL;
    if (memTotalBytes == 0)
        return kFallback;
    quint64 const target = static_cast<quint64>(static_cast<double>(memTotalBytes) * 0.15);
    return std::clamp(target, kMin, kMax);
}

quint64 RavelConfig::readSystemMemTotalBytes()
{
    QFile f(QStringLiteral("/proc/meminfo"));
    if (!f.open(QIODevice::ReadOnly))
        return 0;
    for (QByteArray const& rawLine : f.read(8192).split('\n')) {
        QList<QByteArray> const parts = rawLine.simplified().split(' ');
        if (parts.size() >= 2 && parts.at(0) == "MemTotal:") {
            bool ok = false;
            quint64 const kb = parts.at(1).toULongLong(&ok);
            if (ok)
                return kb * 1024ULL;
        }
    }
    return 0;
}

QString RavelConfig::formatMemoryBudgetLabel(quint64 bytes)
{
    constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
    constexpr double kMiB = 1024.0 * 1024.0;
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        double const gb = static_cast<double>(bytes) / kGiB;
        double const rounded = std::round(gb * 10.0) / 10.0;
        if (std::abs(rounded - std::round(rounded)) < 0.05)
            return QStringLiteral("%1 GB").arg(static_cast<qint64>(std::round(rounded)));
        return QStringLiteral("%1 GB").arg(QString::number(rounded, 'f', 1));
    }
    quint64 const mb = std::max<quint64>(1, static_cast<quint64>(std::round(static_cast<double>(bytes) / kMiB)));
    return QStringLiteral("%1 MB").arg(mb);
}

QString RavelConfig::lifecycleAutoMemoryBudgetLabel() const
{
    return formatMemoryBudgetLabel(autoMemoryBudgetBytes(readSystemMemTotalBytes()));
}

QString RavelConfig::lifecycleKindSleep(QString const& kind) const
{
    if (kind == QStringLiteral("essentials"))
        return m_state.lifecycleEssentialsSleep;
    if (kind == QStringLiteral("pinned"))
        return m_state.lifecyclePinnedSleep;
    if (kind == QStringLiteral("today"))
        return m_state.lifecycleTodaySleep;
    return {};
}

QString RavelConfig::lifecycleKindUnloadAfter(QString const& kind) const
{
    if (kind == QStringLiteral("essentials"))
        return m_state.lifecycleEssentialsUnloadAfter;
    if (kind == QStringLiteral("pinned"))
        return m_state.lifecyclePinnedUnloadAfter;
    if (kind == QStringLiteral("today"))
        return m_state.lifecycleTodayUnloadAfter;
    return {};
}

bool RavelConfig::lifecycleExemptPinnedMigrated() const
{
    // The new tables win over the legacy key; with both pinned and Essentials set explicitly,
    // exempt_pinned no longer changes anything.
    return m_state.lifecycleExemptPinnedExplicit && m_state.lifecycleExemptPinned
        && (m_state.lifecyclePinnedSleep.isEmpty() || m_state.lifecycleEssentialsSleep.isEmpty());
}

void RavelConfig::setLifecycleEnabled(bool enabled)
{
    if (m_state.lifecycleEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.lifecycleEnabled = enabled; });
}

void RavelConfig::setLifecycleFreezeAfter(QString const& value)
{
    if (value != QStringLiteral("30s")
        && value != QStringLiteral("1m")
        && value != QStringLiteral("2m")
        && value != QStringLiteral("5m")
        && value != QStringLiteral("10m")
        && value != QStringLiteral("30m")
        && value != QStringLiteral("never")) {
        return;
    }
    if (m_state.lifecycleFreezeAfter == value)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("freeze_after"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.lifecycleFreezeAfter = value; });
}

void RavelConfig::setLifecycleDiscardAfter(QString const& value)
{
    if (value != QStringLiteral("5m")
        && value != QStringLiteral("15m")
        && value != QStringLiteral("30m")
        && value != QStringLiteral("1h")
        && value != QStringLiteral("2h")
        && value != QStringLiteral("never")) {
        return;
    }
    if (m_state.lifecycleDiscardAfter == value)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("discard_after"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) {
            s.lifecycleDiscardAfter = value;
            s.lifecycleDiscardAfterExplicit = true;
        });
}

void RavelConfig::setLifecyclePsiDiscard(bool enabled)
{
    if (m_state.lifecyclePsiDiscard == enabled)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("psi_discard"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.lifecyclePsiDiscard = enabled; });
}

void RavelConfig::setLifecyclePsiLevel(QString const& level)
{
    if (level != QStringLiteral("some") && level != QStringLiteral("full"))
        return;
    if (m_state.lifecyclePsiLevel == level)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("psi_level"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(level)),
        [level](ConfigState& s) { s.lifecyclePsiLevel = level; });
}

void RavelConfig::setLifecyclePsiStallMs(int stallMs)
{
    if (stallMs < 20 || stallMs > 500)
        return;
    if (m_state.lifecyclePsiStallMs == stallMs)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("psi_stall_ms"),
        ConfigTomlValue::fromLiteral(QString::number(stallMs)),
        [stallMs](ConfigState& s) { s.lifecyclePsiStallMs = stallMs; });
}

void RavelConfig::setLifecycleExemptPinned(bool exempt)
{
    if (m_state.lifecycleExemptPinned == exempt)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("exempt_pinned"),
        ConfigTomlValue::fromLiteral(exempt ? QStringLiteral("true") : QStringLiteral("false")),
        [exempt](ConfigState& s) {
            s.lifecycleExemptPinned = exempt;
            s.lifecycleExemptPinnedExplicit = true;
        });
}

void RavelConfig::setLifecycleNotificationsDoze(bool doze)
{
    if (m_state.lifecycleNotificationsDoze == doze)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("notifications_doze"),
        ConfigTomlValue::fromLiteral(doze ? QStringLiteral("true") : QStringLiteral("false")),
        [doze](ConfigState& s) { s.lifecycleNotificationsDoze = doze; });
}

void RavelConfig::setLifecycleMemoryBudget(QString const& value)
{
    if (!isValidMemoryBudget(value))
        return;
    if (m_state.lifecycleMemoryBudget == value)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("memory_budget"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.lifecycleMemoryBudget = value; });
}

void RavelConfig::writeLifecycleKind(QString const& kind, QString const& level, QString const& unloadAfter)
{
    QString const section = QStringLiteral("lifecycle.") + kind;
    auto fields = [kind](ConfigState& s) -> std::pair<QString*, QString*> {
        if (kind == QStringLiteral("essentials"))
            return { &s.lifecycleEssentialsSleep, &s.lifecycleEssentialsUnloadAfter };
        if (kind == QStringLiteral("pinned"))
            return { &s.lifecyclePinnedSleep, &s.lifecyclePinnedUnloadAfter };
        return { &s.lifecycleTodaySleep, &s.lifecycleTodayUnloadAfter };
    };
    QString const keepUnload = level == QStringLiteral("unload") ? unloadAfter : QString();
    commitSetting(section, QStringLiteral("sleep"),
        level.isEmpty() ? ConfigTomlValue::remove() : ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(level)),
        [fields, level](ConfigState& s) { *fields(s).first = level; });
    commitSetting(section, QStringLiteral("unload_after"),
        keepUnload.isEmpty() ? ConfigTomlValue::remove() : ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(keepUnload)),
        [fields, keepUnload](ConfigState& s) { *fields(s).second = keepUnload; });
}

bool RavelConfig::migrateLegacyLifecycleKeys()
{
    bool changed = false;
    if (m_state.lifecycleExemptPinnedExplicit) {
        // exempt_pinned = true meant "keep pinned tabs and Essentials loaded": Freeze, never unload.
        if (m_state.lifecycleExemptPinned) {
            if (m_state.lifecycleEssentialsSleep.isEmpty())
                writeLifecycleKind(QStringLiteral("essentials"), QStringLiteral("freeze"), {});
            if (m_state.lifecyclePinnedSleep.isEmpty())
                writeLifecycleKind(QStringLiteral("pinned"), QStringLiteral("freeze"), {});
        }
        commitSetting(QStringLiteral("lifecycle"), QStringLiteral("exempt_pinned"), ConfigTomlValue::remove(),
            [](ConfigState& s) {
                s.lifecycleExemptPinned = true;
                s.lifecycleExemptPinnedExplicit = false;
            });
        changed = true;
    }
    if (m_state.lifecycleDiscardAfterExplicit) {
        // discard_after was the Today tabs' unload time; "never" kept them frozen.
        if (m_state.lifecycleTodaySleep.isEmpty()) {
            QString const v = m_state.lifecycleDiscardAfter;
            if (v == QStringLiteral("never"))
                writeLifecycleKind(QStringLiteral("today"), QStringLiteral("freeze"), {});
            else if (isValidSleepDuration(v))
                writeLifecycleKind(QStringLiteral("today"), QStringLiteral("unload"), v);
        }
        commitSetting(QStringLiteral("lifecycle"), QStringLiteral("discard_after"), ConfigTomlValue::remove(),
            [](ConfigState& s) {
                s.lifecycleDiscardAfter = QStringLiteral("15m");
                s.lifecycleDiscardAfterExplicit = false;
            });
        changed = true;
    }
    return changed;
}

bool RavelConfig::setLifecycleKindSleep(QString const& kind, QString const& level, QString const& unloadAfter)
{
    if (kind != QStringLiteral("essentials") && kind != QStringLiteral("pinned") && kind != QStringLiteral("today"))
        return false;
    if (!level.isEmpty() && !isValidSleepLevel(level))
        return false;
    if (!unloadAfter.isEmpty() && !isValidSleepDuration(unloadAfter))
        return false;
    QString const keepUnload = level == QStringLiteral("unload") ? unloadAfter : QString();
    // What this kind had of its own before the old keys were rewritten: "Use default" on a kind
    // that had nothing of its own is a no-op click on the checked row. It must only migrate, and
    // keep what the old keys meant (exempt_pinned = true stays Freeze, discard_after = "1h" stays
    // one hour) instead of clearing the table the migration just wrote.
    QString const before = lifecycleKindSleep(kind);
    bool const migrated = migrateLegacyLifecycleKeys();
    if (level.isEmpty() && before.isEmpty())
        return migrated;
    if (!migrated && lifecycleKindSleep(kind) == level && lifecycleKindUnloadAfter(kind) == keepUnload)
        return false;
    writeLifecycleKind(kind, level, keepUnload);
    return true;
}

void RavelConfig::setLifecycleExemptAudio(bool exempt)
{
    if (m_state.lifecycleExemptAudio == exempt)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("exempt_audio"),
        ConfigTomlValue::fromLiteral(exempt ? QStringLiteral("true") : QStringLiteral("false")),
        [exempt](ConfigState& s) { s.lifecycleExemptAudio = exempt; });
}

}
