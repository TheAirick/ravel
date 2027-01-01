#include "model/TabManager.h"
#include "model/TabManagerInternal.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"

#include <QDateTime>
#include <QSet>
#include <QVariantMap>

#include <algorithm>
#include <utility>

namespace Ravel {

using namespace TabManagerInternal;

void TabManager::setTabPinned(int tabId, bool pinned, bool confirmBoundary)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    if (m_tabs.at(row).isEssential && !confirmBoundary && jarForTab(m_tabs.at(row)) != jarFor(m_currentWorkspaceId, false)) {
        emit boundaryConfirmationRequested(pinned ? "pin" : "unpin", tabId, m_currentWorkspaceId);
        return;
    }
    returnMiniRavelTab(tabId);

    if (m_tabs.at(row).isEssential) {
        withdrawAutomation(tabId);
        // B6: unload before crossing Shared (Essential) -> Sandboxed Space jar.
        bool const crossedJar = (jarForTab(m_tabs.at(row)) != jarFor(m_currentWorkspaceId, false));
        if (crossedJar)
            unloadForSessionBoundary(tabId);
        int const r = findIndexById(tabId);
        if (r < 0)
            return;
        // Demote from Essential to Pinned or Today in current workspace.
        if (!m_tabs.at(r).stackId.isEmpty())
            removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
        else
            m_essentialSlots.removeAll(essential_tab_slot_key(tabId));
        m_tabs[r].isEssential = false;
        m_tabs[r].workspaceId = m_currentWorkspaceId;
        if (crossedJar && m_tabs.at(r).webView)
            m_tabs.at(r).webView->setPrivateSession(isTabSandboxedSession(m_tabs.at(r)));
        m_tabs[r].isPinned = pinned;
        m_tabs[r].groupId.clear();
        emitRowDataChanged(r, { IsEssentialRole, IsPinnedRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole, GroupIdRole, StackIdRole });
        if (crossedJar)
            emit sessionBoundaryUnloaded(tabId, false);
        emit workspacesChanged();
        emit structureChanged();
        return;
    }

    if (!m_tabs.at(row).splitGroupId.isEmpty()) {
        setSplitGroupPinned(m_tabs.at(row).splitGroupId, pinned);
        return;
    }

    if (m_tabs[row].isPinned == pinned)
        return;

    if (!pinned)
        withdrawAutomation(tabId);
    // Unstack if unpinning a member of a Pinned stack (Today tabs never stack).
    if (!pinned && !m_tabs[row].stackId.isEmpty())
        removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);

    m_tabs[row].isPinned = pinned;
    QList<int> changedRoles { IsPinnedRole };
    if (!m_tabs[row].groupId.isEmpty()) {
        if (auto const* grp = groupById(m_tabs[row].groupId); grp && grp->isPinned != pinned) {
            m_tabs[row].groupId.clear();
            changedRoles.append(GroupIdRole);
        }
    }
    if (!pinned || !claimLeftForUserTabIfNeeded(tabId, changedRoles))
        emitRowDataChanged(row, changedRoles);
    emit structureChanged();
}

