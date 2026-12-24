#include "model/TabManager.h"
#include "model/TabManagerInternal.h"

#include "engine/RavelWebViewItem.h"
#include "lifecycle/DiscardBlockers.h"
#include "model/DownloadGuard.h"

#include <QDateTime>
#include <QUrl>

#include <algorithm>

namespace Ravel {

using namespace TabManagerInternal;

// ============================================================================
// The open Mini Ravels as one list (RAV-305)
//
// Each link from another app is a tab with `miniRavelLink` set, shown in a window of its own instead of
// the sidebar. So it loads, sleeps, closes and is saved the way tabs are, and becomes an ordinary tab by
// losing that mark. Only the page a link clicked in Ravel opens is not a tab (id kMiniRavelOwnPage): it
// becomes one when its window has been out of sight for a while. MiniRavels.qml has the windows.
// ============================================================================

namespace {

constexpr quint32 kInUse = DiscardBlocker::PlayingAudio | DiscardBlocker::CapturingAudio | DiscardBlocker::CapturingVideo
    | DiscardBlocker::SharingDisplay | DiscardBlocker::FileSelected;

quint32 blockersOf(RavelWebViewItem const* view)
{
    // Inactivity, because files waiting to be sent don't count when the user asks.
    return (view && view->hasLivePageView()) ? view->discardBlockers(DiscardReason::Inactivity) : quint32(DiscardBlocker::None);
}

}

bool TabManager::hasMiniRavelOwnPage() const
{
    return m_peekWebView && m_miniRavelTabId < 0
        && isWebNavigableUrl(!m_peekWebView->url().isEmpty() ? m_peekWebView->url() : m_peekWebView->initialUrl());
}

int TabManager::miniRavelCount() const
{
    return static_cast<int>(m_miniRavelTabs.size()) + (hasMiniRavelOwnPage() ? 1 : 0);
}

QVariantList TabManager::miniRavels() const
{
    struct Row {
        qint64 usedMs;
        QVariantMap map;
    };
    QVector<Row> rows;
    auto add = [&](int id, qint64 usedMs, QString const& url, QString const& title, QString const& favicon,
                   QString const& workspaceId, bool isPrivate, bool isEssential, bool asleep) {
        QString const site = displayHostForUrl(url);
        rows.append({ usedMs,
            { { QStringLiteral("id"), id },
                { QStringLiteral("url"), url },
                { QStringLiteral("title"), title.isEmpty() ? site : title },
                { QStringLiteral("site"), site },
                { QStringLiteral("faviconSource"), favicon },
                { QStringLiteral("workspaceId"), workspaceId },
                { QStringLiteral("spaceName"), isEssential ? QStringLiteral("Essentials") : workspaceNameForId(workspaceId) },
                { QStringLiteral("spaceAccent"), workspaceAccentForId(workspaceId) },
                { QStringLiteral("ownLogins"), isPrivate },
                { QStringLiteral("asleep"), asleep } } });
    };
    for (auto const& tab : m_tabs) {
        if (tab.inMiniRavel)
            add(tab.id, tab.lastUsedMs, !tab.url.isEmpty() ? tab.url : tab.initialUrl, tab.title, tab.faviconSource,
                tab.workspaceId, isTabSandboxedSession(tab), tab.isEssential, !tab.isLoaded);
    }
    if (hasMiniRavelOwnPage()) {
        auto const& view = *m_peekWebView;
        add(kMiniRavelOwnPage, m_peekUsedMs, !view.url().isEmpty() ? view.url() : view.initialUrl(), view.title(),
            view.faviconSource(), resolvedPeekWorkspaceId(), isPeekViewPrivate(), false, false);
    }
    std::stable_sort(rows.begin(), rows.end(), [](Row const& a, Row const& b) { return a.usedMs > b.usedMs; });
    QVariantList out;
    for (auto const& row : rows)
        out.append(row.map);
    return out;
}

void TabManager::scheduleMiniRavelsChanged()
{
    if (m_miniRavelsChangePending)
        return;
    m_miniRavelsChangePending = true;
    QMetaObject::invokeMethod(this, [this]() {
        m_miniRavelsChangePending = false;
        emit miniRavelsChanged(); }, Qt::QueuedConnection);
}

int TabManager::openMiniRavelLink(QString const& url)
{
    return isWebNavigableUrl(url.trimmed()) ? createMiniRavelTab(url, m_currentWorkspaceId) : -1;
}

bool TabManager::openNewTabInMiniRavel(QString const& url, QString const& workspaceId)
{
    if (!m_onlyMiniRavel)
        return false;
    // A javascript: address has no page to run on.
    if (!url.trimmed().startsWith(QStringLiteral("javascript:"), Qt::CaseInsensitive))
        emit miniRavelNewTabOpened(createMiniRavelTab(url, workspaceId));
    return true;
}

int TabManager::createMiniRavelTab(QString const& url, QString const& workspaceId)
{
    CreateTabOptions opts;
    opts.url = url.trimmed();
    opts.skipStartPage = true;
    opts.startUnloaded = true;
    opts.workspaceId = workspaceId;
    opts.miniRavelLink = true;
    return createTabInternal(opts);
}

int TabManager::miniRavelWithAddress(QString const& url) const
{
    QUrl const wanted(url.trimmed());
    bool const isPrivate = isWorkspaceSandboxed(m_currentWorkspaceId);
    bool const forAssistants = isAutomationWorkspace(m_currentWorkspaceId);
    auto fits = [&](QString const& address, QString const& workspaceId, bool addressIsPrivate) {
        return QUrl(address) == wanted && addressIsPrivate == isPrivate && isAutomationWorkspace(workspaceId) == forAssistants;
    };
    for (auto const& tab : m_tabs) {
        if (!tab.inMiniRavel)
            continue;
        // A site often sends a link on to another address. The link still means this page until the person
        // goes somewhere else in it.
        bool const stillThere = !tab.canGoBack && !tab.miniRavelAddress.isEmpty();
        if (fits(!tab.url.isEmpty() ? tab.url : tab.initialUrl, tab.workspaceId, isTabSandboxedSession(tab))
            || (stillThere && fits(tab.miniRavelAddress, tab.workspaceId, isTabSandboxedSession(tab))))
            return tab.id;
    }
    if (hasMiniRavelOwnPage() && fits(m_peekWebView->url(), resolvedPeekWorkspaceId(), isPeekViewPrivate()))
        return kMiniRavelOwnPage;
    return -1;
}

bool TabManager::miniRavelHasUnsentText(int id) const
{
    if (id == kMiniRavelOwnPage)
        return m_peekWebView && (m_peekWebView->needsBeforeUnloadCheck() || (blockersOf(m_peekWebView) & DiscardBlocker::UserEdits));
    auto const* tab = tabById(id);
    return tab && tab->isLoaded && (needsBeforeUnloadCheckForTab(*tab) || (blockersOf(tab->webView) & DiscardBlocker::UserEdits));
}

bool TabManager::miniRavelIsNeeded(int id) const
{
    if (miniRavelHasUnsentText(id))
        return true;
    auto const* downloads = DownloadGuard::instance();
    if (id == kMiniRavelOwnPage)
        return m_peekWebView && (m_peekWebView->isAudible() || (blockersOf(m_peekWebView) & kInUse) || downloads->hasActiveDownloadOutsideTabs());
    auto const* tab = tabById(id);
    return tab && (tab->isAudible || (blockersOf(tab->webView) & kInUse) || downloads->hasActiveDownloadForTab(id));
}

int TabManager::miniRavelToMakeRoom(int newId) const
{
    if (miniRavelCount() < kMaxMiniRavels + (newId >= 0 ? 1 : 0))
        return -1;
    QVariantList const rows = miniRavels();
    for (auto it = rows.crbegin(); it != rows.crend(); ++it) {
        int const id = it->toMap().value(QStringLiteral("id")).toInt();
        if (id != newId && !miniRavelIsNeeded(id))
            return id;
    }
    return -1;
}

void TabManager::noteMiniRavelUsed(int id)
{
    if (id == kMiniRavelOwnPage)
        m_peekUsedMs = nextActivationTimestamp();
    else if (auto* tab = mutableTabById(id))
        tab->lastUsedMs = nextActivationTimestamp();
    scheduleMiniRavelsChanged();
}

void TabManager::setMiniRavelInSight(int tabId, bool inSight)
{
    auto* tab = isTabInMiniRavel(tabId) ? mutableTabById(tabId) : nullptr;
    if (!tab || tab->miniRavelInSight == inSight)
        return;
    tab->miniRavelInSight = inSight;
    if (inSight)
        wakeTabInBackground(tabId);
    else
        restartTabIdleTimer(tabId, QDateTime::currentMSecsSinceEpoch());
    emit miniRavelSightChanged(tabId);
}

bool TabManager::isMiniRavelInSight(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && tab->miniRavelInSight;
}

bool TabManager::settleMiniRavel(int tabId)
{
    if (!isTabInMiniRavel(tabId))
        return false;
    returnMiniRavelTab(tabId);
    return true;
}

bool TabManager::turnMiniRavelPageIntoTab()
{
    QPointer<RavelWebViewItem> const view = m_peekWebView;
    QString const workspaceId = resolvedPeekWorkspaceId();
    if (!hasMiniRavelOwnPage() || !view->canHandOverPage() || view->isInReplacedSession()
        || !spaceSharesLogins(workspaceId, view->isPageViewPrivate()))
        return false;
    CreateTabOptions opts;
    opts.url = view->url();
    opts.titleOverride = view->title();
    opts.faviconOverride = view->faviconSource();
    opts.activate = false;
    opts.skipStartPage = true;
    opts.workspaceId = workspaceId;
    opts.miniRavelLink = true;
    qint64 const usedMs = m_peekUsedMs;
    int newId = -1;
    bool const taken = RavelWebViewItem::handPageOver(*view, [&]() {
        m_miniRavelTabId = m_nextTabId; // the first Mini Ravel's window keeps showing it
        newId = createTabInternal(opts);
    });
    if (!taken) {
        m_miniRavelTabId = -1;
        if (newId >= 0)
            closeTabInternal(newId, /*quiet=*/true);
        return false;
    }
    clearPeekWebView();
    if (auto* tab = mutableTabById(newId)) {
        tab->lastUsedMs = usedMs;
        tab->miniRavelInSight = true;
    }
    emit miniRavelTabChanged();
    return true;
}

void TabManager::closeMiniRavels(QList<int> const& tabIds)
{
    ++m_miniRavelUndoBatch;
    auto rememberLast = [this](qsizetype before, int revision) {
        // The list of closed tabs has a length limit, so its size alone doesn't tell.
        if (m_closedTabs.size() > before || m_closedTabsRevision != revision)
            m_closedTabs.last().tabs.first().miniRavelUndo = m_miniRavelUndoBatch;
    };
    for (int const id : tabIds) {
        qsizetype const before = m_closedTabs.size();
        int const revision = m_closedTabsRevision;
        if (id == kMiniRavelOwnPage) {
            if (!hasMiniRavelOwnPage())
                continue;
            ClosedTabRecord rec;
            rec.url = QUrl(m_peekWebView->url()).toString(QUrl::RemoveUserInfo | QUrl::RemoveFragment);
            rec.title = m_peekWebView->title();
            rec.faviconSource = m_peekWebView->faviconSource();
            rec.workspaceId = resolvedPeekWorkspaceId();
            rec.sandboxed = isPeekViewPrivate();
            rec.closedAtMs = QDateTime::currentMSecsSinceEpoch();
            rec.miniRavelLink = rec.wasLoaded = true;
            ClosedTabsStep step;
            step.tabs.append(std::move(rec));
            rememberClosedStep(std::move(step));
            rememberLast(before, revision);
            continue;
        }
        auto const* tab = isTabInMiniRavel(id) ? tabById(id) : nullptr;
        if (!tab)
            continue;
        if (tab->isEssential || tab->isPinned) {
            returnMiniRavelTab(id); // a saved spot keeps its page
            continue;
        }
        closeTabInternal(id, /*quiet=*/true);
        rememberLast(before, revision);
    }
}

QList<int> TabManager::undoCloseMiniRavels()
{
    QVector<ClosedTabRecord> records;
    m_closedTabs.removeIf([&](ClosedTabsStep const& step) {
        if (step.first().miniRavelUndo != m_miniRavelUndoBatch || m_miniRavelUndoBatch == 0)
            return false;
        records.append(step.first());
        return true;
    });
    ++m_miniRavelUndoBatch; // once
    if (records.isEmpty())
        return {};
    ++m_closedTabsRevision;
    emit closedTabsChanged();
    QList<int> hadPage;
    for (auto const& rec : records) {
        if (!workspaceById(rec.workspaceId))
            continue;
        CreateTabOptions opts;
        opts.url = rec.url;
        opts.titleOverride = rec.title;
        opts.faviconOverride = rec.faviconSource;
        opts.workspaceId = rec.workspaceId;
        opts.skipStartPage = true;
        opts.startUnloaded = true;
        opts.miniRavelLink = rec.miniRavelLink;
        // A tab that had been moved into Mini Ravel goes back to its own spot in the sidebar.
        if (!rec.miniRavelLink && rec.index >= 0 && rec.index <= m_tabs.size())
            opts.insertIndex = rec.index;
        if (auto const* group = groupById(rec.groupId); group && group->workspaceId == rec.workspaceId) {
            opts.groupId = rec.groupId;
            opts.isPinned = group->isPinned;
        }
        int const id = createTabInternal(opts);
        if (rec.miniRavelLink && rec.wasLoaded)
            hadPage.append(id);
    }
    return hadPage;
}

void TabManager::keepMiniRavelPageForRestart()
{
    if (hasMiniRavelOwnPage() && !isPeekViewPrivate())
        m_peekPageForRestart = qMakePair(m_peekWebView->url(), resolvedPeekWorkspaceId());
}

} // namespace Ravel
