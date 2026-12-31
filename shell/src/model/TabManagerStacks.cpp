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

void TabManager::removeTabFromStackInternal(int tabId, bool insertBesideInEssentials)
{
    int const tabRow = findIndexById(tabId);
    if (tabRow < 0)
        return;

    QString const stackId = m_tabs.at(tabRow).stackId;
    if (stackId.isEmpty())
        return;

    if (auto const* stack = stackById(stackId); stack && (stack->isEssential || stack->memberTabIds.size() == 2))
        withdrawAutomationMembers(stack->memberTabIds);
    else
        withdrawAutomation(tabId);
    int const stackIdx = findStackIndexById(stackId);
    m_tabs[tabRow].stackId.clear();
    emitRowDataChanged(tabRow, { StackIdRole });

    if (stackIdx < 0)
        return;

    TabStackEntry& stack = m_stacks[stackIdx];
    bool const isEssentialStack = stack.isEssential;
    stack.memberTabIds.removeAll(tabId);

    QString const stackSlotKey = essential_stack_slot_key(stackId);
    int const slotIdx = isEssentialStack ? m_essentialSlots.indexOf(stackSlotKey) : -1;

    if (isEssentialStack && insertBesideInEssentials) {
        QString const tabSlotKey = essential_tab_slot_key(tabId);
        m_essentialSlots.removeAll(tabSlotKey);
        if (slotIdx >= 0)
            m_essentialSlots.insert(slotIdx + 1, tabSlotKey);
        else
            m_essentialSlots.append(tabSlotKey);
    }

    if (stack.memberTabIds.size() <= 1) {
        int const remainingId = stack.memberTabIds.isEmpty() ? -1 : stack.memberTabIds.first();
        if (remainingId >= 0) {
            int const remRow = findIndexById(remainingId);
            if (remRow >= 0) {
                m_tabs[remRow].stackId.clear();
                emitRowDataChanged(remRow, { StackIdRole });
            }
            if (isEssentialStack) {
                QString const remKey = essential_tab_slot_key(remainingId);
                int const curStackSlot = m_essentialSlots.indexOf(stackSlotKey);
                if (curStackSlot >= 0)
                    m_essentialSlots[curStackSlot] = remKey;
                else if (!m_essentialSlots.contains(remKey))
                    m_essentialSlots.append(remKey);
            }
        } else if (isEssentialStack) {
            m_essentialSlots.removeAll(stackSlotKey);
        }
        m_stacks.remove(stackIdx, this);
        return;
    }

    if (stack.mruTabId == tabId)
        stack.mruTabId = stack.memberTabIds.first();
}


// ============================================================================
// Essentials & Stacks (§2.5, §3.1–§3.6)
// ============================================================================