void TabManager::setTabGroup(int tabId, QString const& groupId)
{
    int row = findIndexById(tabId);
    if (row < 0)
        return;
    returnMiniRavelTab(tabId);

    TabGroupEntry const* grp = nullptr;
    if (!groupId.isEmpty()) {
        grp = groupById(groupId);
        if (!grp)
            return;
        // One-door rule (§2.4): refuse silent cross-Space moves for non-Essential tabs.
        if (!sameSpaceOrEssentialSource(m_tabs.at(row), grp->workspaceId))
            return;
    }

    if (m_tabs.at(row).groupId != groupId) {
        auto const* stack = stackById(m_tabs.at(row).stackId);
        auto const* split = splitGroupById(m_tabs.at(row).splitGroupId);
        auto const members = stack && !stack->isEssential && (!grp || grp->isPinned) ? stack->memberTabIds
            : split ? split->paneTabIds : QVector<int> { tabId };
        withdrawAutomationMembers(members, m_grants.contains("folder:" + groupId));
        grp = groupById(groupId);
        if (!grp && !groupId.isEmpty())
            return;
        row = findIndexById(tabId);
        if (row < 0)
            return;
    }
    bool crossedJar = false;
    if (m_tabs.at(row).isEssential && grp) {
        // Demoting the active Essential into a folder of a Space that isn't on screen (API,
        // automation) picks a new active tab on screen first (RAV-56 fuzz).
        if (tabId == m_activeTabId && grp->workspaceId != m_currentWorkspaceId) {
            QString const targetGroupId = grp->id;
            showNextAfterLeaving(-1, { tabId });
            grp = groupById(targetGroupId);
            row = findIndexById(tabId);
            if (!grp || row < 0)
                return;
        }
        crossedJar = (jarForTab(m_tabs.at(row)) != jarFor(grp->workspaceId, false));
        if (crossedJar)
            unloadForSessionBoundary(tabId);
        row = findIndexById(tabId);
        if (row < 0)
            return;
        if (!m_tabs.at(row).stackId.isEmpty())
            removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
        else
            m_essentialSlots.removeAll(essential_tab_slot_key(tabId));
        m_tabs[row].isEssential = false;
    }

    if (!m_tabs.at(row).splitGroupId.isEmpty()) {
        setSplitGroupFolder(m_tabs.at(row).splitGroupId, groupId);
        return;
    }

    // Essentials never sit in a folder, so "no folder" leaves an Essential (and its stack and
    // Essential slot) exactly as it is (RAV-56 note 11).
    if (!grp && m_tabs.at(row).isEssential)
        return;

    bool nextPinned = m_tabs[row].isPinned;
    QString nextWorkspace = m_tabs[row].workspaceId;
    if (grp) {
        nextPinned = grp->isPinned;
        nextWorkspace = grp->workspaceId;
    }

    // A Pinned stack lives in one folder: re-foldering one member moves the whole stack
    // (RAV-56 note 11). Moving a member to a Today folder still takes it out of the stack.
    if (QString const stackId = m_tabs.at(row).stackId; nextPinned && !stackId.isEmpty()) {
        if (auto const* st = stackById(stackId); st && !st->isEssential) {
            bool changed = false;
            for (int memberId : st->memberTabIds) {
                int const memberRow = findIndexById(memberId);
                if (memberRow < 0 || m_tabs.at(memberRow).groupId == groupId)
                    continue;
                m_tabs[memberRow].groupId = groupId;
                emitRowDataChanged(memberRow, { GroupIdRole });
                changed = true;
            }
            if (changed) {
                emit workspacesChanged();
                emit structureChanged();
            }
            return;
        }
    }

    if (!nextPinned && !m_tabs[row].stackId.isEmpty())
        removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);

    if (m_tabs[row].groupId == groupId
        && m_tabs[row].isPinned == nextPinned
        && m_tabs[row].workspaceId == nextWorkspace) {
        return;
    }

    if (grp && m_tabs[row].leftForUser) {
        claimLeftForUserTabIfNeeded(tabId);
        row = findIndexById(tabId);
        if (row < 0)
            return;
    }

    bool const workspaceChanged = m_tabs[row].workspaceId != nextWorkspace;
    if (workspaceChanged) {
        if (m_tabs[row].webView)
            m_tabs[row].webView->setInteractiveAgentPage(false);
        m_tabs[row].agentPage.reset();
        m_tabs[row].agentModeOverride.reset();
        m_tabs[row].agentOpeningFullPage = false;
        m_tabs[row].agentModeAppliesNextPage = false;
        m_tabs[row].agentActivityStatus.clear();
    }
    m_tabs[row].groupId = groupId;
    m_tabs[row].isPinned = nextPinned;
    m_tabs[row].workspaceId = nextWorkspace;
    emitRowDataChanged(row, { GroupIdRole, IsPinnedRole, IsEssentialRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
    if (crossedJar)
        emit sessionBoundaryUnloaded(tabId, false);
    if (effectiveConfig() && effectiveConfig()->automationEnabled())
        publishSharingChange();
    emit workspacesChanged();
    emit structureChanged();
}


// ============================================================================
// Drag-and-Drop Moves & Reordering (§3.6)
// ============================================================================

bool TabManager::moveTabToPinned(int tabId, int targetIndex, QString const& workspaceId)
{
    return moveTabToSection(tabId, targetIndex, workspaceId, true);
}

bool TabManager::moveTabToToday(int tabId, int targetIndex, QString const& workspaceId)
{
    return moveTabToSection(tabId, targetIndex, workspaceId, false);
}

bool TabManager::moveTabToSection(int tabId, int targetIndex, QString const& workspaceId, bool pinned)
{
    int row = findIndexById(tabId);
    if (row < 0)
        return false;

    bool const wasEssential = m_tabs.at(row).isEssential;
    QString const targetWs = workspaceId.isEmpty()
        ? (wasEssential ? m_currentWorkspaceId : m_tabs.at(row).workspaceId)
        : workspaceId;

    if (!workspaceById(targetWs) || (wasEssential && jarForTab(m_tabs.at(row)) != jarFor(targetWs, false)))
        return false;
    returnMiniRavelTab(tabId);
    row = findIndexById(tabId);
    if (row < 0)
        return false;
    if (!wasEssential && targetWs != m_tabs.at(row).workspaceId)
        return false;

    if (!m_tabs.at(row).splitGroupId.isEmpty())
        return setSplitGroupPinned(m_tabs.at(row).splitGroupId, pinned);

    bool crossedJar = false;
    if (wasEssential) {
        crossedJar = (jarForTab(m_tabs.at(row)) != jarFor(targetWs, false));
        if (crossedJar)
            unloadForSessionBoundary(tabId);
        row = findIndexById(tabId);
        if (row < 0)
            return false;
    }
    if (wasEssential || !pinned)
        withdrawAutomation(tabId);
    if (wasEssential || !pinned) {
        if (!m_tabs.at(row).stackId.isEmpty())
            removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
        else if (wasEssential)
            m_essentialSlots.removeAll(essential_tab_slot_key(tabId));
        row = findIndexById(tabId);
        if (row < 0)
            return false;
        m_tabs[row].isEssential = false;
        m_tabs[row].workspaceId = targetWs;
    }

    if (pinned && m_tabs[row].leftForUser) {
        claimLeftForUserTabIfNeeded(tabId);
        row = findIndexById(tabId);
        if (row < 0)
            return false;
    }

    m_tabs[row].isPinned = pinned;
    if (!m_tabs[row].groupId.isEmpty()) {
        if (auto const* grp = groupById(m_tabs[row].groupId); grp && grp->isPinned != pinned)
            m_tabs[row].groupId.clear();
    }
    emitRowDataChanged(row, { IsEssentialRole, IsPinnedRole, GroupIdRole, StackIdRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
    if (crossedJar)
        emit sessionBoundaryUnloaded(tabId, false);

    if (targetIndex >= 0 && targetIndex < m_tabs.size()) {
        row = findIndexById(tabId);
        if (row >= 0 && row != targetIndex) {
            int const destRow = (row < targetIndex) ? (targetIndex + 1) : targetIndex;
            beginMoveRows(QModelIndex(), row, row, QModelIndex(), destRow);
            m_tabs.move(row, targetIndex);
            endMoveRows();
        }
    }

    emit workspacesChanged();
    emit structureChanged();
    return true;
}

bool TabManager::moveTabIntoGroup(int tabId, QString const& groupId)
{
    auto const* grp = groupById(groupId);
    if (!grp)
        return false;
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;
    if (!sameSpaceOrEssentialSource(m_tabs.at(row), grp->workspaceId))
        return false;
    setTabGroup(tabId, groupId);
    return true;
}

bool TabManager::moveStackIntoGroup(QString const& stackId, QString const& groupId)
{
    auto const* st = stackById(stackId);
    auto const* grp = groupById(groupId);
    // Only Pinned stacks can move into a Pinned group in the same workspace (Today tabs never stack, M3).
    if (!st || st->isEssential || !grp || !grp->isPinned || st->workspaceId != grp->workspaceId)
        return false;

    auto const members = st->memberTabIds;
    if (!members.isEmpty() && tabById(members.first()) && tabById(members.first())->groupId != groupId)
        withdrawAutomationMembers(members, m_grants.contains("folder:" + groupId));
    for (int memberId : members) {
        int const row = findIndexById(memberId);
        if (row < 0)
            continue;
        if (m_tabs[row].groupId != groupId) {
            m_tabs[row].groupId = groupId;
            emitRowDataChanged(row, { GroupIdRole });
        }
    }

    emit structureChanged();
    return true;
}

bool TabManager::reorderStackRelative(QString const& draggedStackId, int targetTabId, bool insertAfter)
{
    auto const* st = stackById(draggedStackId);
    if (!st || st->isEssential || st->memberTabIds.isEmpty())
        return false;

    int const targetRowInit = findIndexById(targetTabId);
    if (targetRowInit < 0)
        return false;

    TabEntry const targetCopy = m_tabs.at(targetRowInit);
    if (targetCopy.isEssential || !targetCopy.isPinned || targetCopy.workspaceId != st->workspaceId)
        return false;
    if (targetCopy.stackId == draggedStackId)
        return false;

    QVector<int> const memberIds = st->memberTabIds;
    QString const targetGroupId = targetCopy.groupId;

    if (tabById(memberIds.first()) && tabById(memberIds.first())->groupId != targetGroupId)
        withdrawAutomationMembers(memberIds, m_grants.contains("folder:" + targetGroupId));
    // Align groupId across all stack members so the whole stack moves cleanly as one unit.
    for (int memberId : memberIds) {
        int const row = findIndexById(memberId);
        if (row >= 0 && m_tabs[row].groupId != targetGroupId) {
            m_tabs[row].groupId = targetGroupId;
            emitRowDataChanged(row, { GroupIdRole });
        }
    }

    // Anchor on the first (for before) or last (for after) member of targetTab's stack if target is stacked.
    int anchorTabId = targetTabId;
    if (!targetCopy.stackId.isEmpty()) {
        if (auto const* targetStack = stackById(targetCopy.stackId); targetStack && !targetStack->memberTabIds.isEmpty()) {
            anchorTabId = insertAfter ? targetStack->memberTabIds.last() : targetStack->memberTabIds.first();
        }
    }

    moveTabRowsBeside(memberIds, anchorTabId, insertAfter);

    emit structureChanged();
    return true;
}

bool TabManager::reorderTabRelative(int draggedTabId, int targetTabId, bool insertAfter)
{
    if (draggedTabId == targetTabId)
        return false;
    int fromRow = findIndexById(draggedTabId);
    int targetRow = findIndexById(targetTabId);
    if (fromRow < 0 || targetRow < 0)
        return false;

    TabEntry const targetCopy = m_tabs.at(targetRow);
    if (targetCopy.isEssential)
        return false;

    // One-door rule (§2.4): refuse silent cross-Space moves for non-Essential tabs.
    if (!sameSpaceOrEssentialSource(m_tabs.at(fromRow), targetCopy.workspaceId))
        return false;
    // Demoting the active Essential into a Space that isn't on screen (API, automation) must not
    // leave an off-screen active tab: pick a new one on screen first, as moveTabToWorkspace does
    // (RAV-56 fuzz).
    if (m_tabs.at(fromRow).isEssential && draggedTabId == m_activeTabId && targetCopy.workspaceId != m_currentWorkspaceId) {
        showNextAfterLeaving(-1, { draggedTabId });
        fromRow = findIndexById(draggedTabId);
        targetRow = findIndexById(targetTabId);
        if (fromRow < 0 || targetRow < 0)
            return false;
    }

    if (!m_tabs.at(fromRow).splitGroupId.isEmpty())
        return reorderSplitGroupRelative(m_tabs.at(fromRow).splitGroupId, targetTabId, insertAfter);

    bool crossedJar = false;
    if (m_tabs.at(fromRow).isEssential) {
        withdrawAutomation(draggedTabId);
        crossedJar = (jarForTab(m_tabs.at(fromRow)) != jarFor(targetCopy.workspaceId, false));
        if (crossedJar)
            unloadForSessionBoundary(draggedTabId);
        fromRow = findIndexById(draggedTabId);
        if (fromRow < 0)
            return false;
        if (!m_tabs.at(fromRow).stackId.isEmpty())
            removeTabFromStackInternal(draggedTabId, /*insertBesideInEssentials=*/false);
        else
            m_essentialSlots.removeAll(essential_tab_slot_key(draggedTabId));
        m_tabs[fromRow].isEssential = false;
    } else if (!m_tabs.at(fromRow).stackId.isEmpty() && m_tabs.at(fromRow).stackId != targetCopy.stackId) {
        removeTabFromStackInternal(draggedTabId, /*insertBesideInEssentials=*/false);
    }

    fromRow = findIndexById(draggedTabId);
    targetRow = findIndexById(targetTabId);
    if (fromRow < 0 || targetRow < 0)
        return false;

    m_tabs[fromRow].isPinned = targetCopy.isPinned;
    if (m_tabs.at(fromRow).groupId != targetCopy.groupId)
        withdrawAutomation(draggedTabId);
    m_tabs[fromRow].groupId = targetCopy.groupId;
    m_tabs[fromRow].workspaceId = targetCopy.workspaceId;
    emitRowDataChanged(fromRow, { IsEssentialRole, IsPinnedRole, GroupIdRole, StackIdRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
    if (crossedJar)
        emit sessionBoundaryUnloaded(draggedTabId, false);

    // Anchor on the outermost row of a split, in model order.
    int anchorId = targetTabId;
    if (!targetCopy.splitGroupId.isEmpty()) {
        if (auto const* targetSg = splitGroupById(targetCopy.splitGroupId); targetSg && !targetSg->paneTabIds.isEmpty()) {
            for (auto const& tab : std::as_const(m_tabs)) {
                if (tab.splitGroupId != targetCopy.splitGroupId)
                    continue;
                anchorId = tab.id;
                if (!insertAfter)
                    break;
            }
        }
    }
    moveTabRowBeside(draggedTabId, anchorId, insertAfter);

    emit workspacesChanged();
    emit structureChanged();
    return true;
}


// ============================================================================
// Tab Groups (§2.6 & §4.1)
// ============================================================================

QString TabManager::createGroup(
    QString const& name,
    bool isPinned,
    QColor const& color,
    QString const& parentGroupId)
{
    return createGroupInWorkspace(name, isPinned, color, parentGroupId, m_currentWorkspaceId);
}

QString TabManager::createGroupInWorkspace(
    QString const& name,
    bool isPinned,
    QColor const& color,
    QString const& parentGroupId,
    QString const& workspaceId)
{
    bool resolvedPinned = isPinned;
    QString resolvedWorkspace = (!workspaceId.isEmpty() && workspaceById(workspaceId))
        ? workspaceId
        : m_currentWorkspaceId;

    if (!parentGroupId.isEmpty()) {
        auto const* parent = groupById(parentGroupId);
        // Reject unknown parent or nesting deeper than 2 levels (§2.6).
        if (!parent || !parent->parentGroupId.isEmpty())
            return {};
        resolvedPinned = parent->isPinned;
        resolvedWorkspace = parent->workspaceId;
    }

    QString const trimmed = name.trimmed();
    TabGroupEntry group;
    group.id = QStringLiteral("group-%1").arg(m_nextGroupId++);
    group.name = trimmed.isEmpty() ? QStringLiteral("New Folder") : trimmed;
    group.color = color;
    group.isPinned = resolvedPinned;
    group.isExpanded = true;
    group.parentGroupId = parentGroupId;
    group.workspaceId = resolvedWorkspace;

    m_groups.append(group);
    emit structureChanged();
    return group.id;
}

bool TabManager::renameGroup(QString const& groupId, QString const& newName)
{
    QString const trimmed = newName.trimmed();
    if (trimmed.isEmpty())
        return false;
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;
    if (grp->name == trimmed)
        return true;
    grp->name = trimmed;
    emit structureChanged();
    return true;
}

bool TabManager::setGroupColor(QString const& groupId, QColor const& color)
{
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;
    QColor const normalized = (color.isValid() && color.alpha() > 0) ? color : QColor();
    if (grp->color == normalized)
        return true;
    grp->color = normalized;
    emit structureChanged();
    return true;
}

bool TabManager::toggleGroupExpanded(QString const& groupId)
{
    auto const* grp = groupById(groupId);
    if (!grp)
        return false;
    return setGroupExpanded(groupId, !grp->isExpanded);
}

bool TabManager::setGroupExpanded(QString const& groupId, bool expanded)
{
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;
    if (expanded) {
        if (grp->isExpanded && grp->collapsedKeptTabIds.isEmpty())
            return true;
        grp->isExpanded = true;
        grp->collapsedKeptTabIds.clear();
        emit structureChanged();
        return true;
    }

    QString const collapsedMode = effectiveConfig()
        ? effectiveConfig()->collapsedGroupShows()
        : QStringLiteral("active");
    QVector<int> nextKept = (collapsedMode == QStringLiteral("none"))
        ? QVector<int>{}
        : activeTabIdsInGroupSubtree(groupId);
    if (!grp->isExpanded && grp->collapsedKeptTabIds == nextKept)
        return true;
    grp->isExpanded = false;
    grp->collapsedKeptTabIds = std::move(nextKept);
    emit structureChanged();
    return true;
}

bool TabManager::setGroupViewMode(QString const& groupId, QString const& mode)
{
    bool valid = false;
    QString const normalized = normalizeGroupViewMode(mode, &valid);
    if (!valid)
        return false;
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;
    if (grp->viewMode == normalized)
        return true;
    grp->viewMode = normalized;
    emit structureChanged();
    return true;
}

bool TabManager::toggleGroupViewMode(QString const& groupId)
{
    auto const* grp = groupById(groupId);
    if (!grp)
        return false;
    return setGroupViewMode(
        groupId,
        grp->viewMode == QLatin1String("grid") ? QStringLiteral("list") : QStringLiteral("grid"));
}

QString TabManager::groupViewMode(QString const& groupId) const
{
    auto const* grp = groupById(groupId);
    return grp ? grp->viewMode : QString();
}

bool TabManager::setGroupPinned(QString const& groupId, bool pinned)
{
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;

    QSet<QString> affectedGroupIds;
    affectedGroupIds.insert(groupId);
    for (auto const& candidate : m_groups) {
        if (candidate.parentGroupId == groupId)
            affectedGroupIds.insert(candidate.id);
    }

    if (!pinned) {
        for (auto const& id : affectedGroupIds)
            revokeAutomationTarget("folder:" + id);
    }
    // RAV-192: pinning changes whether the row stays while its page is in Mini Ravel, so the page
    // comes back to its row first.
    for (int const id : QSet<int>(m_miniRavelTabs)) {
        auto const* hosted = tabById(id);
        if (hosted && !hosted->miniRavelLink && affectedGroupIds.contains(hosted->groupId) && hosted->isPinned != pinned)
            returnMiniRavelTab(id);
    }
    grp = mutableGroupById(groupId);
    if (!grp)
        return false;

    if (!grp->parentGroupId.isEmpty()) {
        if (auto const* parent = groupById(grp->parentGroupId); parent && parent->isPinned != pinned)
            grp->parentGroupId.clear();
    }

    for (auto& g : m_groups) {
        if (affectedGroupIds.contains(g.id))
            g.isPinned = pinned;
    }

    for (auto& sg : m_splitGroups) {
        if (affectedGroupIds.contains(sg.groupId))
            sg.isPinned = pinned;
    }

    for (int i = 0; i < m_tabs.size(); ++i) {
        if (affectedGroupIds.contains(m_tabs[i].groupId) && m_tabs[i].isPinned != pinned) {
            if (!pinned && !m_tabs[i].stackId.isEmpty())
                removeTabFromStackInternal(m_tabs[i].id, /*insertBesideInEssentials=*/false);
            m_tabs[i].isPinned = pinned;
            emitRowDataChanged(i, { IsPinnedRole });
        }
    }

    emit structureChanged();
    return true;
}

bool TabManager::closeGroup(QString const& groupId)
{
    if (findGroupIndexById(groupId) < 0)
        return false;

    QSet<QString> closingGroups;
    closingGroups.insert(groupId);
    for (auto const& g : m_groups) {
        if (g.parentGroupId == groupId)
            closingGroups.insert(g.id);
    }

    for (auto const& id : closingGroups)
        revokeAutomationTarget("folder:" + id);
    // RAV-192: a tab away in Mini Ravel isn't in the folder the user sees, so closing the folder
    // doesn't close the page they are using. Its spot moves up to the folder around it, or to none.
    auto const* closing = groupById(groupId);
    QString const around = closing && groupById(closing->parentGroupId) ? closing->parentGroupId : QString();
    for (int awayRow = 0; awayRow < m_tabs.size(); ++awayRow) {
        if (!m_tabs.at(awayRow).awayInMiniRavel() || !closingGroups.contains(m_tabs.at(awayRow).groupId))
            continue;
        m_tabs[awayRow].groupId = around;
        emitRowDataChanged(awayRow, { GroupIdRole });
    }

    ClosedTabsStep closedStep = closedStepForFolder(groupId);

    m_groups.removeIf([&](TabGroupEntry const& g) {
        return closingGroups.contains(g.id);
    }, this);

    QVector<int> memberTabIds;
    for (auto const& tab : std::as_const(m_tabs)) {
        if (closingGroups.contains(tab.groupId))
            memberTabIds.append(tab.id);
    }

    closeGroupMembers(ClosedTabsStep::Kind::Folder, memberTabIds, std::move(closedStep));
    return true;
}

bool TabManager::requestCloseGroup(QString const& groupId)
{
    if (findGroupIndexById(groupId) < 0)
        return false;

    QSet<QString> closingGroups;
    closingGroups.insert(groupId);
    for (auto const& g : m_groups) {
        if (g.parentGroupId == groupId)
            closingGroups.insert(g.id);
    }

    QVector<int> candidateIds;
    for (auto const& tab : m_tabs) {
        if (closingGroups.contains(tab.groupId) && !tab.awayInMiniRavel())
            candidateIds.append(tab.id);
    }

    QPointer<TabManager> safeThis(this);
    return requestBulkClose(candidateIds, [safeThis, groupId]() {
        if (safeThis)
            safeThis->closeGroup(groupId);
    });
}

QString TabManager::addTabToNewGroup(int tabId, QString const& name)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return {};

    if (m_tabs.at(row).isEssential)
        setTabEssential(tabId, false);

    int const updatedRow = findIndexById(tabId);
    // Demotion can still be waiting for confirmation. Leave both the stack
    // and the destination folder list untouched in that case.
    if (updatedRow < 0 || m_tabs.at(updatedRow).isEssential)
        return {};

    if (!m_tabs.at(updatedRow).stackId.isEmpty())
        removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);

    // Tab Groups live above the dashed divider as Pinned folders (Ardia / Zen layout).
    // Create the group in the tab's own Space (RAV-47 §2.4).
    QString const tabWorkspaceId = m_tabs.at(updatedRow).workspaceId;
    QString const groupId = createGroupInWorkspace(name, /*isPinned=*/true, QColor(), QString(), tabWorkspaceId);
    if (groupId.isEmpty())
        return {};

    int const finalRow = findIndexById(tabId);
    if (finalRow < 0)
        return {};

    // If tab belongs to a split group, move ALL panes together into the new pinned folder (RAV-29).
    QString const splitId = m_tabs.at(finalRow).splitGroupId;
    if (!splitId.isEmpty()) {
        if (m_pinnedCollapsed && tabWorkspaceId == m_currentWorkspaceId) {
            m_pinnedCollapsed = false;
            emit pinnedCollapsedChanged();
        }
        setSplitGroupFolder(splitId, groupId);
        return groupId;
    }

    withdrawAutomation(tabId);
    m_tabs[finalRow].isPinned = true;
    m_tabs[finalRow].groupId = groupId;
    emitRowDataChanged(finalRow, { IsPinnedRole, GroupIdRole });

    if (m_pinnedCollapsed && tabWorkspaceId == m_currentWorkspaceId) {
        m_pinnedCollapsed = false;
        emit pinnedCollapsedChanged();
    }

    emit structureChanged();
    return groupId;
}

QVariantList TabManager::groupsForPicker(QString const& workspaceId) const
{
    QString const targetWs = workspaceId.isEmpty() ? m_currentWorkspaceId : workspaceId;
    QVariantList result;
    for (auto const& g : m_groups) {
        if (g.workspaceId != targetWs)
            continue;
        QVariantMap item;
        item.insert(QStringLiteral("groupId"), g.id);
        item.insert(QStringLiteral("name"), g.name);
        item.insert(QStringLiteral("color"), (g.color.isValid() && g.color.alpha() > 0) ? g.color : QColor(0, 0, 0, 0));
        item.insert(QStringLiteral("isPinned"), g.isPinned);
        item.insert(QStringLiteral("parentGroupId"), g.parentGroupId);
        item.insert(QStringLiteral("viewMode"), g.viewMode);
        result.append(item);
    }
    return result;
}

QString TabManager::groupWorkspaceId(QString const& groupId) const
{
    auto const* grp = groupById(groupId);
    return grp ? grp->workspaceId : QString();
}


} // namespace Ravel
