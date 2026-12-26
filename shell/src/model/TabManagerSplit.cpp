#include "model/TabManager.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"

#include <QDateTime>
#include <QSet>
#include <QVariantList>

#include <algorithm>
#include <utility>

namespace Ravel {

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
    static_cast<SplitLayout&>(sg) = sg.without(tabId);

    if (sg.paneTabIds.size() <= 1) {
        if (!sg.paneTabIds.isEmpty()) {
            int const remRow = findIndexById(sg.paneTabIds.first());
            if (remRow >= 0) {
                m_tabs[remRow].splitGroupId.clear();
                emitRowDataChanged(remRow, { SplitGroupIdRole });
            }
        }
        m_splitGroups.remove(sgIdx);
    }
}

int TabManager::nearestAwakeSplitPage(int tabId) const
{
    auto const* tab = tabById(tabId);
    auto const* sg = tab ? splitGroupById(tab->splitGroupId) : nullptr;
    if (!sg)
        return -1;
    int empty = -1; // an empty new tab only when there is nothing else
    for (int const id : sg->nearest(tabId)) {
        if (!isTabAwake(id))
            continue;
        if (!tabById(id)->isDraftTab)
            return id;
        empty = id;
    }
    return empty;
}

bool TabManager::splitReturnStands(TabEntry const& tab)
{
    return tab.splitReturn && !tab.isEssential && tab.stackId.isEmpty() && tab.workspaceId == tab.splitReturn->workspaceId
        && tab.isPinned == tab.splitReturn->nowPinned && tab.groupId == tab.splitReturn->nowGroupId;
}

// Taken just before the tab gets the place of `target`.
std::optional<SplitReturn> TabManager::splitReturnFor(int tabId, TabEntry const& target) const
{
    int const row = findIndexById(tabId);
    TabEntry const& tab = m_tabs.at(row);
    std::optional<SplitReturn> back;
    if (tab.isPinned && (!target.isPinned || tab.groupId != target.groupId)) {
        back.emplace();
        back->groupId = tab.groupId;
        for (int i = row - 1; i >= 0; --i) {
            auto const& other = m_tabs.at(i);
            if (other.isPinned && !other.isEssential && other.groupId == tab.groupId && other.workspaceId == tab.workspaceId)
                back->above.append(other.id);
        }
    } else if (splitReturnStands(tab)) {
        back = tab.splitReturn; // straight from one split into another
    }
    if (back) {
        back->workspaceId = target.workspaceId;
        back->nowPinned = target.isPinned;
        back->nowGroupId = target.groupId;
    }
    return back;
}

void TabManager::returnTabsFromSplits()
{
    QVector<int> ids;
    for (auto const& tab : m_tabs) {
        if (tab.splitReturn && tab.splitGroupId.isEmpty())
            ids.append(tab.id);
    }
    for (int const id : ids) {
        TabEntry& tab = m_tabs[findIndexById(id)];
        bool const stands = splitReturnStands(tab);
        SplitReturn const back = *std::exchange(tab.splitReturn, std::nullopt);
        if (!stands)
            continue;
        auto const* folder = groupById(back.groupId);
        tab.isPinned = true;
        tab.groupId = folder && folder->isPinned && folder->workspaceId == tab.workspaceId ? back.groupId : QString();
        emitRowDataChanged(findIndexById(id), { IsPinnedRole, GroupIdRole });

        QString const groupId = tab.groupId;
        QString const workspaceId = tab.workspaceId;
        auto isThere = [&](TabEntry const& other) {
            return other.id != id && other.isPinned && !other.isEssential && other.groupId == groupId && other.workspaceId == workspaceId;
        };
        int above = -1;
        for (int const other : back.above) {
            if (auto const* entry = tabById(other); entry && isThere(*entry)) {
                above = other;
                break;
            }
        }
        if (above >= 0) {
            // Below all of a split or a stack, never between its tabs.
            QString const split = tabById(above)->splitGroupId;
            QString const stack = tabById(above)->stackId;
            for (auto const& other : m_tabs) {
                if (other.id != id && ((!split.isEmpty() && other.splitGroupId == split) || (!stack.isEmpty() && other.stackId == stack)))
                    above = other.id;
            }
            moveTabRowBeside(id, above, /*after=*/true);
            continue;
        }
        auto const first = std::find_if(m_tabs.cbegin(), m_tabs.cend(), isThere);
        if (first != m_tabs.cend())
            moveTabRowBeside(id, first->id, /*after=*/false);
    }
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
    return joinSplit(targetTabId, draggedTabId, [&](SplitLayout const& now) { return now.withAdded(draggedTabId, insertBefore); }, activate);
}