void TabManager::setTabEssential(int tabId, bool essential, bool confirmBoundary)
{
    int row = findIndexById(tabId);
    if (row < 0 || m_tabs.at(row).isEssential == essential)
        return;

    // B6: Essentials always run in the Shared jar; unload before crossing Sandboxed <-> Essential.
    SessionJar const beforeJar = jarForTab(m_tabs.at(row));
    SessionJar const afterJar = essential ? SessionJar::Shared : jarFor(m_currentWorkspaceId, false);
    bool const crossedJar = (beforeJar != afterJar);
    QString const destination = essential ? defaultSharedWorkspaceId() : m_currentWorkspaceId;
    if (crossedJar && destination.isEmpty())
        return;
    if (crossedJar && !confirmBoundary) {
        emit boundaryConfirmationRequested(essential ? "promote" : "demote", tabId, destination);
        return;
    }
    withdrawAutomation(tabId);
    returnMiniRavelTab(tabId);
    if (crossedJar) {
        if (tabId == m_activeTabId && afterJar != jarFor(m_currentWorkspaceId, false))
            showNextAfterLeaving(-1, { tabId });
        unloadForSessionBoundary(tabId);
    }

    row = findIndexById(tabId);
    if (row < 0 || m_tabs.at(row).isEssential == essential)
        return;

    QString const activeSplitBefore = activeSplitGroupId();
    bool affectedActiveSplit = false;
    bool wasAgentActive = false;
    bool wasAgentPaused = false;
    bool wasAgentOpened = false;
    bool wasAgentLive = false;
    bool wasLeftForUser = false;
    bool hadLeftByAgent = false;
    bool wasTakenOver = false;

    if (essential) {
        if (!m_tabs.at(row).splitGroupId.isEmpty()) {
            affectedActiveSplit = (!activeSplitBefore.isEmpty() && m_tabs.at(row).splitGroupId == activeSplitBefore);
            removeTabFromSplitInternal(tabId);
        }
        if (!m_tabs.at(row).stackId.isEmpty())
            removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
        wasAgentActive = m_tabs.at(row).agentActive;
        wasAgentPaused = m_tabs.at(row).agentPaused;
        wasAgentOpened = m_tabs.at(row).agentOpened;
        wasAgentLive = m_tabs.at(row).agentLive;
        wasLeftForUser = m_tabs.at(row).leftForUser;
        hadLeftByAgent = !m_tabs.at(row).leftByAgent.isEmpty();
        wasTakenOver = m_tabs.at(row).agentTakenOver;
        m_tabs[row].agentActive = false;
        m_tabs[row].agentPaused = false;
        m_tabs[row].agentOpened = false;
        m_tabs[row].agentLive = false;
        m_tabs[row].agentBusy = false;
        m_tabs[row].leftForUser = false;
        m_tabs[row].leftByAgent.clear();
        if (wasLeftForUser)
            m_tabs[row].agentTakenOver = true;
        if (crossedJar)
            m_tabs[row].workspaceId = destination;
        m_tabs[row].isEssential = true;
        m_tabs[row].isPinned = false;
        m_tabs[row].groupId.clear();
        m_tabs[row].stackId.clear();
        m_tabs[row].splitGroupId.clear();
        QString const slotKey = essential_tab_slot_key(tabId);
        if (!m_essentialSlots.contains(slotKey))
            m_essentialSlots.append(slotKey);
    } else {
        if (!m_tabs.at(row).stackId.isEmpty())
            removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
        else
            m_essentialSlots.removeAll(essential_tab_slot_key(tabId));
        m_tabs[row].isEssential = false;
        m_tabs[row].isPinned = false;
        m_tabs[row].groupId.clear();
        m_tabs[row].stackId.clear();
        m_tabs[row].workspaceId = m_currentWorkspaceId;
    }

    if (m_tabs.at(row).webView) {
        if (crossedJar)
            m_tabs.at(row).webView->setPrivateSession(isTabSandboxedSession(m_tabs.at(row)));
        m_tabs.at(row).webView->setEssentialTab(essential);
        m_tabs.at(row).webView->setWorkspaceId(m_tabs.at(row).workspaceId);
    }

    QList<int> changedRoles { IsEssentialRole, IsPinnedRole, GroupIdRole, StackIdRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole };
    if (wasAgentActive)
        changedRoles.append(AgentActiveRole);
    if (wasAgentPaused)
        changedRoles.append(AgentPausedRole);
    if (wasAgentOpened)
        changedRoles.append(AgentOpenedRole);
    if (wasAgentLive)
        changedRoles.append(AgentLiveRole);
    if (wasLeftForUser)
        changedRoles.append(LeftForUserRole);
    if (hadLeftByAgent)
        changedRoles.append(LeftByAgentRole);
    emitRowDataChanged(row, changedRoles);
    if (wasAgentActive)
        emit tabAgentActiveChanged(tabId, false);
    if (wasAgentPaused)
        emit tabAgentPausedChanged(tabId, false);
    if (wasLeftForUser) {
        emit tabLeftForUserChanged(tabId, false);
        if (!wasTakenOver)
            emit tabAgentTakenOver(tabId);
        scheduleSessionSave();
    }
    if (crossedJar)
        emit sessionBoundaryUnloaded(tabId, beforeJar != SessionJar::Shared);
    if (affectedActiveSplit || activeSplitGroupId() != activeSplitBefore)
        emit activeTabStateChanged();
    emit workspacesChanged();
    emit structureChanged();
}

bool TabManager::promoteTabToEssentialAt(int tabId, int targetSlotIndex)
{
    if (findIndexById(tabId) < 0)
        return false;

    setTabEssential(tabId, true);

    QString const slotKey = essential_tab_slot_key(tabId);
    int const curIdx = m_essentialSlots.indexOf(slotKey);
    if (curIdx < 0)
        return false;

    if (targetSlotIndex >= 0 && !m_essentialSlots.isEmpty()) {
        int const clamped = std::clamp(targetSlotIndex, 0, static_cast<int>(m_essentialSlots.size()) - 1);
        if (clamped != curIdx)
            reorderEssentialSlot(curIdx, clamped);
    }
    return true;
}

