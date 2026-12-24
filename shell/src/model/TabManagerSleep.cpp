#include "model/TabManager.h"
#include "model/TabManagerInternal.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "lifecycle/DiscardBlockers.h"
#include "lifecycle/DiscardBridge.h"
#include "model/DownloadGuard.h"

#include <QDateTime>
#include <QSet>
#include <QTimer>

#include <algorithm>

namespace Ravel {

using namespace TabManagerInternal;

void TabManager::setTabLoaded(int tabId, bool loaded)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].isLoaded == loaded)
        return;
    if (!loaded && !m_tabs[row].internalPage.isEmpty())
        return;
    if (!loaded && m_tabs[row].readerState != QStringLiteral("off"))
        exitReaderMode(tabId, QStringLiteral("unloaded"));
    notifyBeforeTabWake(tabId);
    m_tabs[row].isLoaded = loaded;
    if (loaded)
        m_tabs[row].explicitlyUnloaded = false;
    LifecycleState const nextState = loaded
        ? (m_tabs[row].isActive ? LifecycleState::Active : LifecycleState::Awake)
        : LifecycleState::Discarded;
    m_tabs[row].lifecycleState = nextState;
    if (m_tabs[row].webView) {
        if (loaded) {
            bool const wantPrivate = isTabSandboxedSession(m_tabs[row]);
            if (m_tabs[row].webView->privateSession() != wantPrivate)
                m_tabs[row].webView->setPrivateSession(wantPrivate);
        }
        m_tabs[row].webView->setDeferredLoad(!loaded);
    }
    emitRowDataChanged(row, { IsLoadedRole, LifecycleStateRole });
    emit tabLifecycleStateChanged(tabId, lifecycleStateToString(nextState));
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

bool TabManager::isTabUnloaded(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? !tab->isLoaded : false;
}


QString TabManager::tabLifecycleState(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? lifecycleStateToString(tab->lifecycleState) : QStringLiteral("awake");
}

void TabManager::setTabLifecycleState(int tabId, LifecycleState state)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].lifecycleState == state)
        return;
    m_tabs[row].lifecycleState = state;
    emitRowDataChanged(row, { LifecycleStateRole });
    emit tabLifecycleStateChanged(tabId, lifecycleStateToString(state));
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

bool TabManager::setTabSleepLevel(int tabId, QString const& level, QString const& unloadAfter)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;
    QString nextLevel;
    QString nextUnload;
    if (!normalizeSleepPair(level, unloadAfter, nextLevel, nextUnload))
        return false;
    TabEntry& tab = m_tabs[row];
    if (tab.sleepLevel == nextLevel && tab.sleepUnloadAfter == nextUnload)
        return true;
    tab.sleepLevel = nextLevel;
    tab.sleepUnloadAfter = nextUnload;
    emit sleepLevelsChanged();
    emit structureChanged();
    return true;
}

QString TabManager::tabSleepLevel(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->sleepLevel : QString();
}

QString TabManager::tabSleepUnloadAfter(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->sleepUnloadAfter : QString();
}

bool TabManager::setGroupSleepLevel(QString const& groupId, QString const& level, QString const& unloadAfter)
{
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;
    QString nextLevel;
    QString nextUnload;
    if (!normalizeSleepPair(level, unloadAfter, nextLevel, nextUnload))
        return false;
    if (grp->sleepLevel == nextLevel && grp->sleepUnloadAfter == nextUnload)
        return true;
    grp->sleepLevel = nextLevel;
    grp->sleepUnloadAfter = nextUnload;
    emit sleepLevelsChanged();
    emit structureChanged();
    return true;
}

QString TabManager::groupSleepLevel(QString const& groupId) const
{
    auto const* grp = groupById(groupId);
    return grp ? grp->sleepLevel : QString();
}

SleepFacts TabManager::sleepFactsForTab(int tabId) const
{
    SleepFacts facts;
    auto const* tab = tabById(tabId);
    if (!tab)
        return facts;
    if (tab->isEssential)
        facts.kind = TabKind::Essential;
    else if (tab->isPinned || !tab->groupId.isEmpty())
        facts.kind = TabKind::Pinned; // folder tabs count as pinned (design §4.3)
    else
        facts.kind = TabKind::Today;
    facts.tab = SleepPolicy::settingFromStrings(tab->sleepLevel, tab->sleepUnloadAfter);

    // Nearest folder first, then its parents (nested folders). Bounded against cycles.
    QString groupId = tab->groupId;
    QSet<QString> seen;
    while (!groupId.isEmpty() && !seen.contains(groupId) && seen.size() < 32) {
        seen.insert(groupId);
        auto const* grp = groupById(groupId);
        if (!grp)
            break;
        facts.folderChain.append(SleepPolicy::settingFromStrings(grp->sleepLevel, grp->sleepUnloadAfter));
        facts.folderNames.append(grp->name);
        groupId = grp->parentGroupId;
    }
    return facts;
}

void TabManager::setBeforeTabWakeCallback(std::function<void(int tabId)> callback)
{
    m_beforeTabWakeCallback = std::move(callback);
}