// Why a tab can't go beside another: "no" for one that never does, "full", or nothing.
QString TabManager::splitRefusal(int targetTabId, int draggedTabId, bool leavesStack) const
{
    auto const* target = tabById(targetTabId);
    auto const* dragged = tabById(draggedTabId);
    if (!target || !dragged || targetTabId == draggedTabId)
        return QStringLiteral("no");
    if (target->isEssential || dragged->isEssential)
        return QStringLiteral("essential");
    // Dropped on a page of its own stack, both leave it: a tab is in a stack or in a split, never both.
    if (leavesStack ? !target->stackId.isEmpty() && target->stackId != dragged->stackId
                    : !target->stackId.isEmpty() || !dragged->stackId.isEmpty())
        return QStringLiteral("stack");
    // One-door rule (§2.4): refuse cross-Space split creation.
    if (target->workspaceId != dragged->workspaceId)
        return QStringLiteral("no");
    if (target->splitGroupId.isEmpty() || target->splitGroupId == dragged->splitGroupId)
        return {};
    auto const* sg = splitGroupById(target->splitGroupId);
    return sg && sg->count() >= kMaxSplitPanes ? QStringLiteral("full") : QString();
}

// A tab from outside joins a page, or the split the page is in; `place` says where in the layout.
QString TabManager::joinSplit(int targetTabId, int draggedTabId,
    std::function<std::optional<SplitLayout>(SplitLayout const&)> const& place, bool activate)
{
    if (!splitRefusal(targetTabId, draggedTabId).isEmpty())
        return {};
    TabEntry const targetInit = *tabById(targetTabId);
    TabEntry const draggedInit = *tabById(draggedTabId);
    if (!targetInit.splitGroupId.isEmpty() && targetInit.splitGroupId == draggedInit.splitGroupId)
        return {};
    auto layoutNow = [&]() -> SplitLayout {
        auto const* sg = splitGroupById(targetInit.splitGroupId);
        return sg ? SplitLayout(*sg) : SplitLayout::row({ targetTabId });
    };
    if (!place(layoutNow()))
        return {};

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

    m_tabs[draggedRow].splitReturn = splitReturnFor(draggedTabId, m_tabs.at(targetRow));
    // Align dragged tab's Space, Pinned state, and folder to match target tab.
    m_tabs[draggedRow].workspaceId = m_tabs.at(targetRow).workspaceId;
    m_tabs[draggedRow].isPinned = m_tabs.at(targetRow).isPinned;
    m_tabs[draggedRow].groupId = m_tabs.at(targetRow).groupId;
    emitRowDataChanged(draggedRow, { WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole, IsPinnedRole, GroupIdRole });

    QString resultSplitId = m_tabs.at(targetRow).splitGroupId;
    std::optional<SplitLayout> const next = place(layoutNow());
    if (!next)
        return {};
    if (resultSplitId.isEmpty()) {
        SplitGroupEntry created;
        created.id = resultSplitId = QStringLiteral("split-%1").arg(m_nextSplitGroupId++);
        m_splitGroups.append(created);
        m_tabs[targetRow].splitGroupId = resultSplitId;
        emitRowDataChanged(targetRow, { SplitGroupIdRole });
    }
    auto* sg = mutableSplitGroupById(resultSplitId);
    if (!sg)
        return {};
    static_cast<SplitLayout&>(*sg) = *next;
    sg->workspaceId = m_tabs.at(targetRow).workspaceId;
    sg->isPinned = m_tabs.at(targetRow).isPinned;
    sg->groupId = m_tabs.at(targetRow).groupId;
    m_tabs[draggedRow].splitGroupId = resultSplitId;
    emitRowDataChanged(draggedRow, { SplitGroupIdRole });

    // The new page goes to its neighbour's row first, so that the split stays where it is in the sidebar.
    QVector<int> const order = next->paneTabIds;
    int const index = static_cast<int>(order.indexOf(draggedTabId));
    if (index == 0)
        moveTabRowBeside(draggedTabId, order.at(1), /*after=*/false);
    else
        moveTabRowBeside(draggedTabId, order.at(index - 1), /*after=*/true);
    moveSplitRowsInOrder(order);

    // Activate newly joined pane only when requested AND in the active Space
    // (RAV-42 G1: background agent splits; RAV-47 I-3: organizer splits never activate non-active Space tabs).
    bool const shouldActivate = activate && (targetInit.workspaceId == m_currentWorkspaceId);
    if (shouldActivate) {
        // RAV-263: the person asked to see these side by side, so panes they had put to sleep wake with
        // the split; otherwise the dropped page would open beside an empty pane, or alone.
        for (int paneId : order) {
            if (int const pane = findIndexById(paneId); pane >= 0)
                m_tabs[pane].explicitlyUnloaded = false;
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

void TabManager::moveTabRowBeside(int tabId, int otherTabId, bool after)
{
    int const row = findIndexById(tabId);
    int const other = findIndexById(otherTabId);
    if (row < 0 || other < 0 || row == other)
        return;
    int const before = after ? other + 1 : other;
    int const desiredRow = row < before ? before - 1 : before;
    if (row == desiredRow)
        return;
    beginMoveRows(QModelIndex(), row, row, QModelIndex(), row < desiredRow ? desiredRow + 1 : desiredRow);
    m_tabs.move(row, desiredRow);
    endMoveRows();
}

// The rows of a split stand together in the order of its pages, so Ctrl+Tab goes through them as they stand.
void TabManager::moveSplitRowsInOrder(QVector<int> const& order)
{
    int first = -1;
    for (int const id : order) {
        int const row = findIndexById(id);
        if (row >= 0 && (first < 0 || row < first))
            first = row;
    }
    if (first < 0)
        return;
    if (int const there = m_tabs.at(first).id; there != order.first())
        moveTabRowBeside(order.first(), there, /*after=*/false);
    for (int i = 1; i < order.size(); ++i)
        moveTabRowBeside(order.at(i), order.at(i - 1), /*after=*/true);
}

// The same pages in other places or sizes.
bool TabManager::applySplitLayout(QString const& splitGroupId, SplitLayout const& next)
{
    auto* sg = mutableSplitGroupById(splitGroupId);
    if (!sg || next.count() != sg->count() || (next.sameShape(*sg) && next.paneTabIds == sg->paneTabIds))
        return false;
    static_cast<SplitLayout&>(*sg) = next;
    moveSplitRowsInOrder(next.paneTabIds);
    if (activeSplitGroupId() == splitGroupId)
        emit activeTabStateChanged();
    emit structureChanged();
    return true;
}

static std::optional<SplitSide> splitSideFromName(QString const& name)
{
    if (name == QLatin1String("left"))
        return SplitSide::Left;
    if (name == QLatin1String("right"))
        return SplitSide::Right;
    if (name == QLatin1String("top") || name == QLatin1String("up"))
        return SplitSide::Top;
    if (name == QLatin1String("bottom") || name == QLatin1String("down"))
        return SplitSide::Bottom;
    return std::nullopt;
}

QString TabManager::splitChanges(int targetTabId, int draggedTabId) const
{
    auto const* target = tabById(targetTabId);
    auto const* dragged = tabById(draggedTabId);
    if (!target || !dragged || (!dragged->splitGroupId.isEmpty() && dragged->splitGroupId == target->splitGroupId))
        return {};
    if (!dragged->groupId.isEmpty() && dragged->groupId != target->groupId)
        return dragged->isPinned && !target->isPinned ? QStringLiteral("unpinsFromFolder") : QStringLiteral("folder");
    return dragged->isPinned && !target->isPinned ? QStringLiteral("unpins") : QString();
}

QVariantMap TabManager::dropPreview(int targetTabId, int draggedTabId, QString const& side) const
{
    auto refused = [](QString const& reason) { return QVariantMap { { QStringLiteral("reason"), reason } }; };
    auto const place = splitSideFromName(side);
    QString const refusal = place ? splitRefusal(targetTabId, draggedTabId, /*leavesStack=*/true) : QStringLiteral("no");
    if (!refusal.isEmpty())
        return refused(refusal);
    TabEntry const& target = *tabById(targetTabId);
    auto const* sg = splitGroupById(target.splitGroupId);
    bool const moves = sg && sg->contains(draggedTabId);
    // An empty new tab goes away when another page comes to the front.
    if (target.isDraftTab && !moves)
        return refused(QStringLiteral("no"));
    SplitLayout now = sg ? SplitLayout(*sg) : SplitLayout::row({ targetTabId });
    if (auto const* front = tabById(m_activeTabId); !moves && front && front->isDraftTab)
        now = now.without(front->id);
    auto const next = now.with(targetTabId, draggedTabId, *place);
    if (!next)
        return refused(QStringLiteral("room"));
    // A tab that joins wakes the whole split; a page that moves leaves it as it is.
    return {
        { QStringLiteral("reason"), QString() },
        { QStringLiteral("panes"), panesOnScreen(moves ? shownSplitLayout(*next) : *next) },
    };
}

QString TabManager::placeBesidePage(int targetTabId, int draggedTabId, QString const& side)
{
    if (!dropPreview(targetTabId, draggedTabId, side).value(QStringLiteral("reason")).toString().isEmpty())
        return {};
    SplitSide const place = *splitSideFromName(side);
    QString const splitId = tabById(targetTabId)->splitGroupId;
    if (auto const* sg = splitGroupById(splitId); sg && sg->contains(draggedTabId)) {
        applySplitLayout(splitId, *sg->with(targetTabId, draggedTabId, place));
        return splitId;
    }
    if (auto const* front = tabById(m_activeTabId); front && front->isDraftTab)
        activateTab(targetTabId);
    // One tab out of a stack leaves it, as when it is dropped in the list.
    unstackTab(draggedTabId);
    unstackTab(targetTabId);
    return joinSplit(targetTabId, draggedTabId,
        [&](SplitLayout const& now) { return now.with(targetTabId, draggedTabId, place); }, true);
}

QVariantList TabManager::tradePreview(int tabId, int otherTabId) const
{
    auto const* tab = tabById(tabId);
    auto const* sg = tab ? splitGroupById(tab->splitGroupId) : nullptr;
    if (!sg || !sg->contains(otherTabId) || tabId == otherTabId)
        return {};
    return panesOnScreen(shownSplitLayout(sg->traded(tabId, otherTabId)));
}

bool TabManager::tradeSplitPanes(int tabId, int otherTabId)
{
    auto const* tab = tabById(tabId);
    auto const* sg = tab ? splitGroupById(tab->splitGroupId) : nullptr;
    return sg && sg->contains(otherTabId) && applySplitLayout(sg->id, sg->traded(tabId, otherTabId));
}

bool TabManager::swapSplitPanes(QString const& splitGroupId)
{
    auto const* sg = splitGroupById(splitGroupId);
    return sg && sg->count() == 2 && tradeSplitPanes(sg->paneTabIds.first(), sg->paneTabIds.last());
}

QString TabManager::layOutTabs(QVariantList const& tabIds, bool activate)
{
    QVector<int> ids;
    for (QVariant const& v : tabIds) {
        int const id = v.toInt();
        QString const refusal = ids.isEmpty() ? QString() : splitRefusal(ids.first(), id);
        // A full split is fine: each leaves the split it was in.
        if (ids.contains(id) || (!refusal.isEmpty() && refusal != QLatin1String("full")))
            return {};
        ids.append(id);
    }
    if (ids.size() < 2 || ids.size() > kMaxSplitPanes)
        return {};
    for (int const id : ids)
        removeTabFromSplitInternal(id);
    QString splitId;
    for (int i = 1; i < ids.size(); ++i) {
        splitId = joinSplit(ids.first(), ids.at(i), [&](SplitLayout const& now) { return now.withAdded(ids.at(i), false); }, false);
        if (splitId.isEmpty())
            return {};
    }
    applySplitLayout(splitId, SplitLayout::forGathered(ids));
    if (activate && tabById(ids.first())->workspaceId == m_currentWorkspaceId)
        activateTab(ids.first());
    return splitId;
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

    for (int i = 0; i < ratios.size(); ++i)
        sg->paneRatios[i] = ratios.at(i).toReal();
    sg->normalize();
    emit splitRatiosChanged();
    if (commitSession)
        scheduleSessionSave();
    return true;
}

bool TabManager::resizeSplit(QString const& splitGroupId, int beforeTabId, int afterTabId, qreal share, bool commitSession)
{
    auto* sg = mutableSplitGroupById(splitGroupId);
    if (!sg || !sg->resize(beforeTabId, afterTabId, share))
        return false;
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

    sg->makeEven();
    emit splitRatiosChanged();
    scheduleSessionSave();
    return true;
}

// RAV-264: the listed pages take the places they hold now, in the order given; pages left out (one that
// is unloaded, so not on screen) stay where they are. In a row each page takes its width with it; in the
// other shapes the places keep their sizes.
bool TabManager::setSplitPaneOrder(QString const& splitGroupId, QVariantList const& tabIds)
{
    auto const* sg = splitGroupById(splitGroupId);
    if (!sg)
        return false;

    QVector<int> from;
    for (QVariant const& v : tabIds) {
        int const index = static_cast<int>(sg->paneTabIds.indexOf(v.toInt()));
        if (index < 0 || from.contains(index))
            return false;
        from.append(index);
    }
    QVector<int> places = from;
    std::sort(places.begin(), places.end());

    SplitLayout next = *sg;
    for (int i = 0; i < places.size(); ++i) {
        next.paneTabIds[places.at(i)] = sg->paneTabIds.at(from.at(i));
        if (sg->isRow())
            next.paneRatios[places.at(i)] = sg->paneRatios.at(from.at(i));
    }
    return applySplitLayout(splitGroupId, next);
}

bool TabManager::moveSplitPane(int tabId, QString const& side)
{
    auto const* tab = tabById(tabId);
    auto const* sg = tab ? splitGroupById(tab->splitGroupId) : nullptr;
    auto const toward = splitSideFromName(side);
    int const other = sg && toward ? sg->neighbour(tabId, *toward) : -1;
    return other >= 0 && tradeSplitPanes(tabId, other);
}

// What the hover card, the menu and the palette say about the split a tab is in; empty when it isn't in one.
QVariantMap TabManager::splitInfo(int tabId) const
{
    auto const* tab = tabById(tabId);
    auto const* sg = tab && !tab->splitGroupId.isEmpty() ? splitGroupById(tab->splitGroupId) : nullptr;
    if (!sg || sg->paneTabIds.size() < 2)
        return {};
    auto canMove = [&](SplitSide side) { return sg->neighbour(tabId, side) >= 0; };
    return {
        { QStringLiteral("id"), sg->id },
        { QStringLiteral("index"), static_cast<int>(sg->paneTabIds.indexOf(tabId)) },
        { QStringLiteral("count"), sg->count() },
        // "row", "stack" (two, one above the other) or "both" (two lines).
        { QStringLiteral("shape"),
            sg->isRow() ? QStringLiteral("row") : (sg->count() == 2 ? QStringLiteral("stack") : QStringLiteral("both")) },
        { QStringLiteral("left"), canMove(SplitSide::Left) },
        { QStringLiteral("right"), canMove(SplitSide::Right) },
        { QStringLiteral("up"), canMove(SplitSide::Top) },
        { QStringLiteral("down"), canMove(SplitSide::Bottom) },
        { QStringLiteral("uneven"), !sg->isEven() },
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
    if (!keepInFront && tabId == m_activeTabId) {
        if (int const heir = nearestAwakeSplitPage(tabId); heir >= 0) {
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

    returnTabsFromSplits();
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