QString TabManager::stackTabs(int targetTabId, int draggedTabId)
{
    if (targetTabId == draggedTabId)
        return {};

    int const targetRow = findIndexById(targetTabId);
    int const draggedRow = findIndexById(draggedTabId);
    if (targetRow < 0 || draggedRow < 0)
        return {};

    TabEntry const& target = m_tabs.at(targetRow);
    TabEntry const& dragged = m_tabs.at(draggedRow);

    bool const bothEssential = target.isEssential && dragged.isEssential;
    bool const bothPinnedSameSpace = !target.isEssential && !dragged.isEssential
        && target.isPinned && dragged.isPinned
        && target.workspaceId == dragged.workspaceId;

    if (!bothEssential && !bothPinnedSameSpace)
        return {};
    returnMiniRavelTab(targetTabId);
    returnMiniRavelTab(draggedTabId);

    // Cleanly unsplit either tab first so Stacks and Split Groups never conflict (RAV-29).
    QString const activeSplitBefore = activeSplitGroupId();
    bool affectedActiveSplit = false;
    if (auto const* current = tabById(targetTabId); current && !current->splitGroupId.isEmpty()) {
        if (!activeSplitBefore.isEmpty() && current->splitGroupId == activeSplitBefore)
            affectedActiveSplit = true;
        removeTabFromSplitInternal(targetTabId);
    }
    if (auto const* dTab = tabById(draggedTabId); dTab && !dTab->splitGroupId.isEmpty()) {
        if (!activeSplitBefore.isEmpty() && dTab->splitGroupId == activeSplitBefore)
            affectedActiveSplit = true;
        removeTabFromSplitInternal(draggedTabId);
    }

    int const refreshedTargetRow = findIndexById(targetTabId);
    int const refreshedDraggedRow = findIndexById(draggedTabId);
    if (refreshedTargetRow < 0 || refreshedDraggedRow < 0)
        return {};

    TabEntry const& targetRef = m_tabs.at(refreshedTargetRow);
    TabEntry const& draggedRef = m_tabs.at(refreshedDraggedRow);

    QString const targetGroupId = targetRef.groupId;
    QString const targetWorkspaceId = targetRef.workspaceId;
    if (!targetRef.stackId.isEmpty() && targetRef.stackId == draggedRef.stackId)
        return targetRef.stackId;

    // Collect members being dragged (stacks never nest: merging stacks flattens into one).
    QVector<int> incomingIds;
    QString const oldDraggedStackId = draggedRef.stackId;
    if (!oldDraggedStackId.isEmpty()) {
        if (auto const* dragStack = stackById(oldDraggedStackId))
            incomingIds = dragStack->memberTabIds;
    }
    if (incomingIds.isEmpty())
        incomingIds.append(draggedTabId);

    QString const existingTargetStackId = targetRef.stackId;
    int existingCount = 1;
    if (!existingTargetStackId.isEmpty()) {
        if (auto const* targetStack = stackById(existingTargetStackId))
            existingCount = static_cast<int>(targetStack->memberTabIds.size());
    }

    if (existingCount + static_cast<int>(incomingIds.size()) > kMaxStackMembers)
        return {};

    auto affected = incomingIds;
    if (auto const* stack = stackById(existingTargetStackId))
        affected.append(stack->memberTabIds);
    else
        affected.append(targetTabId);
    withdrawAutomationMembers(affected);

    // Detach dragged stack (if any) and clean its slot entry.
    if (!oldDraggedStackId.isEmpty()) {
        if (bothEssential)
            m_essentialSlots.removeAll(essential_stack_slot_key(oldDraggedStackId));
        int const oldIdx = findStackIndexById(oldDraggedStackId);
        if (oldIdx >= 0)
            m_stacks.remove(oldIdx, this);
    } else if (bothEssential) {
        m_essentialSlots.removeAll(essential_tab_slot_key(draggedTabId));
    }

    QString resultStackId;

    if (!existingTargetStackId.isEmpty()) {
        auto* targetStack = mutableStackById(existingTargetStackId);
        if (!targetStack)
            return {};
        resultStackId = targetStack->id;
        for (int memberId : incomingIds) {
            if (!targetStack->memberTabIds.contains(memberId))
                targetStack->memberTabIds.append(memberId);
            if (int const mRow = findIndexById(memberId); mRow >= 0) {
                m_tabs[mRow].stackId = resultStackId;
                if (bothPinnedSameSpace)
                    m_tabs[mRow].groupId = targetGroupId;
            }
            if (memberId == m_activeTabId)
                targetStack->mruTabId = m_activeTabId;
        }
    } else {
        TabStackEntry newStack;
        newStack.id = QStringLiteral("stack-%1").arg(m_nextStackId++);
        newStack.name = QStringLiteral("Stack");
        newStack.isEssential = bothEssential;
        newStack.workspaceId = bothEssential ? QString() : targetWorkspaceId;
        newStack.memberTabIds.append(targetTabId);
        for (int memberId : incomingIds) {
            if (!newStack.memberTabIds.contains(memberId))
                newStack.memberTabIds.append(memberId);
        }
        newStack.mruTabId = newStack.memberTabIds.contains(m_activeTabId) ? m_activeTabId : targetTabId;
        resultStackId = newStack.id;
        m_stacks.append(newStack);

        if (bothEssential) {
            QString const oldTargetSlot = essential_tab_slot_key(targetTabId);
            QString const newStackSlot = essential_stack_slot_key(resultStackId);
            int const slotIdx = m_essentialSlots.indexOf(oldTargetSlot);
            if (slotIdx >= 0)
                m_essentialSlots[slotIdx] = newStackSlot;
            else
                m_essentialSlots.append(newStackSlot);
        }

        for (int memberId : newStack.memberTabIds) {
            if (int const mRow = findIndexById(memberId); mRow >= 0) {
                m_tabs[mRow].stackId = resultStackId;
                if (bothPinnedSameSpace)
                    m_tabs[mRow].groupId = targetGroupId;
            }
        }
    }

    // Publish the complete membership before any callback can dissolve the stack.
    if (existingTargetStackId.isEmpty())
        incomingIds.prepend(targetTabId);
    for (int memberId : incomingIds) {
        if (int const row = findIndexById(memberId); row >= 0)
            emitRowDataChanged(row, { StackIdRole, GroupIdRole });
    }
    if (affectedActiveSplit || activeSplitGroupId() != activeSplitBefore)
        emit activeTabStateChanged();
    emit structureChanged();
    return resultStackId;
}