void TabManager::notifyBeforeTabWake(int tabId)
{
    if (m_beforeTabWakeCallback && tabId >= 0)
        m_beforeTabWakeCallback(tabId);
}

bool TabManager::isTabInActiveSplit(int tabId) const
{
    QString const activeSplit = activeSplitGroupId();
    if (activeSplit.isEmpty())
        return false;
    auto const* tab = tabById(tabId);
    return tab && tab->splitGroupId == activeSplit;
}

bool TabManager::isTabEssential(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && tab->isEssential;
}

bool TabManager::isTabStacked(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && !tab->stackId.isEmpty();
}

bool TabManager::discardTabWithSnapshot(int tabId, DiscardSnapshot snapshot)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].isLoaded || !m_tabs[row].internalPage.isEmpty())
        return false;
    if (m_activeTabId == tabId || isTabInActiveSplit(tabId))
        return false;

    if (m_tabs[row].readerState != QStringLiteral("off"))
        exitReaderMode(tabId, QStringLiteral("unloaded"));

    notifyBeforeTabWake(tabId);

    int const resolvedRow = findIndexById(tabId);
    if (resolvedRow < 0 || !m_tabs[resolvedRow].isLoaded)
        return false;

    TabEntry& target = m_tabs[resolvedRow];
    if (!target.url.isEmpty())
        target.initialUrl = target.url;
    target.isLoaded = false;
    target.explicitlyUnloaded = false;
    target.lifecycleState = LifecycleState::Discarded;
    if (snapshot.valid || snapshot.kept) {
        // Smart resume: with upstream's kept history the next page view restores it (its URL gets
        // the site's time parameter); without, the tab reloads its URL with that parameter.
        if (snapshot.url.isEmpty())
            snapshot.url = target.url;
        QString const resumeUrl = snapshot.resumeUrl();
        if (!keptStateHasHistory(snapshot.kept.get()) && !resumeUrl.isEmpty())
            target.initialUrl = resumeUrl;
        if (target.webView)
            target.webView->setPendingDiscardRestore(snapshot.kept, target.url, resumeUrl);
        target.discardSnapshot = std::move(snapshot);
    } else {
        target.discardSnapshot.reset();
        if (target.webView)
            target.webView->setPendingDiscardRestore(nullptr, {}, {});
    }
    target.isLoading = false;
    target.loadProgress = 0.0;
    target.isAudible = false;
    target.isInPip = false;
    target.hoveredUrl.clear();

    if (target.webView)
        target.webView->setDeferredLoad(true);

    emitRowDataChanged(resolvedRow, {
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
    emit tabUnloaded(tabId);
    emit structureChanged();
    return true;
}

bool TabManager::canUnloadTab(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && canUnloadEntry(*tab);
}

bool TabManager::unloadTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !canUnloadEntry(m_tabs[row]))
        return false;

    // Out of sight, its window waits with the page asleep and loads it again when it is back in sight.
    if (!m_tabs[row].miniRavelLink && m_tabs[row].miniRavelInSight)
        settleMiniRavelTab(tabId);
    cancelPendingTabCloseTimer(tabId);
    notifyBeforeTabWake(tabId);
    exitTabHtmlFullscreen(tabId);
    if (auto const* pre = tabById(tabId); pre && pre->readerState != QStringLiteral("off"))
        exitReaderMode(tabId, QStringLiteral("unloaded"));

    int const resolvedRow = findIndexById(tabId);
    if (resolvedRow < 0 || !m_tabs[resolvedRow].isLoaded)
        return false;

    TabEntry& target = m_tabs[resolvedRow];
    bool const wasActive = (m_activeTabId == tabId);
    QString const targetWorkspaceId = target.workspaceId;
    QString const targetSplitGroupId = target.splitGroupId;

    if (!target.url.isEmpty())
        target.initialUrl = target.url;
    target.isLoaded = false;
    target.explicitlyUnloaded = true;
    target.lifecycleState = LifecycleState::Discarded;
    target.discardSnapshot.reset();
    if (target.webView)
        target.webView->setPendingDiscardRestore(nullptr, {}, {});
    target.isLoading = false;
    target.loadProgress = 0.0;
    target.isAudible = false;
    target.isInPip = false;
    target.hoveredUrl.clear();

    if (target.webView)
        target.webView->setDeferredLoad(true);

    emitRowDataChanged(resolvedRow, {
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

    if (wasActive) {
        int preferredSplitSib = -1;
        if (!targetSplitGroupId.isEmpty()) {
            if (auto const* sg = splitGroupById(targetSplitGroupId)) {
                for (int paneId : sg->paneTabIds) {
                    if (paneId != tabId) {
                        preferredSplitSib = paneId;
                        break;
                    }
                }
            }
        }
        int const literalPrev = (m_previousVisitedTabId != tabId && tabById(m_previousVisitedTabId) != nullptr)
            ? m_previousVisitedTabId
            : -1;
        int const nextAwakeTabId = pickNextTabId(
            targetWorkspaceId,
            { tabId },
            preferredSplitSib,
            QStringLiteral("main"),
            /*allowEssentials=*/true,
            literalPrev,
            tabId);
        if (nextAwakeTabId >= 0) {
            activateTab(nextAwakeTabId);
        } else {
            emit activeTabStateChanged();
            emit structureChanged();
        }
    } else {
        if (!targetSplitGroupId.isEmpty() && targetSplitGroupId == activeSplitGroupId())
            emit activeTabStateChanged();
        emit structureChanged();
    }

    emit tabUnloaded(tabId);
    return true;
}

bool TabManager::toggleTabMuted(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].internalPage.isEmpty())
        return false;
    return setTabMuted(tabId, !m_tabs[row].isMuted);
}

