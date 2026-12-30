#include "model/TabManager.h"
#include "model/TabManagerInternal.h"

#include "config/FallbackLauncher.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"

#include <QDateTime>
#include <QVariantMap>

namespace Ravel {

using namespace TabManagerInternal;

bool TabManager::suggestionAllowed(QString const& id) const
{
    auto const current = jarFor(m_currentWorkspaceId, false);
    auto const key = id.section(':', 1);
    if (id.startsWith("history:"))
        return current == SessionJar::Shared;
    if (id.startsWith("tab:")) {
        auto const* tab = tabById(key.toInt());
        return tab && jarForTab(*tab) == current;
    }
    if (id.startsWith("archive:")) {
        for (auto const& entry : m_archivedTabs) {
            if (entry.archiveId == key)
                return entry.sessionJar == sessionJarForWorkspace(m_currentWorkspaceId) && jarFor(entry.workspaceId, false) == current;
        }
        return false;
    }
    if (id.startsWith("mini:")) {
        for (auto const& value : miniRavels()) {
            auto const item = value.toMap();
            if (item.value("id").toInt() == key.toInt())
                return jarFor(item.value("workspaceId").toString(), false) == current
                    && (!item.value("ownLogins").toBool() || current != SessionJar::Shared);
        }
        return false;
    }
    return true;
}

int TabManager::newTabInsertIndexForWorkspace(QString const& workspaceId) const
{
    auto const* cfg = effectiveConfig();
    if (cfg && cfg->newTabPosition() == QLatin1String("top")) {
        for (int i = 0; i < m_tabs.size(); ++i) {
            auto const& t = m_tabs.at(i);
            if (!t.isEssential && !t.isPinned && t.workspaceId == workspaceId)
                return i;
        }
        return static_cast<int>(m_tabs.size());
    }
    return -1;
}

void TabManager::removeUntouchedDraftTabs(int* adjustIndex)
{
    bool clearedActive = false;
    QVector<int> drafts;
    for (auto const& tab : m_tabs) {
        if (tab.isDraftTab)
            drafts.append(tab.id);
    }
    for (auto it = drafts.crbegin(); it != drafts.crend(); ++it) {
        int const tabId = *it;
        auto const* tab = tabById(tabId);
        if (!tab || !tab->isDraftTab)
            continue;
        if (!tab->splitGroupId.isEmpty())
            removeTabFromSplitInternal(tabId);
        notifyBeforeTabWake(tabId);
        int row = findIndexById(tabId);
        if (row < 0 || !m_tabs[row].isDraftTab)
            continue;
        clearReaderModelSilent(m_tabs[row]);
        m_testNavGenOverrides.remove(tabId);
        disconnectTabConnections(m_tabs[row]);
        if (m_tabs[row].webView)
            m_tabs[row].webView->shutdown();
        row = findIndexById(tabId);
        if (row < 0)
            continue;
        if (adjustIndex && *adjustIndex > row)
            --(*adjustIndex);
        beginRemoveRows(QModelIndex(), row, row);
        m_tabs.remove(row, this);
        endRemoveRows();
        for (auto& ws : m_workspaces) {
            if (ws.lastActiveTabId == tabId)
                ws.lastActiveTabId = -1;
        }
        if (m_activeTabId == tabId) {
            m_activeTabId = -1;
            clearedActive = true;
        }
        emit countChanged();
        emit tabClosed(tabId);
    }
    if (clearedActive) {
        emit activeTabChanged();
        emit activeTabStateChanged();
    }
}

int TabManager::createDraftWebsiteTab(QString const& url)
{
    QString const normalized = RavelConfig::normalizeNewTabUrl(url);
    if (normalized.isEmpty())
        return -1;
    CreateTabOptions opts;
    opts.url = normalized;
    opts.activate = true;
    opts.insertIndex = newTabInsertIndexForWorkspace(m_currentWorkspaceId);
    opts.skipStartPage = true;
    opts.isDraftTab = true;
    opts.workspaceId = m_currentWorkspaceId;
    return createTabInternal(opts);
}

void TabManager::enterRestingStartPage(bool quiet)
{
    m_startPageHandoffTimer.stop();
    bool const changed = (m_startPageState != QLatin1String("resting"))
        || (m_draftReturnTabId != -1)
        || (m_quietResting != quiet);
    m_startPageState = QStringLiteral("resting");
    m_draftReturnTabId = -1;
    m_previousVisitedTabId = -1;
    m_quietResting = quiet;
    if (changed)
        emit startPageStateChanged();
}

void TabManager::beginDraft()
{
    if (m_startPageState == QLatin1String("draft")) {
        emit draftFocusRequested();
        return;
    }
    if (m_startPageState == QLatin1String("handoff"))
        finishStartPageHandoff();

    auto const* cfg = effectiveConfig();
    QString const mode = configured_new_tab_page(cfg);
    int returnId = -1;
    if (m_activeTabId >= 0) {
        if (auto const* active = tabById(m_activeTabId); active && !active->isDraftTab && isTabAwake(*active))
            returnId = active->id;
    }

    if (mode == QLatin1String("website")) {
        QString const websiteUrl = RavelConfig::normalizeNewTabUrl(configured_new_tab_url(cfg));
        if (!websiteUrl.isEmpty()) {
            m_draftReturnTabId = returnId;
            m_quietResting = false;
            if (createDraftWebsiteTab(websiteUrl) >= 0) {
                emit draftStarted();
                return;
            }
        }
    }

    m_startPageHandoffTimer.stop();
    m_draftReturnTabId = returnId;
    m_quietResting = false;
    deactivateActiveTabInternal();
    bool const changed = (m_startPageState != QLatin1String("draft"));
    m_startPageState = QStringLiteral("draft");
    if (changed)
        emit startPageStateChanged();
    emit structureChanged();
    emit draftStarted();
}

void TabManager::promoteRestingToDraft()
{
    if (m_startPageState != QLatin1String("resting"))
        return;
    m_startPageHandoffTimer.stop();
    m_draftReturnTabId = -1;
    m_quietResting = false;
    m_startPageState = QStringLiteral("draft");
    emit startPageStateChanged();
    emit structureChanged();
    emit draftStarted();
}

int TabManager::commitDraft(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return -1;

    if (isInternalUrl(trimmed)) {
        QString const prevState = m_startPageState;
        int const prevReturn = m_draftReturnTabId;
        navigateActive(trimmed);
        if (m_activeTabId >= 0) {
            m_startPageHandoffTimer.stop();
            m_draftReturnTabId = -1;
            m_quietResting = false;
            if (m_startPageState != QLatin1String("none")) {
                m_startPageState = QStringLiteral("none");
                emit startPageStateChanged();
            }
        } else if (prevState == QLatin1String("draft")) {
            m_draftReturnTabId = prevReturn;
            m_quietResting = false;
            if (m_startPageState != QLatin1String("draft")) {
                m_startPageState = QStringLiteral("draft");
                emit startPageStateChanged();
            }
        } else {
            enterRestingStartPage(/*quiet=*/false);
        }
        return m_activeTabId;
    }

    auto* cfg = effectiveConfig();
    QString const resolvedUrl = cfg
        ? cfg->resolveAddressInput(trimmed)
        : RavelConfig::instance()->resolveAddressInput(trimmed);
    if (resolvedUrl.isEmpty())
        return -1;

    QString const fallbackCandidate = FallbackLauncher::candidateHttpUrlFromInput(resolvedUrl);
    bool const spaceIsPrivate = isWorkspaceSandboxed(m_currentWorkspaceId);
    if (!fallbackCandidate.isEmpty()
        && FallbackLauncher::instance()->tryAutoRedirect(fallbackCandidate, /*fromNewTab=*/true, m_draftReturnTabId, /*activateNewTab=*/true, spaceIsPrivate, /*userActivated=*/true)) {
        cancelDraft();
        return -1;
    }

    if (m_activeTabId >= 0) {
        if (auto const* active = tabById(m_activeTabId); active && active->isDraftTab) {
            promoteDraftTab(m_activeTabId);
            navigateActive(resolvedUrl);
            focusActiveWebView();
            return m_activeTabId;
        }
    }

    CreateTabOptions opts;
    opts.url = resolvedUrl;
    opts.askedByPerson = true;
    opts.activate = true;
    opts.insertIndex = newTabInsertIndexForWorkspace(m_currentWorkspaceId);
    opts.skipStartPage = true;
    opts.workspaceId = m_currentWorkspaceId;
    int const createdId = createTabInternal(opts);
    if (createdId >= 0) {
        m_startPageState = QStringLiteral("handoff");
        m_draftReturnTabId = -1;
        m_quietResting = false;
        m_startPageHandoffTimer.start();
        emit startPageStateChanged();
        focusActiveWebView();
    }
    return createdId;
}

int TabManager::openTypedAddress(QString const& url)
{
    auto const* active = tabById(m_activeTabId);
    if (!active || active->isDraftTab || isInternalUrl(url) || m_startPageState != QLatin1String("none"))
        return commitDraft(url);
    if (FallbackLauncher::instance()->tryAutoRedirect(url, /*fromNewTab=*/true, m_activeTabId, /*activateNewTab=*/true, isWorkspaceSandboxed(m_currentWorkspaceId), /*userActivated=*/true))
        return -1;
    return createTab(url, /*activate=*/true, newTabInsertIndexForWorkspace(m_currentWorkspaceId), /*skipStartPage=*/true,
        /*askedByPerson=*/true);
}

void TabManager::finishStartPageHandoff()
{
    m_startPageHandoffTimer.stop();
    if (m_startPageState != QLatin1String("handoff"))
        return;
    m_startPageState = QStringLiteral("none");
    emit startPageStateChanged();
}

bool TabManager::cancelDraft()
{
    if (m_startPageState != QLatin1String("draft"))
        return false;

    int const returnId = m_draftReturnTabId;
    int const savedPrevVisited = m_previousVisitedTabId;
    removeUntouchedDraftTabs();

    auto canReturnToTab = [&](int tid) -> bool {
        if (tid < 0)
            return false;
        auto const* t = tabById(tid);
        if (!t || t->isDraftTab)
            return false;
        if (!t->isEssential && t->workspaceId != m_currentWorkspaceId)
            return false;
        if (t->isEssential && jarForTab(*t) != jarFor(m_currentWorkspaceId, false))
            return false;
        return isTabAwake(*t);
    };

    if (canReturnToTab(returnId)) {
        activateTab(returnId);
        m_previousVisitedTabId = (savedPrevVisited != returnId) ? savedPrevVisited : -1;
        focusActiveWebView();
    } else {
        deactivateActiveTabInternal();
        enterRestingStartPage(/*quiet=*/true);
        emit structureChanged();
    }
    emit draftCancelled();
    return true;
}

bool TabManager::promoteDraftTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs.at(row).isDraftTab)
        return false;
    m_tabs[row].isDraftTab = false;
    qint64 const stamp = nextActivationTimestamp();
    m_tabs[row].lastActivatedMs = stamp;
    m_tabs[row].lastUsedMs = stamp;
    m_tabs[row].userVisited = true;
    m_tabs[row].lastVisitedMs = stamp;
    if (!m_tabs.at(row).isEssential) {
        if (auto* ws = mutableWorkspaceById(m_tabs.at(row).workspaceId))
            ws->lastActiveTabId = tabId;
    }
    if (m_activeTabId == tabId)
        m_previousVisitedTabId = m_draftReturnTabId;
    if (m_activeTabId == tabId && m_startPageState == QLatin1String("draft")) {
        m_startPageState = QStringLiteral("none");
        m_draftReturnTabId = -1;
        m_quietResting = false;
        emit startPageStateChanged();
    }
    emitRowDataChanged(row, { IsDraftRole });
    emit activeTabStateChanged();
    emit structureChanged();
    scheduleSessionSave();
    return true;
}

