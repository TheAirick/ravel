#include "model/TabManager.h"
#include "model/SessionStore.h"
#include "automation/AgentActivity.h"
#include "model/TabManagerInternal.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"

#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>

namespace Ravel {

using namespace TabManagerInternal;

#ifdef RAVEL_UNIT_TESTS
void TabManager::setCloseHooksForTesting(CloseHooksForTesting hooks)
{
    m_closeHooksForTesting = std::move(hooks);
}
#endif

void TabManager::setCloseTimeoutMsForTesting(int timeoutMs)
{
    m_closeTimeoutMs = (timeoutMs > 0) ? timeoutMs : kDefaultCloseTimeoutMs;
}

void TabManager::notifyBeforeUnloadRequestedForTesting(int tabId)
{
    handleTabBeforeUnloadRequested(tabId);
}

void TabManager::notifyEngineClosedForTesting(int tabId)
{
    handleTabCloseRequested(tabId);
}

void TabManager::notifyPreflightCompletedForTesting(int tabId, bool approved)
{
    if (auto it = m_pendingTabCloses.find(tabId); it != m_pendingTabCloses.end() && it.value().smartDiscardAction) {
        finishSmartDiscardCheck(tabId, approved);
        return;
    }
    handleQuitPreflightResult(tabId, m_quitPreflightGeneration, approved);
}

void TabManager::notifyBeforeUnloadDismissedForTesting(int tabId)
{
    handleTabBeforeUnloadDismissed(tabId);
}

bool TabManager::isLiveWebTab(TabEntry const& tab) const
{
#ifdef RAVEL_UNIT_TESTS
    if (m_closeHooksForTesting.isLiveWebTab)
        return m_closeHooksForTesting.isLiveWebTab(tab.id);
#endif
    return tab.internalPage.isEmpty() && tab.isLoaded && tab.lifecycleState != LifecycleState::Discarded
        && tab.webView != nullptr && tab.webView->hasLivePage();
}

bool TabManager::needsBeforeUnloadCheckForTab(TabEntry const& tab) const
{
#ifdef RAVEL_UNIT_TESTS
    if (m_closeHooksForTesting.needsBeforeUnloadCheck)
        return m_closeHooksForTesting.needsBeforeUnloadCheck(tab.id);
#endif
    return tab.webView != nullptr && tab.webView->needsBeforeUnloadCheck();
}

void TabManager::focusTabForBeforeUnload(int tabId)
{
    auto const* tab = tabById(tabId);
    if (!tab)
        return;
    // Its question shows over the page, in Mini Ravel.
    if (isTabInMiniRavel(tabId)) {
        emit miniRavelRaiseRequested(tabId);
        return;
    }
    if (!tab->isEssential && tab->workspaceId != m_currentWorkspaceId)
        switchWorkspace(tab->workspaceId);
    activateTab(tabId);
}

void TabManager::cancelPendingTabCloseTimer(int tabId)
{
    auto it = m_pendingTabCloses.find(tabId);
    if (it == m_pendingTabCloses.end())
        return;
    QPointer<QTimer> timer = it.value().timer;
    m_pendingTabCloses.erase(it);
    if (timer) {
        timer->stop();
        timer->deleteLater();
    }
}

void TabManager::cancelSingleTabPendingCloses(QSet<int> const* filterIds)
{
    QList<int> const pendingIds = m_pendingTabCloses.keys();
    for (int const pendingId : pendingIds) {
        if (filterIds && !filterIds->contains(pendingId))
            continue;
        cancelPendingTabCloseTimer(pendingId);
        if (auto const* tab = tabById(pendingId); tab && tab->webView && tab->webView->beforeUnloadPending())
            tab->webView->cancelPendingBeforeUnload(true, false, /*notifyDismissed=*/false);
    }
}

void TabManager::handleTabCloseRequested(int tabId)
{
    if (m_quitPhase == QuitPhase::Draining && m_quitDrainingTabs.contains(tabId)) {
        finishDrainedQuitTab(tabId);
        return;
    }
    if (auto it = m_pendingTabCloses.find(tabId); it != m_pendingTabCloses.end() && it.value().unloadOnly) {
        cancelPendingTabCloseTimer(tabId);
        unloadTab(tabId);
        return;
    }
    closeTab(tabId);
}

void TabManager::handleTabBeforeUnloadRequested(int tabId)
{
    bool const isPendingClose = m_pendingTabCloses.contains(tabId);
    bool const isCurrentQuitPreflight = (m_quitPhase == QuitPhase::Preflight && m_quitCurrentTabId == tabId);
    if (!isPendingClose && !isCurrentQuitPreflight)
        return;

    if (isPendingClose) {
        PendingTabClose& pending = m_pendingTabCloses[tabId];
        pending.promptShowing = true;
        if (pending.timer)
            pending.timer->stop();
    }
    if (isCurrentQuitPreflight)
        m_quitTimer.stop();

    focusTabForBeforeUnload(tabId);
    emit beforeUnloadPromptShown(tabId);
}

void TabManager::handleTabBeforeUnloadAnswered(int tabId, bool leave)
{
    if (m_pendingTabCloses.contains(tabId)) {
        if (!leave) {
            cancelPendingTabCloseTimer(tabId);
        } else {
            PendingTabClose& pending = m_pendingTabCloses[tabId];
            pending.promptShowing = false;
            if (pending.timer)
                pending.timer->start(m_closeTimeoutMs);
        }
    }
    if (m_quitPhase == QuitPhase::Preflight && m_quitCurrentTabId == tabId && leave)
        m_quitTimer.start(m_closeTimeoutMs);
}

void TabManager::handleTabBeforeUnloadDismissed(int tabId)
{
    if (m_pendingTabCloses.contains(tabId))
        cancelPendingTabCloseTimer(tabId);
    if (m_quitPhase == QuitPhase::Preflight && m_quitCurrentTabId == tabId) {
        auto const* tab = tabById(tabId);
        bool const promptVisible = tab && tab->webView && tab->webView->beforeUnloadPending();
        if (!promptVisible)
            m_quitTimer.start(m_closeTimeoutMs);
    }
}

void TabManager::handleTabWebContentCrashed(int tabId)
{
    if (auto it = m_pendingTabCloses.find(tabId); it != m_pendingTabCloses.end()) {
        if (it.value().smartDiscardAction) {
            finishSmartDiscardCheck(tabId, true);
        } else {
            bool const unloadOnly = it.value().unloadOnly;
            cancelPendingTabCloseTimer(tabId);
            if (unloadOnly)
                unloadTab(tabId);
            else
                closeTab(tabId);
        }
    }
    if (m_quitPhase == QuitPhase::Preflight && m_quitCurrentTabId == tabId) {
        m_quitTimer.stop();
        m_quitTimedOutTabs.insert(tabId);
        m_quitCurrentTabId = -1;
        ++m_quitPreflightGeneration;
        advanceQuitPreflight();
    } else if (m_quitPhase == QuitPhase::Draining && m_quitDrainingTabs.contains(tabId)) {
        finishDrainedQuitTab(tabId);
    }
}

void TabManager::advanceQuitPreflight()
{
    while (!m_quitPreflightQueue.isEmpty()) {
        int const tabId = m_quitPreflightQueue.takeFirst();
        auto const* tab = tabById(tabId);
        if (!tab || !isLiveWebTab(*tab))
            continue;
        if (!needsBeforeUnloadCheckForTab(*tab))
            continue;

        m_quitCurrentTabId = tabId;
        quint64 const generation = ++m_quitPreflightGeneration;
        notifyBeforeTabWake(tabId);
        tab = tabById(tabId);
        if (!tab || generation != m_quitPreflightGeneration || m_quitCurrentTabId != tabId)
            return;
        QPointer<RavelWebViewItem> view = tab->webView;
        m_quitTimer.start(m_closeTimeoutMs);

#ifdef RAVEL_UNIT_TESTS
        if (m_closeHooksForTesting.requestClosePreflight) {
            m_closeHooksForTesting.requestClosePreflight(tabId);
        } else
#endif
        if (view) {
            QPointer<TabManager> safeThis(this);
            view->requestClosePreflight([safeThis, tabId, generation](bool approved) {
                if (safeThis)
                    safeThis->handleQuitPreflightResult(tabId, generation, approved);
            });
        } else {
            handleQuitPreflightResult(tabId, generation, true);
        }
        return;
    }

    beginQuitDrain();
}

void TabManager::handleQuitPreflightResult(int tabId, quint64 generation, bool approved)
{
    if (m_quitPhase != QuitPhase::Preflight || m_quitCurrentTabId != tabId || generation != m_quitPreflightGeneration)
        return;

    m_quitTimer.stop();
    m_quitCurrentTabId = -1;

    if (!approved) {
        BatchCloseKind const kind = m_batchCloseKind;
        std::function<void()> cancelCb = std::move(m_batchCancelAction);
        m_quitPhase = QuitPhase::Idle;
        m_batchCloseKind = BatchCloseKind::None;
        m_batchTargetTabIds.clear();
        m_batchCommitAction = {};
        m_batchCancelAction = {};
        m_quitPreflightQueue.clear();
        m_quitTimedOutTabs.clear();
        m_quitDrainingTabs.clear();
        if (kind == BatchCloseKind::BulkClose) {
            emit bulkCloseCancelled();
        } else {
            if (cancelCb)
                cancelCb();
            emit windowCloseCancelled();
        }
        return;
    }

    advanceQuitPreflight();
}

void TabManager::beginQuitDrain()
{
    m_quitDrainingTabs.clear();
    QVector<int> idsToDrain;
    QVector<int> cleanDetachedBulkIds;
    if (m_batchCloseKind == BatchCloseKind::BulkClose) {
        for (int const tid : m_batchTargetTabIds) {
            if (m_quitTimedOutTabs.contains(tid))
                continue;
            auto const* tab = tabById(tid);
            if (!tab || !isLiveWebTab(*tab))
                continue;
            if (!needsBeforeUnloadCheckForTab(*tab)) {
                cleanDetachedBulkIds.append(tid);
            } else {
                idsToDrain.append(tid);
                m_quitDrainingTabs.insert(tid);
            }
        }
    } else {
        for (auto const& tab : m_tabs) {
            if (!m_quitTimedOutTabs.contains(tab.id) && isLiveWebTab(tab)) {
                idsToDrain.append(tab.id);
                m_quitDrainingTabs.insert(tab.id);
            }
        }
    }

    for (int const tid : cleanDetachedBulkIds) {
        notifyBeforeTabWake(tid);
        auto const* tab = tabById(tid);
#ifdef RAVEL_UNIT_TESTS
        if (m_closeHooksForTesting.requestClose)
            m_closeHooksForTesting.requestClose(tid);
        else
#endif
        if (tab && tab->webView)
            tab->webView->detachForCleanClose(m_closeTimeoutMs);
    }

    if (idsToDrain.isEmpty()) {
        finishBatchClose();
        return;
    }

    m_quitPhase = QuitPhase::Draining;
    m_quitTimer.start(m_closeTimeoutMs);

    for (int const tabId : idsToDrain) {
        if (!m_quitDrainingTabs.contains(tabId))
            continue;
        auto const* tab = tabById(tabId);
        if (!tab || !isLiveWebTab(*tab)) {
            m_quitDrainingTabs.remove(tabId);
            continue;
        }
        notifyBeforeTabWake(tabId);
        tab = tabById(tabId);
        if (!tab || !m_quitDrainingTabs.contains(tabId))
            continue;
        QPointer<RavelWebViewItem> view = tab->webView;
#ifdef RAVEL_UNIT_TESTS
        if (m_closeHooksForTesting.requestCloseWithoutPrompting)
            m_closeHooksForTesting.requestCloseWithoutPrompting(tabId);
        else
#endif
        if (view)
            view->requestCloseWithoutPrompting();
    }

    if (m_quitPhase == QuitPhase::Draining && m_quitDrainingTabs.isEmpty())
        finishBatchClose();
}

void TabManager::finishDrainedQuitTab(int tabId)
{
    if (tabById(tabId))
        notifyBeforeTabWake(tabId);
    if (int const row = findIndexById(tabId); row >= 0) {
        clearReaderModelSilent(m_tabs[row]);
        if (m_batchCloseKind == BatchCloseKind::RestartCallback) {
            if (!m_restartDrainedTabIds.contains(tabId))
                m_restartDrainedTabIds.append(tabId);
            if (m_tabs[row].webView) {
                if (m_tabs[row].webView->deferredLoad())
                    m_tabs[row].webView->unloadPageView();
                else
                    m_tabs[row].webView->setDeferredLoad(true);
            }
        } else {
            disconnectTabConnections(m_tabs[row]);
            if (m_tabs[row].webView)
                m_tabs[row].webView->shutdown();
        }
    }
    m_quitDrainingTabs.remove(tabId);
    if (m_quitPhase == QuitPhase::Draining && m_quitDrainingTabs.isEmpty())
        finishBatchClose();
}

void TabManager::finishBatchClose()
{
    BatchCloseKind const kind = m_batchCloseKind;
    std::function<void()> commitCb = std::move(m_batchCommitAction);
    m_quitTimer.stop();
    m_quitCurrentTabId = -1;
    m_batchTargetTabIds.clear();
    m_batchCommitAction = {};
    m_batchCancelAction = {};
    m_quitPreflightQueue.clear();
    m_quitDrainingTabs.clear();
    m_quitTimedOutTabs.clear();

    if (kind == BatchCloseKind::BulkClose) {
        m_quitPhase = QuitPhase::Idle;
        m_batchCloseKind = BatchCloseKind::None;
        if (commitCb)
            commitCb();
        return;
    }

    m_quitPhase = QuitPhase::Approved;
    m_batchCloseKind = BatchCloseKind::None;
    if (kind == BatchCloseKind::RestartCallback) {
        if (commitCb)
            commitCb();
        return;
    }
    emit windowCloseApproved();
}

void TabManager::onQuitTimeout()
{
    if (m_quitPhase == QuitPhase::Preflight) {
        if (m_quitCurrentTabId >= 0) {
            int const timedOutTabId = m_quitCurrentTabId;
            m_quitTimedOutTabs.insert(timedOutTabId);
            if (auto const* tab = tabById(timedOutTabId); tab && tab->webView)
                tab->webView->cancelPendingBeforeUnload(false);
            m_quitCurrentTabId = -1;
            ++m_quitPreflightGeneration;
        }
        advanceQuitPreflight();
        return;
    }

    if (m_quitPhase == QuitPhase::Draining) {
        QVector<int> const remaining(m_quitDrainingTabs.begin(), m_quitDrainingTabs.end());
        for (int const tabId : remaining)
            finishDrainedQuitTab(tabId);
        if (m_quitPhase == QuitPhase::Draining && m_quitDrainingTabs.isEmpty())
            finishBatchClose();
    }
}

bool TabManager::handlePendingTabClose(TabEntry const& tab, bool closing)
{
    int const tabId = tab.id;
    auto it = m_pendingTabCloses.find(tabId);
    if (it == m_pendingTabCloses.end())
        return false;
    auto& pending = it.value();
    if (closing)
        pending.unloadOnly = false;
    if (tab.webView ? tab.webView->beforeUnloadPending() : pending.promptShowing) {
        focusTabForBeforeUnload(tabId);
        return true;
    }
    if (pending.timer && pending.timer->isActive())
        return true;
    cancelPendingTabCloseTimer(tabId);
    return false;
}

void TabManager::armPendingTabClose(int tabId, PendingTabClose pending, bool preflight)
{
    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    pending.timer = timer;
    m_pendingTabCloses.insert(tabId, std::move(pending));
    connect(timer, &QTimer::timeout, this, [this, tabId, timer, preflight]() {
        auto it = m_pendingTabCloses.constFind(tabId);
        if (it == m_pendingTabCloses.cend() || it->timer != timer)
            return;
        if (preflight && !it->smartDiscardAction)
            return;
        bool const unloadOnly = it->unloadOnly;
        if (!preflight)
            cancelPendingTabCloseTimer(tabId);
        if (auto const* tab = tabById(tabId); tab && tab->webView)
            tab->webView->cancelPendingBeforeUnload(false);
        if (preflight)
            finishSmartDiscardCheck(tabId, true);
        else if (unloadOnly)
            unloadTab(tabId);
        else
            closeTab(tabId);
    });
    timer->start(m_closeTimeoutMs);
}

bool TabManager::requestCloseTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;

