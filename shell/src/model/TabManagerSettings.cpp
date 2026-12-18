#include "model/TabManager.h"
#include "model/SettingsRoutes.h"
#include "model/UrlDisplayParts.h"

#include "config/FallbackLauncher.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"

#include <QDateTime>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

namespace Ravel {

QString TabManager::displayHostForUrl(QString const& rawUrl)
{
    return display_host_for_url(rawUrl);
}

QVariantMap TabManager::urlDisplayParts(QString const& rawUrl)
{
    return url_display_parts(rawUrl);
}

bool TabManager::isUrlInsecure(QString const& rawUrl)
{
    return rawUrl.trimmed().startsWith(QStringLiteral("http://"), Qt::CaseInsensitive);
}

QString TabManager::internalPageForUrl(QString const& url)
{
    return internal_page_for_url(url);
}

QString TabManager::internalSectionForUrl(QString const& url)
{
    if (internalPageForUrl(url) != QStringLiteral("settings"))
        return {};
    return settings_route_path(parse_settings_route(url));
}

QString TabManager::internalAnchorForUrl(QString const& url)
{
    if (internalPageForUrl(url) != QStringLiteral("settings"))
        return {};
    return parse_settings_route(url).anchor;
}

QString TabManager::settingsUrlForRoute(QString const& route)
{
    QString const trimmed = route.trimmed();
    if (!trimmed.isEmpty() && trimmed.contains(QLatin1Char(':')) && internalPageForUrl(trimmed) != QStringLiteral("settings"))
        return QStringLiteral("ravel://settings/general");
    return settings_url_for_route(parse_settings_route(trimmed));
}

QStringList TabManager::settingsPageSlugs()
{
    return settings_page_slugs();
}

bool TabManager::isInternalUrl(QString const& url)
{
    QString const trimmed = url.trimmed();
    if (trimmed.isEmpty())
        return false;
    if (trimmed.startsWith(QStringLiteral("ravel:"), Qt::CaseInsensitive))
        return true;
    return !internalPageForUrl(trimmed).isEmpty();
}

bool TabManager::isWebNavigableUrl(QString const& url)
{
    QString normalized;
    return FallbackLauncher::isLaunchableHttpUrl(url, normalized);
}

QString TabManager::normalizeInternalUrl(QString const& url)
{
    if (internalPageForUrl(url) != QStringLiteral("settings"))
        return url.trimmed();
    return settings_url_for_route(parse_settings_route(url));
}

void TabManager::applyInternalPageDefaults(TabEntry& entry) const
{
    QString const page = internalPageForUrl(entry.url);
    if (page != QStringLiteral("settings"))
        return;
    entry.internalPage = page;
    entry.url = normalizeInternalUrl(entry.url);
    entry.initialUrl = entry.url;
    entry.title = QStringLiteral("Settings");
    entry.faviconSource = QStringLiteral("qrc:/qt/qml/Ravel/Shell/icons/settings-tab.svg");
    if (auto const* cfg = effectiveConfig())
        entry.themeColor = cfg->accent();
    else
        entry.themeColor = QColor(QStringLiteral("#7AA2F7"));
    entry.isLoaded = true;
    entry.explicitlyUnloaded = false;
    entry.skipStartPage = true;
    entry.settingsHistory = { SettingsHistoryEntry { entry.url, 0.0, QString() } };
    entry.settingsHistoryIndex = 0;
    entry.canGoBack = false;
    entry.canGoForward = false;
}

int TabManager::openSettings(QString const& section, QString const& workspaceId)
{
    QString targetWorkspace = m_currentWorkspaceId;
    if (!workspaceId.isEmpty() && findWorkspaceIndexById(workspaceId) >= 0)
        targetWorkspace = workspaceId;

    if (targetWorkspace != m_currentWorkspaceId)
        switchWorkspace(targetWorkspace);

    QString const cleanSection = section.trimmed();

    // 1. Reuse existing Settings tab in the target Space.
    int foundId = -1;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == targetWorkspace && tab.internalPage == QStringLiteral("settings")) {
            foundId = tab.id;
            break;
        }
    }
    // 2. Otherwise reuse an Essential Settings tab globally.
    if (foundId < 0) {
        for (auto const& tab : m_tabs) {
            if (tab.isEssential && tab.internalPage == QStringLiteral("settings")) {
                foundId = tab.id;
                break;
            }
        }
    }

    if (foundId >= 0) {
        if (!cleanSection.isEmpty())
            settingsNavigate(foundId, cleanSection, true);
        activateTab(foundId);
        emit internalPageFocusRequested(foundId);
        return foundId;
    }

    int insertIdx = -1;
    auto const* cfg = effectiveConfig();
    if (cfg && cfg->newTabPosition() == QStringLiteral("top")) {
        insertIdx = static_cast<int>(m_tabs.size());
        for (int i = 0; i < m_tabs.size(); ++i) {
            auto const& t = m_tabs.at(i);
            if (!t.isEssential && !t.isPinned && t.workspaceId == targetWorkspace) {
                insertIdx = i;
                break;
            }
        }
    }

    CreateTabOptions opts;
    opts.url = settingsUrlForRoute(cleanSection);
    opts.activate = true;
    opts.insertIndex = insertIdx;
    opts.skipStartPage = true;
    opts.workspaceId = targetWorkspace;
    int const createdId = createTabInternal(opts);
    if (createdId >= 0)
        emit internalPageFocusRequested(createdId);
    return createdId;
}

