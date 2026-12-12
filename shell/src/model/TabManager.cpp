#include "model/TabManager.h"

#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "engine/StringUtils.h"

#include <LibWebView/Application.h>

#include <QMetaObject>
#include <QUrl>

#include <algorithm>

namespace Ravel {

TabManager::TabManager(QObject* parent)
    : QAbstractListModel(parent)
{
}

TabManager::~TabManager()
{
    if (m_boundToWebApp) {
        RavelWebViewItem::setNewWebViewCallback({});
        if (WebView::Application::is_initialized())
            RavelWebApplication::the().set_open_url_in_new_tab_handler({});
    }
    for (auto& tab : m_tabs)
        disconnectTabConnections(tab);
}

int TabManager::rowCount(QModelIndex const& parent) const
{
    if (parent.isValid())
        return 0;
    return static_cast<int>(m_tabs.size());
}

QVariant TabManager::data(QModelIndex const& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_tabs.size())
        return {};

    TabEntry const& tab = m_tabs.at(index.row());
    switch (role) {
    case TabIdRole:
        return tab.id;
    case TitleRole:
        return tab.title;
    case UrlRole:
        return tab.url;
    case InitialUrlRole:
        return tab.initialUrl;
    case SkipStartPageRole:
        return tab.skipStartPage;
    case IsLoadingRole:
        return tab.isLoading;
    case LoadProgressRole:
        return tab.loadProgress;
    case CanGoBackRole:
        return tab.canGoBack;
    case CanGoForwardRole:
        return tab.canGoForward;
    case FaviconSourceRole:
        return tab.faviconSource;
    case ThemeColorRole:
        return tab.themeColor;
    case HoveredUrlRole:
        return tab.hoveredUrl;
    case IsActiveRole:
        return tab.isActive;
    case IsPinnedRole:
        return tab.isPinned;
    case GroupIdRole:
        return tab.groupId;
    case WorkspaceIdRole:
        return tab.workspaceId;
    default:
        return {};
    }
}

QHash<int, QByteArray> TabManager::roleNames() const
{
    return {
        { TabIdRole, QByteArrayLiteral("tabId") },
        { TitleRole, QByteArrayLiteral("title") },
        { UrlRole, QByteArrayLiteral("url") },
        { InitialUrlRole, QByteArrayLiteral("initialUrl") },
        { SkipStartPageRole, QByteArrayLiteral("skipStartPage") },
        { IsLoadingRole, QByteArrayLiteral("isLoading") },
        { LoadProgressRole, QByteArrayLiteral("loadProgress") },
        { CanGoBackRole, QByteArrayLiteral("canGoBack") },
        { CanGoForwardRole, QByteArrayLiteral("canGoForward") },
        { FaviconSourceRole, QByteArrayLiteral("faviconSource") },
        { ThemeColorRole, QByteArrayLiteral("themeColor") },
        { HoveredUrlRole, QByteArrayLiteral("hoveredUrl") },
        { IsActiveRole, QByteArrayLiteral("isActive") },
        { IsPinnedRole, QByteArrayLiteral("isPinned") },
        { GroupIdRole, QByteArrayLiteral("groupId") },
        { WorkspaceIdRole, QByteArrayLiteral("workspaceId") },
    };
}

int TabManager::findIndexById(int tabId) const
{
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs.at(i).id == tabId)
            return i;
    }
    return -1;
}

TabEntry* TabManager::mutableTabById(int tabId)
{
    int const idx = findIndexById(tabId);
    return idx >= 0 ? &m_tabs[idx] : nullptr;
}

TabEntry const* TabManager::tabAt(int index) const
{
    if (index < 0 || index >= m_tabs.size())
        return nullptr;
    return &m_tabs.at(index);
}

TabEntry const* TabManager::tabById(int tabId) const
{
    int const idx = findIndexById(tabId);
    return idx >= 0 ? &m_tabs.at(idx) : nullptr;
}