    TabEntry const& tab = m_tabs.at(row);
    if (!isLiveWebTab(tab))
        return closeTab(tabId);

    if (handlePendingTabClose(tab, /*closing=*/true))
        return true;

    if (!needsBeforeUnloadCheckForTab(tab)) {
        notifyBeforeTabWake(tabId);
        auto const* current = tabById(tabId);
        if (!current)
            return true;
        QPointer<RavelWebViewItem> view = current->webView;
#ifdef RAVEL_UNIT_TESTS
        if (m_closeHooksForTesting.requestClose)
            m_closeHooksForTesting.requestClose(tabId);
        else
#endif
        if (view)
            view->detachForCleanClose(m_closeTimeoutMs);
        return (findIndexById(tabId) >= 0) ? closeTab(tabId) : true;
    }

    notifyBeforeTabWake(tabId);
    auto const* current = tabById(tabId);
    if (!current)
        return true;
    QPointer<RavelWebViewItem> view = current->webView;

    armPendingTabClose(tabId, {});

#ifdef RAVEL_UNIT_TESTS
    if (m_closeHooksForTesting.requestClose)
        m_closeHooksForTesting.requestClose(tabId);
    else
#endif
    if (view)
        view->requestClose();
    return true;
}

bool TabManager::requestUnloadTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !canUnloadEntry(m_tabs[row]))
        return false;

    TabEntry const& tab = m_tabs.at(row);
    if (!isLiveWebTab(tab) || !needsBeforeUnloadCheckForTab(tab))
        return unloadTab(tabId);

    if (handlePendingTabClose(tab, /*closing=*/false))
        return true;

    notifyBeforeTabWake(tabId);
    auto const* current = tabById(tabId);
    if (!current)
        return true;
    QPointer<RavelWebViewItem> view = current->webView;

    PendingTabClose pending;
    pending.unloadOnly = true;
    armPendingTabClose(tabId, std::move(pending));

#ifdef RAVEL_UNIT_TESTS
    if (m_closeHooksForTesting.requestClose)
        m_closeHooksForTesting.requestClose(tabId);
    else
#endif
    if (view)
        view->requestClose();
    return true;
}

