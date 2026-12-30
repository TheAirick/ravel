#include "model/DownloadGuard.h"

#include "engine/RavelWebApplication.h"
#include "engine/StringUtils.h"
#include "model/UrlDisplayParts.h"

#include <LibURL/Parser.h>
#include <LibWebView/Application.h>
#include <LibWebView/FileDownloader.h>

#include <QJSEngine>
#include <QMetaObject>
#include <QStringList>
#include <QTimer>
#include <QVariant>

#include <algorithm>
#include <iostream>
#include <iterator>

namespace Ravel {

// Watches downloads and the ones Allow fetched again, so active downloads protect tabs and failures show in the notice.
class DownloadGuardObserver final : public WebView::FileDownloaderObserver {
public:
    explicit DownloadGuardObserver(DownloadGuard* guard)
        : m_guard(guard)
    {
    }

    void download_added(WebView::FileDownloader::Download const& download) override
    {
        if (!m_guard)
            return;
        m_guard->handleDownloadAdded(
            download.id,
            qstring_from_ak_string(download.url.serialize()),
            WebView::FileDownloader::status_is_active(download.status));
    }

    void download_updated(WebView::FileDownloader::Download const& download) override
    {
        if (!m_guard || WebView::FileDownloader::status_is_active(download.status))
            return;
        bool const failed = download.status == WebView::FileDownloader::DownloadStatus::Failed;
        m_guard->handleDownloadFinished(download.id, failed, failed && download.downloaded_size == 0);
    }