bool TabManager::unstackTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs.at(row).stackId.isEmpty())
        return false;

    bool const isPinned = m_tabs.at(row).isPinned && !m_tabs.at(row).isEssential;
    QString const stackId = m_tabs.at(row).stackId;

    // For Pinned stacks, note the position after the last member so the unstacked tab sits beside the stack.
    int lastStackMemberRow = -1;
    if (isPinned) {
        for (int i = 0; i < m_tabs.size(); ++i) {
            if (m_tabs.at(i).stackId == stackId && m_tabs.at(i).id != tabId)
                lastStackMemberRow = i;
        }
    }

    removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/true);

    if (isPinned && lastStackMemberRow >= 0) {
        int const curRow = findIndexById(tabId);
        int targetRow = lastStackMemberRow;
        if (curRow >= 0 && curRow > lastStackMemberRow)
            targetRow = lastStackMemberRow + 1;
        if (curRow >= 0 && curRow != targetRow && targetRow >= 0 && targetRow < m_tabs.size()) {
            int const destRow = (curRow < targetRow) ? (targetRow + 1) : targetRow;
            beginMoveRows(QModelIndex(), curRow, curRow, QModelIndex(), destRow);
            m_tabs.move(curRow, targetRow);
            endMoveRows();
        }
    }

    emit structureChanged();
    return true;
}

bool TabManager::unstackAll(QString const& stackId)
{
    int const stackIdx = findStackIndexById(stackId);
    if (stackIdx < 0)
        return false;

    TabStackEntry const stack = m_stacks.at(stackIdx);
    withdrawAutomationMembers(stack.memberTabIds);
    m_stacks.remove(stackIdx, this);

    if (stack.isEssential) {
        QString const stackSlotKey = essential_stack_slot_key(stackId);
        int const slotIdx = m_essentialSlots.indexOf(stackSlotKey);
        if (slotIdx >= 0) {
            m_essentialSlots.removeAt(slotIdx);
            int insertAt = slotIdx;
            for (int memberId : stack.memberTabIds) {
                QString const tabKey = essential_tab_slot_key(memberId);
                m_essentialSlots.removeAll(tabKey);
                m_essentialSlots.insert(insertAt++, tabKey);
            }
        } else {
            for (int memberId : stack.memberTabIds) {
                QString const tabKey = essential_tab_slot_key(memberId);
                if (!m_essentialSlots.contains(tabKey))
                    m_essentialSlots.append(tabKey);
            }
        }
    }

    for (int memberId : stack.memberTabIds) {
        if (int const mRow = findIndexById(memberId); mRow >= 0) {
            m_tabs[mRow].stackId.clear();
            emitRowDataChanged(mRow, { StackIdRole });
        }
    }

    emit structureChanged();
    return true;
}