void TabManager::finishSmartDiscardCheck(int tabId, bool approved)
{
    auto it = m_pendingTabCloses.find(tabId);
    if (it == m_pendingTabCloses.end() || !it.value().smartDiscardAction)
        return;

    std::function<void()> action = std::move(it.value().smartDiscardAction);
    QString const returnWorkspaceId = std::move(it.value().returnWorkspaceId);
    int const returnTabId = it.value().returnTabId;
    cancelPendingTabCloseTimer(tabId);

    if (!approved)
        return;

    if (m_activeTabId == tabId || isTabInActiveSplit(tabId)) {
        if (returnTabId >= 0 && returnTabId != tabId && tabById(returnTabId)) {
            if (!returnWorkspaceId.isEmpty() && returnWorkspaceId != m_currentWorkspaceId
                && findWorkspaceIndexById(returnWorkspaceId) >= 0) {
                switchWorkspace(returnWorkspaceId);
            }
            activateTab(returnTabId);
        }
        if (m_activeTabId == tabId || isTabInActiveSplit(tabId)) {
            int const nextId = pickNextTabId(
                m_currentWorkspaceId,
                { tabId },
                -1,
                QStringLiteral("main"),
                true,
                -1,
                tabId);
            if (nextId >= 0 && nextId != tabId)
                activateTab(nextId);
        }
        if (m_activeTabId == tabId || isTabInActiveSplit(tabId)) {
            unloadTab(tabId);
            return;
        }
    }

    QPointer<TabManager> safeThis(this);
    QTimer::singleShot(0, this, [safeThis, cb = std::move(action)]() mutable {
        if (safeThis && cb)
            cb();
    });
}

bool TabManager::requestSleepDiscardCheck(int tabId, std::function<void()> onApproved)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !canUnloadEntry(m_tabs[row]))
        return false;

    TabEntry const& tab = m_tabs.at(row);
    if (!isLiveWebTab(tab) || !needsBeforeUnloadCheckForTab(tab)) {
        if (onApproved)
            onApproved();
        return true;
    }

    if (handlePendingTabClose(tab, /*closing=*/false))
        return true;

    QString const returnWorkspaceId = m_currentWorkspaceId;
    int const returnTabId = m_activeTabId;
    notifyBeforeTabWake(tabId);
    auto const* current = tabById(tabId);
    if (!current)
        return true;
    QPointer<RavelWebViewItem> view = current->webView;

    PendingTabClose pending;
    pending.unloadOnly = true;
    pending.smartDiscardAction = std::move(onApproved);
    pending.returnWorkspaceId = returnWorkspaceId;
    pending.returnTabId = returnTabId;
    armPendingTabClose(tabId, std::move(pending), /*preflight=*/true);

#ifdef RAVEL_UNIT_TESTS
    if (m_closeHooksForTesting.requestClosePreflight) {
        m_closeHooksForTesting.requestClosePreflight(tabId);
    } else
#endif
    if (view) {
        QPointer<TabManager> safeThis(this);
        view->requestClosePreflight([safeThis, tabId](bool approved) {
            if (safeThis)
                safeThis->finishSmartDiscardCheck(tabId, approved);
        });
    } else {
        finishSmartDiscardCheck(tabId, true);
    }
    return true;
}

bool TabManager::answerBeforeUnload(int tabId, bool leave)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;

#ifdef RAVEL_UNIT_TESTS
    if (m_closeHooksForTesting.answerBeforeUnload) {
        m_closeHooksForTesting.answerBeforeUnload(tabId, leave);
        handleTabBeforeUnloadAnswered(tabId, leave);
        return true;
    }
#endif

    auto const& tab = m_tabs.at(row);
    if (tab.webView && tab.webView->beforeUnloadPending()) {
        tab.webView->answerBeforeUnload(leave);
        return true;
    }
    return false;
}

TabManager::BatchStartOutcome TabManager::startQuitOrRestartBatch(
    BatchCloseKind kind,
    std::function<void()> onApproved,
    std::function<void()> onCancelled)
{
    if (m_quitPhase == QuitPhase::Approved)
        return BatchStartOutcome::NoLiveTabsImmediate;

    if (m_quitPhase == QuitPhase::Preflight && m_batchCloseKind == BatchCloseKind::BulkClose) {
        m_quitTimer.stop();
        if (m_quitCurrentTabId >= 0) {
            if (auto const* tab = tabById(m_quitCurrentTabId); tab && tab->webView && tab->webView->beforeUnloadPending())
                tab->webView->cancelPendingBeforeUnload(true, false, /*notifyDismissed=*/false);
        }
        m_quitCurrentTabId = -1;
        ++m_quitPreflightGeneration;
        m_quitPhase = QuitPhase::Idle;
        m_batchCloseKind = BatchCloseKind::None;
        m_batchTargetTabIds.clear();
        m_batchCommitAction = {};
        m_batchCancelAction = {};
        m_quitPreflightQueue.clear();
        m_quitTimedOutTabs.clear();
        m_quitDrainingTabs.clear();
        emit bulkCloseCancelled();
    } else if (m_quitPhase == QuitPhase::Draining && m_batchCloseKind == BatchCloseKind::BulkClose) {
        QVector<int> const remaining(m_quitDrainingTabs.begin(), m_quitDrainingTabs.end());
        for (int const tabId : remaining)
            finishDrainedQuitTab(tabId);
        if (m_quitPhase == QuitPhase::Draining)
            finishBatchClose();
    }

    if (m_quitPhase == QuitPhase::Preflight) {
        if (m_quitCurrentTabId >= 0) {
            if (auto const* tab = tabById(m_quitCurrentTabId); tab && tab->webView && tab->webView->beforeUnloadPending())
                focusTabForBeforeUnload(m_quitCurrentTabId);
        }
        return BatchStartOutcome::AsyncInFlight;
    }
    if (m_quitPhase == QuitPhase::Draining)
        return BatchStartOutcome::AsyncInFlight;

    QVector<int> liveIds;
    if (auto const* active = tabById(m_activeTabId); active && isLiveWebTab(*active))
        liveIds.append(active->id);
    for (auto const& tab : m_tabs) {
        if (tab.id != m_activeTabId && isLiveWebTab(tab))
            liveIds.append(tab.id);
    }

    if (liveIds.isEmpty())
        return BatchStartOutcome::NoLiveTabsImmediate;

    cancelSingleTabPendingCloses(nullptr);

    m_quitPhase = QuitPhase::Preflight;
    m_batchCloseKind = kind;
    m_batchTargetTabIds = liveIds;
    m_batchCommitAction = std::move(onApproved);
    m_batchCancelAction = std::move(onCancelled);
    m_quitPreflightQueue = std::move(liveIds);
    m_quitTimedOutTabs.clear();
    m_quitDrainingTabs.clear();
    m_restartDrainedTabIds.clear();
    m_quitCurrentTabId = -1;
    advanceQuitPreflight();
    return (m_quitPhase == QuitPhase::Approved)
        ? BatchStartOutcome::CompletedSynchronously
        : BatchStartOutcome::AsyncInFlight;
}

bool TabManager::prepareWindowClose()
{
    return startQuitOrRestartBatch(BatchCloseKind::WindowClose, {}, {}) != BatchStartOutcome::AsyncInFlight;
}

bool TabManager::prepareQuitForCallback(std::function<void()> onApproved, std::function<void()> onCancelled)
{
    BatchStartOutcome const outcome = startQuitOrRestartBatch(
        BatchCloseKind::RestartCallback,
        std::move(onApproved),
        std::move(onCancelled));
    return outcome == BatchStartOutcome::NoLiveTabsImmediate;
}

bool TabManager::prepareQuitWithPeekForCallback(
    QObject* rootObject,
    std::function<void()> onApproved,
    std::function<void()> onCancelled)
{
    QObject* peekWin = rootObject ? rootObject->findChild<QObject*>(QStringLiteral("peekWindow")) : nullptr;
    bool peekNeedsCheck = false;
    if (peekWin && peekWin->property("visible").toBool()) {
        QVariant res;
        if (QMetaObject::invokeMethod(peekWin, "needsLiveBeforeUnloadCheck", Q_RETURN_ARG(QVariant, res)))
            peekNeedsCheck = res.toBool();
    }

    if (peekNeedsCheck) {
        if (m_peekRestartWindow == peekWin
            && peekWin->property("_pendingCloseAction").toString() == QStringLiteral("restart")) {
            QMetaObject::invokeMethod(peekWin, "requestCloseForRestart");
            return false;
        }
        if (m_peekRestartWindow)
            QObject::disconnect(m_peekRestartWindow, nullptr, this, nullptr);
        m_peekRestartWindow = peekWin;
        m_peekRestartApprovedAction = std::move(onApproved);
        m_peekRestartCancelAction = std::move(onCancelled);
        QObject::connect(peekWin, SIGNAL(restartCheckApproved()), this, SLOT(onPeekRestartCheckApproved()), Qt::UniqueConnection);
        QObject::connect(peekWin, SIGNAL(restartCheckCancelled()), this, SLOT(onPeekRestartCheckCancelled()), Qt::UniqueConnection);
        QMetaObject::invokeMethod(peekWin, "requestCloseForRestart");
        return false;
    }

    QPointer<QObject> safePeek(peekWin);
    auto wrappedOnApproved = [safePeek, approved = std::move(onApproved)]() mutable {
        if (safePeek && safePeek->property("visible").toBool())
            QMetaObject::invokeMethod(safePeek, "dismissCleanForRestart");
        if (approved)
            approved();
    };

    bool const noLiveTabs = prepareQuitForCallback(std::move(wrappedOnApproved), std::move(onCancelled));
    if (noLiveTabs) {
        if (safePeek && safePeek->property("visible").toBool())
            QMetaObject::invokeMethod(safePeek, "dismissCleanForRestart");
        return true;
    }
    return false;
}