    void download_removed(u64 id, WebView::IsPrivate) override
    {
        if (m_guard)
            m_guard->handleDownloadRemoved(id);
    }

private:
    QPointer<DownloadGuard> m_guard;
};

namespace {

// RAVEL_TRACE_DOWNLOADS=1: one stderr line per gate decision (for --verify-download-flood and bug reports).
bool traceOn()
{
    static bool const on = qEnvironmentVariableIntValue("RAVEL_TRACE_DOWNLOADS") == 1;
    return on;
}

char const* verdictName(DownloadGate::Verdict verdict)
{
    switch (verdict) {
    case DownloadGate::Verdict::Allow:
        return "save";
    case DownloadGate::Verdict::Hold:
        return "hold";
    case DownloadGate::Verdict::Block:
        return "block";
    case DownloadGate::Verdict::AgentBlock:
        return "agent-block";
    case DownloadGate::Verdict::Drop:
        return "drop";
    }
    return "?";
}

char const* whyName(DownloadGate::Why why)
{
    switch (why) {
    case DownloadGate::Why::Explicit:
        return "picked in Ravel";
    case DownloadGate::Why::Click:
        return "after a click";
    case DownloadGate::Why::FirstOnPage:
        return "the page's first";
    case DownloadGate::Why::KeepsFailing:
        return "its downloads keep failing";
    case DownloadGate::Why::SiteAllowed:
        return "site allowed";
    case DownloadGate::Why::SiteBlocked:
        return "site blocked";
    case DownloadGate::Why::Asked:
        return "asking";
    case DownloadGate::Why::PromptUp:
        return "prompt up";
    case DownloadGate::Why::OverCap:
        return "over the burst cap";
    case DownloadGate::Why::Agent:
        return "agent tab";
    case DownloadGate::Why::Unattributed:
        return "no open tab";
    }
    return "?";
}

}

DownloadGuard::DownloadGuard(QObject* parent)
    : QObject(parent)
{
    m_clock.start();
    installGateLookups();
}

void DownloadGuard::installGateLookups()
{
    m_gate.setPermissionLookup([this](QString const& site, bool isPrivate, int viewKey) {
        return permissionFor(site, isPrivate, viewKey);
    });
    m_gate.setAgentLookup([this](int tabId) {
        return isAgentTab(tabId);
    });
}

DownloadGuard::~DownloadGuard()
{
    detachFromWebApplication();
}

DownloadGuard* DownloadGuard::instance()
{
    static DownloadGuard* s_instance = new DownloadGuard();
    return s_instance;
}

DownloadGuard* DownloadGuard::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

qint64 DownloadGuard::now() const
{
    if (m_clockForTesting)
        return m_clockForTesting();
    return m_clock.elapsed();
}

void DownloadGuard::setTabManager(QObject* manager)
{
    if (m_tabManager == manager)
        return;
    if (m_tabManager)
        disconnect(m_tabManager, nullptr, this, nullptr);
    m_tabManager = manager;
    if (m_tabManager) {
        if (m_tabManager->metaObject()->indexOfSignal("tabClosed(int)") >= 0)
            connect(m_tabManager, SIGNAL(tabClosed(int)), this, SLOT(onTabClosed(int)));
        if (m_tabManager->metaObject()->indexOfSignal("privateSessionReset()") >= 0)
            connect(m_tabManager, SIGNAL(privateSessionReset()), this, SLOT(onPrivateSessionReset()));
    }
    emit tabManagerChanged();
}

void DownloadGuard::setSitePrefsStore(QObject* store)
{
    if (m_sitePrefsStore == store)
        return;
    if (m_sitePrefsStore)
        disconnect(m_sitePrefsStore, nullptr, this, nullptr);
    m_sitePrefsStore = store;
    if (m_sitePrefsStore && m_sitePrefsStore->metaObject()->indexOfSignal("prefsChanged()") >= 0)
        connect(m_sitePrefsStore, SIGNAL(prefsChanged()), this, SIGNAL(sitePermissionsChanged()));
    emit sitePrefsStoreChanged();
    ++m_permissionsRevision;
    emit sitePermissionsChanged();
}

void DownloadGuard::attachToWebApplication()
{
    if (!WebView::Application::is_initialized())
        return;
    QPointer<DownloadGuard> safeThis(this);
    RavelWebApplication::the().set_download_gate([safeThis](WebView::Application::DownloadOrigin const& origin, URL::URL const& url, ByteString const& suggestedFilename) {
        if (!safeThis)
            return true;
        return safeThis->decideDownload(qstring_from_ak_string(url.serialize()),
            QString::fromUtf8(suggestedFilename.characters(), static_cast<qsizetype>(suggestedFilename.length())),
            origin.is_private == WebView::IsPrivate::Yes,
            origin.view_id.has_value() ? static_cast<qint64>(*origin.view_id) : -1,
            origin.is_get);
    });
    if (!m_observer) {
        m_observer = std::make_unique<DownloadGuardObserver>(this);
    }
    if (traceOn())
        std::cerr << "ravel-shell: downloads trace: attached to the engine\n";
}

void DownloadGuard::detachFromWebApplication()
{
    m_observer.reset();
    if (WebView::Application::is_initialized())
        RavelWebApplication::the().set_download_gate({});
}

void DownloadGuard::registerView(QObject* view)
{
    if (!view || m_viewKeys.contains(view))
        return;
    int const key = m_nextViewKey++;
    m_viewKeys.insert(view, key);
    m_gate.addView(key, now());

    QMetaObject const* mo = view->metaObject();
    auto connectIf = [&](char const* signal, char const* signature, char const* slot) {
        if (mo->indexOfSignal(signature) >= 0)
            connect(view, signal, this, slot);
    };
    connectIf(SIGNAL(tabIdChanged()), "tabIdChanged()", SLOT(onViewTabIdChanged()));
    connectIf(SIGNAL(privateSessionChanged()), "privateSessionChanged()", SLOT(onViewPrivateChanged()));
    connectIf(SIGNAL(urlChanged()), "urlChanged()", SLOT(onViewUrlChanged()));
    connectIf(SIGNAL(aboutToNavigate()), "aboutToNavigate()", SLOT(onViewAboutToNavigate()));
    connectIf(SIGNAL(navigationStarted()), "navigationStarted()", SLOT(onViewNavigationStarted()));
    connectIf(SIGNAL(userGesture()), "userGesture()", SLOT(onViewUserGesture()));
    connect(view, &QObject::destroyed, this, &DownloadGuard::onViewDestroyed);

    // Whatever the view already has (tests, or a view registered late).
    QVariant const tabId = view->property("tabId");
    if (tabId.isValid())
        m_gate.setViewTabId(key, tabId.toInt());
    QVariant const isPrivate = view->property("privateSession");
    if (isPrivate.isValid())
        m_gate.setViewPrivate(key, isPrivate.toBool());
    QVariant const url = view->property("url");
    if (url.isValid() && !url.toString().isEmpty())
        m_gate.notePageUrl(key, url.toString(), now());
}

void DownloadGuard::movePage(QObject* from, QObject* to)
{
    int const fromKey = m_viewKeys.value(from, -1);
    int const toKey = m_viewKeys.value(to, -1);
    if (!m_gate.movePage(fromKey, toKey))
        return;
    m_notices.remove(toKey);
    if (auto const notice = m_notices.take(fromKey); !notice.isEmpty())
        m_notices.insert(toKey, notice);
    for (auto& refetch : m_refetches) {
        if (refetch.first == fromKey)
            refetch.first = toKey;
    }
    // Downloads of the page that was no tab until now.
    for (int& tabId : m_activeDownloadsById) {
        if (tabId < 0)
            tabId = m_gate.tabIdForView(toKey);
    }
    bumpPrompts();
}

QString DownloadGuard::debugState() const
{
    QStringList lines;
    lines << QStringLiteral("engine hooks %1").arg(m_observer ? QStringLiteral("attached") : QStringLiteral("not attached"));
    for (int const key : m_gate.viewKeys()) {
        auto const prompt = m_gate.prompt(key);
        lines << QStringLiteral("view %1: tab %2%3%4 site \"%5\" downloads %6 held %7")
                     .arg(key)
                     .arg(m_gate.tabIdForView(key))
                     .arg(m_gate.viewIsPrivate(key) ? QStringLiteral(" private") : QString())
                     .arg(m_gate.isViewAgent(key) ? QStringLiteral(" agent") : QString())
                     .arg(m_gate.viewIsPrivate(key) ? QString() : m_gate.viewSite(key))
                     .arg(m_gate.downloadCount(key))
                     .arg(prompt.count);
    }
    return lines.join(QLatin1Char('\n'));
}

int DownloadGuard::senderKey() const
{
    return m_viewKeys.value(sender(), -1);
}

void DownloadGuard::onViewTabIdChanged()
{
    int const key = senderKey();
    if (key >= 0)
        m_gate.setViewTabId(key, sender()->property("tabId").toInt());
}

void DownloadGuard::onViewPrivateChanged()
{
    int const key = senderKey();
    if (key >= 0)
        m_gate.setViewPrivate(key, sender()->property("privateSession").toBool());
}

void DownloadGuard::onViewUrlChanged()
{
    int const key = senderKey();
    if (key < 0)
        return;
    dropHeld(m_gate.notePageUrl(key, sender()->property("url").toString(), now()), QStringLiteral("the page moved to another site"));
}

void DownloadGuard::onViewAboutToNavigate()
{
    int const key = senderKey();
    if (key < 0)
        return;
    m_notices.remove(key);
    dropHeld(m_gate.noteUserNavigation(key, now()), QStringLiteral("the page was left"));
}

void DownloadGuard::onViewNavigationStarted()
{
    int const key = senderKey();
    if (key >= 0)
        dropHeld(m_gate.noteLoadStarted(key, now()), QStringLiteral("the page was left"));
}

void DownloadGuard::onViewUserGesture()
{
    int const key = senderKey();
    if (key >= 0)
        m_gate.noteUserGesture(key, now());
}

void DownloadGuard::onViewDestroyed(QObject* view)
{
    int const key = m_viewKeys.take(view);
    for (auto it = m_engineViewCache.begin(); it != m_engineViewCache.end();)
        it = it.value() == view ? m_engineViewCache.erase(it) : std::next(it);
    m_notices.remove(key);
    if (key > 0)
        dropHeld(m_gate.removeView(key), QStringLiteral("the tab closed"));
}

void DownloadGuard::onTabClosed(int tabId)
{
    for (auto it = m_activeDownloadsById.begin(); it != m_activeDownloadsById.end();)
        it = (it.value() == tabId) ? m_activeDownloadsById.erase(it) : std::next(it);
    m_pendingAllowedDownloads.erase(
        std::remove_if(m_pendingAllowedDownloads.begin(), m_pendingAllowedDownloads.end(),
            [tabId](PendingAllowedDownload const& p) { return p.tabId == tabId; }),
        m_pendingAllowedDownloads.end());
    m_testActiveDownloadTabs.remove(tabId);
    for (int const key : m_gate.viewKeysForTab(tabId))
        dropHeld(m_gate.noteUserNavigation(key, now()), QStringLiteral("the tab closed"));
}

void DownloadGuard::onPrivateSessionReset()
{
    // Drop unanswered requests too. A late click must never grant access or
    // restart a held download after the private session has ended.
    for (int const key : m_gate.viewKeys()) {
        if (!m_gate.viewIsPrivate(key))
            continue;
        m_gate.noteUserNavigation(key, now());
        m_notices.remove(key);
    }
    m_privatePermissions.clear();
    bumpPrompts();
    ++m_permissionsRevision;
    emit sitePermissionsChanged();
}

void DownloadGuard::dropHeld(QVector<DownloadGate::HeldDownload> const& dropped, QString const& why)
{
    if (dropped.isEmpty())
        return;
    std::cerr << "ravel-shell: downloads: dropped " << dropped.size() << " held download(s): "
              << why.toStdString() << '\n';
    bumpPrompts();
}

void DownloadGuard::bumpPrompts()
{
    ++m_revision;
    emit promptsChanged();
}

DownloadGuard::ExplicitDownloadScope::ExplicitDownloadScope(QObject* view)
{
    auto* guard = DownloadGuard::instance();
    m_previous = guard->m_explicitViewKey;
    int const key = guard->viewKeyFor(view);
    // A view the guard does not know still marks the download as the user's own.
    guard->m_explicitViewKey = key >= 0 ? key : 0;
}

DownloadGuard::ExplicitDownloadScope::~ExplicitDownloadScope()
{
    DownloadGuard::instance()->m_explicitViewKey = m_previous;
}

int DownloadGuard::viewKeyForEngineView(qint64 engineViewId) const
{
    if (engineViewId < 0)
        return -1;
    auto idOf = [](QObject* view) {
        bool ok = false;
        qint64 const id = view->property("engineViewId").toLongLong(&ok);
        return ok ? id : qint64 { -1 };
    };
    // Usually one lookup. A cached view is used only while it is still registered and still has
    // that engine view (a view gets a new one when its page view is created again); otherwise scan.
    if (QObject* cached = m_engineViewCache.value(engineViewId, nullptr);
        cached && m_viewKeys.contains(cached) && idOf(cached) == engineViewId)
        return m_viewKeys.value(cached);
    m_engineViewCache.remove(engineViewId);
    for (auto it = m_viewKeys.constBegin(); it != m_viewKeys.constEnd(); ++it) {
        if (it.key() && idOf(it.key()) == engineViewId) {
            m_engineViewCache.insert(engineViewId, it.key());
            return it.value();
        }
    }
    return -1;
}

bool DownloadGuard::decideDownload(QString const& url, QString const& filename, bool isPrivate, qint64 engineViewId, bool isGet)
{
    DownloadGate::Request request;
    request.url = url;
    request.filename = sanitize_download_filename(filename);
    request.isPrivate = isPrivate;
    request.isGet = isGet;
    request.viewKey = viewKeyForEngineView(engineViewId);
    // "Download Link": the scope names the view the user picked it in (0: a view the guard doesn't know).
    if (m_explicitViewKey >= 0) {
        request.explicitDownload = true;
        if (request.viewKey < 0 && m_explicitViewKey > 0)
            request.viewKey = m_explicitViewKey;
    }
    auto const decision = m_gate.decide(request, now());
    if (decision.verdict == DownloadGate::Verdict::Allow) {
        int const tabId = m_gate.tabIdForView(decision.viewKey); // -1: a page in Mini Ravel that is no tab
        if (decision.viewKey >= 0) {
            qint64 const t = now();
            m_pendingAllowedDownloads.erase(
                std::remove_if(m_pendingAllowedDownloads.begin(), m_pendingAllowedDownloads.end(),
                    [t](PendingAllowedDownload const& p) { return (t - p.atMs) > 30000; }),
                m_pendingAllowedDownloads.end());
            if (m_pendingAllowedDownloads.size() >= 128)
                m_pendingAllowedDownloads.removeFirst();
            m_pendingAllowedDownloads.append(PendingAllowedDownload { url, tabId, t, decision.pageId });
        }
    }
    if (traceOn())
        std::cerr << "ravel-shell: downloads trace: " << (isPrivate ? "private page" : "page") << " (engine view " << engineViewId
                  << ", view " << decision.viewKey << (isGet ? "" : ", POST") << "): " << verdictName(decision.verdict)
                  << ", " << whyName(decision.why) << '\n';
    reportDecision(decision, url);
    return decision.verdict == DownloadGate::Verdict::Allow;
}

void DownloadGuard::reportDecision(DownloadGate::Decision const& decision, QString const&)
{
    switch (decision.verdict) {
    case DownloadGate::Verdict::Hold: {
        auto const state = m_gate.prompt(decision.viewKey);
        if (state.count == 1 && !state.more) {
            std::cerr << "ravel-shell: downloads: holding downloads from "
                      << (m_gate.viewIsPrivate(decision.viewKey) || state.site.isEmpty() ? std::string("a page") : state.site.toStdString())
                      << (state.overCap ? " (over the burst cap)" : "") << " until the user answers\n";
        }
        // The engine is inside its own call: tell QML from the event loop.
        QPointer<DownloadGuard> safeThis(this);
        QTimer::singleShot(0, this, [safeThis]() {
            if (safeThis)
                safeThis->bumpPrompts();
        });
        break;
    }
    case DownloadGate::Verdict::AgentBlock:
        if (m_gate.agentBlockedCount(decision.viewKey) == 1)
            std::cerr << "ravel-shell: downloads: blocking more downloads in an agent tab\n";
        break;
    case DownloadGate::Verdict::Drop:
        std::cerr << "ravel-shell: downloads: dropped a download no open tab started: "
                  << "unknown page" << '\n';
        break;
    case DownloadGate::Verdict::Block:
    case DownloadGate::Verdict::Allow:
        break;
    }
}

void DownloadGuard::fetchNow(QString const& url, QString const& filename, bool isPrivate, int viewKey)
{
    if (m_fetchForTesting) {
        m_fetchForTesting(url, filename, isPrivate);
        return;
    }
    if (!WebView::Application::is_initialized())
        return;
    auto parsed = URL::Parser::basic_parse(ak_string_from_qstring(url));
    if (!parsed.has_value()) {
        addNotice(viewKey, { filename });
        return;
    }
    WebView::Application& app = RavelWebApplication::the();
    // Same resolver as any download (unique name in the Downloads folder, reserved until done).
    auto destination = app.default_path_for_downloaded_file(ak_byte_string_from_qstring(filename));
    if (destination.is_error()) {
        addNotice(viewKey, { filename });
        return;
    }
    int const tabId = m_gate.tabIdForView(viewKey);
    if (viewKey >= 0) {
        if (m_pendingAllowedDownloads.size() >= 128)
            m_pendingAllowedDownloads.removeFirst();
        m_pendingAllowedDownloads.append(PendingAllowedDownload { url, tabId, now() });
    }
    u64 const id = app.file_downloader().download_file(
        isPrivate ? WebView::IsPrivate::Yes : WebView::IsPrivate::No,
        *parsed,
        destination.release_value(),
        WebView::FileDownloader::MayReplaceDestination::No);
    if (viewKey >= 0)
        m_activeDownloadsById.insert(id, tabId);
    m_refetches.insert(id, { viewKey, filename });
    if (m_refetches.size() > 4096)
        m_refetches.erase(m_refetches.begin());
}

void DownloadGuard::handleDownloadAdded(quint64 downloadId, QString const& url, bool active)
{
    if (!active || m_activeDownloadsById.contains(downloadId))
        return;
    qint64 const t = now();
    for (qsizetype i = m_pendingAllowedDownloads.size() - 1; i >= 0; --i) {
        PendingAllowedDownload const& entry = m_pendingAllowedDownloads.at(i);
        if ((t - entry.atMs) > 30000)
            continue;
        if (entry.url == url) {
            m_activeDownloadsById.insert(downloadId, entry.tabId);
            if (entry.pageId != 0)
                m_pageByDownload.insert(downloadId, entry.pageId);
            m_pendingAllowedDownloads.removeAt(i);
            return;
        }
    }
}

void DownloadGuard::handleDownloadFinished(quint64 downloadId, bool failed, bool nothingSaved)
{
    m_activeDownloadsById.remove(downloadId);
    quint64 const pageId = m_pageByDownload.take(downloadId);
    if (failed && nothingSaved && m_gate.noteNothingSaved(pageId) && traceOn())
        std::cerr << "ravel-shell: downloads trace: a download failed with nothing saved; it doesn't count for its page\n";
    auto it = m_refetches.find(downloadId);
    if (it == m_refetches.end())
        return;
    auto const [viewKey, filename] = it.value();
    m_refetches.erase(it);
    if (failed)
        addNotice(viewKey, { filename });
}

void DownloadGuard::handleDownloadRemoved(quint64 downloadId)
{
    m_activeDownloadsById.remove(downloadId);
    m_pageByDownload.remove(downloadId);
}

void DownloadGuard::addNotice(int viewKey, QStringList const& files)
{
    if (viewKey < 0 || !m_gate.hasView(viewKey) || files.isEmpty())
        return;
    QStringList& list = m_notices[viewKey];
    for (QString const& file : files)
        list.append(sanitize_download_filename(file));
    // A page can't grow the list without limit.
    if (list.size() > DownloadGate::kHeldLimit)
        list = list.mid(list.size() - DownloadGate::kHeldLimit);
    std::cerr << "ravel-shell: downloads: " << files.size() << " file(s) from a page couldn't be saved; the page has to start them again\n";
    bumpPrompts();
}

int DownloadGuard::noticeCount(QObject* view) const
{
    return static_cast<int>(m_notices.value(m_viewKeys.value(view, -1)).size());
}

QStringList DownloadGuard::noticeFiles(QObject* view) const
{
    return m_notices.value(m_viewKeys.value(view, -1));
}

void DownloadGuard::dismissNotice(QObject* view)
{
    if (m_notices.remove(m_viewKeys.value(view, -1)) > 0)
        bumpPrompts();
}

bool DownloadGuard::promptPending(QObject* view) const
{
    return m_gate.prompt(m_viewKeys.value(view, -1)).pending;
}

QString DownloadGuard::promptSite(QObject* view) const
{
    int const key = m_viewKeys.value(view, -1);
    if (!m_gate.prompt(key).pending || m_gate.viewSite(key).isEmpty())
        return {};
    // The host the way the address bar shows it (punycode, so a look-alike name can't pass).
    return display_host_for_url(m_gate.viewPageUrl(key));
}

int DownloadGuard::promptCount(QObject* view) const
{
    return m_gate.prompt(m_viewKeys.value(view, -1)).count;
}

bool DownloadGuard::promptMore(QObject* view) const
{
    return m_gate.prompt(m_viewKeys.value(view, -1)).more;
}

void DownloadGuard::answerPrompt(QObject* view, bool allow)
{
    int const key = m_viewKeys.value(view, -1);
    if (key >= 0)
        applyAnswer(key, allow);
}

void DownloadGuard::applyAnswer(int viewKey, bool allow)
{
    auto const answer = m_gate.answerPrompt(viewKey, allow, now());
    if (!answer.ok)
        return;
    std::cerr << "ravel-shell: downloads: " << (allow ? "allowed " : "blocked ")
              << (allow ? answer.released.size() + answer.notFetchable.size() : answer.dropped.size()) << " held download(s) from "
              << (answer.isPrivate || answer.site.isEmpty() ? std::string("a page") : answer.site.toStdString()) << '\n';
    if (!answer.site.isEmpty())
        storePermission(answer.site, answer.isPrivate, answer.remembered, viewKey);
    for (auto const& held : answer.released)
        fetchNow(held.url, held.filename, held.isPrivate, viewKey);
    QStringList notSaved;
    for (auto const& held : answer.notFetchable)
        notSaved.append(held.filename);
    addNotice(viewKey, notSaved);
    bumpPrompts();
}

QString DownloadGuard::privateKey(QString const& site, int viewKey) const
{
    auto* view = m_viewKeys.key(viewKey, nullptr);
    auto const space = view ? view->property("workspaceId").toString()
                            : m_tabManager ? m_tabManager->property("activeWorkspaceId").toString() : QString();
    return space + QChar::Null + site;
}

AutoDownloadPermission DownloadGuard::permissionFor(QString const& site, bool isPrivate, int viewKey) const
{
    QString const key = site.trimmed().toLower();
    if (key.isEmpty())
        return AutoDownloadPermission::Ask;
    if (isPrivate)
        return m_privatePermissions.value(privateKey(key, viewKey), AutoDownloadPermission::Ask);
    if (!m_sitePrefsStore)
        return m_memoryPermissions.value(key, AutoDownloadPermission::Ask);
    QVariant value;
    QMetaObject::invokeMethod(m_sitePrefsStore.data(), "sitePref", Qt::DirectConnection,
        Q_RETURN_ARG(QVariant, value),
        Q_ARG(QString, key),
        Q_ARG(QString, QString::fromLatin1(kPermissionKey)),
        Q_ARG(QVariant, QVariant()));
    return autoDownloadPermissionFromString(value.toString());
}

void DownloadGuard::storePermission(QString const& site, bool isPrivate, AutoDownloadPermission permission, int viewKey)
{
    QString const key = site.trimmed().toLower();
    if (key.isEmpty())
        return;
    if (permissionFor(key, isPrivate, viewKey) == permission)
        return;
    if (isPrivate) {
        if (permission == AutoDownloadPermission::Ask)
            m_privatePermissions.remove(privateKey(key, viewKey));
        else
            m_privatePermissions.insert(privateKey(key, viewKey), permission);
    } else if (!m_sitePrefsStore) {
        if (permission == AutoDownloadPermission::Ask)
            m_memoryPermissions.remove(key);
        else
            m_memoryPermissions.insert(key, permission);
    } else if (permission == AutoDownloadPermission::Ask) {
        QMetaObject::invokeMethod(m_sitePrefsStore.data(), "removeSitePref", Qt::DirectConnection,
            Q_ARG(QString, key), Q_ARG(QString, QString::fromLatin1(kPermissionKey)));
    } else {
        QMetaObject::invokeMethod(m_sitePrefsStore.data(), "setSitePref", Qt::DirectConnection,
            Q_ARG(QString, key), Q_ARG(QString, QString::fromLatin1(kPermissionKey)),
            Q_ARG(QVariant, QVariant(autoDownloadPermissionToString(permission))));
    }
    std::cerr << "ravel-shell: downloads: automatic downloads for " << (isPrivate ? std::string("a private page") : key.toStdString()) << ": "
              << autoDownloadPermissionToString(permission).toStdString() << (isPrivate ? " (private, not saved)" : "") << '\n';
    ++m_permissionsRevision;
    emit sitePermissionsChanged();
}

QString DownloadGuard::sitePermission(QString const& siteKey, bool isPrivate) const
{
    return autoDownloadPermissionToString(permissionFor(siteKey, isPrivate));
}

void DownloadGuard::setSitePermission(QString const& siteKey, QString const& value, bool isPrivate)
{
    QString const key = siteKey.trimmed().toLower();
    if (key.isEmpty())
        return;
    AutoDownloadPermission const permission = autoDownloadPermissionFromString(value);
    storePermission(key, isPrivate, permission);
    if (permission == AutoDownloadPermission::Ask)
        return;
    // A prompt for this site that is up now gets the same answer.
    for (int const viewKey : m_gate.viewKeys()) {
        auto const state = m_gate.prompt(viewKey);
        if (state.pending && state.site == key && m_gate.viewIsPrivate(viewKey) == isPrivate
            && (!isPrivate || privateKey(key, viewKey) == privateKey(key)))
            applyAnswer(viewKey, permission == AutoDownloadPermission::Allow);
    }
}

void DownloadGuard::forgetOrigin(QString const& origin)
{
    // Downloads use origin keys, including scheme and non-default port.
    QString const site = siteKeyForUrl(origin);
    if (site.isEmpty())
        return;
    QString const suffix = QChar::Null + site;
    m_privatePermissions.removeIf([&](auto it) { return it.key().endsWith(suffix); });
    m_memoryPermissions.remove(site);
    bool dismissed = false;
    for (int key : m_gate.viewKeys()) {
        if (m_gate.viewSite(key) == site && m_gate.prompt(key).pending) {
            // Drop held files without remembering a Block or resetting the flood limit.
            m_gate.answerPrompt(key, false, now());
            dismissed = true;
        }
    }
    // Also clears persisted origin permissions and notifies permission observers.
    resetSitePermissions(site);
    if (dismissed)
        bumpPrompts();
}

void DownloadGuard::resetSitePermissions(QString const& siteKey, bool isPrivate)
{
    QString const key = siteKey.trimmed().toLower();
    if (key.isEmpty())
        return;
    if (isPrivate) {
        m_privatePermissions.remove(privateKey(key));
    } else if (!m_sitePrefsStore) {
        m_memoryPermissions.remove(key);
    } else {
        QStringList keys;
        QMetaObject::invokeMethod(m_sitePrefsStore.data(), "sitePrefKeys", Qt::DirectConnection,
            Q_RETURN_ARG(QStringList, keys), Q_ARG(QString, key));
        for (QString const& prefKey : keys) {
            if (prefKey.startsWith(QString::fromLatin1(kPermissionPrefix)))
                QMetaObject::invokeMethod(m_sitePrefsStore.data(), "removeSitePref", Qt::DirectConnection,
                    Q_ARG(QString, key), Q_ARG(QString, prefKey));
        }
    }
    ++m_permissionsRevision;
    emit sitePermissionsChanged();
}

bool DownloadGuard::isAgentTab(int tabId) const
{
    if (!m_tabManager || tabId < 0)
        return false;
    auto ask = [&](char const* method) {
        bool result = false;
        QMetaObject::invokeMethod(m_tabManager.data(), method, Qt::DirectConnection,
            Q_RETURN_ARG(bool, result), Q_ARG(int, tabId));
        return result;
    };
    if (ask("isTabEssential"))
        return false;
    if (ask("isTabAgentTakenOver"))
        return false;
    return ask("isTabAgentActive") || ask("isTabAgentOpened");
}

bool DownloadGuard::hasActiveDownloadForTab(int tabId) const
{
    if (tabId < 0)
        return false;
    if (m_testActiveDownloadTabs.contains(tabId))
        return true;
    for (auto it = m_activeDownloadsById.constBegin(); it != m_activeDownloadsById.constEnd(); ++it) {
        if (it.value() == tabId)
            return true;
    }
    return false;
}

bool DownloadGuard::hasActiveDownloadOutsideTabs() const
{
    return std::any_of(m_activeDownloadsById.cbegin(), m_activeDownloadsById.cend(), [](int tabId) { return tabId < 0; });
}

void DownloadGuard::setActiveDownloadForTabForTesting(int tabId, bool active)
{
    if (tabId < 0)
        return;
    if (active)
        m_testActiveDownloadTabs.insert(tabId);
    else
        m_testActiveDownloadTabs.remove(tabId);
}

void DownloadGuard::resetForTesting()
{
    m_gate = DownloadGate();
    installGateLookups();
    for (auto it = m_viewKeys.begin(); it != m_viewKeys.end(); ++it) {
        if (it.key())
            disconnect(it.key(), nullptr, this, nullptr);
    }
    m_viewKeys.clear();
    m_engineViewCache.clear();
    m_privatePermissions.clear();
    m_memoryPermissions.clear();
    m_explicitViewKey = -1;
    m_clockForTesting = {};
    m_fetchForTesting = {};
    m_activeDownloadsById.clear();
    m_pageByDownload.clear();
    m_pendingAllowedDownloads.clear();
    m_testActiveDownloadTabs.clear();
    m_refetches.clear();
    m_notices.clear();
    bumpPrompts();
}

}
