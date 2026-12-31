#include "model/TabManager.h"
#include "model/SessionStore.h"
#include "model/TabManagerInternal.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/DownloadGuard.h"

#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>

namespace Ravel {

namespace {

constexpr qsizetype kMaxArchivedTabs = 500;

void appendArchive(QVector<ArchivedTabEntry>& archive, QStringList& lastIds, QVector<ArchivedTabEntry> const& entries)
{
    archive.append(entries);
    if (archive.size() > kMaxArchivedTabs)
        archive.remove(0, archive.size() - kMaxArchivedTabs);
    for (qsizetype i = std::max<qsizetype>(0, entries.size() - kMaxArchivedTabs); i < entries.size(); ++i)
        lastIds.append(entries.at(i).archiveId);
}

constexpr qint64 kHourMs = 3600LL * 1000LL;
constexpr qint64 kDayMs = 24LL * kHourMs;

QString normalized_http_host(QString const& rawUrl)
{
    QUrl const parsed(rawUrl.trimmed());
    QString const scheme = parsed.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    QString host = parsed.host().toLower();
    if (host.startsWith(QStringLiteral("www.")) && host.size() > 4)
        host = host.mid(4);
    return host;
}

} // namespace

// ============================================================================
// Today Tab Auto-Archive (§4.4)
// ============================================================================

qint64 TabManager::archiveThresholdMsForSetting(QString const& archiveAfter)
{
    if (archiveAfter == QStringLiteral("12h"))
        return 12LL * kHourMs;
    if (archiveAfter == QStringLiteral("24h"))
        return 24LL * kHourMs;
    if (archiveAfter == QStringLiteral("7d"))
        return 7LL * kDayMs;
    if (archiveAfter == QStringLiteral("30d"))
        return 30LL * kDayMs;
    return -1;
}

void TabManager::computeArchiveWarning(
    TabEntry const& tab,
    qint64 nowMs,
    qreal& outFraction,
    int& outMinutesRemaining) const
{
    outFraction = 0.0;
    outMinutesRemaining = -1;

    if (tab.isEssential || tab.isPinned || jarForTab(tab) != SessionJar::Shared)
        return;

    auto* cfg = effectiveConfig();
    qint64 const thresholdMs = archiveThresholdMsForSetting(cfg ? cfg->archiveAfter() : QStringLiteral("12h"));
    if (thresholdMs <= 0)
        return;

    qint64 const elapsed = std::max<qint64>(0, nowMs - tab.lastActiveMs);
    qint64 const remaining = thresholdMs - elapsed;
    if (remaining <= 0 || remaining > kHourMs)
        return;

    if (isProtectedFromAutoArchive(tab, activeSplitGroupId()))
        return;

    outMinutesRemaining = std::clamp(static_cast<int>(std::ceil(static_cast<double>(remaining) / 60000.0)), 1, 60);
    outFraction = std::clamp(1.0 - (static_cast<double>(remaining) / static_cast<double>(kHourMs)), 0.01, 1.0);
}

bool TabManager::isProtectedFromAutoArchive(TabEntry const& tab, QString const& activeSplitId) const
{
    if (tab.id == m_activeTabId || tab.isAudible || tab.isInPip || tab.inMiniRavel || tab.agentActive || tab.agentBusy || tab.leftForUser)
        return true;
    // Still a pinned tab, only lent to a split with a loose page (RAV-309).
    if (splitReturnStands(tab))
        return true;
    if (m_pendingTabCloses.contains(tab.id))
        return true;
    if ((m_quitPhase == QuitPhase::Preflight || m_quitPhase == QuitPhase::Draining)
        && (m_quitCurrentTabId == tab.id || m_quitPreflightQueue.contains(tab.id) || m_quitDrainingTabs.contains(tab.id))) {
        return true;
    }
    if (!activeSplitId.isEmpty() && tab.splitGroupId == activeSplitId)
        return true;
    if (DownloadGuard::instance()->hasActiveDownloadForTab(tab.id))
        return true;
    if (tab.webView
        && (DownloadGuard::instance()->promptPending(tab.webView)
            || tab.webView->pasteConfirmationPending()
            || tab.webView->beforeUnloadPending())) {
        return true;
    }

    quint32 rawBlockers = DiscardBlocker::None;
    if (m_discardBlockersHookForTesting)
        rawBlockers = m_discardBlockersHookForTesting(tab.id);
    else if (tab.isLoaded && tab.webView && tab.webView->hasLivePageView())
        rawBlockers = tab.webView->discardBlockers(DiscardReason::Inactivity);

    return (DiscardBlocker::relevant(rawBlockers)
               & ~quint32(DiscardBlocker::MayShowNotifications | DiscardBlocker::Loading))
        != DiscardBlocker::None;
}

void TabManager::removeTodayTabs(QVector<int> const& ids, QVector<ArchivedTabEntry>& entries, QVector<LentTab>& lentTabs, bool clearing)
{
    // Split changes and wake notifications can move rows. Work from the captured IDs.
    for (auto it = ids.crbegin(); it != ids.crend(); ++it) {
        int const tabId = *it;
        if (clearing)
            cancelPendingTabCloseTimer(tabId);
        if (auto const* tab = tabById(tabId); tab && !tab->splitGroupId.isEmpty())
            removeTabFromSplitInternal(tabId);
        if (teardownAndRemoveClosingTab(tabId))
            emit tabClosed(tabId);
    }

    // A split that ended here sends its pinned tab home.
    returnTabsFromSplits();
    lentTabs.removeIf([this](LentTab const& lent) {
        auto const* tab = tabById(lent.id);
        return !tab || !tab->isPinned;
    });
    // Undo mustn't count returned pinned tabs in Today.
    for (auto& entry : entries) {
        entry.originalTodayOrder -= static_cast<int>(std::count_if(lentTabs.cbegin(), lentTabs.cend(), [&](LentTab const& tab) {
            return tab.workspaceId == entry.workspaceId && tab.order < entry.originalTodayOrder;
        }));
    }
}

int TabManager::runAutoArchivePass(qint64 nowMs)
{
    qint64 const now = (nowMs >= 0) ? nowMs : QDateTime::currentMSecsSinceEpoch();

    auto* cfg = effectiveConfig();
    QString const setting = cfg ? cfg->archiveAfter() : QStringLiteral("12h");
    qint64 const thresholdMs = archiveThresholdMsForSetting(setting);
    if (thresholdMs <= 0)
        return 0;

    // Track per-workspace Today order so Undo restores exact relative order.
    QHash<QString, int> todayOrderCounter;
    QVector<int> idsToArchive;
    QVector<ArchivedTabEntry> newEntries;
    QVector<LentTab> lentTabs;

    QString const activeSplitId = activeSplitGroupId();
    for (int i = 0; i < m_tabs.size(); ++i) {
        TabEntry const& tab = m_tabs.at(i);
        if (tab.isEssential || tab.isPinned || jarForTab(tab) != SessionJar::Shared)
            continue;
        int const orderInWorkspace = todayOrderCounter[tab.workspaceId]++;
        if (splitReturnStands(tab))
            lentTabs.append({ tab.id, tab.workspaceId, orderInWorkspace });
        if (isProtectedFromAutoArchive(tab, activeSplitId))
            continue;
        if ((now - tab.lastActiveMs) < thresholdMs)
            continue;

        idsToArchive.append(tab.id);
        // Idle internal pages (e.g. Settings) close cleanly without entering the Archive (§3.1).
        if (!tab.internalPage.isEmpty())
            continue;

        ArchivedTabEntry archived;
        archived.archiveId = QStringLiteral("archive-%1").arg(m_nextArchiveId++);
        archived.url = SessionStore::sanitizeSessionUrl(tab.url);
        archived.title = tab.title == tab.url ? archived.url : tab.title;
        archived.faviconSource = tab.faviconSource;
        archived.groupId = tab.groupId;
        archived.workspaceId = tab.workspaceId;
        archived.sandboxed = isWorkspaceSandboxed(tab.workspaceId);
        archived.sessionJar = sessionJarForWorkspace(tab.workspaceId);
        archived.archivedAtMs = now;
        archived.originalTodayOrder = orderInWorkspace;
        newEntries.append(archived);
    }

    if (idsToArchive.isEmpty())
        return 0;

    removeTodayTabs(idsToArchive, newEntries, lentTabs, /*clearing=*/false);

    if (!newEntries.isEmpty()) {
        m_lastArchivedIds.clear();
        m_lastClearedFolders.clear();
        m_lastArchiveReason = QStringLiteral("archived");
        appendArchive(m_archivedTabs, m_lastArchivedIds, newEntries);
        m_archiveNoticeTimer.start();
    }

    emit countChanged();
    emit workspacesChanged();
    if (!newEntries.isEmpty()) {
        emit archiveChanged();
        emit archiveNoticeChanged();
    }
    if (activeSplitGroupId() != activeSplitId)
        emit activeTabStateChanged();
    emit structureChanged();
    return static_cast<int>(newEntries.size());
}

int TabManager::undoLastArchive()
{
    if (m_lastArchivedIds.isEmpty())
        return 0;

    m_archiveNoticeTimer.stop();
    for (auto const& entry : m_archivedTabs) {
        if (m_lastArchivedIds.contains(entry.archiveId)
            && (!workspaceById(entry.workspaceId) || entry.sessionJar != sessionJarForWorkspace(entry.workspaceId)
                || entry.sessionJar != sessionJarForWorkspace(m_currentWorkspaceId)))
            return 0;
    }
    QStringList const idsToRestore = m_lastArchivedIds;
    m_lastArchivedIds.clear();

    // The folders Clear took away come back first, so their tabs go back into them (RAV-268).
    QSet<QString> restoredFolders;
    for (auto const& removed : std::exchange(m_lastClearedFolders, {})) {
        if (groupById(removed.folder.id) || !workspaceById(removed.folder.workspaceId))
            continue;
        m_groups.insert(std::clamp(removed.index, 0, static_cast<int>(m_groups.size())), removed.folder);
        restoredFolders.insert(removed.folder.id);
    }
    // One whose surroundings are gone, pinned or in another Space by now stands on its own.
    for (auto& group : m_groups) {
        auto const* parent = groupById(group.parentGroupId);
        if (restoredFolders.contains(group.id) && (!parent || parent->isPinned || parent->workspaceId != group.workspaceId))
            group.parentGroupId.clear();
    }

    QVector<ArchivedTabEntry> batch;
    QSet<QString> const wanted(idsToRestore.cbegin(), idsToRestore.cend());
    m_archivedTabs.removeIf([&](ArchivedTabEntry const& entry) {
        if (!wanted.contains(entry.archiveId))
            return false;
        batch.append(entry);
        return true;
    });

    // Sort by originalTodayOrder ascending so inserting in sequence reproduces original order.
    std::stable_sort(batch.begin(), batch.end(), [](ArchivedTabEntry const& a, ArchivedTabEntry const& b) {
        if (a.workspaceId != b.workspaceId)
            return a.workspaceId < b.workspaceId;
        return a.originalTodayOrder < b.originalTodayOrder;
    });

    int restored = 0;
    for (auto const& entry : batch) {
        // Compute target index in m_tabs corresponding to originalTodayOrder among Today tabs of entry.workspaceId.
        int insertAt = static_cast<int>(m_tabs.size());
        int seenTodayInWs = 0;
        for (int i = 0; i < m_tabs.size(); ++i) {
            TabEntry const& t = m_tabs.at(i);
            if (!t.isEssential && !t.isPinned && t.workspaceId == entry.workspaceId) {
                if (seenTodayInWs == entry.originalTodayOrder) {
                    insertAt = i;
                    break;
                }
                ++seenTodayInWs;
            }
        }

        CreateTabOptions opts;
        opts.automationUserOnly = true;
        opts.url = entry.url;
        opts.activate = false;
        opts.insertIndex = insertAt;
        opts.isPinned = false;
        opts.isEssential = false;
        opts.workspaceId = workspaceById(entry.workspaceId) ? entry.workspaceId : m_currentWorkspaceId;
        if (!entry.groupId.isEmpty()) {
            if (auto const* grp = groupById(entry.groupId);
                grp && !grp->isPinned && grp->workspaceId == opts.workspaceId) {
                opts.groupId = entry.groupId;
            }
        }
        opts.titleOverride = entry.title;
        opts.faviconOverride = entry.faviconSource;
        // Asleep, like after a restart, or they would all load at once (RAV-284). None of them takes the place
        // of the tab in front, which was never archived. Ravel's own pages don't sleep.
        opts.startUnloaded = internalPageForUrl(entry.url).isEmpty();
        int const tabId = createTabInternal(opts);
        // Nobody unloaded it on purpose, so it wakes together with the rest of a split it joins.
        if (int const row = findIndexById(tabId); row >= 0) {
            m_tabs[row].explicitlyUnloaded = false;
            ++restored;
        }
    }

    emit archiveChanged();
    emit archiveNoticeChanged();
    emit structureChanged();
    return restored;
}

// Keep the original login boundary. Like Today, separate-login archives live only
// in this session. Never unpin a folder to run the general auto-archive pass.
bool TabManager::requestArchiveResearchFolder(QString const& groupId)
{
    QString const target = "folder:" + groupId;
    if (!automationSummary(target).value("agentCreated").toBool() || groupWorkspaceId(groupId) != m_currentWorkspaceId)
        return false;
    QVector<int> ids;
    for (auto const& tab : m_tabs) {
        if (tab.groupId == groupId)
            ids.append(tab.id);
    }
    if (ids.size() > kMaxArchivedTabs)
        return false;
    auto const ready = [this, groupId, ids, space = m_currentWorkspaceId, jar = sessionJarForWorkspace(m_currentWorkspaceId)] {
        auto const* folder = groupById(groupId);
        if (!folder || !folder->isPinned || folder->workspaceId != space || sessionJarForWorkspace(space) != jar
            || m_grants.contains("folder:" + groupId) || !effectiveConfig() || !effectiveConfig()->automationEnabled())
            return false;
        for (auto const& group : m_groups) {
            if (group.parentGroupId == groupId)
                return false;
        }
        QVector<int> members;
        for (auto const& tab : m_tabs) {
            if (tab.groupId != groupId)
                continue;
            if (tab.workspaceId != space || tab.inMiniRavel || tab.isEssential || !tab.internalPage.isEmpty()
                || SessionStore::sanitizeSessionUrl(tab.url).isEmpty())
                return false;
            members.append(tab.id);
        }
        return members == ids;
    };
    if (!ready())
        return false;
    revokeAutomationTarget(target);
    if (!ready())
        return false;
    auto const selection = sharingSelection(target);
    return requestBulkClose(ids, [this, target, groupId, ids, ready, selection] {
        if (!ready() || selection != sharingSelection(target))
            return;
        QVector<ArchivedTabEntry> entries;
        for (int id : ids) {
            auto const& tab = *tabById(id);
            ArchivedTabEntry entry;
            entry.archiveId = QStringLiteral("archive-%1").arg(m_nextArchiveId++);
            entry.url = SessionStore::sanitizeSessionUrl(tab.url);
            entry.title = tab.title == tab.url ? entry.url : tab.title;
            entry.faviconSource = tab.faviconSource;
            entry.workspaceId = tab.workspaceId;
            entry.sandboxed = isWorkspaceSandboxed(tab.workspaceId);
            entry.sessionJar = sessionJarForWorkspace(tab.workspaceId);
            entry.archivedAtMs = QDateTime::currentMSecsSinceEpoch();
            entries.append(entry);
        }
        auto const previous = m_archivedTabs;
        QStringList saved;
        appendArchive(m_archivedTabs, saved, entries);
        if (!saveSessionNow()) {
            m_archivedTabs = previous;
            emit internalPageErrorToast(tr("Couldn’t save the archive. Your tabs are still open and sharing is off."));
            return;
        }
        emit archiveChanged();
        if (ready() && selection == sharingSelection(target)) {
            closeGroup(groupId);
            emit internalPageErrorToast(tr("Saved in Archived Tabs"));
        }
    });
}

int TabManager::restoreArchivedTab(QString const& archiveId)
{
    int foundIdx = -1;
    for (int i = 0; i < m_archivedTabs.size(); ++i) {
        if (m_archivedTabs.at(i).archiveId == archiveId) {
            foundIdx = i;
            break;
        }
    }
    if (foundIdx < 0)
        return -1;

    ArchivedTabEntry const entry = m_archivedTabs.at(foundIdx);
    if (!workspaceById(entry.workspaceId) || entry.sessionJar != sessionJarForWorkspace(entry.workspaceId)
        || entry.sessionJar != sessionJarForWorkspace(m_currentWorkspaceId))
        return -1;
    m_archivedTabs.remove(foundIdx);
    bool const noticeAffected = m_lastArchivedIds.removeAll(archiveId) > 0;

    QString const targetWorkspace = workspaceById(entry.workspaceId) ? entry.workspaceId : m_currentWorkspaceId;
    if (targetWorkspace != m_currentWorkspaceId)
        switchWorkspace(targetWorkspace);

    // Top of Today in the target workspace (right after Pinned/Essential tabs).
    int insertAt = 0;
    while (insertAt < m_tabs.size() && (m_tabs.at(insertAt).isEssential || m_tabs.at(insertAt).isPinned))
        ++insertAt;

    CreateTabOptions opts;
    opts.automationUserOnly = true;
    opts.url = entry.url;
    opts.activate = true;
    opts.insertIndex = insertAt;
    opts.isPinned = false;
    opts.isEssential = false;
    opts.workspaceId = targetWorkspace;
    if (!entry.groupId.isEmpty()) {
        if (auto const* grp = groupById(entry.groupId);
            grp && !grp->isPinned && grp->workspaceId == targetWorkspace) {
            opts.groupId = entry.groupId;
        }
    }
    opts.titleOverride = entry.title;
    opts.faviconOverride = entry.faviconSource;
    int const restoredId = createTabInternal(opts);

    emit archiveChanged();
    if (noticeAffected)
        emit archiveNoticeChanged();
    emit structureChanged();
    return restoredId;
}

bool TabManager::forgetArchivedTab(QString const& archiveId)
{
    for (int i = 0; i < m_archivedTabs.size(); ++i) {
        if (m_archivedTabs.at(i).archiveId == archiveId) {
            m_archivedTabs.remove(i);
            bool const noticeAffected = m_lastArchivedIds.removeAll(archiveId) > 0;
            emit archiveChanged();
            if (noticeAffected)
                emit archiveNoticeChanged();
            emit structureChanged();
            return true;
        }
    }
    return false;
}

bool TabManager::forgetArchivedTabsOf(std::function<bool(QString const& workspaceId)> const& matches)
{
    m_lastClearedFolders.removeIf([&](RemovedFolder const& removed) { return matches(removed.folder.workspaceId); });
    bool noticeAffected = false;
    auto const forgotten = m_archivedTabs.removeIf([&](ArchivedTabEntry const& entry) {
        if (!matches(entry.workspaceId))
            return false;
        noticeAffected = m_lastArchivedIds.removeAll(entry.archiveId) > 0 || noticeAffected;
        return true;
    });
    if (forgotten == 0)
        return false;
    emit archiveChanged();
    if (noticeAffected) {
        if (m_lastArchivedIds.isEmpty())
            m_archiveNoticeTimer.stop();
        emit archiveNoticeChanged();
    }
    return true;
}

void TabManager::dismissArchiveNotice()
{
    m_archiveNoticeTimer.stop();
    m_lastClearedFolders.clear();
    if (m_lastArchivedIds.isEmpty())
        return;
    m_lastArchivedIds.clear();
    emit archiveNoticeChanged();
    emit structureChanged();
}

QVariantList TabManager::archivedTabs(QString const& filterQuery) const
{
    QString const needle = filterQuery.trimmed().toLower();

    QVector<ArchivedTabEntry const*> matching;
    matching.reserve(m_archivedTabs.size());
    auto const currentJar = sessionJarForWorkspace(m_currentWorkspaceId);
    for (auto const& entry : m_archivedTabs) {
        if (entry.sessionJar != currentJar || sessionJarForWorkspace(entry.workspaceId) != currentJar)
            continue;
        if (!needle.isEmpty()) {
            if (!entry.title.toLower().contains(needle) && !entry.url.toLower().contains(needle))
                continue;
        }
        matching.append(&entry);
    }

    std::stable_sort(matching.begin(), matching.end(), [](ArchivedTabEntry const* a, ArchivedTabEntry const* b) {
        return a->archivedAtMs > b->archivedAtMs;
    });

    QDate const todayDate = QDate::currentDate();
    QDate const yesterdayDate = todayDate.addDays(-1);

    QVariantList result;
    result.reserve(matching.size());
    for (auto const* entry : matching) {
        QDateTime const dt = QDateTime::fromMSecsSinceEpoch(entry->archivedAtMs);
        QDate const d = dt.date();
        QString dayGroup;
        if (d == todayDate)
            dayGroup = QStringLiteral("Today");
        else if (d == yesterdayDate)
            dayGroup = QStringLiteral("Yesterday");
        else
            dayGroup = dt.toString(QStringLiteral("ddd MMM d"));

        QVariantMap item;
        item.insert(QStringLiteral("archiveId"), entry->archiveId);
        item.insert(QStringLiteral("title"), entry->title);
        item.insert(QStringLiteral("url"), entry->url);
        item.insert(QStringLiteral("faviconSource"), entry->faviconSource);
        item.insert(QStringLiteral("workspaceId"), entry->workspaceId);
        item.insert(QStringLiteral("archivedAtMs"), entry->archivedAtMs);
        item.insert(QStringLiteral("sandboxed"), entry->sandboxed);
        item.insert(QStringLiteral("dayGroup"), dayGroup);
        item.insert(QStringLiteral("timeLabel"), dt.toString(QStringLiteral("HH:mm")));
        result.append(item);
    }
    return result;
}


int TabManager::clearTodayTabs()
{
    return clearTodayTabsByIds(nullptr, -1);
}

bool TabManager::requestClearTodayTabs()
{
    QVector<int> candidateIds;
    QString const activeSplitId = activeSplitGroupId();
    for (auto const& tab : m_tabs) {
        if (tab.isEssential || tab.workspaceId != m_currentWorkspaceId || tab.isPinned)
            continue;
        if (tab.id == m_activeTabId || tab.isAudible || tab.inMiniRavel || splitReturnStands(tab))
            continue;
        if (!activeSplitId.isEmpty() && tab.splitGroupId == activeSplitId)
            continue;
        candidateIds.append(tab.id);
    }

    int const restoreActiveTabId = m_activeTabId;
    QSet<int> const targetIds(candidateIds.begin(), candidateIds.end());
    QPointer<TabManager> safeThis(this);
    return requestBulkClose(candidateIds, [safeThis, targetIds, restoreActiveTabId]() {
        if (safeThis)
            safeThis->clearTodayTabsByIds(&targetIds, restoreActiveTabId);
    });
}

int TabManager::clearTodayTabsByIds(QSet<int> const* onlyTabIds, int restoreActiveTabId)
{
    qint64 const now = QDateTime::currentMSecsSinceEpoch();
    QVector<int> idsToArchive;
    QVector<ArchivedTabEntry> newEntries;
    QVector<LentTab> lentTabs;
    int orderInWorkspace = 0;

    QString const activeSplitId = activeSplitGroupId();
    bool closedActive = false;
    for (int i = 0; i < m_tabs.size(); ++i) {
        TabEntry const& tab = m_tabs.at(i);
        if (tab.isEssential || tab.workspaceId != m_currentWorkspaceId || tab.isPinned)
            continue;
        int const curOrder = orderInWorkspace++;
        if (splitReturnStands(tab)) {
            lentTabs.append({ tab.id, tab.workspaceId, curOrder });
            continue; // still a pinned tab, only lent to a split with a loose page (RAV-309)
        }
        if (onlyTabIds) {
            if (!onlyTabIds->contains(tab.id))
                continue;
        } else {
            // Safe Clear: never wipe the currently active tab, its split siblings, or an audible tab!
            if (tab.id == m_activeTabId || tab.isAudible || tab.inMiniRavel)
                continue;
            if (!activeSplitId.isEmpty() && tab.splitGroupId == activeSplitId)
                continue;
        }
        if (tab.id == m_activeTabId)
            closedActive = true;

        ArchivedTabEntry archived;
        archived.archiveId = QStringLiteral("archive-%1").arg(m_nextArchiveId++);
        archived.url = SessionStore::sanitizeSessionUrl(tab.url);
        archived.title = tab.title == tab.url ? archived.url : tab.title;
        archived.faviconSource = tab.faviconSource;
        archived.groupId = tab.groupId;
        archived.workspaceId = tab.workspaceId;
        archived.sandboxed = isWorkspaceSandboxed(tab.workspaceId);
        archived.sessionJar = sessionJarForWorkspace(tab.workspaceId);
        archived.archivedAtMs = now;
        archived.originalTodayOrder = curOrder;
        idsToArchive.append(tab.id);
        newEntries.append(archived);
    }

    int const clearedCount = static_cast<int>(idsToArchive.size());
    if (clearedCount == 0)
        return 0;

    removeTodayTabs(idsToArchive, newEntries, lentTabs, /*clearing=*/true);

    // Prune now-empty unpinned Today groups (pinned folders above divider stay intact). A folder with a
    // folder in it that keeps a tab isn't empty.
    QSet<QString> inUse;
    for (auto const& tab : m_tabs) {
        for (auto const* g = groupById(tab.groupId); g && !inUse.contains(g->id); g = groupById(g->parentGroupId))
            inUse.insert(g->id);
    }
    QVector<TabGroupEntry> keptGroups;
    m_lastClearedFolders.clear();
    for (int i = 0; i < m_groups.size(); ++i) {
        TabGroupEntry const& g = m_groups.at(i);
        if (g.workspaceId != m_currentWorkspaceId || g.isPinned || inUse.contains(g.id)) {
            keptGroups.append(g);
            continue;
        }
        m_lastClearedFolders.append({ g, i });
        m_lastClearedFolders.last().folder.collapsedKeptTabIds.clear();
    }
    m_groups.replace(std::move(keptGroups), this);

    m_lastArchivedIds.clear();
    m_lastArchiveReason = QStringLiteral("cleared");
    appendArchive(m_archivedTabs, m_lastArchivedIds, newEntries);

    m_archiveNoticeTimer.start();

    emit countChanged();
    emit workspacesChanged();
    emit archiveChanged();
    emit archiveNoticeChanged();
    if (activeSplitGroupId() != activeSplitId)
        emit activeTabStateChanged();

    if (m_tabs.isEmpty()) {
        deactivateActiveTabInternal();
        emit structureChanged();
        enterRestingStartPage(/*quiet=*/false);
    } else if (closedActive) {
        if (restoreActiveTabId >= 0 && tabById(restoreActiveTabId) != nullptr && restoreActiveTabId != m_activeTabId)
            activateTab(restoreActiveTabId);
        else
            showNextAfterLeaving();
    } else {
        emit structureChanged();
    }
    return clearedCount;
}

void TabManager::sortTodayTabs(QString const& mode)
{
    if (mode != QStringLiteral("manual")
        && mode != QStringLiteral("recent")
        && mode != QStringLiteral("domain")) {
        return;
    }

    m_todaySortMode = mode;
    if (mode == QStringLiteral("manual")) {
        emit structureChanged();
        return;
    }

    QVector<int> todayTabIds;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == m_currentWorkspaceId && !tab.isPinned)
            todayTabIds.append(tab.id);
    }

    if (todayTabIds.size() <= 1) {
        emit structureChanged();
        return;
    }

    if (mode == QStringLiteral("recent")) {
        std::stable_sort(todayTabIds.begin(), todayTabIds.end(), [&](int aId, int bId) {
            auto const* a = tabById(aId);
            auto const* b = tabById(bId);
            if (!a || !b)
                return false;
            return a->lastActivatedMs > b->lastActivatedMs;
        });
    } else if (mode == QStringLiteral("domain")) {
        std::stable_sort(todayTabIds.begin(), todayTabIds.end(), [&](int aId, int bId) {
            auto const* a = tabById(aId);
            auto const* b = tabById(bId);
            if (!a || !b)
                return false;
            QString const hostA = displayHostForUrl(a->url).toLower();
            QString const hostB = displayHostForUrl(b->url).toLower();
            if (hostA.isEmpty() != hostB.isEmpty())
                return !hostA.isEmpty();
            if (hostA != hostB)
                return hostA < hostB;
            return a->title.compare(b->title, Qt::CaseInsensitive) < 0;
        });
    }

    for (int targetPos = 0; targetPos < todayTabIds.size(); ++targetPos) {
        int const desiredId = todayTabIds.at(targetPos);

        int slotIndex = -1;
        int seenToday = 0;
        for (int i = 0; i < m_tabs.size(); ++i) {
            if (!m_tabs.at(i).isEssential && m_tabs.at(i).workspaceId == m_currentWorkspaceId && !m_tabs.at(i).isPinned) {
                if (seenToday == targetPos) {
                    slotIndex = i;
                    break;
                }
                ++seenToday;
            }
        }
        int const currentIndex = findIndexById(desiredId);
        if (slotIndex < 0 || currentIndex < 0 || currentIndex == slotIndex)
            continue;

        int const destRow = (currentIndex < slotIndex) ? (slotIndex + 1) : slotIndex;
        beginMoveRows(QModelIndex(), currentIndex, currentIndex, QModelIndex(), destRow);
        m_tabs.move(currentIndex, slotIndex);
        endMoveRows();
    }

    emit structureChanged();
}

