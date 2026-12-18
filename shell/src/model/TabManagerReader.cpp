#include "model/TabManager.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "reader/ReaderArticleModel.h"
#include "reader/ReaderExtractor.h"

#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

namespace Ravel {

QString TabManager::stripUrlFragment(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    qsizetype const hash = trimmed.indexOf(QLatin1Char('#'));
    return hash >= 0 ? trimmed.left(hash) : trimmed;
}

QString TabManager::urlOrigin(QString const& rawUrl)
{
    QUrl const u(rawUrl.trimmed(), QUrl::TolerantMode);
    if (!u.isValid() || u.isRelative())
        return {};
    QString const scheme = u.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    QString host = u.host(QUrl::FullyEncoded).trimmed().toLower();
    if (host.isEmpty())
        return {};
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        host = QLatin1Char('[') + host + QLatin1Char(']');
    int const port = u.port(-1);
    bool const isDefaultPort = (port == -1)
        || (scheme == QStringLiteral("http") && port == 80)
        || (scheme == QStringLiteral("https") && port == 443);
    if (isDefaultPort)
        return scheme + QStringLiteral("://") + host;
    return scheme + QStringLiteral("://") + host + QLatin1Char(':') + QString::number(port);
}

bool TabManager::isReaderAvailableForTab(TabEntry const& tab, QString* unavailableCodeOut) const
{
    auto setCode = [&](QString const& code) {
        if (unavailableCodeOut)
            *unavailableCodeOut = code;
        return false;
    };

    if (!tab.internalPage.isEmpty() || !ReaderExtractor::isEligibleUrl(tab.url))
        return setCode(QStringLiteral("not-web"));
    if (!tab.isLoaded)
        return setCode(QStringLiteral("unloaded"));
    if (tab.isInPip)
        return setCode(QStringLiteral("pip"));
    if (tab.htmlFullscreen)
        return setCode(QStringLiteral("fullscreen"));
    RavelConfig const* cfg = effectiveConfig();
    if (cfg && cfg->automationEnabled() && tab.agentActive)
        return setCode(QStringLiteral("agent"));
    if (!tab.webView && !m_readerExtractHook)
        return setCode(QStringLiteral("not-web"));
    if (unavailableCodeOut)
        unavailableCodeOut->clear();
    return true;
}

QString TabManager::activeReaderState() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->readerState : QStringLiteral("off");
}

bool TabManager::activeReaderOn() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab && tab->readerState == QStringLiteral("on");
}

int TabManager::activeReaderMinutes() const
{
    auto const* tab = tabById(m_activeTabId);
    if (!tab || tab->readerState != QStringLiteral("on") || !tab->readerModel)
        return 0;
    return tab->readerModel->article().readingMinutes;
}

bool TabManager::activeReaderAvailable() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab && isReaderAvailableForTab(*tab);
}

bool TabManager::activeReaderUnavailableHere() const
{
    auto const* tab = tabById(m_activeTabId);
    if (!tab || tab->readerUnavailableUrl.isEmpty())
        return false;
    return stripUrlFragment(tab->url) == tab->readerUnavailableUrl;
}

QString TabManager::activeReaderUnavailableReason() const
{
    auto const* tab = tabById(m_activeTabId);
    if (!tab)
        return QStringLiteral("not-web");
    QString code;
    isReaderAvailableForTab(*tab, &code);
    return code;
}

void TabManager::clearReaderModelSilent(TabEntry& entry)
{
    ++entry.readerRequestSeq;
    entry.readerState = QStringLiteral("off");
    if (entry.readerModel) {
        ReaderArticleModel* old = entry.readerModel.data();
        entry.readerModel = nullptr;
        old->deleteLater();
    }
    entry.readerUrlNoFragment.clear();
    entry.readerNavGen = 0;
    entry.readerView = nullptr;
}

QObject* TabManager::readerArticleModel(int tabId) const
{
    auto const* tab = tabById(tabId);
    if (!tab || tab->readerState != QStringLiteral("on"))
        return nullptr;
    return tab->readerModel.data();
}

bool TabManager::toggleReaderModeActive()
{
    return toggleReaderMode(m_activeTabId);
}