bool TabManager::setTabMuted(int tabId, bool muted)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].internalPage.isEmpty())
        return false;
    if (m_tabs[row].isMuted == muted) {
        if (m_tabs[row].webView)
            m_tabs[row].webView->setMuted(muted);
        return muted;
    }
    m_tabs[row].isMuted = muted;
    if (m_tabs[row].webView)
        m_tabs[row].webView->setMuted(muted);
    emitRowDataChanged(row, { IsMutedRole });
    emit structureChanged();
    return muted;
}

void TabManager::setTabInPip(int tabId, bool inPip)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].isInPip == inPip)
        return;
    m_tabs[row].isInPip = inPip;
    if (inPip && m_tabs[row].readerState != QStringLiteral("off"))
        exitReaderMode(tabId, QStringLiteral("pip"));
    emitRowDataChanged(row, { IsInPipRole });
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

RavelWebViewItem* TabManager::webViewForTab(int tabId) const
{
    auto const* tab = tabById(tabId);
    if (!tab || !tab->internalPage.isEmpty())
        return nullptr;
    return tab->webView.data();
}

void TabManager::setTabAudibleForTesting(int tabId, bool audible)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].isAudible == audible)
        return;
    m_tabs[row].isAudible = audible;
    emitRowDataChanged(row, { IsAudibleRole });
    emit structureChanged();
}

void TabManager::setTabHtmlFullscreenForTesting(int tabId, bool fullscreen)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    if (fullscreen && m_activeTabId != tabId)
        return;
    if (auto* view = m_tabs[row].webView.data()) {
        view->setHtmlFullscreenForTesting(fullscreen);
        return;
    }
    if (m_tabs[row].htmlFullscreen == fullscreen)
        return;
    m_tabs[row].htmlFullscreen = fullscreen;
    if (fullscreen && m_tabs[row].readerState != QStringLiteral("off"))
        exitReaderMode(tabId, QStringLiteral("fullscreen"));
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
}

void TabManager::setTabFaviconForTesting(int tabId, QString const& faviconSource, QColor const& themeColor)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    m_tabs[row].faviconSource = faviconSource;
    m_tabs[row].themeColor = themeColor;
    emitRowDataChanged(row, { FaviconSourceRole, ThemeColorRole });
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

void TabManager::setTabLastActiveMsForTesting(int tabId, qint64 lastActiveMs)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    m_tabs[row].lastActiveMs = lastActiveMs;
    emit structureChanged();
}

void TabManager::setDiscardBlockersHookForTesting(std::function<quint32(int tabId)> hook)
{
    m_discardBlockersHookForTesting = std::move(hook);
}

void TabManager::setTabLastActivatedMsForTesting(int tabId, qint64 lastActivatedMs)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    m_tabs[row].lastActivatedMs = lastActivatedMs;
    m_tabs[row].lastIdleSinceMs = lastActivatedMs;
}

void TabManager::restartTabIdleTimer(int tabId, qint64 nowMs)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].isActive)
        return;
    m_tabs[row].lastIdleSinceMs = nowMs;
}

bool TabManager::wakeTabInBackground(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].internalPage.isEmpty())
        return false;
    if (m_tabs[row].isLoaded) {
        // Thaws a frozen (or dozing) tab at once (< 5 ms); nothing to do for an awake one.
        notifyBeforeTabWake(tabId);
    } else {
        // Loads it again in the background, in its own view. The view's session is its Space's
        // (WebCanvasFrame binds privateSession to the Space), so a Sandboxed tab never reloads
        // through a shared-session view. setTabLoaded thaws first and keeps the smart-resume
        // snapshot, which the next loadFinished applies.
        setTabLoaded(tabId, true);
    }
    restartTabIdleTimer(tabId, QDateTime::currentMSecsSinceEpoch());
    return true;
}

double TabManager::tabResumeMediaSeconds(int tabId) const
{
    auto const* tab = tabById(tabId);
    if (!tab || tab->isLoaded || !tab->discardSnapshot.has_value())
        return -1.0;
    return tab->discardSnapshot->primaryMediaSeconds();
}

bool TabManager::setResumePlaybackOnRestore(int tabId, bool play, quint64 seq)
{
    auto* tab = mutableTabById(tabId);
    if (!tab || !tab->discardSnapshot.has_value())
        return false;
    tab->discardSnapshot->resumePlayback = play;
    tab->discardSnapshot->resumePlaybackSeq = play ? seq : 0;
    return true;
}


} // namespace Ravel