QString TabManager::tidyGroupNameForHost(QString const& normalizedHost)
{
    if (normalizedHost == QStringLiteral("github.com"))
        return QStringLiteral("GitHub");
    if (normalizedHost == QStringLiteral("youtube.com"))
        return QStringLiteral("YouTube");
    if (normalizedHost == QStringLiteral("gitlab.com"))
        return QStringLiteral("GitLab");
    if (normalizedHost == QStringLiteral("nixos.org"))
        return QStringLiteral("NixOS");
    if (normalizedHost == QStringLiteral("stackoverflow.com"))
        return QStringLiteral("Stack Overflow");
    if (normalizedHost == QStringLiteral("reddit.com"))
        return QStringLiteral("Reddit");
    if (normalizedHost == QStringLiteral("kagi.com"))
        return QStringLiteral("Kagi");
    if (normalizedHost == QStringLiteral("amazon.com"))
        return QStringLiteral("Amazon");
    if (normalizedHost == QStringLiteral("nullbee.com"))
        return QStringLiteral("NullBee");
    if (normalizedHost == QStringLiteral("linear.app"))
        return QStringLiteral("Linear");
    if (normalizedHost == QStringLiteral("twitch.tv"))
        return QStringLiteral("Twitch");
    if (normalizedHost == QStringLiteral("news.ycombinator.com"))
        return QStringLiteral("Hacker News");
    if (normalizedHost == QStringLiteral("wikipedia.org") || normalizedHost.endsWith(QStringLiteral(".wikipedia.org")))
        return QStringLiteral("Wikipedia");

    QStringList const parts = normalizedHost.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    QString label = (parts.size() >= 2) ? parts.at(parts.size() - 2) : normalizedHost;
    if (!label.isEmpty())
        label[0] = label.at(0).toUpper();
    return label;
}