int TabManager::indexOfTab(int tabId) const
{
    return findIndexById(tabId);
}

int TabManager::activeIndex() const
{
    return findIndexById(m_activeTabId);
}

QString TabManager::activeTitle() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->title : QString();
}

QString TabManager::activeUrl() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->url : QString();
}

bool TabManager::activeIsLoading() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->isLoading : false;
}

qreal TabManager::activeLoadProgress() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->loadProgress : 0.0;
}

bool TabManager::activeCanGoBack() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->canGoBack : false;
}

bool TabManager::activeCanGoForward() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->canGoForward : false;
}

QString TabManager::activeHoveredUrl() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->hoveredUrl : QString();
}

QString TabManager::activePresentationMode() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->presentationMode : QStringLiteral("none");
}

QString TabManager::activeFaviconSource() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->faviconSource : QString();
}

RavelWebViewItem* TabManager::activeWebView() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->webView.data() : nullptr;
}

int TabManager::createTab(QString const& url, bool activate, int insertIndex, bool skipStartPage)
{
    int const row = (insertIndex < 0 || insertIndex > m_tabs.size())
        ? static_cast<int>(m_tabs.size())
        : insertIndex;

    bool const shouldActivate = activate || m_tabs.isEmpty();
    int const prevActiveRow = shouldActivate ? findIndexById(m_activeTabId) : -1;

    TabEntry entry;
    entry.id = m_nextTabId++;
    entry.initialUrl = url.trimmed();
    entry.url = entry.initialUrl;
    entry.title = entry.initialUrl.isEmpty() ? QStringLiteral("New Tab") : displayHostForUrl(entry.initialUrl);
    if (entry.title.isEmpty())
        entry.title = QStringLiteral("New Tab");
    entry.skipStartPage = skipStartPage;
    entry.isActive = shouldActivate;

    if (shouldActivate && prevActiveRow >= 0) {
        m_tabs[prevActiveRow].isActive = false;
        emitRowDataChanged(prevActiveRow, { IsActiveRole });
    }

    beginInsertRows(QModelIndex(), row, row);
    m_tabs.insert(row, entry);
    endInsertRows();

    emit countChanged();

    if (shouldActivate) {
        m_activeTabId = entry.id;
        emit activeTabChanged();
        emit activeTabStateChanged();
    }

    emit tabCreated(entry.id, shouldActivate);
    return entry.id;
}

int TabManager::computeSpawnInsertIndex(int sourceTabId, QString& outGroupId, QString& outWorkspaceId) const
{
    outGroupId.clear();
    outWorkspaceId = QStringLiteral("default");

    int const sourceIdx = findIndexById(sourceTabId);
    if (sourceIdx < 0)
        return static_cast<int>(m_tabs.size());

    TabEntry const& source = m_tabs.at(sourceIdx);
    outWorkspaceId = source.workspaceId;

    // Spec §4.2: if the source is Pinned, new tabs go to the top of Today (after pinned tabs)
    // and do NOT inherit the pinned folder.
    if (source.isPinned) {
        int insertAt = 0;
        while (insertAt < m_tabs.size() && m_tabs.at(insertAt).isPinned)
            ++insertAt;
        return insertAt;
    }

    // Inherit the source's Today Tab Group and append after any existing tabs already
    // spawned directly from this source (Firefox-style reading order).
    outGroupId = source.groupId;
    int insertAt = sourceIdx + 1;
    while (insertAt < m_tabs.size() && m_tabs.at(insertAt).spawnedFromTabId == sourceTabId)
        ++insertAt;
    return insertAt;
}

int TabManager::openUrlFromSource(QString const& url, bool activate, int sourceTabId, bool skipStartPage)
{
    QString groupId;
    QString workspaceId;
    int const insertIdx = computeSpawnInsertIndex(sourceTabId, groupId, workspaceId);
    int const newId = createTab(url, activate, insertIdx, skipStartPage);
    int const row = findIndexById(newId);
    if (row >= 0) {
        m_tabs[row].groupId = groupId;
        m_tabs[row].workspaceId = workspaceId;
        if (sourceTabId > 0) {
            auto const* source = tabById(sourceTabId);
            if (source && !source->isPinned)
                m_tabs[row].spawnedFromTabId = sourceTabId;
        }
        emitRowDataChanged(row, { GroupIdRole, WorkspaceIdRole });
    }
    return newId;
}

