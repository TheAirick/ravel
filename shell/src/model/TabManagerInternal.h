#pragma once

#include "config/RavelConfig.h"
#include "lifecycle/SleepPolicy.h"
#include "model/TabManager.h"

#include <QLatin1Char>
#include <QLatin1String>
#include <QString>
#include <QUrl>

namespace Ravel::TabManagerInternal {

inline QString normalize_start_page_shortcut_url(QString const& raw)
{
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return {};
    QString candidate = trimmed;
    if (!candidate.contains(QStringLiteral("://"))) {
        if (candidate.contains(QLatin1Char(':')) || candidate.contains(QLatin1Char(' ')) || !candidate.contains(QLatin1Char('.')))
            return {};
        candidate = QStringLiteral("https://") + candidate;
    }
    if (!TabManager::isWebNavigableUrl(candidate))
        return {};
    QUrl const parsed = QUrl::fromUserInput(candidate);
    if (!parsed.isValid())
        return {};
    QString const scheme = parsed.scheme().toLower();
    if (scheme != QLatin1String("http") && scheme != QLatin1String("https"))
        return {};
    if (parsed.host().trimmed().isEmpty())
        return {};
    return parsed.toString(QUrl::RemoveUserInfo);
}

inline QString configured_new_tab_page(RavelConfig const* cfg)
{
    return cfg ? cfg->newTabPage() : QStringLiteral("start-page");
}

inline QString configured_new_tab_url(RavelConfig const* cfg)
{
    return cfg ? cfg->newTabUrl() : QString();
}

inline QString essential_tab_slot_key(int tabId)
{
    return QStringLiteral("tab:%1").arg(tabId);
}

inline QString essential_stack_slot_key(QString const& stackId)
{
    return QStringLiteral("stack:%1").arg(stackId);
}

// Validates a (level, unloadAfter) pair from QML or session.json. An empty level clears it.
inline bool normalizeSleepPair(QString const& levelIn, QString const& unloadIn, QString& levelOut, QString& unloadOut)
{
    QString const level = levelIn.trimmed().toLower();
    if (level.isEmpty()) {
        levelOut.clear();
        unloadOut.clear();
        return true;
    }
    auto const parsed = SleepPolicy::levelFromString(level);
    if (!parsed)
        return false;
    levelOut = SleepPolicy::levelToString(*parsed);
    unloadOut.clear();
    if (*parsed == SleepLevel::Unload && !unloadIn.trimmed().isEmpty()) {
        qint64 const ms = SleepPolicy::parseDuration(unloadIn.trimmed().toLower());
        if (ms <= 0)
            return false;
        unloadOut = SleepPolicy::formatDuration(ms);
    }
    return true;
}

} // namespace Ravel::TabManagerInternal
