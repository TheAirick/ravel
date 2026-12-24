#include "model/TabManager.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"

#include <QDateTime>
#include <QSet>
#include <QVariantList>

#include <algorithm>
#include <cmath>

namespace Ravel {

QVector<qreal> TabManager::normalizeSplitRatios(QVector<qreal> const& ratios, int count)
{
    if (count <= 0)
        return {};
    if (count == 1)
        return { 1.0 };

    qreal const minR = std::min(kMinSplitPaneRatio, 1.0 / static_cast<qreal>(count));
    QVector<qreal> vals(count, 1.0 / static_cast<qreal>(count));
    if (ratios.size() == count) {
        for (int i = 0; i < count; ++i) {
            qreal const v = ratios.at(i);
            vals[i] = (std::isfinite(v) && v > 0.0) ? v : minR;
        }
    }

    QVector<bool> locked(count, false);
    for (int iter = 0; iter < count; ++iter) {
        int lockedCount = 0;
        qreal unlockedSum = 0.0;
        for (int i = 0; i < count; ++i) {
            if (locked.at(i))
                ++lockedCount;
            else
                unlockedSum += vals.at(i);
        }
        qreal const remainingBudget = std::max<qreal>(0.0, 1.0 - static_cast<qreal>(lockedCount) * minR);
        int const unlockedCount = count - lockedCount;
        if (unlockedCount <= 0)
            break;

        bool anyNewlyLocked = false;
        for (int i = 0; i < count; ++i) {
            if (locked.at(i))
                continue;
            qreal const scaled = (unlockedSum > 0.0)
                ? (vals.at(i) / unlockedSum) * remainingBudget
                : (remainingBudget / static_cast<qreal>(unlockedCount));
            if (scaled < minR - 1e-9) {
                vals[i] = minR;
                locked[i] = true;
                anyNewlyLocked = true;
            } else {
                vals[i] = scaled;
            }
        }
        if (!anyNewlyLocked)
            break;
    }

    qreal sum = 0.0;
    for (qreal v : vals)
        sum += v;
    if (sum > 0.0 && std::abs(sum - 1.0) > 1e-9) {
        vals.last() = std::max(minR, vals.last() + (1.0 - sum));
    }
    return vals;
}


void TabManager::removeTabFromSplitInternal(int tabId)
{
    int const tabRow = findIndexById(tabId);
    if (tabRow < 0)
        return;

    QString const splitId = m_tabs.at(tabRow).splitGroupId;
    if (splitId.isEmpty())
        return;

    m_tabs[tabRow].splitGroupId.clear();
    emitRowDataChanged(tabRow, { SplitGroupIdRole });

    int const sgIdx = findSplitGroupIndexById(splitId);
    if (sgIdx < 0)
        return;

    SplitGroupEntry& sg = m_splitGroups[sgIdx];
    int const paneIdx = sg.paneTabIds.indexOf(tabId);
    if (paneIdx >= 0) {
        sg.paneTabIds.remove(paneIdx);
        if (paneIdx < sg.paneRatios.size())
            sg.paneRatios.remove(paneIdx);
    }

    if (sg.paneTabIds.size() <= 1) {
        if (!sg.paneTabIds.isEmpty()) {
            int const remRow = findIndexById(sg.paneTabIds.first());
            if (remRow >= 0) {
                m_tabs[remRow].splitGroupId.clear();
                emitRowDataChanged(remRow, { SplitGroupIdRole });
            }
        }
        m_splitGroups.remove(sgIdx);
        return;
    }

    sg.paneRatios = normalizeSplitRatios(sg.paneRatios, static_cast<int>(sg.paneTabIds.size()));
}

void TabManager::wakeSplitGroupPanes(QString const& splitGroupId)
{
    auto const* sg = splitGroupById(splitGroupId);
    if (!sg)
        return;

    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    QVector<int> const paneIds = sg->paneTabIds;
    for (int paneId : paneIds) {
        int const pRow = findIndexById(paneId);
        if (pRow < 0)
            continue;
        if (m_tabs[pRow].explicitlyUnloaded)
            continue;
        notifyBeforeTabWake(paneId);
        bool const wasDeferred = !m_tabs[pRow].isLoaded;
        LifecycleState const nextState = m_tabs[pRow].isActive ? LifecycleState::Active : LifecycleState::Awake;
        bool const stateChanged = (m_tabs[pRow].lifecycleState != nextState);
        m_tabs[pRow].isLoaded = true;
        m_tabs[pRow].lifecycleState = nextState;
        m_tabs[pRow].lastActiveMs = nowMs;
        if (m_tabs[pRow].webView && m_tabs[pRow].webView->deferredLoad())
            m_tabs[pRow].webView->setDeferredLoad(false);
        if (wasDeferred || stateChanged) {
            emitRowDataChanged(pRow, { IsLoadedRole, LifecycleStateRole });
            if (stateChanged)
                emit tabLifecycleStateChanged(paneId, lifecycleStateToString(nextState));
        }
    }
}


// ============================================================================
// Multi-Pane Split View (RAV-29)
// ============================================================================

QString TabManager::splitTabs(int targetTabId, int draggedTabId, bool insertBefore, bool activate)
{
    if (targetTabId == draggedTabId)
        return {};

    int const targetRowInit = findIndexById(targetTabId);
    int const draggedRowInit = findIndexById(draggedTabId);
    if (targetRowInit < 0 || draggedRowInit < 0)
        return {};

    TabEntry const targetInit = m_tabs.at(targetRowInit);
    TabEntry const draggedInit = m_tabs.at(draggedRowInit);

    if (targetInit.isEssential || draggedInit.isEssential)
        return {};
    // One-door rule (§2.4): refuse cross-Space split creation.
    if (targetInit.workspaceId != draggedInit.workspaceId)
        return {};
    if (!targetInit.stackId.isEmpty() || !draggedInit.stackId.isEmpty())
        return {};
    if (!targetInit.splitGroupId.isEmpty() && targetInit.splitGroupId == draggedInit.splitGroupId)
        return {};

    if (!targetInit.splitGroupId.isEmpty()) {
        auto const* existingSg = splitGroupById(targetInit.splitGroupId);
        if (existingSg && existingSg->paneTabIds.size() >= kMaxSplitPanes)
            return {};
    }

    settleMiniRavelTab(targetTabId);
    settleMiniRavelTab(draggedTabId);
    // Detach draggedTabId from any previous split group cleanly before joining target.
    if (!draggedInit.splitGroupId.isEmpty())
        removeTabFromSplitInternal(draggedTabId);

    bool const targetWasLeft = tabById(targetTabId) && tabById(targetTabId)->leftForUser;
    bool const draggedWasLeft = tabById(draggedTabId) && tabById(draggedTabId)->leftForUser;
    if (targetWasLeft)
        claimLeftForUserTabIfNeeded(targetTabId);
    if (draggedWasLeft)
        claimLeftForUserTabIfNeeded(draggedTabId);

    int const targetRow = findIndexById(targetTabId);
    int const draggedRow = findIndexById(draggedTabId);
    if (targetRow < 0 || draggedRow < 0)
        return {};
    if (targetWasLeft)
        m_tabs[targetRow].explicitlyUnloaded = false;
    if (draggedWasLeft)
        m_tabs[draggedRow].explicitlyUnloaded = false;

    QString const targetWorkspace = m_tabs.at(targetRow).workspaceId;
    bool const targetPinned = m_tabs.at(targetRow).isPinned;
    QString const targetGroupId = m_tabs.at(targetRow).groupId;
    QString const existingTargetSplitId = m_tabs.at(targetRow).splitGroupId;

    // Align dragged tab's Space, Pinned state, and folder to match target tab.
    m_tabs[draggedRow].workspaceId = targetWorkspace;
    m_tabs[draggedRow].isPinned = targetPinned;
    m_tabs[draggedRow].groupId = targetGroupId;
    emitRowDataChanged(draggedRow, { WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole, IsPinnedRole, GroupIdRole });

    QString resultSplitId;
    if (!existingTargetSplitId.isEmpty()) {
        auto* sg = mutableSplitGroupById(existingTargetSplitId);
        if (!sg || sg->paneTabIds.size() >= kMaxSplitPanes)
            return {};
        if (insertBefore)
            sg->paneTabIds.prepend(draggedTabId);
        else
            sg->paneTabIds.append(draggedTabId);
        sg->paneRatios = normalizeSplitRatios({}, static_cast<int>(sg->paneTabIds.size()));
        sg->workspaceId = targetWorkspace;
        sg->isPinned = targetPinned;
        sg->groupId = targetGroupId;
        resultSplitId = sg->id;

        m_tabs[draggedRow].splitGroupId = resultSplitId;
        emitRowDataChanged(draggedRow, { SplitGroupIdRole });
    } else {
        SplitGroupEntry sg;
        sg.id = QStringLiteral("split-%1").arg(m_nextSplitGroupId++);
        if (insertBefore)
            sg.paneTabIds = { draggedTabId, targetTabId };
        else
            sg.paneTabIds = { targetTabId, draggedTabId };
        sg.paneRatios = { 0.5, 0.5 };
        sg.workspaceId = targetWorkspace;
        sg.isPinned = targetPinned;
        sg.groupId = targetGroupId;
        resultSplitId = sg.id;
        m_splitGroups.append(sg);

        m_tabs[targetRow].splitGroupId = resultSplitId;
        m_tabs[draggedRow].splitGroupId = resultSplitId;
        emitRowDataChanged(targetRow, { SplitGroupIdRole });
        emitRowDataChanged(draggedRow, { SplitGroupIdRole });
    }

    // Keep dragged tab adjacent to target split group in m_tabs so Ctrl+Tab order matches pane order.
    if (auto const* sg = splitGroupById(resultSplitId); sg && sg->paneTabIds.size() >= 2) {
        int const peerId = insertBefore
            ? sg->paneTabIds.at(1)
            : sg->paneTabIds.at(sg->paneTabIds.size() - 2);
        int const curDraggedRow = findIndexById(draggedTabId);
        int const peerRow = findIndexById(peerId);
        if (curDraggedRow >= 0 && peerRow >= 0) {
            int desiredRow = insertBefore ? peerRow : (peerRow + 1);
            if (curDraggedRow < desiredRow)
                --desiredRow;
            desiredRow = std::clamp(desiredRow, 0, static_cast<int>(m_tabs.size()) - 1);
            if (curDraggedRow != desiredRow) {
                int const destRow = (curDraggedRow < desiredRow) ? (desiredRow + 1) : desiredRow;
                beginMoveRows(QModelIndex(), curDraggedRow, curDraggedRow, QModelIndex(), destRow);
                m_tabs.move(curDraggedRow, desiredRow);
                endMoveRows();
            }
        }
    }

    // Activate newly joined pane only when requested AND in the active Space
    // (RAV-42 G1: background agent splits; RAV-47 I-3: organizer splits never activate non-active Space tabs).
    bool const shouldActivate = activate && (targetInit.workspaceId == m_currentWorkspaceId);
    if (shouldActivate) {
        // RAV-263: the person asked to see these side by side, so panes they had put to sleep wake with
        // the split; otherwise the dropped page would open beside an empty pane, or alone.
        if (auto const* sg = splitGroupById(resultSplitId)) {
            for (int paneId : sg->paneTabIds) {
                if (int const pane = findIndexById(paneId); pane >= 0)
                    m_tabs[pane].explicitlyUnloaded = false;
            }
        }
        activateTab(draggedTabId);
    }
    wakeSplitGroupPanes(resultSplitId);
    if (shouldActivate)
        emit activeTabStateChanged();
    emit workspacesChanged();
    emit structureChanged();
    return resultSplitId;
}

int TabManager::createSplitWithNewTab(int sourceTabId, QString const& url, bool activate, bool agentOpened)
{
    // An empty new tab goes away when another page comes to the front, and would take the one made here
    // along (RAV-264). So it goes first. An empty tab already in a split is the new one; on its own it has
    // nothing to sit beside.
    if (activate && !agentOpened && url.trimmed().isEmpty()) {
        auto const* source = tabById(sourceTabId);
        if (source && source->isDraftTab)
            return !source->splitGroupId.isEmpty() && activateTab(sourceTabId) ? sourceTabId : -1;
        if (auto const* active = tabById(m_activeTabId); source && !source->isDraftTab && active && active->isDraftTab)
            activateTab(sourceTabId);
    }

    int const sourceRow = findIndexById(sourceTabId);
    if (sourceRow < 0)
        return -1;

    TabEntry const source = m_tabs.at(sourceRow);
    if (source.isEssential || !source.stackId.isEmpty())
        return -1;

    if (!source.splitGroupId.isEmpty()) {
        auto const* sg = splitGroupById(source.splitGroupId);
        if (sg && sg->paneTabIds.size() >= kMaxSplitPanes)
            return -1;
    }

    CreateTabOptions opts;
    opts.url = url;
    opts.activate = false;
    opts.insertIndex = sourceRow + 1;
    opts.skipStartPage = true;
    opts.isDraftTab = url.trimmed().isEmpty();
    opts.isPinned = source.isPinned;
    opts.isEssential = false;
    opts.agentOpened = agentOpened;
    opts.isMuted = agentOpened;
    opts.groupId = source.groupId;
    opts.workspaceId = source.workspaceId;

    int const newTabId = createTabInternal(opts);
    if (newTabId < 0)
        return -1;

    QString const sgId = splitTabs(sourceTabId, newTabId, /*insertBefore=*/false, activate);
    if (sgId.isEmpty()) {
        closeTab(newTabId);
        return -1;
    }
    return newTabId;
}

bool TabManager::setSplitPaneRatios(QString const& splitGroupId, QVariantList const& ratios, bool commitSession)
{
    auto* sg = mutableSplitGroupById(splitGroupId);
    if (!sg || sg->paneTabIds.size() < 2 || ratios.size() != sg->paneTabIds.size())
        return false;

    QVector<qreal> raw;
    raw.reserve(ratios.size());
    for (QVariant const& v : ratios)
        raw.append(v.toReal());

    sg->paneRatios = normalizeSplitRatios(raw, static_cast<int>(sg->paneTabIds.size()));
    emit splitRatiosChanged();
    if (commitSession)
        scheduleSessionSave();
    return true;
}

bool TabManager::setVisibleSplitPaneRatios(
    QString const& splitGroupId,
    QVariantList const& visibleTabIds,
    QVariantList const& visibleRatios,
    bool commitSession)
{
    auto* sg = mutableSplitGroupById(splitGroupId);
    if (!sg || sg->paneTabIds.size() < 2 || visibleTabIds.size() != visibleRatios.size() || visibleTabIds.size() < 2)
        return false;
    if (visibleTabIds.size() == sg->paneTabIds.size())
        return setSplitPaneRatios(splitGroupId, visibleRatios, commitSession);

    QVector<qreal> fullRatios = normalizeSplitRatios(sg->paneRatios, static_cast<int>(sg->paneTabIds.size()));
    QVector<int> visIndices;
    QVector<qreal> visRaw;
    visIndices.reserve(visibleTabIds.size());
    visRaw.reserve(visibleRatios.size());
    for (int i = 0; i < visibleTabIds.size(); ++i) {
        int const tid = visibleTabIds.at(i).toInt();
        int const origIdx = sg->paneTabIds.indexOf(tid);
        if (origIdx < 0)
            return false;
        visIndices.append(origIdx);
        visRaw.append(visibleRatios.at(i).toReal());
    }
    QVector<qreal> const visNorm = normalizeSplitRatios(visRaw, static_cast<int>(visIndices.size()));
    qreal sleepingSum = 0.0;
    for (int i = 0; i < fullRatios.size(); ++i) {
        if (!visIndices.contains(i))
            sleepingSum += fullRatios.at(i);
    }
    qreal const awakeBudget = std::max(0.2, 1.0 - sleepingSum);
    for (int i = 0; i < visIndices.size(); ++i)
        fullRatios[visIndices.at(i)] = visNorm.at(i) * awakeBudget;

    sg->paneRatios = normalizeSplitRatios(fullRatios, static_cast<int>(sg->paneTabIds.size()));
    emit splitRatiosChanged();
    if (commitSession)
        scheduleSessionSave();
    return true;
}

void TabManager::commitSplitPaneRatios()
{
    scheduleSessionSave();
}

bool TabManager::resetSplitPaneRatios(QString const& splitGroupId)
{
    auto* sg = mutableSplitGroupById(splitGroupId);
    if (!sg || sg->paneTabIds.size() < 2)
        return false;

    sg->paneRatios = normalizeSplitRatios({}, static_cast<int>(sg->paneTabIds.size()));
    emit splitRatiosChanged();
    scheduleSessionSave();
    return true;
}

// RAV-264: the listed pages take the places they hold now, in the order given; pages left out (one that
// is unloaded, so not on screen) stay where they are. Each page takes its width with it.
bool TabManager::setSplitPaneOrder(QString const& splitGroupId, QVariantList const& tabIds)
{
    auto* sg = mutableSplitGroupById(splitGroupId);
    if (!sg)
        return false;

    int const count = static_cast<int>(sg->paneTabIds.size());
    QVector<int> places;
    QVector<int> from;
    for (QVariant const& v : tabIds) {
        int const index = static_cast<int>(sg->paneTabIds.indexOf(v.toInt()));
        if (index < 0 || from.contains(index))
            return false;
        from.append(index);
    }
    places = from;
    std::sort(places.begin(), places.end());
    if (places == from)
        return false;

    QVector<int> const oldIds = sg->paneTabIds;
    QVector<qreal> const oldRatios = normalizeSplitRatios(sg->paneRatios, count);
    QVector<qreal> nextRatios = oldRatios;
    for (int i = 0; i < places.size(); ++i) {
        sg->paneTabIds[places.at(i)] = oldIds.at(from.at(i));
        nextRatios[places.at(i)] = oldRatios.at(from.at(i));
    }
    sg->paneRatios = nextRatios;

    // The rows follow, so Ctrl+Tab goes through the pages as they stand.
    QVector<int> const order = sg->paneTabIds;
    int firstRow = -1;
    for (int id : order) {
        int const row = findIndexById(id);
        if (row >= 0 && (firstRow < 0 || row < firstRow))
            firstRow = row;
    }
    for (int i = 0; i < order.size(); ++i) {
        int const row = findIndexById(order.at(i));
        int const target = (i == 0) ? firstRow : findIndexById(order.at(i - 1)) + 1;
        if (row < 0 || target < 0)
            continue;
        int const desiredRow = (row < target) ? target - 1 : target;
        if (row == desiredRow)
            continue;
        beginMoveRows(QModelIndex(), row, row, QModelIndex(), (row < desiredRow) ? desiredRow + 1 : desiredRow);
        m_tabs.move(row, desiredRow);
        endMoveRows();
    }

    if (activeSplitGroupId() == splitGroupId)
        emit activeTabStateChanged();
    emit structureChanged();
    return true;
}

// One place to the left (step < 0) or to the right; false at the end of the row.
bool TabManager::moveSplitPane(int tabId, int step)
{
    auto const* tab = tabById(tabId);
    auto const* sg = tab ? splitGroupById(tab->splitGroupId) : nullptr;
    if (!sg || step == 0)
        return false;
    int const index = static_cast<int>(sg->paneTabIds.indexOf(tabId));
    int const target = index + (step < 0 ? -1 : 1);
    if (index < 0 || target < 0 || target >= sg->paneTabIds.size())
        return false;

    QVector<int> order = sg->paneTabIds;
    order.move(index, target);
    QVariantList ids;
    for (int id : order)
        ids.append(id);
    return setSplitPaneOrder(sg->id, ids);
}

// What the hover card, the menu and the palette say about the split a tab is in; empty when it isn't in one.
QVariantMap TabManager::splitInfo(int tabId) const
{
    auto const* tab = tabById(tabId);
    auto const* sg = tab && !tab->splitGroupId.isEmpty() ? splitGroupById(tab->splitGroupId) : nullptr;
    if (!sg || sg->paneTabIds.size() < 2)
        return {};
    int const count = static_cast<int>(sg->paneTabIds.size());
    bool uneven = false;
    for (qreal ratio : normalizeSplitRatios(sg->paneRatios, count))
        uneven = uneven || std::abs(ratio - 1.0 / count) > kEvenSplitTolerance;
    return {
        { QStringLiteral("id"), sg->id },
        { QStringLiteral("index"), static_cast<int>(sg->paneTabIds.indexOf(tabId)) },
        { QStringLiteral("count"), count },
        { QStringLiteral("uneven"), uneven },
        { QStringLiteral("pinned"), sg->isPinned },
    };
}

// RAV-264: when the page in front is taken out, its neighbour takes over first, so what is left of the
// split stays on screen. `keepInFront` is for leaving Split View with the page you are in. A half that
// is unloaded is never woken for this: with no other page on screen, the tab stays in front.
bool TabManager::unsplitTab(int tabId, bool keepInFront)
{
    int row = findIndexById(tabId);
    if (row < 0 || m_tabs.at(row).splitGroupId.isEmpty())
        return false;

    QString const splitId = m_tabs.at(row).splitGroupId;
    if (auto const* sg = splitGroupById(splitId); sg && !keepInFront && tabId == m_activeTabId) {
        int const index = static_cast<int>(sg->paneTabIds.indexOf(tabId));
        auto awake = [&](int i) {
            auto const* pane = (i >= 0 && i < sg->paneTabIds.size()) ? tabById(sg->paneTabIds.at(i)) : nullptr;
            return pane && pane->isLoaded && !pane->explicitlyUnloaded;
        };
        int heir = -1;
        for (int offset : { 1, -1, 2, -2 }) {
            if (awake(index + offset)) {
                heir = sg->paneTabIds.at(index + offset);
                break;
            }
        }
        if (heir >= 0) {
            activateTab(heir);
            // An empty new page goes away as soon as another page is in front.
            row = findIndexById(tabId);
            if (row < 0 || m_tabs.at(row).splitGroupId.isEmpty())
                return true;
        }
    }
    QString const activeSplitBefore = activeSplitGroupId();

    // Find the last surviving member row so the detached tab lands directly below the split group.
    int lastRemainingPeerId = -1;
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs.at(i).splitGroupId == splitId && m_tabs.at(i).id != tabId)
            lastRemainingPeerId = m_tabs.at(i).id;
    }

    removeTabFromSplitInternal(tabId);

    if (lastRemainingPeerId >= 0) {
        int const curRow = findIndexById(tabId);
        int const peerRow = findIndexById(lastRemainingPeerId);
        if (curRow >= 0 && peerRow >= 0) {
            int desiredRow = (curRow < peerRow) ? peerRow : (peerRow + 1);
            desiredRow = std::clamp(desiredRow, 0, static_cast<int>(m_tabs.size()) - 1);
            if (curRow != desiredRow) {
                int const destRow = (curRow < desiredRow) ? (desiredRow + 1) : desiredRow;
                beginMoveRows(QModelIndex(), curRow, curRow, QModelIndex(), destRow);
                m_tabs.move(curRow, desiredRow);
                endMoveRows();
            }
        }
    }

    if (splitId == activeSplitBefore)
        emit activeTabStateChanged();
    emit structureChanged();
    return true;
}