bool TabManager::activateTab(int tabId)
{
    int const targetRow = findIndexById(tabId);
    if (targetRow < 0)
        return false;
    if (m_activeTabId == tabId)
        return true;

    int const prevRow = findIndexById(m_activeTabId);
    if (prevRow >= 0) {
        m_tabs[prevRow].isActive = false;
        emitRowDataChanged(prevRow, { IsActiveRole });
    }

    m_tabs[targetRow].isActive = true;
    m_activeTabId = tabId;
    emitRowDataChanged(targetRow, { IsActiveRole });

    emit activeTabChanged();
    emit activeTabStateChanged();
    return true;
}

bool TabManager::activateTabAt(int index)
{
    if (index < 0 || index >= m_tabs.size())
        return false;
    return activateTab(m_tabs.at(index).id);
}

bool TabManager::closeTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;

    bool const wasActive = (m_activeTabId == tabId);
    disconnectTabConnections(m_tabs[row]);
    if (m_tabs[row].webView)
        m_tabs[row].webView->shutdown();

    beginRemoveRows(QModelIndex(), row, row);
    m_tabs.remove(row);
    endRemoveRows();

    emit countChanged();
    emit tabClosed(tabId);

    if (m_tabs.isEmpty()) {
        m_activeTabId = -1;
        // Keep the browser alive with a fresh welcome tab when the last tab closes.
        createTab(QString(), true);
        return true;
    }

    if (wasActive) {
        int const nextRow = std::min(row, static_cast<int>(m_tabs.size()) - 1);
        m_activeTabId = -1;
        activateTab(m_tabs.at(nextRow).id);
    }

    return true;
}

void TabManager::cycleNextTab()
{
    if (m_tabs.size() <= 1)
        return;
    int const current = activeIndex();
    int const next = (current < 0) ? 0 : (current + 1) % static_cast<int>(m_tabs.size());
    activateTabAt(next);
}

void TabManager::cyclePreviousTab()
{
    if (m_tabs.size() <= 1)
        return;
    int const current = activeIndex();
    int const n = static_cast<int>(m_tabs.size());
    int const prev = (current <= 0) ? (n - 1) : (current - 1);
    activateTabAt(prev);
}

void TabManager::navigateActive(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return;
    if (m_tabs.isEmpty()) {
        createTab(trimmed, true);
        return;
    }
    if (auto* view = activeWebView()) {
        view->loadUrl(trimmed);
        return;
    }
    // Headless/model-only fallback when no QML RavelWebViewItem is attached yet.
    int const row = activeIndex();
    if (row >= 0) {
        m_tabs[row].url = trimmed;
        m_tabs[row].initialUrl = trimmed;
        emitRowDataChanged(row, { UrlRole, InitialUrlRole });
        emit activeTabStateChanged();
    }
}

void TabManager::loadStartPageActive()
{
    if (auto* view = activeWebView())
        view->loadStartPage();
}

void TabManager::goBack()
{
    if (auto* view = activeWebView())
        view->goBack();
}

void TabManager::goForward()
{
    if (auto* view = activeWebView())
        view->goForward();
}

void TabManager::reload()
{
    if (auto* view = activeWebView())
        view->reload();
}

void TabManager::stop()
{
    if (auto* view = activeWebView())
        view->stopLoading();
}

void TabManager::setTabPinned(int tabId, bool pinned)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].isPinned == pinned)
        return;
    m_tabs[row].isPinned = pinned;
    emitRowDataChanged(row, { IsPinnedRole });
}

