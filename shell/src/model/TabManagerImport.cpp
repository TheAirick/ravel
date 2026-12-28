#include "model/TabManager.h"
#include "model/TabManagerInternal.h"

#include "importer/ImportSafety.h"

#include <QDateTime>
#include <QSet>

namespace Ravel {

using namespace TabManagerInternal;

QSet<QString> TabManager::importDedupKeysForWorkspace(QString const& workspaceId) const
{
    QSet<QString> keys;
    for (TabEntry const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId != workspaceId)
            continue;
        if (tab.url.isEmpty())
            continue;
        keys.insert(importDedupKey(tab.url));
    }
    return keys;
}

QString TabManager::findImportTargetGroup(
    QString const& workspaceId,
    QString const& parentGroupId,
    QString const& name,
    bool pinned) const
{
    QString const cleanName = sanitizeFolderName(name);
    for (TabGroupEntry const& grp : m_groups) {
        if (grp.workspaceId != workspaceId)
            continue;
        if (grp.isPinned != pinned)
            continue;
        if (grp.parentGroupId != parentGroupId)
            continue;
        if (grp.name.compare(cleanName, Qt::CaseInsensitive) == 0)
            return grp.id;
    }
    return {};
}

TabManager::ImportApplyResult TabManager::applyImportPlan(
    QString const& workspaceId,
    bool pinned,
    QVector<ImportPlanFolder> const& folders,
    QVector<ImportPlanItem> const& items)
{
    ImportApplyResult res;
    if (!workspaceById(workspaceId) || isWorkspaceSandboxed(workspaceId) || isAutomationWorkspace(workspaceId))
        return res;

    QSet<QString> dedupKeys = importDedupKeysForWorkspace(workspaceId);
    int essentialSlotsUsed = static_cast<int>(m_essentialSlots.size());

    struct ValidatedItem {
        QString url;
        QString title;
        QString folderKey;
        bool forcePinned { false };
        bool isEssential { false };
        bool forceToday { false };
    };
    QVector<ValidatedItem> keptItems;
    keptItems.reserve(std::min<int>(static_cast<int>(items.size()), ImportLimits::kMaxImportedItems));

    for (ImportPlanItem const& item : items) {
        auto const sanitized = sanitizeImportUrl(item.url);
        if (sanitized.status != UrlSanitizeStatus::Ok)
            continue;
        QString const key = importDedupKey(sanitized.url);
        if (dedupKeys.contains(key)) {
            ++res.skippedDuplicates;
            continue;
        }
        if (keptItems.size() >= ImportLimits::kMaxImportedItems) {
            ++res.skippedOverLimit;
            continue;
        }
        dedupKeys.insert(key);

        bool makeEssential = item.isEssential;
        bool makeForcePinned = item.forcePinned;
        bool makeForceToday = item.forceToday;
        QString folderKey = item.folderKey;

        if (makeEssential) {
            folderKey.clear();
            makeForceToday = false;
            if (essentialSlotsUsed < ImportLimits::kMaxImportedEssentials) {
                ++essentialSlotsUsed;
                makeForcePinned = false;
            } else {
                // Essentials grid cap reached: keep the link safely as a loose Pinned tab.
                makeEssential = false;
                makeForcePinned = true;
            }
        } else if (makeForceToday) {
            folderKey.clear();
            makeForcePinned = false;
        }

        keptItems.append(ValidatedItem {
            sanitized.url,
            sanitizeImportTitle(item.title, sanitized.url),
            folderKey,
            makeForcePinned,
            makeEssential,
            makeForceToday,
        });
    }

    if (keptItems.isEmpty())
        return res;

    // Determine which plan folders are actually referenced by kept items (plus their parents).
    QHash<QString, ImportPlanFolder> folderByKey;
    folderByKey.reserve(folders.size());
    for (ImportPlanFolder const& f : folders)
        folderByKey.insert(f.key, f);

    QSet<QString> usedFolderKeys;
    for (ValidatedItem const& it : keptItems) {
        if (!it.folderKey.isEmpty() && folderByKey.contains(it.folderKey)) {
            usedFolderKeys.insert(it.folderKey);
            QString const& pKey = folderByKey.value(it.folderKey).parentKey;
            if (!pKey.isEmpty() && folderByKey.contains(pKey))
                usedFolderKeys.insert(pKey);
        }
    }

    // Resolve top-level folders first, then 1-level child subfolders directly in target workspace.
    QHash<QString, QString> resolvedGroupIds;
    auto resolveFolder = [&](ImportPlanFolder const& f) {
        if (!usedFolderKeys.contains(f.key))
            return;
        QString resolvedParentId;
        if (!f.parentKey.isEmpty()) {
            resolvedParentId = resolvedGroupIds.value(f.parentKey);
            if (resolvedParentId.isEmpty())
                return;
        }
        QString const cleanName = sanitizeFolderName(f.name);
        bool const groupPinned = pinned || f.forcePinned;
        QString const existingId = findImportTargetGroup(workspaceId, resolvedParentId, cleanName, groupPinned);
        if (!existingId.isEmpty()) {
            resolvedGroupIds.insert(f.key, existingId);
            ++res.mergedFolders;
            return;
        }
        TabGroupEntry grp;
        grp.id = QStringLiteral("group-%1").arg(m_nextGroupId++);
        grp.name = cleanName;
        grp.color = QColor();
        grp.isPinned = groupPinned;
        grp.isExpanded = false;
        grp.parentGroupId = resolvedParentId;
        grp.workspaceId = workspaceId;
        m_groups.append(grp);
        resolvedGroupIds.insert(f.key, grp.id);
        res.createdGroupIds.append(grp.id);
        ++res.addedFolders;
    };

    for (ImportPlanFolder const& f : folders) {
        if (f.parentKey.isEmpty())
            resolveFolder(f);
    }
    for (ImportPlanFolder const& f : folders) {
        if (!f.parentKey.isEmpty())
            resolveFolder(f);
    }

    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    QVector<TabEntry> newEntries;
    newEntries.reserve(keptItems.size());
    res.createdTabIds.reserve(keptItems.size());

    for (ValidatedItem const& it : keptItems) {
        TabEntry entry;
        entry.id = m_nextTabId++;
        entry.url = it.url;
        entry.initialUrl = it.url;
        entry.title = it.title;
        entry.faviconSource = QString();
        entry.isLoaded = false;
        entry.explicitlyUnloaded = true;
        entry.lifecycleState = LifecycleState::Discarded;
        entry.isActive = false;
        entry.recentlySpawned = false;
        entry.skipStartPage = true;
        if (it.isEssential) {
            entry.isEssential = true;
            entry.isPinned = false;
            entry.groupId = QString();
            entry.workspaceId = (!m_currentWorkspaceId.isEmpty() && workspaceById(m_currentWorkspaceId))
                ? m_currentWorkspaceId
                : workspaceId;
            res.createdEssentialTabIds.append(entry.id);
            ++res.addedEssentials;
        } else if (it.forceToday) {
            entry.isEssential = false;
            entry.isPinned = false;
            entry.groupId = QString();
            entry.workspaceId = workspaceId;
            ++res.addedOpenTabs;
        } else {
            entry.isEssential = false;
            entry.isPinned = pinned || it.forcePinned;
            entry.groupId = resolvedGroupIds.value(it.folderKey);
            entry.workspaceId = workspaceId;
            if (entry.isPinned)
                ++res.addedPinnedTabs;
            else
                ++res.addedOpenTabs;
        }
        entry.lastActiveMs = nowMs;
        entry.lastActivatedMs = nowMs;
        entry.lastIdleSinceMs = nowMs;
        res.createdTabIds.append(entry.id);
        newEntries.append(std::move(entry));
    }

    int const firstRow = static_cast<int>(m_tabs.size());
    int const lastRow = firstRow + static_cast<int>(newEntries.size()) - 1;
    beginInsertRows(QModelIndex(), firstRow, lastRow);
    for (TabEntry& e : newEntries)
        m_tabs.append(std::move(e));
    endInsertRows();

    for (int essId : res.createdEssentialTabIds) {
        QString const slotKey = essential_tab_slot_key(essId);
        if (!m_essentialSlots.contains(slotKey))
            m_essentialSlots.append(slotKey);
    }

    res.batchId = QStringLiteral("import-%1").arg(m_nextImportBatchId++);
    res.addedTabs = static_cast<int>(res.createdTabIds.size());

    ImportBatchRecord rec;
    rec.batchId = res.batchId;
    rec.workspaceId = workspaceId;
    rec.createdTabIds = res.createdTabIds;
    rec.createdEssentialTabIds = res.createdEssentialTabIds;
    rec.createdGroupIds = res.createdGroupIds;
    m_importBatches.append(std::move(rec));
    while (m_importBatches.size() > 3)
        m_importBatches.removeFirst();

    emit countChanged();
    emit workspacesChanged();
    emit structureChanged();
    emit tabsImported(res.batchId, res.addedTabs);

    if (m_autoSaveEnabled)
        saveSessionNow();

    return res;
}