void TabManager::onPeekRestartCheckApproved()
{
    if (m_peekRestartWindow)
        QObject::disconnect(m_peekRestartWindow, nullptr, this, nullptr);
    m_peekRestartWindow.clear();
    std::function<void()> approved = std::move(m_peekRestartApprovedAction);
    std::function<void()> cancelled = std::move(m_peekRestartCancelAction);
    m_peekRestartApprovedAction = {};
    m_peekRestartCancelAction = {};

    bool const noLiveTabs = prepareQuitForCallback(approved, std::move(cancelled));
    if (noLiveTabs && approved)
        approved();
}

void TabManager::onPeekRestartCheckCancelled()
{
    if (m_peekRestartWindow)
        QObject::disconnect(m_peekRestartWindow, nullptr, this, nullptr);
    m_peekRestartWindow.clear();
    std::function<void()> cancelled = std::move(m_peekRestartCancelAction);
    m_peekRestartApprovedAction = {};
    m_peekRestartCancelAction = {};
    if (cancelled)
        cancelled();
}

void TabManager::recoverFromFailedRestart()
{
    if (m_peekRestartWindow)
        QObject::disconnect(m_peekRestartWindow, nullptr, this, nullptr);
    m_peekRestartWindow.clear();
    m_peekRestartApprovedAction = {};
    m_peekRestartCancelAction = {};
    if (m_quitPhase != QuitPhase::Approved && m_restartDrainedTabIds.isEmpty())
        return;

    m_quitPhase = QuitPhase::Idle;
    m_batchCloseKind = BatchCloseKind::None;
    m_quitTimer.stop();
    m_quitCurrentTabId = -1;
    m_quitPreflightQueue.clear();
    m_quitDrainingTabs.clear();
    m_quitTimedOutTabs.clear();
    m_batchTargetTabIds.clear();
    m_batchCommitAction = {};
    m_batchCancelAction = {};

    QSet<int> visibleIds;
    if (m_activeTabId >= 0)
        visibleIds.insert(m_activeTabId);
    for (int const tabId : std::as_const(m_miniRavelTabs)) {
        if (auto const* tab = tabById(tabId); tab && tab->miniRavelInSight)
            visibleIds.insert(tabId);
    }
    QString const activeSplitId = activeSplitGroupId();
    if (!activeSplitId.isEmpty()) {
        if (auto const* sg = splitGroupById(activeSplitId)) {
            for (int const paneId : sg->paneTabIds)
                visibleIds.insert(paneId);
        }
    }

    QVector<int> const drained = std::exchange(m_restartDrainedTabIds, {});
    for (int const tabId : drained) {
        int const row = findIndexById(tabId);
        if (row < 0)
            continue;
        TabEntry& tab = m_tabs[row];
        if (tab.initialUrl.isEmpty() && !tab.url.isEmpty())
            tab.initialUrl = tab.url;

        bool const reloadNow = visibleIds.contains(tabId);
        if (reloadNow) {
            tab.isLoaded = true;
            tab.lifecycleState = LifecycleState::Active;
            if (tab.webView)
                tab.webView->setDeferredLoad(false);
            emitRowDataChanged(row, { IsLoadedRole, LifecycleStateRole, InitialUrlRole });
        } else {
            tab.isLoaded = false;
            tab.lifecycleState = LifecycleState::Discarded;
            tab.isLoading = false;
            tab.loadProgress = 0.0;
            tab.isAudible = false;
            tab.isInPip = false;
            tab.hoveredUrl.clear();
            if (tab.webView)
                tab.webView->setDeferredLoad(true);
            emitRowDataChanged(row, {
                IsLoadedRole,
                LifecycleStateRole,
                IsLoadingRole,
                LoadProgressRole,
                IsAudibleRole,
                IsInPipRole,
                HoveredUrlRole,
                InitialUrlRole,
            });
            emit tabLifecycleStateChanged(tabId, lifecycleStateToString(LifecycleState::Discarded));
        }
#ifdef RAVEL_UNIT_TESTS
        if (m_closeHooksForTesting.restoreDrainedTab)
            m_closeHooksForTesting.restoreDrainedTab(tabId, reloadNow);
#endif
    }

    emit activeTabStateChanged();
    emit structureChanged();
}

bool TabManager::requestBulkClose(QVector<int> candidateTabIds, std::function<void()> commitAction)
{
    if (m_quitPhase != QuitPhase::Idle) {
        if (m_quitPhase == QuitPhase::Preflight && m_quitCurrentTabId >= 0) {
            if (auto const* tab = tabById(m_quitCurrentTabId); tab && tab->webView && tab->webView->beforeUnloadPending())
                focusTabForBeforeUnload(m_quitCurrentTabId);
        }
        return false;
    }

    QVector<int> liveIds;
    QSet<int> seen;
    if (candidateTabIds.contains(m_activeTabId)) {
        if (auto const* active = tabById(m_activeTabId); active && isLiveWebTab(*active)) {
            liveIds.append(active->id);
            seen.insert(active->id);
        }
    }
    for (int const tid : candidateTabIds) {
        if (seen.contains(tid))
            continue;
        auto const* tab = tabById(tid);
        if (tab && isLiveWebTab(*tab)) {
            liveIds.append(tid);
            seen.insert(tid);
        }
    }

    if (liveIds.isEmpty()) {
        if (commitAction)
            commitAction();
        return true;
    }

    bool anyNeedsCheck = false;
    for (int const tid : liveIds) {
        if (auto const* tab = tabById(tid); tab && needsBeforeUnloadCheckForTab(*tab)) {
            anyNeedsCheck = true;
            break;
        }
    }

    cancelSingleTabPendingCloses(&seen);

    if (!anyNeedsCheck) {
        for (int const tid : liveIds) {
            notifyBeforeTabWake(tid);
            auto const* tab = tabById(tid);
#ifdef RAVEL_UNIT_TESTS
            if (m_closeHooksForTesting.requestClose)
                m_closeHooksForTesting.requestClose(tid);
            else
#endif
            if (tab && tab->webView)
                tab->webView->detachForCleanClose(m_closeTimeoutMs);
        }
        if (commitAction)
            commitAction();
        return true;
    }

    m_quitPhase = QuitPhase::Preflight;
    m_batchCloseKind = BatchCloseKind::BulkClose;
    m_batchTargetTabIds = liveIds;
    m_batchCommitAction = std::move(commitAction);
    m_batchCancelAction = {};
    m_quitPreflightQueue = liveIds;
    m_quitTimedOutTabs.clear();
    m_quitDrainingTabs.clear();
    m_restartDrainedTabIds.clear();
    m_quitCurrentTabId = -1;
    advanceQuitPreflight();
    return true;
}

bool TabManager::closeTab(int tabId)
{
    return closeTabInternal(tabId, /*quiet=*/false);
}

bool TabManager::closeTabFromAgent(int tabId)
{
    auto const* tab = tabById(tabId);
    auto const space = tab ? tab->workspaceId : QString();
    bool const privateOrSandboxed = !tab || isTabSandboxedSession(*tab) || jarForTab(*tab) != SessionJar::Shared;
    auto const host = privateOrSandboxed ? QString() : QUrl(tab->url).host();
    bool const closed = closeTabInternal(tabId, /*quiet=*/true);
    recordAgentActivity(QStringLiteral("close_tab"), tabId, space, closed ? host : QString(), 0, closed);
    return closed;
}

void TabManager::closeGroupMembers(ClosedTabsStep::Kind kind, QVector<int> const& memberTabIds,
    ClosedTabsStep closedStep, QSet<int> const& memberSet)
{
    // The undo step can collapse to a single tab, so use the original kind for cleanup.
    bool const closedActive = memberTabIds.contains(m_activeTabId);
    bool anyRemoved = false;
    for (int idx = static_cast<int>(memberTabIds.size()) - 1; idx >= 0; --idx) {
        int const tabId = memberTabIds.at(idx);
        if (kind == ClosedTabsStep::Kind::Folder) {
            if (auto const* tab = tabById(tabId); tab && !tab->splitGroupId.isEmpty())
                removeTabFromSplitInternal(tabId);
            if (auto const* tab = tabById(tabId); tab && !tab->stackId.isEmpty())
                removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
        }
        if (teardownAndRemoveClosingTab(tabId)) {
            anyRemoved = true;
            emit tabClosed(tabId);
        }
    }
    pruneCollapsedKeptTabs();

    for (auto& ws : m_workspaces) {
        if (memberSet.contains(ws.lastActiveTabId))
            ws.lastActiveTabId = -1;
    }
    if (kind == ClosedTabsStep::Kind::Split && memberSet.contains(m_hoveredPaneTabId))
        m_hoveredPaneTabId = -1;
    rememberClosedStep(std::move(closedStep));

    if (anyRemoved)
        emit countChanged();
    emit workspacesChanged();

    if (m_tabs.isEmpty()) {
        deactivateActiveTabInternal();
        emit structureChanged();
        enterRestingStartPage(/*quiet=*/false);
        return;
    }

    if (closedActive) {
        showNextAfterLeaving();
    } else {
        if (kind == ClosedTabsStep::Kind::Split)
            emit activeTabStateChanged();
        emit structureChanged();
    }
}

bool TabManager::teardownAndRemoveClosingTab(int tabId)
{
    withdrawAutomation(tabId);
    exitTabHtmlFullscreen(tabId);
    if (findIndexById(tabId) < 0)
        return false;

    // Synchronously thaw BEFORE tearing down WebContent so IPC/exit never stalls on a frozen process.
    notifyBeforeTabWake(tabId);
    endMiniRavelHosting(tabId, QStringLiteral("closed"));
    int removeRow = findIndexById(tabId);
    if (removeRow < 0)
        return false;
    clearReaderModelSilent(m_tabs[removeRow]);
    m_testNavGenOverrides.remove(tabId);
    disconnectTabConnections(m_tabs[removeRow]);
    if (m_tabs[removeRow].webView)
        m_tabs[removeRow].webView->shutdown();

    removeRow = findIndexById(tabId);
    if (removeRow < 0)
        return false;
    beginRemoveRows(QModelIndex(), removeRow, removeRow);
    m_tabs.remove(removeRow, this);
    endRemoveRows();

    for (auto& ws : m_workspaces) {
        if (ws.lastActiveTabId == tabId)
            ws.lastActiveTabId = -1;
    }
    if (m_previousVisitedTabId == tabId)
        m_previousVisitedTabId = -1;
    if (m_hoveredPaneTabId == tabId)
        m_hoveredPaneTabId = -1;

    return true;
}