bool TabManager::toggleReaderMode(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;
    QString const state = m_tabs[row].readerState;
    if (state == QStringLiteral("on")) {
        exitReaderMode(tabId, QStringLiteral("user"));
        return true;
    }
    if (state == QStringLiteral("loading")) {
        ++m_tabs[row].readerRequestSeq;
        m_tabs[row].readerState = QStringLiteral("off");
        m_tabs[row].readerUrlNoFragment.clear();
        m_tabs[row].readerNavGen = 0;
        m_tabs[row].readerView = nullptr;
        emitRowDataChanged(row, { ReaderStateRole, ReaderOnRole });
        if (m_activeTabId == tabId)
            emit activeTabStateChanged();
        return true;
    }
    return enterReaderMode(tabId);
}

bool TabManager::enterReaderMode(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;
    TabEntry& entry = m_tabs[row];
    if (entry.readerState != QStringLiteral("off"))
        return false;
    if (!isReaderAvailableForTab(entry))
        return false;

    QString const urlSnapshot = entry.url;
    QString const urlNoFragSnapshot = stripUrlFragment(urlSnapshot);
    QString const originSnapshot = urlOrigin(urlSnapshot);
    if (originSnapshot.isEmpty())
        return false;

    RavelWebViewItem* viewSnapshot = entry.webView.data();
    quint64 const navGenSnapshot = viewSnapshot
        ? viewSnapshot->navigationGeneration()
        : m_testNavGenOverrides.value(tabId, 0);
    quint64 const requestSeq = ++entry.readerRequestSeq;

    entry.readerState = QStringLiteral("loading");
    entry.readerUrlNoFragment = urlNoFragSnapshot;
    entry.readerNavGen = navGenSnapshot;
    entry.readerView = viewSnapshot;

    emitRowDataChanged(row, { ReaderStateRole, ReaderOnRole });
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();

    QPointer<TabManager> safeSelf(this);
    if (m_readerExtractHook) {
        m_readerExtractHook(tabId,
            [safeSelf, tabId, requestSeq, navGenSnapshot, urlSnapshot, urlNoFragSnapshot, originSnapshot, viewSnapshot](QString rawJson) {
                if (!safeSelf)
                    return;
                safeSelf->handleReaderExtractionResult(
                    tabId, requestSeq, navGenSnapshot, urlSnapshot, urlNoFragSnapshot, originSnapshot, viewSnapshot, rawJson);
            });
        return true;
    }

    if (!viewSnapshot) {
        entry.readerState = QStringLiteral("off");
        emitRowDataChanged(row, { ReaderStateRole, ReaderOnRole });
        if (m_activeTabId == tabId)
            emit activeTabStateChanged();
        return false;
    }

    viewSnapshot->extractReaderArticle(
        [safeSelf, tabId, requestSeq, navGenSnapshot, urlSnapshot, urlNoFragSnapshot, originSnapshot, viewSnapshot](
            QString rawJson, quint64 cbNavGen, QString cbUrl) {
            if (!safeSelf)
                return;
            if (cbNavGen != navGenSnapshot || stripUrlFragment(cbUrl) != urlNoFragSnapshot) {
                safeSelf->resetStaleReaderLoading(tabId, requestSeq);
                return;
            }
            safeSelf->handleReaderExtractionResult(
                tabId, requestSeq, navGenSnapshot, urlSnapshot, urlNoFragSnapshot, originSnapshot, viewSnapshot, rawJson);
        });
    return true;
}

void TabManager::resetStaleReaderLoading(int tabId, quint64 requestSeq)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    TabEntry& entry = m_tabs[row];
    if (entry.readerState != QStringLiteral("loading") || entry.readerRequestSeq != requestSeq)
        return;
    entry.readerState = QStringLiteral("off");
    entry.readerUrlNoFragment.clear();
    entry.readerNavGen = 0;
    entry.readerView = nullptr;
    emitRowDataChanged(row, { ReaderStateRole, ReaderOnRole });
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
}