bool TabManager::toggleSettings(QString const& section)
{
    auto const* active = tabById(m_activeTabId);
    if (active && active->internalPage == QStringLiteral("settings")) {
        QString const clean = section.trimmed();
        if (!clean.isEmpty() && active->url != settingsUrlForRoute(clean)) {
            settingsNavigate(active->id, clean, true);
            emit internalPageFocusRequested(active->id);
            return true;
        }
        // Switch back to the MRU awake previous non-Settings tab in the current Space (or Essential).
        bool const activeSandboxed = isWorkspaceSandboxed(m_currentWorkspaceId);
        int bestId = -1;
        qint64 bestStamp = 0;
        for (auto const& tab : m_tabs) {
            if (tab.id == m_activeTabId || tab.isDraftTab || tab.internalPage == QStringLiteral("settings"))
                continue;
            if (!tab.isEssential && tab.workspaceId != m_currentWorkspaceId)
                continue;
            if (tab.isEssential && activeSandboxed)
                continue;
            if (!tab.userVisited || !isTabAwake(tab) || isTabInCollapsedFolder(tab))
                continue;
            if (tab.lastVisitedMs > bestStamp) {
                bestStamp = tab.lastVisitedMs;
                bestId = tab.id;
            }
        }
        if (bestId >= 0) {
            activateTab(bestId);
            return false;
        }
        return true;
    }
    openSettings(section);
    return true;
}

void TabManager::setInternalPageSection(int tabId, QString const& section)
{
    settingsNavigate(tabId, section, true);
}

void TabManager::applySettingsHistoryUrl(int row, QString const& url)
{
    TabEntry& tab = m_tabs[row];
    bool const back = tab.settingsHistoryIndex > 0;
    bool const fwd = tab.settingsHistoryIndex >= 0 && tab.settingsHistoryIndex < tab.settingsHistory.size() - 1;
    bool const urlChanged = tab.url != url;
    bool const navChanged = tab.canGoBack != back || tab.canGoForward != fwd;
    tab.url = url;
    tab.initialUrl = url;
    tab.canGoBack = back;
    tab.canGoForward = fwd;
    if (!urlChanged && !navChanged)
        return;
    emitRowDataChanged(row, { UrlRole, InitialUrlRole, CanGoBackRole, CanGoForwardRole });
    if (m_activeTabId == tab.id)
        emit activeTabStateChanged();
    if (urlChanged) {
        emit structureChanged();
        scheduleSessionSave();
    }
}

bool TabManager::settingsNavigate(int tabId, QString const& route, bool push)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].internalPage != QStringLiteral("settings"))
        return false;
    QString const nextUrl = settingsUrlForRoute(route);
    TabEntry& tab = m_tabs[row];
    if (tab.settingsHistory.isEmpty() || tab.settingsHistoryIndex < 0 || tab.settingsHistoryIndex >= tab.settingsHistory.size()) {
        tab.settingsHistory = { SettingsHistoryEntry { tab.url, 0.0, QString() } };
        tab.settingsHistoryIndex = 0;
    }
    // Re-picking the current page never pushes (RAV-51 §3.2).
    if (tab.url == nextUrl)
        return false;
    emit settingsHistoryAboutToMove(tabId);
    int const rowAfter = findIndexById(tabId);
    if (rowAfter < 0)
        return false;
    TabEntry& t = m_tabs[rowAfter];
    if (push) {
        t.settingsHistory.resize(t.settingsHistoryIndex + 1);
        t.settingsHistory.append(SettingsHistoryEntry { nextUrl, 0.0, QString() });
        while (t.settingsHistory.size() > kSettingsHistoryCap)
            t.settingsHistory.removeFirst();
        t.settingsHistoryIndex = static_cast<int>(t.settingsHistory.size()) - 1;
    } else {
        t.settingsHistory[t.settingsHistoryIndex] = SettingsHistoryEntry { nextUrl, 0.0, QString() };
    }
    applySettingsHistoryUrl(rowAfter, nextUrl);
    return true;
}