bool TabManager::closeTabInternal(int tabId, bool quiet, int miniRavelUndo)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;

    cancelPendingTabCloseTimer(tabId);
    m_quitPreflightQueue.removeAll(tabId);
    m_batchTargetTabIds.removeAll(tabId);
    m_quitDrainingTabs.remove(tabId);
    bool const wasCurrentQuitPreflight = (m_quitPhase == QuitPhase::Preflight && m_quitCurrentTabId == tabId);
    if (wasCurrentQuitPreflight) {
        m_quitTimer.stop();
        m_quitCurrentTabId = -1;
        ++m_quitPreflightGeneration;
    }

    bool const wasActive = (m_activeTabId == tabId);
    bool const wasEssential = m_tabs.at(row).isEssential;
    bool const wasDraftTab = m_tabs.at(row).isDraftTab;
    QString const activeSplitBefore = activeSplitGroupId();

    std::optional<ClosedTabRecord> closedRecord = closedRecordForTab(tabId);
    // Only the ten-second Mini Ravel offer needs the exact route. Keep the
    // ordinary history address sanitized, including after this offer expires.
    if (closedRecord && miniRavelUndo) {
        closedRecord->miniRavelUndo = miniRavelUndo;
        closedRecord->miniRavelUndoUrl = QUrl(m_tabs.at(row).url).toString(QUrl::RemoveUserInfo);
    }

    exitTabHtmlFullscreen(tabId);
    int const refreshedRow = findIndexById(tabId);
    if (refreshedRow < 0)
        return false;

    int const awakeSplitPage = nearestAwakeSplitPage(tabId);
    int asleepSplitPage = -1;
    QString const closingSplitId = m_tabs.at(refreshedRow).splitGroupId;
    if (!closingSplitId.isEmpty()) {
        if (auto const* sg = splitGroupById(closingSplitId)) {
            for (int const id : sg->nearest(tabId)) {
                if (auto const* page = tabById(id); asleepSplitPage < 0 && page && !page->isDraftTab)
                    asleepSplitPage = id;
            }
            if (auto const* page = tabById(awakeSplitPage); page && !page->isDraftTab)
                asleepSplitPage = -1;
        }
        removeTabFromSplitInternal(tabId);
    }

    if (auto const* current = tabById(tabId); current && !current->stackId.isEmpty())
        removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
    else if (wasEssential)
        m_essentialSlots.removeAll(essential_tab_slot_key(tabId));

    if (!teardownAndRemoveClosingTab(tabId))
        return false;
    pruneCollapsedKeptTabs();

    if (closedRecord.has_value()) {
        ClosedTabsStep step;
        step.tabs.append(std::move(*closedRecord));
        rememberClosedStep(std::move(step));
    }

    returnTabsFromSplits();

    int const literalPrev = (m_previousVisitedTabId != tabId && tabById(m_previousVisitedTabId) != nullptr)
        ? m_previousVisitedTabId
        : -1;

    emit countChanged();
    emit tabClosed(tabId);
    emit workspacesChanged();

    auto maybeOpenWebsiteDraftOnClose = [&]() -> bool {
        if (quiet || wasDraftTab)
            return false;
        auto const* cfg = effectiveConfig();
        if (configured_new_tab_page(cfg) != QLatin1String("website"))
            return false;
        QString const websiteUrl = RavelConfig::normalizeNewTabUrl(configured_new_tab_url(cfg));
        if (websiteUrl.isEmpty())
            return false;
        m_startPageHandoffTimer.stop();
        m_draftReturnTabId = -1;
        m_quietResting = false;
        if (createDraftWebsiteTab(websiteUrl) >= 0) {
            emit draftStarted();
            return true;
        }
        return false;
    };

    if (m_tabs.isEmpty()) {
        if (wasActive) {
            deactivateActiveTabInternal();
            emit structureChanged();
            if (!maybeOpenWebsiteDraftOnClose())
                enterRestingStartPage(quiet);
            if (wasDraftTab)
                emit draftCancelled();
        } else {
            emit structureChanged();
            if (quiet && m_startPageState == QLatin1String("resting") && !m_quietResting) {
                m_quietResting = true;
                emit startPageStateChanged();
            }
        }
        if (wasCurrentQuitPreflight)
            advanceQuitPreflight();
        else if (m_quitPhase == QuitPhase::Draining && m_quitDrainingTabs.isEmpty())
            finishBatchClose();
        return true;
    }

    if (wasActive) {
        // RAV-67: Use shared awake-MRU rule (split sibling first, immediate-previous awake pinned/Essential,
        // MRU awake ordinary tab, or awake Ctrl+click child; never wake sleeping tabs or collapsed folders).
        // RAV-309: with every other page of the split asleep, the nearest wakes rather than a tab outside it.
        int const nextId = asleepSplitPage >= 0 ? asleepSplitPage : pickNextTabId(
            m_currentWorkspaceId,
            {},
            awakeSplitPage,
            QStringLiteral("main"),
            true,
            literalPrev,
            tabId);
        if (nextId >= 0) {
            activateTab(nextId);
        } else {
            deactivateActiveTabInternal();
            emit structureChanged();
            if (!maybeOpenWebsiteDraftOnClose())
                enterRestingStartPage(quiet);
        }
        if (wasDraftTab)
            emit draftCancelled();
    } else {
        if (!closingSplitId.isEmpty() && closingSplitId == activeSplitBefore)
            emit activeTabStateChanged();
        emit structureChanged();
    }

    if (wasCurrentQuitPreflight)
        advanceQuitPreflight();
    else if (m_quitPhase == QuitPhase::Draining && m_quitDrainingTabs.isEmpty())
        finishBatchClose();

    return true;
}

std::optional<TabManager::ClosedTabRecord> TabManager::closedRecordForTab(int tabId) const
{
    // A Reopen Closed Tab record (Ctrl+Shift+T, RAV-35) for real non-internal web tabs, stripping
    // URL credentials and fragments before storage so secrets never linger in memory.
    int const row = findIndexById(tabId);
    if (row < 0)
        return std::nullopt;
    TabEntry const& closing = m_tabs.at(row);
    QString const trimmedUrl = closing.url.trimmed();
    if (closing.isDraftTab
        || !closing.internalPage.isEmpty()
        || trimmedUrl.isEmpty()
        || isInternalUrl(trimmedUrl)
        || trimmedUrl.startsWith(QStringLiteral("about:"), Qt::CaseInsensitive)
        || trimmedUrl.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive)) {
        return std::nullopt;
    }
    QString const sanitizedUrl = SessionStore::sanitizeSessionUrl(trimmedUrl);
    if (sanitizedUrl.isEmpty())
        return std::nullopt;

    ClosedTabRecord rec;
    rec.url = sanitizedUrl;
    rec.title = closing.title == trimmedUrl ? sanitizedUrl : closing.title;
    rec.faviconSource = closing.faviconSource;
    rec.workspaceId = closing.workspaceId;
    rec.groupId = closing.groupId;
    if (!closing.stackId.isEmpty()) {
        rec.stackId = closing.stackId;
        if (auto const* st = stackById(closing.stackId)) {
            rec.stackName = st->name;
            rec.stackMemberIndex = static_cast<int>(st->memberTabIds.indexOf(tabId));
            for (int memberId : st->memberTabIds) {
                if (memberId != tabId) {
                    rec.stackSiblingTabId = memberId;
                    break;
                }
            }
        }
    }
    // Even the last page, now on its own, can still be named in an earlier closed
    // page's layout. Reopening it must update that layout with the new tab number.
    rec.splitTabId = tabId;
    if (auto const* sg = splitGroupById(closing.splitGroupId)) {
        rec.split = *sg;
        if (splitReturnStands(closing))
            rec.splitReturn = closing.splitReturn;
    }
    rec.isPinned = closing.isPinned;
    rec.isEssential = closing.isEssential;
    // RAV-42 §1.2 & RAV-67 & RAV-146: Closed agent tabs can be reopened too. One that ran with
    // separate logins is marked, so it is never listed and only reopens in a Space with those logins.
    rec.sandboxed = isTabSandboxedSession(closing);
    rec.sessionJar = sessionJarForWorkspace(closing.workspaceId);
    rec.index = row;
    rec.closedAtMs = QDateTime::currentMSecsSinceEpoch();
    rec.miniRavelLink = closing.miniRavelLink;
    rec.wasLoaded = closing.isLoaded;
    return rec;
}