bool TabManager::addStartPageShortcut(
    QString const& url,
    QString const& title,
    QString const& faviconSource,
    QString const& workspaceId)
{
    QString const normalized = normalize_start_page_shortcut_url(url);
    if (normalized.isEmpty())
        return false;
    QString const wsId = workspaceId.isEmpty() ? m_currentWorkspaceId : workspaceId;
    if (jarFor(wsId, false) != SessionJar::Shared || jarFor(m_currentWorkspaceId, false) != SessionJar::Shared)
        return false;
    auto* ws = mutableWorkspaceById(wsId);
    if (!ws)
        return false;

    QString cleanTitle = title.trimmed();
    if (cleanTitle.isEmpty())
        cleanTitle = displayHostForUrl(normalized);
    if (cleanTitle.isEmpty())
        cleanTitle = normalized;

    for (auto& existing : ws->startPageShortcuts) {
        if (existing.url == normalized) {
            existing.title = cleanTitle;
            if (!faviconSource.trimmed().isEmpty())
                existing.faviconSource = faviconSource.trimmed();
            emit startPageShortcutsChanged();
            emit workspacesChanged();
            scheduleSessionSave();
            return true;
        }
    }
    if (ws->startPageShortcuts.size() >= kMaxStartPageShortcuts)
        return false;

    StartPageShortcut entry;
    entry.url = normalized;
    entry.title = cleanTitle;
    entry.faviconSource = faviconSource.trimmed();
    ws->startPageShortcuts.append(std::move(entry));
    emit startPageShortcutsChanged();
    emit workspacesChanged();
    scheduleSessionSave();
    return true;
}