bool TabManager::renameStack(QString const& stackId, QString const& newName)
{
    QString const trimmed = newName.trimmed();
    if (trimmed.isEmpty())
        return false;
    auto* st = mutableStackById(stackId);
    if (!st)
        return false;
    if (st->name == trimmed)
        return true;
    st->name = trimmed;
    emit structureChanged();
    return true;
}

bool TabManager::closeStack(QString const& stackId)
{
    int const stackIdx = findStackIndexById(stackId);
    if (stackIdx < 0)
        return false;

    TabStackEntry const stack = m_stacks.at(stackIdx);
    ClosedTabsStep closedStep = closedStepForTabs(ClosedTabsStep::Kind::Stack, stack.memberTabIds, stack.mruTabId);
    if (stack.isEssential)
        closedStep.essentialSlot = static_cast<int>(m_essentialSlots.indexOf(essential_stack_slot_key(stackId)));
    m_stacks.remove(stackIdx, this);
    if (stack.isEssential)
        m_essentialSlots.removeAll(essential_stack_slot_key(stackId));

    QSet<int> const memberSet(stack.memberTabIds.begin(), stack.memberTabIds.end());
    QVector<int> memberTabIds;
    for (auto const& tab : std::as_const(m_tabs)) {
        if (memberSet.contains(tab.id))
            memberTabIds.append(tab.id);
    }

    closeGroupMembers(ClosedTabsStep::Kind::Stack, memberTabIds, std::move(closedStep), memberSet);
    return true;
}

bool TabManager::requestCloseStack(QString const& stackId)
{
    auto const* stack = stackById(stackId);
    if (!stack)
        return false;
    QPointer<TabManager> safeThis(this);
    return requestBulkClose(stack->memberTabIds, [safeThis, stackId]() {
        if (safeThis)
            safeThis->closeStack(stackId);
    });
}

TabEntry const* TabManager::representativeTabForStack(TabStackEntry const& stack) const
{
    TabEntry const* firstTab = nullptr;
    TabEntry const* mruTab = nullptr;
    TabEntry const* activeTab = nullptr;
    TabEntry const* bestLoadedTab = nullptr;

    for (int memberId : stack.memberTabIds) {
        auto const* member = tabById(memberId);
        if (!member)
            continue;
        if (!firstTab)
            firstTab = member;
        if (member->id == stack.mruTabId)
            mruTab = member;
        if (member->isActive)
            activeTab = member;
        if (member->isLoaded && !member->explicitlyUnloaded) {
            if (!bestLoadedTab
                || member->lastActivatedMs > bestLoadedTab->lastActivatedMs
                || (member->lastActivatedMs == bestLoadedTab->lastActivatedMs
                    && member->lastActiveMs > bestLoadedTab->lastActiveMs)) {
                bestLoadedTab = member;
            }
        }
    }
    if (!firstTab)
        return nullptr;
    if (activeTab)
        return activeTab;
    if (mruTab && mruTab->isLoaded && !mruTab->explicitlyUnloaded)
        return mruTab;
    if (bestLoadedTab)
        return bestLoadedTab;
    if (mruTab)
        return mruTab;
    return firstTab;
}

bool TabManager::activateStack(QString const& stackId)
{
    auto const* st = stackById(stackId);
    if (!st || st->memberTabIds.isEmpty())
        return false;
    auto const* target = representativeTabForStack(*st);
    if (!target)
        return false;
    return activateTab(target->id);
}

QVariantList TabManager::stackMembers(QString const& stackId) const
{
    QVariantList out;
    auto const* st = stackById(stackId);
    if (!st)
        return out;
    for (int memberId : st->memberTabIds) {
        auto const* tab = tabById(memberId);
        if (!tab)
            continue;
        QVariantMap m;
        m.insert(QStringLiteral("tabId"), tab->id);
        m.insert(QStringLiteral("title"), tab->title);
        m.insert(QStringLiteral("url"), tab->url);
        m.insert(QStringLiteral("faviconSource"), tab->faviconSource);
        m.insert(QStringLiteral("isActive"), tab->isActive);
        m.insert(QStringLiteral("isLoaded"), tab->isLoaded);
        out.append(m);
    }
    return out;
}

bool TabManager::reorderEssentialSlot(int fromSlotIndex, int toSlotIndex)
{
    if (fromSlotIndex < 0 || fromSlotIndex >= m_essentialSlots.size()
        || toSlotIndex < 0 || toSlotIndex >= m_essentialSlots.size()) {
        return false;
    }
    if (fromSlotIndex == toSlotIndex)
        return true;
    m_essentialSlots.move(fromSlotIndex, toSlotIndex);
    emit structureChanged();
    return true;
}


} // namespace Ravel