TabManager::ClosedTabsStep TabManager::closedStepForTabs(
    ClosedTabsStep::Kind kind,
    QVector<int> const& tabIds,
    int preferredShownTabId) const
{
    ClosedTabsStep step;
    step.kind = kind;
    int const shownTabId = (!tabIds.contains(m_activeTabId) && tabIds.contains(preferredShownTabId))
        ? preferredShownTabId
        : frontTabAmong(tabIds);
    QVector<int> kept;
    for (int const tabId : tabIds) {
        auto rec = closedRecordForTab(tabId);
        if (!rec)
            continue;
        if (tabId == shownTabId)
            step.shownIndex = static_cast<int>(step.tabs.size());
        step.tabs.append(std::move(*rec));
        kept.append(tabId);
    }
    if (kind == ClosedTabsStep::Kind::Split && !kept.isEmpty()) {
        auto const* first = tabById(kept.first());
        if (auto const* sg = first ? splitGroupById(first->splitGroupId) : nullptr)
            step.layout = sg->renamed([&](int id) { return static_cast<int>(kept.indexOf(id)); });
    }
    // The rest were Ravel's own pages or empty: what is left is one ordinary closed tab.
    if (step.tabs.size() == 1) {
        step.kind = ClosedTabsStep::Kind::Tab;
        step.shownIndex = 0;
    }
    return step;
}

// The tab on screen, else the one visited last.
int TabManager::frontTabAmong(QVector<int> const& tabIds) const
{
    if (tabIds.contains(m_activeTabId))
        return m_activeTabId;
    int front = -1;
    qint64 newest = -1;
    for (int const tabId : tabIds) {
        if (auto const* tab = tabById(tabId); tab && tab->lastVisitedMs > newest) {
            newest = tab->lastVisitedMs;
            front = tabId;
        }
    }
    return front;
}

// Taken while the folder, its tabs and their splits and stacks are all still there. Empty when no tab in
// the folder is one that can be reopened.
TabManager::ClosedTabsStep TabManager::closedStepForFolder(QString const& groupId) const
{
    ClosedTabsStep step;
    step.kind = ClosedTabsStep::Kind::Folder;
    QSet<QString> closing;
    for (int i = 0; i < m_groups.size(); ++i) {
        TabGroupEntry const& group = m_groups.at(i);
        if (group.id != groupId && group.parentGroupId != groupId)
            continue;
        closing.insert(group.id);
        step.folders.insert(group.id == groupId ? 0 : step.folders.size(), RemovedFolder { group, i });
    }

    QVector<int> tabIds;
    int leftOut = 0;
    for (auto const& tab : m_tabs) {
        if (!closing.contains(tab.groupId))
            continue;
        auto rec = closedRecordForTab(tab.id);
        if (!rec) {
            ++leftOut;
            continue;
        }
        // Tabs that don't come back (an empty one, a Settings page) leave no gap.
        rec->index -= leftOut;
        tabIds.append(tab.id);
        step.tabs.append(std::move(*rec));
    }
    if (step.tabs.isEmpty())
        return step;
    step.shownIndex = std::max(0, static_cast<int>(tabIds.indexOf(frontTabAmong(tabIds))));

    auto placesOf = [&](QVector<int> const& ids) {
        QVector<int> places;
        for (int const id : ids) {
            if (int const place = static_cast<int>(tabIds.indexOf(id)); place >= 0)
                places.append(place);
        }
        return places;
    };
    for (auto& removed : step.folders)
        removed.folder.collapsedKeptTabIds = placesOf(removed.folder.collapsedKeptTabIds);
    for (auto const& sg : m_splitGroups) {
        SplitLayout const split = sg.renamed([&](int id) { return static_cast<int>(tabIds.indexOf(id)); });
        if (split.count() >= 2)
            step.splits.append(split);
    }
    for (auto const& st : m_stacks) {
        ClosedTabsStep::Inside stack;
        stack.tabs = placesOf(st.memberTabIds);
        if (stack.tabs.size() < 2)
            continue;
        stack.stackId = st.id;
        stack.stackName = st.name;
        stack.stackShown = static_cast<int>(tabIds.indexOf(st.mruTabId));
        step.stacks.append(std::move(stack));
    }
    return step;
}

void TabManager::forgetClosedSteps(std::function<bool(ClosedTabRecord const&)> const& matches)
{
    // A grouped step can contain several sites. Never bring a forgotten site back with a sibling.
    if (m_closedTabs.removeIf([&](ClosedTabsStep const& step) {
            return std::any_of(step.tabs.cbegin(), step.tabs.cend(), matches);
        }) == 0)
        return;
    ++m_closedTabsRevision;
    emit closedTabsChanged();
}

void TabManager::rememberClosedStep(ClosedTabsStep step)
{
    if (step.tabs.isEmpty())
        return;
    m_closedTabs.append(std::move(step));
    while (m_closedTabs.size() > kMaxClosedTabs)
        m_closedTabs.removeFirst();
    ++m_closedTabsRevision;
    emit closedTabsChanged();
}

int TabManager::reopenLastClosedTab()
{
    if (m_closedTabs.isEmpty())
        return -1;

    // Scope Ctrl+Shift+T strictly to the active Space (plus non-sandboxed global Essentials
    // and tabs orphaned by a deleted Space) so reopening in Space A never yanks the user into Space B (RAV-35).
    bool const activeSandboxed = isWorkspaceSandboxed(m_currentWorkspaceId);
    int matchIdx = -1;
    for (int i = static_cast<int>(m_closedTabs.size()) - 1; i >= 0; --i) {
        ClosedTabRecord const& candidate = m_closedTabs.at(i).first();
        if (candidate.sessionJar != sessionJarForWorkspace(m_currentWorkspaceId))
            continue;
        bool const sameSpace = (candidate.workspaceId == m_currentWorkspaceId);
        if ((sameSpace && (!candidate.sandboxed || activeSandboxed))
            || (!activeSandboxed && !candidate.sandboxed
                && (candidate.isEssential || workspaceById(candidate.workspaceId) == nullptr))) {
            matchIdx = i;
            break;
        }
    }
    if (matchIdx < 0)
        return -1;
    return reopenClosedStepAtIndex(matchIdx);
}

int TabManager::reopenClosedTabAt(int closedIndex)
{
    if (closedIndex < 0 || closedIndex >= m_closedTabs.size())
        return -1;
    return reopenClosedStepAtIndex(closedIndex);
}

int TabManager::reopenClosedStepAtIndex(int closedIdx)
{
    if (closedIdx < 0 || closedIdx >= m_closedTabs.size())
        return -1;

    bool const fromStartPage = (m_activeTabId < 0
        && (m_startPageState == QLatin1String("resting") || m_startPageState == QLatin1String("draft")));

    // Validate the whole batch before taking it or creating any folders or tabs.
    for (auto const& rec : m_closedTabs.at(closedIdx).tabs) {
        auto const target = workspaceById(rec.workspaceId) ? rec.workspaceId : m_currentWorkspaceId;
        if (rec.sessionJar != sessionJarForWorkspace(target) || rec.sessionJar != sessionJarForWorkspace(m_currentWorkspaceId))
            return -1;
    }
    ClosedTabsStep const step = m_closedTabs.takeAt(closedIdx);
    ++m_closedTabsRevision;
    emit closedTabsChanged();

    int const reopenedId = (step.kind == ClosedTabsStep::Kind::Tab) ? reopenClosedTab(step.first())
        : (step.kind == ClosedTabsStep::Kind::Folder)               ? reopenClosedFolder(step)
                                                                    : reopenClosedTogether(step);
    if (reopenedId >= 0 && fromStartPage) {
        m_startPageState = QStringLiteral("handoff");
        m_startPageHandoffTimer.start();
        emit startPageStateChanged();
    }
    return reopenedId;
}

// An untouched new tab gives way before tabs come back, so it can't shift where they go. Returns by how
// much their old places moved up.
int TabManager::clearDraftsBeforeReopening(ClosedTabsStep const& step)
{
    int firstIndex = step.first().index;
    for (auto const& rec : step.tabs)
        firstIndex = std::min(firstIndex, rec.index);
    int adjustedFirstIndex = firstIndex;
    removeUntouchedDraftTabs(&adjustedFirstIndex);
    return firstIndex - adjustedFirstIndex;
}

// `stack` says what the stack is like; its id is the one it had.
void TabManager::attachReopenedStack(QVector<int> const& ids, TabStackEntry stack, int essentialSlot)
{
    if (ids.size() < 2 || std::any_of(ids.begin(), ids.end(), [this](int id) { return !tabById(id); }))
        return;
    // Its old name tag, so a tab closed out of this stack earlier still finds its way back into it.
    if (stack.id.isEmpty() || stackById(stack.id))
        stack.id = QStringLiteral("stack-%1").arg(m_nextStackId++);
    if (stack.name.isEmpty())
        stack.name = TabStackEntry().name;
    if (stack.isEssential)
        stack.workspaceId.clear();
    stack.memberTabIds = ids;
    m_stacks.append(stack);
    if (stack.isEssential) {
        for (int const id : ids)
            m_essentialSlots.removeAll(essential_tab_slot_key(id));
        int const slot = (essentialSlot >= 0 && essentialSlot <= m_essentialSlots.size())
            ? essentialSlot
            : static_cast<int>(m_essentialSlots.size());
        m_essentialSlots.insert(slot, essential_stack_slot_key(stack.id));
    }
    for (int const id : ids) {
        if (int const row = findIndexById(id); row >= 0)
            m_tabs[row].stackId = stack.id;
    }
    for (int const id : ids) {
        if (int const row = findIndexById(id); row >= 0)
            emitRowDataChanged(row, { StackIdRole });
    }
}