bool TabManager::closeSplitGroup(QString const& splitGroupId)
{
    int const sgIdx = findSplitGroupIndexById(splitGroupId);
    if (sgIdx < 0)
        return false;

    SplitGroupEntry const sg = m_splitGroups.at(sgIdx);
    ClosedTabsStep closedStep = closedStepForTabs(ClosedTabsStep::Kind::Split, sg.paneTabIds, -1);
    if (closedStep.tabs.size() == sg.paneTabIds.size())
        closedStep.paneRatios = sg.paneRatios;
    m_splitGroups.remove(sgIdx);

    QSet<int> memberSet(sg.paneTabIds.begin(), sg.paneTabIds.end());
    for (int paneId : sg.paneTabIds)
        exitTabHtmlFullscreen(paneId);

    QVector<int> memberRows;
    bool closedActive = false;
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (memberSet.contains(m_tabs.at(i).id)) {
            m_tabs[i].splitGroupId.clear();
            if (m_tabs.at(i).id == m_activeTabId)
                closedActive = true;
            memberRows.append(i);
        }
    }

    for (int idx = static_cast<int>(memberRows.size()) - 1; idx >= 0; --idx) {
        int const row = memberRows.at(idx);
        int const tabId = m_tabs.at(row).id;
        if (isTabInMiniRavel(tabId))
            endMiniRavelHosting(QStringLiteral("closed"));
        disconnectTabConnections(m_tabs[row]);
        if (m_tabs[row].webView)
            m_tabs[row].webView->shutdown();

        beginRemoveRows(QModelIndex(), row, row);
        m_tabs.remove(row);
        endRemoveRows();
        emit tabClosed(tabId);
    }

    for (auto& ws : m_workspaces) {
        if (memberSet.contains(ws.lastActiveTabId))
            ws.lastActiveTabId = -1;
    }
    if (memberSet.contains(m_hoveredPaneTabId))
        m_hoveredPaneTabId = -1;
    rememberClosedStep(std::move(closedStep));

    if (!memberRows.isEmpty())
        emit countChanged();
    emit workspacesChanged();

    if (m_tabs.isEmpty()) {
        deactivateActiveTabInternal();
        emit structureChanged();
        enterRestingStartPage(/*quiet=*/false);
        return true;
    }

    if (closedActive) {
        showNextAfterLeaving();
    } else {
        emit activeTabStateChanged();
        emit structureChanged();
    }

    return true;
}