bool TabManager::addTabToStartPage(int tabId)
{
    auto const* tab = tabById(tabId);
    if (!tab || tab->isDraftTab || !tab->internalPage.isEmpty())
        return false;
    if (jarForTab(*tab) != SessionJar::Shared)
        return false;
    QString const targetWs = tab->isEssential ? m_currentWorkspaceId : tab->workspaceId;
    return addStartPageShortcut(tab->url, tab->title, tab->faviconSource, targetWs);
}

bool TabManager::removeStartPageShortcut(QString const& url, QString const& workspaceId)
{
    QString const wsId = workspaceId.isEmpty() ? m_currentWorkspaceId : workspaceId;
    auto* ws = mutableWorkspaceById(wsId);
    if (!ws)
        return false;
    QString const normalized = normalize_start_page_shortcut_url(url);
    QString const target = normalized.isEmpty() ? url.trimmed() : normalized;
    for (int i = 0; i < ws->startPageShortcuts.size(); ++i) {
        if (ws->startPageShortcuts.at(i).url == target || ws->startPageShortcuts.at(i).url == url.trimmed()) {
            ws->startPageShortcuts.remove(i);
            emit startPageShortcutsChanged();
            emit workspacesChanged();
            scheduleSessionSave();
            return true;
        }
    }
    return false;
}