int TabManager::tidyTodayTabs()
{
    // Snapshot current Today tabs before mutating so 1-click Undo reverts everything cleanly.
    TidyUndoState snapshot;
    snapshot.workspaceId = m_currentWorkspaceId;
    snapshot.prevSortMode = m_todaySortMode;

    QVector<int> ungroupedIds;
    for (int i = 0; i < m_tabs.size(); ++i) {
        TabEntry const& tab = m_tabs.at(i);
        if (tab.isEssential || tab.workspaceId != m_currentWorkspaceId || tab.isPinned)
            continue;
        snapshot.tabBackups.append(TidyTabBackup { tab.id, tab.isPinned, tab.groupId, i });
        bool const hasValidGroup = !tab.groupId.isEmpty() && groupById(tab.groupId) != nullptr;
        if (!hasValidGroup && tab.splitGroupId.isEmpty() && !tab.leftForUser && !tab.inMiniRavel)
            ungroupedIds.append(tab.id);
    }

    if (ungroupedIds.isEmpty())
        return 0;

    // 1. Build domain -> existing folder affinity map across ALL folders in current Space
    //    (including Pinned folders above the divider such as "Media").
    QHash<QString, QHash<QString, int>> domainGroupCounts;
    for (auto const& tab : m_tabs) {
        if (tab.isEssential || tab.workspaceId != m_currentWorkspaceId || tab.groupId.isEmpty())
            continue;
        auto const* grp = groupById(tab.groupId);
        if (!grp || grp->workspaceId != m_currentWorkspaceId)
            continue;
        QString const host = normalized_http_host(tab.url);
        if (!host.isEmpty())
            domainGroupCounts[host][grp->id] += 1;
    }

    QHash<QString, QString> affinityGroupForHost;
    for (auto it = domainGroupCounts.constBegin(); it != domainGroupCounts.constEnd(); ++it) {
        QString bestGroupId;
        int bestCount = -1;
        bool bestPinned = false;
        int bestOrder = 0x7fffffff;
        for (auto gIt = it.value().constBegin(); gIt != it.value().constEnd(); ++gIt) {
            int const gIdx = findGroupIndexById(gIt.key());
            if (gIdx < 0)
                continue;
            bool const gPinned = m_groups.at(gIdx).isPinned;
            int const cnt = gIt.value();
            if (cnt > bestCount
                || (cnt == bestCount && gPinned && !bestPinned)
                || (cnt == bestCount && gPinned == bestPinned && gIdx < bestOrder)) {
                bestCount = cnt;
                bestPinned = gPinned;
                bestOrder = gIdx;
                bestGroupId = gIt.key();
            }
        }
        if (!bestGroupId.isEmpty())
            affinityGroupForHost.insert(it.key(), bestGroupId);
    }

    // 2. Move stray Today tabs matching an existing folder's domain directly into that folder!
    QSet<int> movedTabIds;
    QHash<QString, int> movedToExistingByFolderName;
    int movedToExistingCount = 0;
    bool movedIntoPinned = false;

    QHash<QString, QVector<int>> remainingHostBuckets;
    QStringList remainingHostOrder;

    for (int tabId : ungroupedIds) {
        int const row = findIndexById(tabId);
        if (row < 0)
            continue;
        QString const host = normalized_http_host(m_tabs.at(row).url);
        if (host.isEmpty())
            continue;

        auto affIt = affinityGroupForHost.constFind(host);
        if (affIt != affinityGroupForHost.constEnd()) {
            auto const* folder = groupById(affIt.value());
            if (folder) {
                m_tabs[row].isPinned = folder->isPinned;
                m_tabs[row].groupId = folder->id;
                movedTabIds.insert(tabId);
                ++movedToExistingCount;
                movedToExistingByFolderName[folder->name] += 1;
                if (folder->isPinned)
                    movedIntoPinned = true;
                emitRowDataChanged(row, { IsPinnedRole, GroupIdRole });
                continue;
            }
        }

        if (!remainingHostBuckets.contains(host))
            remainingHostOrder.append(host);
        remainingHostBuckets[host].append(tabId);
    }

    // 3. Group remaining 2+ same-domain Today tabs into clean Pinned folders above the divider.
    for (QString const& host : remainingHostOrder) {
        auto const& ids = remainingHostBuckets[host];
        if (ids.size() < 2)
            continue;

        QString const groupName = tidyGroupNameForHost(host);
        QString targetGroupId;
        for (auto const& g : m_groups) {
            if (g.workspaceId == m_currentWorkspaceId && g.parentGroupId.isEmpty()
                && g.name.compare(groupName, Qt::CaseInsensitive) == 0) {
                targetGroupId = g.id;
                break;
            }
        }
        if (targetGroupId.isEmpty()) {
            targetGroupId = createGroup(groupName, /*isPinned=*/true);
            if (!targetGroupId.isEmpty())
                snapshot.createdGroupIds.append(targetGroupId);
        }

        auto const* folder = groupById(targetGroupId);
        bool const folderPinned = folder ? folder->isPinned : true;
        if (folderPinned)
            movedIntoPinned = true;

        for (int tabId : ids) {
            int const row = findIndexById(tabId);
            if (row >= 0) {
                m_tabs[row].isPinned = folderPinned;
                m_tabs[row].groupId = targetGroupId;
                movedTabIds.insert(tabId);
            }
        }
    }

    // 4. Sort remaining singleton Today tabs alphabetically by domain.
    QVector<int> remainingBefore;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == m_currentWorkspaceId && !tab.isPinned
            && (tab.groupId.isEmpty() || groupById(tab.groupId) == nullptr)) {
            remainingBefore.append(tab.id);
        }
    }

    sortTodayTabs(QStringLiteral("domain"));

    QVector<int> remainingAfter;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == m_currentWorkspaceId && !tab.isPinned
            && (tab.groupId.isEmpty() || groupById(tab.groupId) == nullptr)) {
            remainingAfter.append(tab.id);
        }
    }

    int sortedMovedCount = 0;
    if (remainingBefore != remainingAfter)
        sortedMovedCount = static_cast<int>(remainingAfter.size());

    int const totalAffected = static_cast<int>(movedTabIds.size()) + sortedMovedCount;
    if (totalAffected > 0) {
        snapshot.affectedCount = totalAffected;
        if (movedToExistingCount == totalAffected && movedToExistingByFolderName.size() == 1) {
            QString const folderName = movedToExistingByFolderName.constBegin().key();
            snapshot.summaryText = (movedToExistingCount == 1)
                ? QStringLiteral("Moved 1 tab to %1").arg(folderName)
                : QStringLiteral("Moved %1 tabs to %2").arg(movedToExistingCount).arg(folderName);
        } else {
            snapshot.summaryText = (totalAffected == 1)
                ? QStringLiteral("Tidied 1 tab")
                : QStringLiteral("Tidied %1 tabs").arg(totalAffected);
        }

        m_tidyUndoState = snapshot;
        m_tidyNoticeTimer.start();

        if (movedIntoPinned && m_pinnedCollapsed) {
            m_pinnedCollapsed = false;
            emit pinnedCollapsedChanged();
        }
        emit tidyNoticeChanged();
    }

    emit structureChanged();
    return totalAffected;
}