bool TabManager::requestCloseSplitGroup(QString const& splitGroupId)
{
    auto const* sg = splitGroupById(splitGroupId);
    if (!sg)
        return false;
    QPointer<TabManager> safeThis(this);
    return requestBulkClose(sg->paneTabIds, [safeThis, splitGroupId]() {
        if (safeThis)
            safeThis->closeSplitGroup(splitGroupId);
    });
}

bool TabManager::setSplitGroupPinned(QString const& splitGroupId, bool pinned)
{
    auto* sg = mutableSplitGroupById(splitGroupId);
    if (!sg)
        return false;

    bool clearGroup = false;
    if (!sg->groupId.isEmpty()) {
        if (auto const* grp = groupById(sg->groupId); grp && grp->isPinned != pinned)
            clearGroup = true;
    }

    sg->isPinned = pinned;
    if (clearGroup)
        sg->groupId.clear();

    QVector<int> const paneIds = sg->paneTabIds;
    for (int paneId : paneIds) {
        int const row = findIndexById(paneId);
        if (row < 0)
            continue;
        m_tabs[row].isPinned = pinned;
        if (clearGroup)
            m_tabs[row].groupId.clear();
        emitRowDataChanged(row, { IsPinnedRole, GroupIdRole });
    }

    emit structureChanged();
    return true;
}