bool TabManager::isUrlOnStartPage(QString const& url, QString const& workspaceId) const
{
    QString const wsId = workspaceId.isEmpty() ? m_currentWorkspaceId : workspaceId;
    auto const* ws = workspaceById(wsId);
    if (!ws)
        return false;
    QString const normalized = normalize_start_page_shortcut_url(url);
    QString const target = normalized.isEmpty() ? url.trimmed() : normalized;
    if (target.isEmpty())
        return false;
    for (auto const& s : ws->startPageShortcuts) {
        if (s.url == target)
            return true;
    }
    return false;
}

QVariantList TabManager::startPageShortcutsForWorkspace(QString const& workspaceId) const
{
    QString const wsId = workspaceId.isEmpty() ? m_currentWorkspaceId : workspaceId;
    auto const* ws = workspaceById(wsId);
    if (!ws)
        return {};
    QVariantList out;
    out.reserve(ws->startPageShortcuts.size());
    for (auto const& s : ws->startPageShortcuts) {
        QVariantMap item;
        item.insert(QStringLiteral("url"), s.url);
        QString const host = displayHostForUrl(s.url);
        item.insert(QStringLiteral("host"), host);
        item.insert(QStringLiteral("title"), s.title.isEmpty() ? host : s.title);
        item.insert(QStringLiteral("faviconSource"), s.faviconSource);
        out.append(item);
    }
    return out;
}


} // namespace Ravel