void TabManager::attachReopenedSplit(SplitLayout const& layout)
{
    if (layout.paneTabIds.isEmpty()
        || std::any_of(layout.paneTabIds.begin(), layout.paneTabIds.end(), [this](int id) { return !tabById(id); }))
        return;
    auto const* pane = tabById(layout.paneTabIds.first());
    if (!pane)
        return;
    SplitGroupEntry sg;
    static_cast<SplitLayout&>(sg) = layout;
    sg.id = QStringLiteral("split-%1").arg(m_nextSplitGroupId++);
    sg.workspaceId = pane->workspaceId;
    sg.isPinned = pane->isPinned;
    sg.groupId = pane->groupId;
    m_splitGroups.append(sg);
    for (int const id : layout.paneTabIds) {
        if (int const row = findIndexById(id); row >= 0)
            m_tabs[row].splitGroupId = sg.id;
    }
    for (int const id : layout.paneTabIds) {
        if (int const row = findIndexById(id); row >= 0)
            emitRowDataChanged(row, { SplitGroupIdRole });
    }
}

// RAV-309: a page closed out of a split goes back to its place, with the sizes as they were, while the rest
// of the split still stands as it left it. Otherwise it is a tab of its own.
void TabManager::rejoinReopenedSplit(ClosedTabRecord const& rec, int tabId)
{
    auto const renamed = [&](SplitLayout const& split) {
        return split.renamed([&](int id) { return id == rec.splitTabId ? tabId : id; });
    };
    // Pages closed before it out of the same split know it by its old number.
    for (auto& step : m_closedTabs) {
        for (auto& earlier : step.tabs) {
            if (earlier.split.contains(rec.splitTabId))
                earlier.split = renamed(earlier.split);
        }
    }

    if (rec.split.paneTabIds.isEmpty())
        return;
    SplitLayout const rest = rec.split.without(rec.splitTabId);
    auto const* page = rest.paneTabIds.isEmpty() ? nullptr : tabById(rest.paneTabIds.first());
    auto const* reopened = tabById(tabId);
    if (!page || !reopened || !page->stackId.isEmpty() || page->workspaceId != reopened->workspaceId)
        return;
    auto const* sg = splitGroupById(page->splitGroupId);
    bool const stands = sg ? (sg->paneTabIds == rest.paneTabIds && sg->sameShape(rest)) : rest.count() == 1;
    if (!stands)
        return;
    auto const asItWas = [&](SplitLayout const&) { return std::optional(renamed(rec.split)); };
    // The one page left went back to its place in Pinned: it is that one that joins, as it did before.
    if (!sg && page->isPinned && !reopened->isPinned) {
        joinSplit(tabId, page->id, asItWas, false);
        activateTab(tabId);
        return;
    }
    joinSplit(page->id, tabId, asItWas, true);
}

int TabManager::reopenClosedFolder(ClosedTabsStep const& step)
{
    QString targetWorkspace = workspaceById(step.first().workspaceId) ? step.first().workspaceId : m_currentWorkspaceId;
    if (targetWorkspace.isEmpty())
        targetWorkspace = QStringLiteral("default");

    // Back inside the folder it was in, which decides between Pinned and Today. If that one is gone or in
    // another Space now, it stands on its own.
    TabGroupEntry const& closed = step.folders.first().folder;
    QString parentId;
    bool pinned = closed.isPinned;
    if (auto const* parent = groupById(closed.parentGroupId);
        parent && parent->workspaceId == targetWorkspace && parent->parentGroupId.isEmpty()) {
        parentId = parent->id;
        pinned = parent->isPinned;
    }

    int const indexShift = clearDraftsBeforeReopening(step);

    // The folders keep their old name tags, so tabs closed or archived out of them earlier still find them.
    QHash<QString, QString> folderIds;
    for (auto const& removed : step.folders) {
        folderIds.insert(removed.folder.id,
            groupById(removed.folder.id) ? QStringLiteral("group-%1").arg(m_nextGroupId++) : removed.folder.id);
    }
    QVector<RemovedFolder> folders = step.folders;
    std::sort(folders.begin(), folders.end(), [](RemovedFolder const& a, RemovedFolder const& b) { return a.index < b.index; });
    for (auto const& removed : folders) {
        TabGroupEntry folder = removed.folder;
        folder.id = folderIds.value(removed.folder.id);
        folder.parentGroupId = (removed.folder.id == closed.id) ? parentId : folderIds.value(closed.id);
        folder.workspaceId = targetWorkspace;
        folder.isPinned = pinned;
        folder.collapsedKeptTabIds.clear();
        m_groups.insert(std::clamp(removed.index, 0, static_cast<int>(m_groups.size())), folder);
    }

    // From the top down, as in reopenClosedTogether. All asleep, like the tabs of a restored session: only
    // the one shown in the end loads (and the panes beside it).
    QVector<int> ids;
    for (auto const& rec : step.tabs) {
        int const index = rec.index - indexShift;
        CreateTabOptions opts;
        opts.automationUserOnly = true;
        opts.url = rec.url;
        opts.activate = false;
        opts.insertIndex = (index >= 0 && index <= m_tabs.size()) ? index : -1;
        opts.skipStartPage = true;
        opts.isPinned = pinned;
        opts.groupId = folderIds.value(rec.groupId);
        opts.workspaceId = targetWorkspace;
        opts.titleOverride = rec.title;
        opts.faviconOverride = rec.faviconSource;
        opts.startUnloaded = true;
        ids.append(createTabInternal(opts));
        // Nobody unloaded it on purpose, so it wakes together with the rest of its split.
        if (int const row = findIndexById(ids.last()); row >= 0)
            m_tabs[row].explicitlyUnloaded = false;
    }
    auto idsAt = [&](QVector<int> const& places) {
        QVector<int> out;
        for (int const place : places)
            if (place >= 0 && place < ids.size())
                out.append(ids.at(place));
        return out;
    };

    // Only pinned tabs stack.
    for (auto const& stack : step.stacks) {
        if (!pinned)
            break;
        TabStackEntry entry;
        entry.id = stack.stackId;
        entry.name = stack.stackName;
        entry.workspaceId = targetWorkspace;
        if (stack.tabs.isEmpty())
            continue;
        entry.mruTabId = ids.value(stack.stackShown >= 0 ? stack.stackShown : stack.tabs.first(), -1);
        if (entry.mruTabId < 0)
            continue;
        attachReopenedStack(idsAt(stack.tabs), entry, -1);
    }
    for (auto const& split : step.splits)
        attachReopenedSplit(split.renamed([&](int place) { return ids.value(place, -1); }));
    for (auto const& removed : step.folders) {
        if (auto* folder = mutableGroupById(folderIds.value(removed.folder.id)))
            folder->collapsedKeptTabIds = idsAt(removed.folder.collapsedKeptTabIds);
    }

    // Not back into a Pinned section that is folded away, where nobody would see it.
    if (pinned && m_pinnedCollapsed && targetWorkspace == m_currentWorkspaceId) {
        m_pinnedCollapsed = false;
        emit pinnedCollapsedChanged();
    }

    int const shownId = ids.value(step.shownIndex, -1);
    if (!tabById(shownId))
        return -1;
    activateTab(shownId);
    emit activeTabStateChanged();
    emit workspacesChanged();
    emit structureChanged();
    scheduleSessionSave();
    return shownId;
}

int TabManager::reopenClosedTogether(ClosedTabsStep const& step)
{
    ClosedTabRecord const& first = step.first();
    bool const isStack = (step.kind == ClosedTabsStep::Kind::Stack);

    QString targetWorkspace = workspaceById(first.workspaceId) ? first.workspaceId : m_currentWorkspaceId;
    if (targetWorkspace.isEmpty())
        targetWorkspace = QStringLiteral("default");

    // As for a single tab, the folder decides between Pinned and Today (RAV-56 bug 9). A stack is always
    // pinned, so it stays out of a folder that has moved to Today.
    bool pinned = first.isPinned && !first.isEssential;
    QString targetGroup;
    if (auto const* grp = (first.isEssential || first.groupId.isEmpty()) ? nullptr : groupById(first.groupId);
        grp && grp->workspaceId == targetWorkspace && (!isStack || grp->isPinned)) {
        targetGroup = grp->id;
        pinned = grp->isPinned;
    }

    int const indexShift = clearDraftsBeforeReopening(step);

    // Put them back from the top down: each one's old place is right once those above it are back.
    QVector<int> order(step.tabs.size());
    for (int i = 0; i < order.size(); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](int a, int b) { return step.tabs.at(a).index < step.tabs.at(b).index; });

    int const shownIndex = std::clamp(step.shownIndex, 0, static_cast<int>(step.tabs.size()) - 1);
    QVector<int> ids(step.tabs.size(), -1);
    for (int const i : order) {
        ClosedTabRecord const& rec = step.tabs.at(i);
        int const index = rec.index - indexShift;
        CreateTabOptions opts;
        opts.automationUserOnly = true;
        opts.url = rec.url;
        opts.activate = false;
        opts.insertIndex = (index >= 0 && index <= m_tabs.size()) ? index : -1;
        opts.skipStartPage = true;
        opts.isPinned = pinned;
        opts.isEssential = rec.isEssential;
        opts.groupId = targetGroup;
        opts.workspaceId = targetWorkspace;
        opts.titleOverride = rec.title;
        opts.faviconOverride = rec.faviconSource;
        // Every pane of a split is on screen. In a stack only one tab is: the others load when picked.
        opts.startUnloaded = isStack && i != shownIndex;
        ids[i] = createTabInternal(opts);
    }
    int const shownId = ids.at(shownIndex);

    if (isStack) {
        TabStackEntry stack;
        stack.id = first.stackId;
        stack.name = first.stackName;
        stack.isEssential = first.isEssential;
        stack.workspaceId = targetWorkspace;
        stack.mruTabId = shownId;
        attachReopenedStack(ids, stack, step.essentialSlot);
    } else {
        attachReopenedSplit(step.layout.renamed([&](int place) { return ids.value(place, -1); }));
        for (int i = 0; i < ids.size(); ++i)
            if (int const row = findIndexById(ids.at(i)); row >= 0)
                m_tabs[row].splitReturn = step.tabs.at(i).splitReturn;
    }

    activateTab(shownId);
    emit activeTabStateChanged();
    emit workspacesChanged();
    emit structureChanged();
    scheduleSessionSave();
    return shownId;
}