int TabManager::undoLastTidy()
{
    m_tidyNoticeTimer.stop();
    if (!hasTidyUndo())
        return 0;

    TidyUndoState const snapshot = m_tidyUndoState;
    m_tidyUndoState = TidyUndoState {};

    int restored = 0;
    for (auto const& backup : snapshot.tabBackups) {
        int const row = findIndexById(backup.tabId);
        if (row < 0)
            continue;
        QString const restoredGroup = (!backup.prevGroupId.isEmpty() && groupById(backup.prevGroupId) != nullptr)
            ? backup.prevGroupId
            : QString();
        if (m_tabs[row].isPinned != backup.wasPinned || m_tabs[row].groupId != restoredGroup) {
            if (!backup.wasPinned && !m_tabs[row].stackId.isEmpty())
                removeTabFromStackInternal(backup.tabId, /*insertBesideInEssentials=*/false);
            int const curRow = findIndexById(backup.tabId);
            if (curRow >= 0) {
                m_tabs[curRow].isPinned = backup.wasPinned;
                m_tabs[curRow].groupId = restoredGroup;
                emitRowDataChanged(curRow, { IsPinnedRole, GroupIdRole });
            }
        }
        ++restored;
    }

    // Restore original relative Today tab order cleanly via beginMoveRows.
    QVector<int> liveIdsInOrigOrder;
    for (auto const& backup : snapshot.tabBackups) {
        if (findIndexById(backup.tabId) >= 0)
            liveIdsInOrigOrder.append(backup.tabId);
    }
    for (int targetPos = 0; targetPos < liveIdsInOrigOrder.size(); ++targetPos) {
        int const desiredId = liveIdsInOrigOrder.at(targetPos);
        int slotIndex = -1;
        int seen = 0;
        for (int i = 0; i < m_tabs.size(); ++i) {
            if (!m_tabs.at(i).isEssential && m_tabs.at(i).workspaceId == snapshot.workspaceId && !m_tabs.at(i).isPinned) {
                if (seen == targetPos) {
                    slotIndex = i;
                    break;
                }
                ++seen;
            }
        }
        int const curIdx = findIndexById(desiredId);
        if (slotIndex < 0 || curIdx < 0 || curIdx == slotIndex)
            continue;
        int const destRow = (curIdx < slotIndex) ? (slotIndex + 1) : slotIndex;
        beginMoveRows(QModelIndex(), curIdx, curIdx, QModelIndex(), destRow);
        m_tabs.move(curIdx, slotIndex);
        endMoveRows();
    }

    // Remove newly created Tidy folders that are now empty.
    if (!snapshot.createdGroupIds.isEmpty()) {
        QSet<QString> const createdSet(snapshot.createdGroupIds.begin(), snapshot.createdGroupIds.end());
        m_groups.removeIf([&](TabGroupEntry const& g) {
            if (!createdSet.contains(g.id))
                return false;
            for (auto const& tab : m_tabs) {
                if (tab.groupId == g.id)
                    return false;
            }
            return true;
        }, this);
    }

    if (!snapshot.prevSortMode.isEmpty())
        m_todaySortMode = snapshot.prevSortMode;

    emit tidyNoticeChanged();
    emit structureChanged();
    return restored;
}

void TabManager::dismissTidyNotice()
{
    m_tidyNoticeTimer.stop();
    if (!hasTidyUndo())
        return;
    m_tidyUndoState = TidyUndoState {};
    emit tidyNoticeChanged();
}


} // namespace Ravel