void TabManager::handleReaderExtractionResult(
    int tabId,
    quint64 requestSeq,
    quint64 navGenSnapshot,
    QString const& urlSnapshot,
    QString const& urlNoFragmentSnapshot,
    QString const& originSnapshot,
    RavelWebViewItem* viewSnapshot,
    QString const& rawJson)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    TabEntry& entry = m_tabs[row];
    if (entry.readerState != QStringLiteral("loading") || entry.readerRequestSeq != requestSeq)
        return;
    if (entry.webView.data() != viewSnapshot) {
        resetStaleReaderLoading(tabId, requestSeq);
        return;
    }
    quint64 const currentNavGen = entry.webView
        ? entry.webView->navigationGeneration()
        : m_testNavGenOverrides.value(tabId, 0);
    if (currentNavGen != navGenSnapshot) {
        resetStaleReaderLoading(tabId, requestSeq);
        return;
    }
    if (urlOrigin(entry.url) != originSnapshot || stripUrlFragment(entry.url) != urlNoFragmentSnapshot) {
        resetStaleReaderLoading(tabId, requestSeq);
        return;
    }
    if (!isReaderAvailableForTab(entry)) {
        resetStaleReaderLoading(tabId, requestSeq);
        return;
    }

    QElapsedTimer parseTimer;
    parseTimer.start();
    ReaderResult res;
    if (rawJson.isEmpty()) {
        res.ok = false;
        res.reason = QStringLiteral("timeout");
    } else {
        res = ReaderExtractor::parse(rawJson, urlSnapshot);
    }
    m_lastReaderParseMs = parseTimer.elapsed();

    if (!res.ok) {
        entry.readerState = QStringLiteral("off");
        entry.readerUrlNoFragment.clear();
        entry.readerNavGen = 0;
        entry.readerView = nullptr;
        entry.readerUnavailableUrl = urlNoFragmentSnapshot;
        entry.readerUnavailableReason = res.reason.isEmpty() ? QStringLiteral("error") : res.reason;
        emitRowDataChanged(row, { ReaderStateRole, ReaderOnRole });
        if (m_activeTabId == tabId)
            emit activeTabStateChanged();
        emit readerUnavailable(tabId, entry.readerUnavailableReason);
        return;
    }

    if (entry.readerModel) {
        ReaderArticleModel* old = entry.readerModel.data();
        entry.readerModel = nullptr;
        old->deleteLater();
    }

    auto* model = new ReaderArticleModel(std::move(res.article), this);
    QQmlEngine::setObjectOwnership(model, QQmlEngine::CppOwnership);
    entry.readerModel = model;
    entry.readerState = QStringLiteral("on");
    entry.readerUnavailableUrl.clear();
    entry.readerUnavailableReason.clear();

    emitRowDataChanged(row, { ReaderStateRole, ReaderOnRole });
    if (m_activeTabId == tabId) {
        emit activeTabStateChanged();
        emit readerFocusRequested(tabId);
    }
}

void TabManager::exitReaderMode(int tabId, QString const& cause)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    TabEntry& entry = m_tabs[row];
    if (entry.readerState == QStringLiteral("off"))
        return;

    bool const wasOn = (entry.readerState == QStringLiteral("on"));
    bool focusWasInReader = false;
    if (wasOn && m_activeTabId == tabId && entry.webView && entry.webView->window()) {
        QString const overlayName = QStringLiteral("readerOverlay_%1").arg(tabId);
        for (QQuickItem* cur = entry.webView->window()->activeFocusItem(); cur != nullptr; cur = cur->parentItem()) {
            if (cur->objectName() == overlayName) {
                focusWasInReader = true;
                break;
            }
        }
    }

    ++entry.readerRequestSeq;
    entry.readerState = QStringLiteral("off");
    if (entry.readerModel) {
        ReaderArticleModel* old = entry.readerModel.data();
        entry.readerModel = nullptr;
        old->deleteLater();
    }
    entry.readerUrlNoFragment.clear();
    entry.readerNavGen = 0;
    entry.readerView = nullptr;

    emitRowDataChanged(row, { ReaderStateRole, ReaderOnRole });
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit readerExited(tabId, cause);

    if (wasOn && m_activeTabId == tabId && entry.isLoaded && (cause == QStringLiteral("user") || focusWasInReader))
        focusActiveWebView();
}

void TabManager::setReaderExtractHookForTesting(std::function<void(int tabId, std::function<void(QString)>)> hook)
{
    m_readerExtractHook = std::move(hook);
}


} // namespace Ravel