int TabManager::reopenClosedTab(ClosedTabRecord const& rec)
{
    QString targetWorkspace = workspaceById(rec.workspaceId) ? rec.workspaceId : m_currentWorkspaceId;
    if (rec.sessionJar != sessionJarForWorkspace(targetWorkspace))
        return -1;
    if (targetWorkspace.isEmpty())
        targetWorkspace = QStringLiteral("default");

    QString targetGroup;
    if (!rec.groupId.isEmpty()) {
        if (auto const* grp = groupById(rec.groupId); grp && grp->workspaceId == targetWorkspace)
            targetGroup = rec.groupId;
    }

    CreateTabOptions opts;
    opts.automationUserOnly = true;
    opts.url = rec.url;
    opts.activate = true;
    opts.insertIndex = (rec.index >= 0 && rec.index <= m_tabs.size()) ? rec.index : -1;
    opts.skipStartPage = true;
    opts.isPinned = rec.isPinned && !rec.isEssential;
    // The folder may have moved between Pinned and Today since the tab closed: the tab takes
    // the folder's kind, never its own stale flag (RAV-56 bug 9).
    if (!rec.isEssential && !targetGroup.isEmpty()) {
        if (auto const* grp = groupById(targetGroup))
            opts.isPinned = grp->isPinned;
    }
    opts.isEssential = rec.isEssential;
    opts.groupId = rec.isEssential ? QString() : targetGroup;
    opts.workspaceId = targetWorkspace;
    opts.titleOverride = rec.title;
    opts.faviconOverride = rec.faviconSource;
    int const reopenedId = createTabInternal(opts);
    if (reopenedId < 0)
        return reopenedId;
    if (rec.splitTabId >= 0) {
        rejoinReopenedSplit(rec, reopenedId);
        if (int const row = findIndexById(reopenedId); row >= 0 && rec.splitReturn) {
            m_tabs[row].splitReturn = rec.splitReturn;
            emit structureChanged();
        }
    }
    if (rec.stackId.isEmpty())
        return reopenedId;

    // Re-attach back into its original Essential or Pinned Stack when still alive
    // (or recreate the 2-tab stack with its surviving sibling if closing dissolved it, RAV-35).
    if (auto* existingStack = mutableStackById(rec.stackId)) {
        bool const compatible = (existingStack->isEssential == rec.isEssential)
            && (existingStack->isEssential || (existingStack->workspaceId == targetWorkspace && opts.isPinned))
            && existingStack->memberTabIds.size() < kMaxStackMembers;
        if (compatible) {
            if (rec.isEssential)
                m_essentialSlots.removeAll(essential_tab_slot_key(reopenedId));
            int const insertPos = (rec.stackMemberIndex >= 0 && rec.stackMemberIndex <= existingStack->memberTabIds.size())
                ? rec.stackMemberIndex
                : static_cast<int>(existingStack->memberTabIds.size());
            if (!existingStack->memberTabIds.contains(reopenedId))
                existingStack->memberTabIds.insert(insertPos, reopenedId);
            existingStack->mruTabId = reopenedId;
            if (int const newRow = findIndexById(reopenedId); newRow >= 0) {
                m_tabs[newRow].stackId = existingStack->id;
                if (!rec.isEssential) {
                    for (int siblingId : existingStack->memberTabIds) {
                        if (siblingId == reopenedId)
                            continue;
                        if (auto const* sib = tabById(siblingId)) {
                            m_tabs[newRow].groupId = sib->groupId;
                            break;
                        }
                    }
                }
                emitRowDataChanged(newRow, { StackIdRole, GroupIdRole });
            }
            emit structureChanged();
            scheduleSessionSave();
        }
    } else if (rec.stackSiblingTabId >= 0) {
        if (auto const* sib = tabById(rec.stackSiblingTabId);
            sib != nullptr
            && sib->isEssential == rec.isEssential
            && sib->isPinned == opts.isPinned
            && (rec.isEssential || sib->workspaceId == targetWorkspace)) {
            QString const recreatedId = stackTabs(rec.stackSiblingTabId, reopenedId);
            if (!recreatedId.isEmpty()) {
                if (auto* st = mutableStackById(recreatedId)) {
                    if (!rec.stackName.isEmpty())
                        st->name = rec.stackName;
                    if (rec.stackMemberIndex == 0 && st->memberTabIds.size() >= 2 && st->memberTabIds.last() == reopenedId) {
                        st->memberTabIds.removeAll(reopenedId);
                        st->memberTabIds.prepend(reopenedId);
                    }
                    st->mruTabId = reopenedId;
                }
                emit structureChanged();
                scheduleSessionSave();
            }
        }
    }
    return reopenedId;
}

QString TabManager::formatClosedRelativeTime(qint64 closedAtMs, qint64 nowMs)
{
    if (closedAtMs <= 0)
        return QStringLiteral("Just now");
    qint64 const now = (nowMs > 0) ? nowMs : QDateTime::currentMSecsSinceEpoch();
    qint64 const deltaSec = std::max<qint64>(0, (now - closedAtMs) / 1000LL);
    if (deltaSec < 60)
        return QStringLiteral("Just now");
    qint64 const mins = deltaSec / 60;
    if (mins < 60)
        return QStringLiteral("%1m ago").arg(mins);
    qint64 const hours = mins / 60;
    if (hours < 24)
        return QStringLiteral("%1h ago").arg(hours);
    qint64 const days = hours / 24;
    return QStringLiteral("%1d ago").arg(days);
}

QVariantList TabManager::closedTabsForWorkspace(QString const& workspaceId, int limit) const
{
    QString const wsId = workspaceId.isEmpty() ? m_currentWorkspaceId : workspaceId;
    if (isWorkspaceSandboxed(wsId))
        return {};
    auto const requestedJar = sessionJarForWorkspace(wsId);
    int const maxRows = std::max(0, limit);
    if (maxRows == 0 || m_closedTabs.isEmpty())
        return {};
    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    QVariantList out;
    out.reserve(std::min<int>(maxRows, static_cast<int>(m_closedTabs.size())));
    for (int i = static_cast<int>(m_closedTabs.size()) - 1; i >= 0 && out.size() < maxRows; --i) {
        ClosedTabsStep const& step = m_closedTabs.at(i);
        ClosedTabRecord const& rec = step.first();
        if (rec.sessionJar != requestedJar || rec.sandboxed)
            continue;
        if (rec.workspaceId != wsId && !(rec.isEssential || workspaceById(rec.workspaceId) == nullptr))
            continue;
        QVariantMap row;
        row.insert(QStringLiteral("index"), i);
        row.insert(QStringLiteral("url"), rec.url);
        QString const host = displayHostForUrl(rec.url);
        row.insert(QStringLiteral("host"), host);
        // One line for a split, stack or folder too: every name in it or its own, and what it was: "detail"
        // says it in words, "kind" lets the row show an icon instead of them (RAV-314).
        QStringList names;
        for (auto const& closed : step.tabs) {
            QString const closedHost = displayHostForUrl(closed.url);
            names.append(closed.title.isEmpty() ? (closedHost.isEmpty() ? closed.url : closedHost) : closed.title);
        }
        QString title = names.join(QStringLiteral(" + "));
        QString detail = host;
        QString kind = QStringLiteral("page");
        if (step.kind == ClosedTabsStep::Kind::Split) {
            kind = QStringLiteral("split");
            detail = QStringLiteral("Split of %1 tabs").arg(step.tabs.size());
        } else if (step.kind == ClosedTabsStep::Kind::Stack) {
            kind = QStringLiteral("stack");
            detail = QStringLiteral("Stack of %1 tabs").arg(step.tabs.size());
            if (!rec.stackName.isEmpty() && rec.stackName != QStringLiteral("Stack"))
                title = rec.stackName;
        } else if (step.kind == ClosedTabsStep::Kind::Folder) {
            kind = QStringLiteral("folder");
            title = step.folders.first().folder.name;
            detail = step.tabs.size() == 1 ? QStringLiteral("Folder of 1 tab")
                                           : QStringLiteral("Folder of %1 tabs").arg(step.tabs.size());
        }
        bool const isFolder = (step.kind == ClosedTabsStep::Kind::Folder);
        row.insert(QStringLiteral("title"), title);
        row.insert(QStringLiteral("detail"), detail);
        row.insert(QStringLiteral("kind"), kind);
        row.insert(QStringLiteral("tabCount"), static_cast<int>(step.tabs.size()));
        // A folder shows the folder icon, not the icon of whichever site comes first in it.
        row.insert(QStringLiteral("icon"), isFolder ? QStringLiteral("folder") : QStringLiteral("globe"));
        row.insert(QStringLiteral("faviconSource"), isFolder ? QString() : rec.faviconSource);
        row.insert(QStringLiteral("closedAtMs"), rec.closedAtMs);
        row.insert(QStringLiteral("relativeTime"), formatClosedRelativeTime(rec.closedAtMs, nowMs));
        out.append(row);
    }
    return out;
}

void TabManager::clearClosedTabsForTesting()
{
    if (m_closedTabs.isEmpty())
        return;
    m_closedTabs.clear();
    ++m_closedTabsRevision;
    emit closedTabsChanged();
}


} // namespace Ravel