bool TabManager::settingsBack(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].internalPage != QStringLiteral("settings") || m_tabs[row].settingsHistoryIndex <= 0)
        return false;
    emit settingsHistoryAboutToMove(tabId);
    int const rowAfter = findIndexById(tabId);
    if (rowAfter < 0 || m_tabs[rowAfter].settingsHistoryIndex <= 0)
        return false;
    TabEntry& t = m_tabs[rowAfter];
    t.settingsHistoryIndex -= 1;
    applySettingsHistoryUrl(rowAfter, t.settingsHistory.at(t.settingsHistoryIndex).url);
    return true;
}

bool TabManager::settingsForward(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].internalPage != QStringLiteral("settings")
        || m_tabs[row].settingsHistoryIndex >= m_tabs[row].settingsHistory.size() - 1) {
        return false;
    }
    emit settingsHistoryAboutToMove(tabId);
    int const rowAfter = findIndexById(tabId);
    if (rowAfter < 0 || m_tabs[rowAfter].settingsHistoryIndex >= m_tabs[rowAfter].settingsHistory.size() - 1)
        return false;
    TabEntry& t = m_tabs[rowAfter];
    t.settingsHistoryIndex += 1;
    applySettingsHistoryUrl(rowAfter, t.settingsHistory.at(t.settingsHistoryIndex).url);
    return true;
}

void TabManager::setSettingsLocalBack(int tabId, bool pending)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    TabEntry& tab = m_tabs[row];
    bool const next = pending && tab.internalPage == QStringLiteral("settings");
    if (tab.settingsLocalBack == next)
        return;
    tab.settingsLocalBack = next;
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
}

bool TabManager::settingsCanGoBack(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && tab->internalPage == QStringLiteral("settings") && tab->settingsHistoryIndex > 0;
}

bool TabManager::settingsCanGoForward(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && tab->internalPage == QStringLiteral("settings")
        && tab->settingsHistoryIndex >= 0 && tab->settingsHistoryIndex < tab->settingsHistory.size() - 1;
}

int TabManager::settingsHistoryLength(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? static_cast<int>(tab->settingsHistory.size()) : 0;
}

int TabManager::settingsHistoryIndex(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->settingsHistoryIndex : -1;
}

QVariantList TabManager::settingsHistoryEntries(int tabId) const
{
    QVariantList out;
    auto const* tab = tabById(tabId);
    if (!tab)
        return out;
    for (auto const& e : tab->settingsHistory) {
        QVariantMap m;
        m.insert(QStringLiteral("url"), e.url);
        m.insert(QStringLiteral("route"), internalSectionForUrl(e.url));
        m.insert(QStringLiteral("scrollY"), e.scrollY);
        m.insert(QStringLiteral("query"), e.query);
        out.append(m);
    }
    return out;
}

void TabManager::settingsSaveViewState(int tabId, qreal scrollY, QString const& query)
{
    auto* tab = mutableTabById(tabId);
    if (!tab || tab->settingsHistoryIndex < 0 || tab->settingsHistoryIndex >= tab->settingsHistory.size())
        return;
    auto& e = tab->settingsHistory[tab->settingsHistoryIndex];
    e.scrollY = std::max<qreal>(0.0, scrollY);
    e.query = query;
}

QVariantMap TabManager::settingsViewState(int tabId) const
{
    QVariantMap out;
    out.insert(QStringLiteral("scrollY"), 0.0);
    out.insert(QStringLiteral("query"), QString());
    auto const* tab = tabById(tabId);
    if (!tab || tab->settingsHistoryIndex < 0 || tab->settingsHistoryIndex >= tab->settingsHistory.size())
        return out;
    auto const& e = tab->settingsHistory.at(tab->settingsHistoryIndex);
    out.insert(QStringLiteral("scrollY"), e.scrollY);
    out.insert(QStringLiteral("query"), e.query);
    out.insert(QStringLiteral("url"), e.url);
    return out;
}

} // namespace Ravel
