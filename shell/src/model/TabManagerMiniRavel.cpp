#include "model/TabManager.h"
#include "model/TabManagerInternal.h"

#include "engine/RavelWebViewItem.h"

#include <QDateTime>
#include <QPointer>
#include <QScopedValueRollback>

#include <memory>

namespace Ravel {

using namespace TabManagerInternal;

// ============================================================================
// Moving a tab's live page into Mini Ravel and back (RAV-192)
//
// The tab entry stays in m_tabs with its folder, position, logins and history. Only `inMiniRavel`
// changes, and the shell shows the tab's own web view in Mini Ravel's window while it is set (the
// way Picture-in-Picture borrows a view). So there is never a second page, a second request or a
// second row, and session.json always has the tab in its own spot.
// ============================================================================

bool TabManager::canMoveTabToMiniRavel(int tabId) const
{
    auto const* tab = tabById(tabId);
    if (!tab || tab->isDraftTab || !tab->internalPage.isEmpty())
        return false;
    // A split pane or a stack member shares its row with other tabs; the menus don't offer it there.
    if (!tab->splitGroupId.isEmpty() || !tab->stackId.isEmpty())
        return false;
    if (tab->url.trimmed().isEmpty() && tab->initialUrl.trimmed().isEmpty())
        return false;
    return m_peekSupportsPrivate || !isTabSandboxedSession(*tab);
}

bool TabManager::requestMoveTabToMiniRavel(int tabId)
{
    if (isTabInMiniRavel(tabId)) {
        emit miniRavelRaiseRequested(tabId);
        return true;
    }
    if (!canMoveTabToMiniRavel(tabId))
        return false;
    emit moveTabToMiniRavelRequested(tabId);
    return true;
}

bool TabManager::hostTabInMiniRavel(int tabId)
{
    if (isTabInMiniRavel(tabId))
        return true;
    if (!canMoveTabToMiniRavel(tabId))
        return false;

    // A regular hosted tab returns to its row. A link keeps a window.
    auto const* previous = tabById(m_miniRavelTabId);
    if ((!previous || previous->miniRavelLink) && !admitMiniRavel())
        return false;

    // Only one page fits: the one there now goes back to its own spot.
    returnMiniRavelTabQuietly();
    // Choosing a tab an agent left makes it the user's, as clicking its row does (RAV-146).
    claimLeftForUserTabIfNeeded(tabId);
    exitTabHtmlFullscreen(tabId);
    if (auto const* tab = tabById(tabId); tab && tab->readerState != QStringLiteral("off"))
        exitReaderMode(tabId, QStringLiteral("mini-ravel"));
    notifyBeforeTabWake(tabId);
    // Picture-in-Picture gives the page back first.
    emit miniRavelHostingStarting(tabId);

    int const row = findIndexById(tabId);
    if (row < 0)
        return false;

    m_miniRavelTabId = tabId;
    m_miniRavelTabs.insert(tabId);
    m_tabs[row].inMiniRavel = true;
    m_tabs[row].miniRavelInSight = true;
    m_tabs[row].hoveredUrl.clear();
    if (m_hoveredPaneTabId == tabId)
        m_hoveredPaneTabId = -1;
    // The view changes window here, before its pane is hidden below, so the page never becomes
    // hidden: media keeps playing and timers keep their pace.
    emit miniRavelTabChanged();
    emitRowDataChanged(row, { InMiniRavelRole, HoveredUrlRole });

    if (m_activeTabId == tabId)
        showNextAfterLeaving(-1, { tabId });
    else
        emit structureChanged();

    // A sleeping tab loads now, in its own view and session, through smart resume.
    if (isTabInMiniRavel(tabId))
        wakeTabInBackground(tabId);
    return isTabInMiniRavel(tabId);
}

void TabManager::endMiniRavelHosting(int tabId, QString const& how)
{
    if (!isTabInMiniRavel(tabId))
        return;
    exitTabHtmlFullscreen(tabId);
    emit miniRavelTabLeaving(tabId, how);

    m_miniRavelTabs.remove(tabId);
    if (m_miniRavelTabId == tabId)
        m_miniRavelTabId = -1;
    if (int const row = findIndexById(tabId); row >= 0) {
        if (m_standaloneStart && m_tabs[row].miniRavelLink)
            m_standaloneLinks.insert(tabId);
        m_tabs[row].inMiniRavel = false;
        m_tabs[row].miniRavelLink = false;
        m_tabs[row].miniRavelInSight = false;
        emitRowDataChanged(row, { InMiniRavelRole });
    }
    emit miniRavelTabChanged();
    scheduleMiniRavelsChanged();
    emit miniRavelTabLeft(tabId, how);
}

void TabManager::returnMiniRavelTab(int tabId)
{
    if (!isTabInMiniRavel(tabId))
        return;
    endMiniRavelHosting(tabId, QStringLiteral("quiet"));
    restartTabIdleTimer(tabId, QDateTime::currentMSecsSinceEpoch());
    emit structureChanged();
}

void TabManager::returnMiniRavelTabQuietly()
{
    int const tabId = m_miniRavelTabId;
    auto const* tab = tabById(tabId);
    if (!tab || !tab->miniRavelLink) {
        returnMiniRavelTab(tabId);
        return;
    }
    // A link has no spot in the sidebar to go back to, so it stays a Mini Ravel.
    m_miniRavelTabId = -1;
    emit miniRavelTabChanged();
    emit miniRavelNeedsWindow(tabId);
}

void TabManager::settleMiniRavelTab(int tabId)
{
    returnMiniRavelTab(tabId);
}

QVariantMap TabManager::miniRavelTabContext(int tabId) const
{
    QVariantMap out;
    auto const* tab = tabById(tabId >= 0 ? tabId : m_miniRavelTabId);
    if (!tab)
        return out;
    out.insert(QStringLiteral("tabId"), tab->id);
    // An Essential belongs to no Space: "Open in" offers the one on screen when it shares its logins.
    bool const onScreenSpace = tab->isEssential && spaceSharesLogins(m_currentWorkspaceId, isTabSandboxedSession(*tab));
    out.insert(QStringLiteral("workspaceId"), onScreenSpace ? m_currentWorkspaceId : workspaceIdForTab(tab->id));
    out.insert(QStringLiteral("url"), !tab->url.isEmpty() ? tab->url : tab->initialUrl);
    out.insert(QStringLiteral("isPrivate"), isTabSandboxedSession(*tab));
    out.insert(QStringLiteral("isEssential"), tab->isEssential);
    out.insert(QStringLiteral("isPinned"), !tab->isEssential && tab->isPinned);
    return out;
}

bool TabManager::spaceSharesLogins(QString const& workspaceId, bool isPrivate) const
{
    return workspaceById(workspaceId) != nullptr
        && !isAutomationWorkspace(workspaceId)
        && isWorkspaceSandboxed(workspaceId) == isPrivate;
}

bool TabManager::isTabInPrivateSession(int tabId) const
{
    auto const* tab = tabById(tabId);
    if (!tab)
        return false;
    return (tab->webView && tab->webView->hasLivePageView())
        ? tab->webView->isPageViewPrivate()
        : isTabSandboxedSession(*tab);
}

int TabManager::adoptMiniRavelPage(RavelWebViewItem* view, QString const& workspaceId, bool activate)
{
    if (!view || !view->canHandOverPage() || view->isInReplacedSession() || !spaceSharesLogins(workspaceId, view->isPageViewPrivate()))
        return -1;
    QString const url = view->url();
    int newId = -1;
    bool const taken = RavelWebViewItem::handPageOver(*view, [&]() {
        newId = createTabInWorkspace(workspaceId, url, activate);
    });
    if (taken)
        return newId;
    // Nothing took the page (it is back in Mini Ravel), so don't leave an empty tab behind.
    if (newId >= 0)
        closeTabInternal(newId, /*quiet=*/true);
    return -1;
}

int TabManager::openMiniRavelTabInSpace(QString const& workspaceId, int tabId)
{
    if (tabId < 0)
        tabId = m_miniRavelTabId;
    auto const* tab = tabById(tabId);
    if (!tab || !isTabInMiniRavel(tabId))
        return -1;

    QString target = workspaceId.trimmed();
    if (!workspaceById(target))
        target = tab->isEssential ? m_currentWorkspaceId : tab->workspaceId;
    bool const isPrivate = isTabInPrivateSession(tabId);

    auto showInWindow = [&]() -> int {
        // Let the Space switch land on this tab at once instead of showing another one first.
        if (target != m_currentWorkspaceId) {
            QScopedValueRollback const landing(m_landingMiniRavelTabId, tabId);
            if (auto const* cur = tabById(tabId); cur && !cur->isEssential)
                setWorkspaceLastActiveTab(target, tabId);
            if (!switchWorkspace(target))
                return -1;
        }
        return activateTab(tabId) ? tabId : -1;
    };

    // Its own Space: back into its own row, folder and position.
    if (!tab->isEssential && target == tab->workspaceId)
        return showInWindow();
    // An Essential shows in every Space that uses the same logins, always from its one tile.
    if (tab->isEssential && spaceSharesLogins(target, isPrivate))
        return showInWindow();

    if (!tab->isEssential && spaceSharesLogins(target, isPrivate)) {
        QVariantMap const check = checkMoveToWorkspace(QStringLiteral("tab"), QString::number(tabId), target);
        if (check.value(QStringLiteral("ok")).toBool() && !check.value(QStringLiteral("crossedBoundary")).toBool()) {
            QVariantMap const moved = moveTabToWorkspace(tabId, target, { { QStringLiteral("activate"), true } });
            return moved.value(QStringLiteral("ok")).toBool() ? tabId : -1;
        }
    }
    return openFreshFromMiniRavel(tabId, target);
}

// The Space uses different logins, so this page may not go there: its address loads fresh in the
// Space's own session. A saved spot keeps its page; an ordinary tab moves, so it is never doubled.
int TabManager::openFreshFromMiniRavel(int tabId, QString const& workspaceId)
{
    auto const* tab = tabById(tabId);
    if (!tab || !workspaceById(workspaceId))
        return -1;
    QString const url = !tab->url.trimmed().isEmpty() ? tab->url : tab->initialUrl;

    if (tab->isEssential || tab->isPinned) {
        returnMiniRavelTab(tabId);
        return createTabInWorkspace(workspaceId, url, true);
    }

    auto newId = std::make_shared<int>(-1);
    QPointer<TabManager> safeThis(this);
    auto moveFresh = [safeThis, tabId, workspaceId, url, newId]() {
        if (!safeThis || !safeThis->tabById(tabId))
            return;
        // The page may have been picked up or put back while it asked whether to leave.
        if (!safeThis->isTabInMiniRavel(tabId) || !safeThis->workspaceById(workspaceId))
            return;
        QVariantMap const moved = safeThis->moveTabToWorkspace(
            tabId,
            workspaceId,
            { { QStringLiteral("activate"), true }, { QStringLiteral("confirmBoundary"), true } });
        if (moved.value(QStringLiteral("ok")).toBool()) {
            *newId = tabId;
            return;
        }
        *newId = safeThis->createTabInWorkspace(workspaceId, url, true);
        if (*newId >= 0)
            safeThis->closeTab(tabId);
    };
    if (!requestSleepDiscardCheck(tabId, moveFresh))
        moveFresh();
    return *newId;
}

bool TabManager::closeMiniRavelTab(int tabId)
{
    if (tabId < 0)
        tabId = m_miniRavelTabId;
    auto const* tab = tabById(tabId);
    if (!tab)
        return true;
    if (tab->isEssential || tab->isPinned) {
        returnMiniRavelTab(tabId);
        return true;
    }
    requestCloseTab(tabId);
    return !isTabInMiniRavel(tabId);
}

} // namespace Ravel