void TabManager::setTabGroup(int tabId, QString const& groupId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].groupId == groupId)
        return;
    m_tabs[row].groupId = groupId;
    emitRowDataChanged(row, { GroupIdRole });
}

void TabManager::disconnectTabConnections(TabEntry& entry)
{
    for (auto const& conn : entry.connections)
        QObject::disconnect(conn);
    entry.connections.clear();
}

void TabManager::attachWebView(int tabId, RavelWebViewItem* view)
{
    if (!view)
        return;
    auto* entry = mutableTabById(tabId);
    if (!entry)
        return;
    if (entry->webView == view)
        return;

    disconnectTabConnections(*entry);
    entry->webView = view;

    auto connectProp = [&](auto signal, auto handler) {
        entry->connections.append(QObject::connect(view, signal, this, handler));
    };

    connectProp(&RavelWebViewItem::titleChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        QString const t = view->title().isEmpty()
            ? (view->url().isEmpty() ? QStringLiteral("New Tab") : displayHostForUrl(view->url()))
            : view->title();
        if (m_tabs[row].title != t) {
            m_tabs[row].title = t;
            emitRowDataChanged(row, { TitleRole });
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
        }
    });

    connectProp(&RavelWebViewItem::urlChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].url != view->url()) {
            m_tabs[row].url = view->url();
            emitRowDataChanged(row, { UrlRole });
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
        }
    });

    connectProp(&RavelWebViewItem::isLoadingChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].isLoading != view->isLoading()) {
            m_tabs[row].isLoading = view->isLoading();
            emitRowDataChanged(row, { IsLoadingRole });
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
        }
    });

    connectProp(&RavelWebViewItem::loadProgressChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        m_tabs[row].loadProgress = view->loadProgress();
        emitRowDataChanged(row, { LoadProgressRole });
        if (m_activeTabId == tabId)
            emit activeTabStateChanged();
    });

    connectProp(&RavelWebViewItem::canGoBackChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].canGoBack != view->canGoBack()) {
            m_tabs[row].canGoBack = view->canGoBack();
            emitRowDataChanged(row, { CanGoBackRole });
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
        }
    });

    connectProp(&RavelWebViewItem::canGoForwardChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].canGoForward != view->canGoForward()) {
            m_tabs[row].canGoForward = view->canGoForward();
            emitRowDataChanged(row, { CanGoForwardRole });
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
        }
    });

    connectProp(&RavelWebViewItem::faviconSourceChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].faviconSource != view->faviconSource()) {
            m_tabs[row].faviconSource = view->faviconSource();
            emitRowDataChanged(row, { FaviconSourceRole });
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
        }
    });

    connectProp(&RavelWebViewItem::themeColorChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].themeColor != view->themeColor()) {
            m_tabs[row].themeColor = view->themeColor();
            emitRowDataChanged(row, { ThemeColorRole });
        }
    });

    connectProp(&RavelWebViewItem::hoveredUrlChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].hoveredUrl != view->hoveredUrl()) {
            m_tabs[row].hoveredUrl = view->hoveredUrl();
            emitRowDataChanged(row, { HoveredUrlRole });
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
        }
    });

    connectProp(&RavelWebViewItem::presentationModeChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].presentationMode != view->presentationMode()) {
            m_tabs[row].presentationMode = view->presentationMode();
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
        }
    });

    connectProp(&RavelWebViewItem::activateRequested, [this, tabId]() {
        activateTab(tabId);
    });

    connectProp(&RavelWebViewItem::closeRequested, [this, tabId]() {
        QMetaObject::invokeMethod(
            this,
            [this, tabId]() { closeTab(tabId); },
            Qt::QueuedConnection);
    });

    syncTabFromWebView(tabId, view);
    if (m_activeTabId == tabId)
        emit activeTabChanged();
}

void TabManager::detachWebView(int tabId, RavelWebViewItem* view)
{
    auto* entry = mutableTabById(tabId);
    if (!entry || entry->webView != view)
        return;
    disconnectTabConnections(*entry);
    entry->webView = nullptr;
    if (m_activeTabId == tabId)
        emit activeTabChanged();
}