bool TabManager::undoImportBatch(QString const& batchId)
{
    if (batchId.isEmpty())
        return false;

    int batchIdx = -1;
    for (int i = 0; i < m_importBatches.size(); ++i) {
        if (m_importBatches.at(i).batchId == batchId) {
            batchIdx = i;
            break;
        }
    }
    if (batchIdx < 0)
        return false;

    ImportBatchRecord const rec = m_importBatches.takeAt(batchIdx);
    QSet<int> const batchTabIds(rec.createdTabIds.cbegin(), rec.createdTabIds.cend());
    QSet<int> const batchEssentialTabIds(rec.createdEssentialTabIds.cbegin(), rec.createdEssentialTabIds.cend());

    // Only remove tabs from this batch that still exist, remain unloaded/never woken,
    // and have not been stacked, split, modified across Spaces, or manually promoted/demoted.
    // Newly imported Essentials are undone safely only if still untouched Essentials (with
    // their essentialSlots cleaned up); regular imported tabs manually promoted to Essential
    // by the user survive undo.
    QVector<int> rowsToRemove;
    rowsToRemove.reserve(rec.createdTabIds.size());
    for (int row = 0; row < m_tabs.size(); ++row) {
        TabEntry const& tab = m_tabs.at(row);
        if (!batchTabIds.contains(tab.id))
            continue;
        if (tab.isLoaded || !tab.explicitlyUnloaded || tab.isActive || tab.webView
            || !tab.stackId.isEmpty() || !tab.splitGroupId.isEmpty()) {
            continue;
        }
        bool const wasImportedEssential = batchEssentialTabIds.contains(tab.id);
        if (wasImportedEssential) {
            if (!tab.isEssential)
                continue;
        } else {
            if (tab.isEssential || tab.workspaceId != rec.workspaceId)
                continue;
        }
        rowsToRemove.append(row);
    }

    // Group into contiguous ranges and remove highest first (never pushing onto closed-tabs stack).
    if (!rowsToRemove.isEmpty()) {
        int i = static_cast<int>(rowsToRemove.size()) - 1;
        while (i >= 0) {
            int const rangeEnd = rowsToRemove.at(i);
            int rangeStart = rangeEnd;
            while (i > 0 && rowsToRemove.at(i - 1) == rangeStart - 1) {
                --i;
                rangeStart = rowsToRemove.at(i);
            }
            beginRemoveRows(QModelIndex(), rangeStart, rangeEnd);
            for (int r = rangeStart; r <= rangeEnd; ++r) {
                int const removedId = m_tabs[r].id;
                if (m_tabs[r].isEssential)
                    m_essentialSlots.removeAll(essential_tab_slot_key(removedId));
                if (m_hoveredPaneTabId == removedId)
                    m_hoveredPaneTabId = -1;
                for (WorkspaceEntry& ws : m_workspaces) {
                    if (ws.lastActiveTabId == removedId)
                        ws.lastActiveTabId = -1;
                }
                disconnectTabConnections(m_tabs[r]);
            }
            m_tabs.erase(m_tabs.begin() + rangeStart, m_tabs.begin() + rangeEnd + 1);
            endRemoveRows();
            --i;
        }
    }

    // Remove groups created by this batch that are now empty (subfolders first, then parents).
    if (!rec.createdGroupIds.isEmpty()) {
        QSet<QString> const batchGroupIds(rec.createdGroupIds.cbegin(), rec.createdGroupIds.cend());
        for (int pass = 0; pass < 2; ++pass) {
            QSet<QString> nonEmptyGroups;
            for (TabEntry const& tab : m_tabs) {
                if (!tab.groupId.isEmpty())
                    nonEmptyGroups.insert(tab.groupId);
            }
            for (TabGroupEntry const& g : m_groups) {
                if (!g.parentGroupId.isEmpty())
                    nonEmptyGroups.insert(g.parentGroupId);
            }
            m_groups.erase(
                std::remove_if(m_groups.begin(), m_groups.end(), [&](TabGroupEntry const& g) {
                    return batchGroupIds.contains(g.id) && !nonEmptyGroups.contains(g.id);
                }),
                m_groups.end());
        }
    }

    emit countChanged();
    emit workspacesChanged();
    emit structureChanged();

    if (m_autoSaveEnabled)
        saveSessionNow();

    return true;
}

} // namespace Ravel
