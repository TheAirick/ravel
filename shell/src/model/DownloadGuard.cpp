#include "model/DownloadGuard.h"

#include "engine/RavelWebApplication.h"
#include "engine/StringUtils.h"

#include <LibURL/Parser.h>
#include <LibWebView/Application.h>
#include <LibWebView/FileDownloader.h>

#include <QJSEngine>
#include <QMetaObject>
#include <QStringList>
#include <QTimer>
#include <QVariant>

#include <iostream>

namespace Ravel {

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
        auto const destBytes = download.destination.string();
        m_guard->handleDownloadAdded(download.id,
            qstring_from_ak_string(download.url.serialize()),
            QString::fromUtf8(destBytes.characters(), static_cast<qsizetype>(destBytes.length())),
            download.is_private == WebView::IsPrivate::Yes);
    }

    void download_updated(WebView::FileDownloader::Download const& download) override
    {
        if (!m_guard || WebView::FileDownloader::status_is_active(download.status))
            return;
        m_guard->handleDownloadFinished(download.id, download.status == WebView::FileDownloader::DownloadStatus::Failed);
    }

private:
    QPointer<DownloadGuard> m_guard;
};

namespace {

QString permissionLabelForLog(AutoDownloadPermission permission)
{
    return autoDownloadPermissionToString(permission);
}

// RAVEL_TRACE_DOWNLOADS=1: one stderr line per gate decision (for --verify-download-flood and bug reports).
bool traceOn()
{
    static bool const on = qEnvironmentVariableIntValue("RAVEL_TRACE_DOWNLOADS") == 1;
    return on;
}

char const* startKindName(DownloadGate::StartKind kind)
{
    switch (kind) {
    case DownloadGate::StartKind::Explicit:
        return "explicit";
    case DownloadGate::StartKind::Gesture:
        return "gesture";
    case DownloadGate::StartKind::QuickFirst:
        return "first";
    case DownloadGate::StartKind::Defer:
        return "defer";
    }
    return "?";
}

char const* verdictName(DownloadGate::Verdict verdict)
{
    switch (verdict) {
    case DownloadGate::Verdict::Allow:
        return "allow";
    case DownloadGate::Verdict::Hold:
        return "hold";
    case DownloadGate::Verdict::Block:
        return "block";
    case DownloadGate::Verdict::AgentBlock:
        return "agent-block";
    case DownloadGate::Verdict::NoView:
        return "no-view";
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
    m_gate.setPermissionLookup([this](QString const& site, bool isPrivate) {
        return permissionFor(site, isPrivate);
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
    RavelWebApplication::the().set_download_gate([safeThis](ByteString const& file) {
        RavelWebApplication::DownloadGateAnswer answer;
        if (!safeThis)
            return answer;
        QString holdPath;
        QString const name = QString::fromUtf8(file.characters(), static_cast<qsizetype>(file.length()));
        if (safeThis->decideAtStart(name, &holdPath) == StartAnswer::Hold) {
            answer.kind = RavelWebApplication::DownloadGateAnswer::Kind::Hold;
            answer.hold_path = ak_byte_string_from_qstring(holdPath);
        }
        return answer;
    });
    if (!m_observer)
        m_observer = std::make_unique<DownloadGuardObserver>(this);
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
                     .arg(m_gate.viewSite(key))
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
    m_notices.remove(key);
    if (key > 0)
        dropHeld(m_gate.removeView(key), QStringLiteral("the tab closed"));
}

void DownloadGuard::onTabClosed(int tabId)
{
    for (int const key : m_gate.viewKeysForTab(tabId))
        dropHeld(m_gate.noteUserNavigation(key, now()), QStringLiteral("the tab closed"));
}

void DownloadGuard::onPrivateSessionReset()
{
    if (m_privatePermissions.isEmpty())
        return;
    m_privatePermissions.clear();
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

DownloadGuard::StartAnswer DownloadGuard::decideAtStart(QString const& filename, QString* holdPathOut)
{
    m_pendingStartValid = false;
    m_pendingFilename = filename;
    // Released downloads are fetched with a path already chosen; this only runs for them when
    // fetchNow() resolves their path, and that must never hold them again.
    if (m_fetching)
        return StartAnswer::Proceed;
    if (m_explicitViewKey > 0) {
        m_pendingStart = m_gate.decideAtStart(now(), m_explicitViewKey);
        m_pendingStartValid = true;
        return StartAnswer::Proceed;
    }
    if (m_explicitViewKey == 0) {
        m_pendingStart = { DownloadGate::StartKind::Explicit, -1 };
        m_pendingStartValid = true;
        return StartAnswer::Proceed;
    }
    m_pendingStart = m_gate.decideAtStart(now());
    m_pendingStartValid = true;
    if (traceOn())
        std::cerr << "ravel-shell: downloads trace: start " << filename.toStdString() << ": "
                  << startKindName(m_pendingStart.kind) << " view " << m_pendingStart.viewKey << '\n';
    if (m_pendingStart.kind != DownloadGate::StartKind::Defer)
        return StartAnswer::Proceed;

    quint64 const holdId = m_nextHoldId++;
    m_holdNames.insert(holdId, filename);
    // Keep at most a few thousand unclaimed names (a download that never showed up).
    if (m_holdNames.size() > 4096) {
        auto oldest = m_holdNames.begin();
        for (auto it = m_holdNames.begin(); it != m_holdNames.end(); ++it) {
            if (it.key() < oldest.key())
                oldest = it;
        }
        m_holdNames.erase(oldest);
    }
    if (holdPathOut)
        *holdPathOut = DownloadGate::holdPathPrefix() + QString::number(holdId) + QStringLiteral("/held");
    return StartAnswer::Hold;
}

void DownloadGuard::handleDownloadAdded(quint64 downloadId, QString const& url, QString const& destination, bool isPrivate)
{
    if (traceOn())
        std::cerr << "ravel-shell: downloads trace: added " << url.toStdString() << " -> " << destination.toStdString()
                  << (isPrivate ? " (private)" : "") << (m_fetching ? " (released)" : "") << '\n';
    if (m_fetching)
        return;
    if (!DownloadGate::isHoldPath(destination)) {
        if (!m_pendingStartValid)
            return;
        m_pendingStartValid = false;
        auto const result = m_gate.noteStarted(m_pendingStart, url, m_pendingFilename, isPrivate, now());
        if (traceOn())
            std::cerr << "ravel-shell: downloads trace: started " << url.toStdString() << ": " << verdictName(result.verdict)
                      << " view " << result.viewKey << (result.reassigned ? " (not the clicked page's)" : "") << '\n';
        if (result.verdict == DownloadGate::Verdict::Allow)
            return;
        // It started at once, but it isn't this page's to save without asking after all: stop it
        // (from the event loop, never inside the engine's callback) and take it out of the list.
        cancelSoon(downloadId);
        reportVerdict(result);
        return;
    }
    m_pendingStartValid = false;

    QString const rest = destination.mid(DownloadGate::holdPathPrefix().size());
    quint64 const holdId = rest.section(QLatin1Char('/'), 0, 0).toULongLong();
    QString const filename = m_holdNames.take(holdId);

    auto const result = m_gate.classifyDeferred(url, filename, isPrivate, now());
    if (traceOn())
        std::cerr << "ravel-shell: downloads trace: deferred " << url.toStdString() << ": " << verdictName(result.verdict)
                  << " view " << result.viewKey << '\n';
    // The engine fails a held download right after this call returns; its record is of no use.
    forgetFailedSoon(downloadId);
    if (result.verdict == DownloadGate::Verdict::Allow) {
        // Fetch it again from the event loop (never from inside the engine's observer callback).
        QPointer<DownloadGuard> safeThis(this);
        int const viewKey = result.viewKey;
        QTimer::singleShot(0, this, [safeThis, url, filename, isPrivate, viewKey]() {
            if (safeThis)
                safeThis->fetchNow(url, filename, isPrivate, viewKey);
        });
        return;
    }
    reportVerdict(result);
}

void DownloadGuard::reportVerdict(DownloadGate::Classification const& result)
{
    switch (result.verdict) {
    case DownloadGate::Verdict::Hold: {
        auto const state = m_gate.prompt(result.viewKey);
        if (state.count == 1) {
            std::cerr << "ravel-shell: downloads: holding downloads from "
                      << (state.site.isEmpty() ? std::string("a page") : state.site.toStdString())
                      << (state.overCap ? " (over the burst cap)" : "") << " until the user answers\n";
        }
        QPointer<DownloadGuard> safeThis(this);
        QTimer::singleShot(0, this, [safeThis]() {
            if (safeThis)
                safeThis->bumpPrompts();
        });
        break;
    }
    case DownloadGate::Verdict::AgentBlock:
        if (m_gate.agentBlockedCount(result.viewKey) == 1)
            std::cerr << "ravel-shell: downloads: blocking more downloads in an agent tab\n";
        break;
    case DownloadGate::Verdict::NoView:
        std::cerr << "ravel-shell: downloads: dropped a download no open tab could ask about\n";
        break;
    case DownloadGate::Verdict::Block:
    case DownloadGate::Verdict::Allow:
        break;
    }
}

void DownloadGuard::cancelSoon(quint64 downloadId)
{
    if (m_cancelForTesting) {
        m_cancelForTesting(downloadId);
        return;
    }
    QTimer::singleShot(0, this, [downloadId]() {
        if (!WebView::Application::is_initialized())
            return;
        auto& downloader = RavelWebApplication::the().file_downloader();
        downloader.cancel_download(downloadId);
        downloader.remove_inactive_download(downloadId);
    });
}

void DownloadGuard::forgetFailedSoon(quint64 downloadId)
{
    if (m_cancelForTesting)
        return;
    QTimer::singleShot(0, this, [downloadId]() {
        if (WebView::Application::is_initialized())
            RavelWebApplication::the().file_downloader().remove_inactive_download(downloadId);
    });
}

void DownloadGuard::fetchNow(QString const& url, QString const& filename, bool isPrivate, int viewKey)
{
    // blob: and data: addresses only live in the page that made them: they can't be fetched again.
    QString const scheme = url.section(QLatin1Char(':'), 0, 0).toLower();
    if (scheme == QStringLiteral("blob") || scheme == QStringLiteral("data")) {
        addNotice(viewKey, 1);
        return;
    }
    if (m_fetchForTesting) {
        m_fetchForTesting(url, filename, isPrivate);
        return;
    }
    if (!WebView::Application::is_initialized())
        return;
    auto parsed = URL::Parser::basic_parse(ak_string_from_qstring(url));
    if (!parsed.has_value()) {
        addNotice(viewKey, 1);
        return;
    }
    WebView::Application& app = RavelWebApplication::the();
    m_fetching = true;
    // Same resolver as any download (unique name in the Downloads folder, reserved until done).
    auto destination = app.default_path_for_downloaded_file(ak_byte_string_from_qstring(filename));
    if (!destination.is_error()) {
        u64 const id = app.file_downloader().download_file(
            isPrivate ? WebView::IsPrivate::Yes : WebView::IsPrivate::No,
            *parsed,
            destination.release_value(),
            WebView::FileDownloader::MayReplaceDestination::No);
        m_refetchViews.insert(id, viewKey);
        if (m_refetchViews.size() > 4096)
            m_refetchViews.erase(m_refetchViews.begin());
    } else {
        addNotice(viewKey, 1);
    }
    m_fetching = false;
}

void DownloadGuard::handleDownloadFinished(quint64 downloadId, bool failed)
{
    auto it = m_refetchViews.find(downloadId);
    if (it == m_refetchViews.end())
        return;
    int const viewKey = it.value();
    m_refetchViews.erase(it);
    if (failed)
        addNotice(viewKey, 1);
}

void DownloadGuard::addNotice(int viewKey, int files)
{
    if (viewKey < 0 || !m_gate.hasView(viewKey) || files <= 0)
        return;
    m_notices[viewKey] += files;
    std::cerr << "ravel-shell: downloads: " << files << " allowed file(s) couldn't be saved; the page has to start them again\n";
    bumpPrompts();
}

int DownloadGuard::noticeCount(QObject* view) const
{
    return m_notices.value(m_viewKeys.value(view, -1), 0);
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
    return m_gate.prompt(m_viewKeys.value(view, -1)).site;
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
              << (allow ? answer.released.size() : answer.dropped.size()) << " held download(s) from "
              << (answer.site.isEmpty() ? std::string("a page") : answer.site.toStdString()) << '\n';
    // Only an answer about the page's own downloads becomes the page's site permission.
    if (answer.remember && !answer.site.isEmpty())
        storePermission(answer.site, answer.isPrivate, answer.remembered);
    for (auto const& held : answer.released)
        fetchNow(held.url, held.filename, held.isPrivate, viewKey);
    bumpPrompts();
}

AutoDownloadPermission DownloadGuard::permissionFor(QString const& site, bool isPrivate) const
{
    QString const key = site.trimmed().toLower();
    if (key.isEmpty())
        return AutoDownloadPermission::Ask;
    if (isPrivate)
        return m_privatePermissions.value(key, AutoDownloadPermission::Ask);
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

void DownloadGuard::storePermission(QString const& site, bool isPrivate, AutoDownloadPermission permission)
{
    QString const key = site.trimmed().toLower();
    if (key.isEmpty())
        return;
    if (permissionFor(key, isPrivate) == permission)
        return;
    if (isPrivate) {
        if (permission == AutoDownloadPermission::Ask)
            m_privatePermissions.remove(key);
        else
            m_privatePermissions.insert(key, permission);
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
    std::cerr << "ravel-shell: downloads: automatic downloads for " << key.toStdString() << ": "
              << permissionLabelForLog(permission).toStdString() << (isPrivate ? " (private, not saved)" : "") << '\n';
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
        if (state.pending && state.remember && state.site == key && m_gate.viewIsPrivate(viewKey) == isPrivate)
            applyAnswer(viewKey, permission == AutoDownloadPermission::Allow);
    }
}

void DownloadGuard::resetSitePermissions(QString const& siteKey, bool isPrivate)
{
    QString const key = siteKey.trimmed().toLower();
    if (key.isEmpty())
        return;
    if (isPrivate) {
        m_privatePermissions.remove(key);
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
    if (ask("isTabAgentTakenOver"))
        return false;
    return ask("isTabAgentActive") || ask("isTabAgentOpened");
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
    m_holdNames.clear();
    m_privatePermissions.clear();
    m_memoryPermissions.clear();
    m_pendingStartValid = false;
    m_explicitViewKey = -1;
    m_clockForTesting = {};
    m_fetchForTesting = {};
    m_cancelForTesting = {};
    m_refetchViews.clear();
    m_notices.clear();
    bumpPrompts();
}

}