void TabManager::syncTabFromWebView(int tabId, RavelWebViewItem* view)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !view)
        return;

    auto& tab = m_tabs[row];
    if (!view->title().isEmpty())
        tab.title = view->title();
    if (!view->url().isEmpty())
        tab.url = view->url();
    tab.isLoading = view->isLoading();
    tab.loadProgress = view->loadProgress();
    tab.canGoBack = view->canGoBack();
    tab.canGoForward = view->canGoForward();
    tab.faviconSource = view->faviconSource();
    tab.themeColor = view->themeColor();
    tab.hoveredUrl = view->hoveredUrl();
    tab.presentationMode = view->presentationMode();

    emitRowDataChanged(row, {
        TitleRole,
        UrlRole,
        IsLoadingRole,
        LoadProgressRole,
        CanGoBackRole,
        CanGoForwardRole,
        FaviconSourceRole,
        ThemeColorRole,
        HoveredUrlRole,
    });
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
}

int TabManager::tabIdForPageView(WebView::ViewImplementation const* pageView) const
{
    if (!pageView)
        return -1;
    for (auto const& tab : m_tabs) {
        if (tab.webView && tab.webView->pageViewPtr() == pageView)
            return tab.id;
    }
    return -1;
}

void TabManager::bindToWebApplication()
{
    if (m_boundToWebApp)
        return;
    m_boundToWebApp = true;

    RavelWebViewItem::setNewWebViewCallback(
        [this](int sourceTabId, bool activate, WebView::CanonicalTraversable& traversable) -> String {
            RavelWebViewItem::setPendingParentTraversable(&traversable);
            int const newTabId = openUrlFromSource(QString(), activate, sourceTabId, /*skipStartPage=*/true);
            RavelWebViewItem::setPendingParentTraversable(nullptr);
            auto const* entry = tabById(newTabId);
            if (entry && entry->webView)
                return entry->webView->pageViewHandle();
            return {};
        });

    if (!WebView::Application::is_initialized())
        return;

    RavelWebApplication::the().set_open_url_in_new_tab_handler(
        [this](URL::URL const& url, Web::HTML::ActivateTab activate_tab, WebView::ViewImplementation const* source_view) {
            QString const serialized = qstring_from_ak_string(url.serialize());
            bool const activate = (activate_tab == Web::HTML::ActivateTab::Yes);
            int const sourceId = tabIdForPageView(source_view);
            QMetaObject::invokeMethod(
                this,
                [this, serialized, activate, sourceId]() {
                    openUrlFromSource(serialized, activate, sourceId, /*skipStartPage=*/false);
                },
                Qt::QueuedConnection);
        });
}

void TabManager::focusActiveWebView()
{
    if (auto* view = activeWebView())
        view->forceActiveFocus();
}

void TabManager::emitRowDataChanged(int row, QList<int> const& roles)
{
    if (row < 0 || row >= m_tabs.size())
        return;
    QModelIndex const idx = index(row, 0);
    emit dataChanged(idx, idx, roles);
}

QString TabManager::displayHostForUrl(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty() || trimmed == QStringLiteral("about:blank"))
        return {};
    if (trimmed.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive))
        return QStringLiteral("data");

    QUrl const parsed = QUrl::fromUserInput(trimmed);
    QString host = parsed.host();
    if (!host.isEmpty()) {
        if (host.startsWith(QStringLiteral("www."), Qt::CaseInsensitive) && host.size() > 4)
            host = host.mid(4);
        return host;
    }

    if (parsed.isLocalFile())
        return parsed.fileName().isEmpty() ? QStringLiteral("file") : parsed.fileName();

    return trimmed;
}

bool TabManager::isUrlInsecure(QString const& rawUrl)
{
    return rawUrl.trimmed().startsWith(QStringLiteral("http://"), Qt::CaseInsensitive);
}

}