bool TabManager::setSplitGroupFolder(QString const& splitGroupId, QString const& groupId)
{
    auto* sg = mutableSplitGroupById(splitGroupId);
    if (!sg)
        return false;

    bool nextPinned = sg->isPinned;
    QString nextWorkspace = sg->workspaceId;
    if (!groupId.isEmpty()) {
        auto const* grp = groupById(groupId);
        if (!grp)
            return false;
        // One-door rule (§2.4): refuse moving a split group into a folder in another Space.
        if (grp->workspaceId != sg->workspaceId)
            return false;
        nextPinned = grp->isPinned;
        nextWorkspace = grp->workspaceId;
    }

    sg->groupId = groupId;
    sg->isPinned = nextPinned;
    sg->workspaceId = nextWorkspace;

    QVector<int> const paneIds = sg->paneTabIds;
    for (int paneId : paneIds) {
        int const row = findIndexById(paneId);
        if (row < 0)
            continue;
        m_tabs[row].groupId = groupId;
        m_tabs[row].isPinned = nextPinned;
        m_tabs[row].workspaceId = nextWorkspace;
        emitRowDataChanged(row, { GroupIdRole, IsPinnedRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
    }

    emit workspacesChanged();
    emit structureChanged();
    return true;
}

bool TabManager::reorderSplitGroupRelative(QString const& draggedSplitGroupId, int targetTabId, bool insertAfter)
{
    auto* sg = mutableSplitGroupById(draggedSplitGroupId);
    if (!sg || sg->paneTabIds.isEmpty())
        return false;

    int const targetRowInit = findIndexById(targetTabId);
    if (targetRowInit < 0)
        return false;

    TabEntry const targetCopy = m_tabs.at(targetRowInit);
    if (targetCopy.isEssential || targetCopy.splitGroupId == draggedSplitGroupId)
        return false;
    // One-door rule (§2.4): refuse cross-Space split reorder.
    if (targetCopy.workspaceId != sg->workspaceId)
        return false;

    sg->isPinned = targetCopy.isPinned;
    sg->groupId = targetCopy.groupId;
    sg->workspaceId = targetCopy.workspaceId;

    QVector<int> const paneIds = sg->paneTabIds;
    for (int paneId : paneIds) {
        int const row = findIndexById(paneId);
        if (row >= 0) {
            m_tabs[row].isPinned = targetCopy.isPinned;
            m_tabs[row].groupId = targetCopy.groupId;
            m_tabs[row].workspaceId = targetCopy.workspaceId;
            emitRowDataChanged(row, { IsPinnedRole, GroupIdRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
        }
    }

    int anchorTabId = targetTabId;
    if (!targetCopy.splitGroupId.isEmpty()) {
        if (auto const* targetSg = splitGroupById(targetCopy.splitGroupId); targetSg && !targetSg->paneTabIds.isEmpty())
            anchorTabId = insertAfter ? targetSg->paneTabIds.last() : targetSg->paneTabIds.first();
    } else if (!targetCopy.stackId.isEmpty()) {
        if (auto const* targetStack = stackById(targetCopy.stackId); targetStack && !targetStack->memberTabIds.isEmpty())
            anchorTabId = insertAfter ? targetStack->memberTabIds.last() : targetStack->memberTabIds.first();
    }

    for (int i = 0; i < paneIds.size(); ++i) {
        int const paneId = paneIds.at(i);
        int const fromRow = findIndexById(paneId);
        int const refRow = findIndexById(i == 0 ? anchorTabId : paneIds.at(i - 1));
        if (fromRow < 0 || refRow < 0)
            continue;

        bool const placeAfterRef = (i == 0) ? insertAfter : true;
        int desiredRow = placeAfterRef ? (refRow + 1) : refRow;
        if (fromRow < desiredRow)
            --desiredRow;
        desiredRow = std::clamp(desiredRow, 0, static_cast<int>(m_tabs.size()) - 1);

        if (fromRow != desiredRow) {
            int const destRow = (fromRow < desiredRow) ? (desiredRow + 1) : desiredRow;
            beginMoveRows(QModelIndex(), fromRow, fromRow, QModelIndex(), destRow);
            m_tabs.move(fromRow, desiredRow);
            endMoveRows();
        }
    }

    emit workspacesChanged();
    emit structureChanged();
    return true;
}

void TabManager::focusNextSplitPane()
{
    QString const sgId = activeSplitGroupId();
    if (sgId.isEmpty())
        return;
    auto const* sg = splitGroupById(sgId);
    if (!sg || sg->paneTabIds.size() < 2)
        return;
    int const idx = sg->paneTabIds.indexOf(m_activeTabId);
    if (idx < 0)
        return;
    int const nextIdx = (idx + 1) % static_cast<int>(sg->paneTabIds.size());
    activateTab(sg->paneTabIds.at(nextIdx));
    focusActiveWebView();
}

void TabManager::focusPreviousSplitPane()
{
    QString const sgId = activeSplitGroupId();
    if (sgId.isEmpty())
        return;
    auto const* sg = splitGroupById(sgId);
    if (!sg || sg->paneTabIds.size() < 2)
        return;
    int const idx = sg->paneTabIds.indexOf(m_activeTabId);
    if (idx < 0)
        return;
    int const n = static_cast<int>(sg->paneTabIds.size());
    int const prevIdx = (idx - 1 + n) % n;
    activateTab(sg->paneTabIds.at(prevIdx));
    focusActiveWebView();
}


} // namespace Ravel
