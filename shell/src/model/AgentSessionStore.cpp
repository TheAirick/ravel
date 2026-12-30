#include "model/SafeStateFile.h"
#include <QScopeGuard>
#include "model/AgentSessionStore.h"

#include "config/RavelConfig.h"
#include "credentials/CredentialTypes.h"
#include "engine/AgentSessionGate.h"
#include "engine/RavelWebViewItem.h"
#include "engine/StringUtils.h"
#include "model/SessionStore.h"
#include "model/TabManager.h"

#include <LibWebView/Application.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/StorageJar.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <chrono>
#include <iostream>

#include <pthread.h>
#include "config/PrivateFolders.h"
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

namespace {

constexpr auto kLocalStorage = WebView::StorageEndpointType::LocalStorage;
QString const kAutomationSpaceId = QStringLiteral("automation");
QString const kFileName = QStringLiteral("agent-session.bin");
QString const kSetAsidePrefix = QStringLiteral("agent-session.unreadable-");
// Ids (not secret) of keys whose files are gone. The keyring may not answer when a file is deleted, so
// they are tried again at the next start.
QString const kOldKeysName = QStringLiteral("agent-session.old-keys");

bool openSessionFile(QFile& file, bool lock = false)
{
    int const flags = lock ? O_CREAT | O_RDWR : O_RDONLY;
    int const fd = ::open(QFile::encodeName(file.fileName()).constData(), flags | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd < 0)
        return false;
    struct stat st {};
    if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() && st.st_nlink == 1
        && (!lock || ::flock(fd, LOCK_EX | LOCK_NB) == 0)
        && file.open(fd, lock ? QIODevice::ReadWrite : QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
        return true;
    ::close(fd);
    return false;
}

bool lockSession(QFile& lock, QString const& path)
{
    auto const dir = QFileInfo(path).absoluteDir();
    lock.setFileName(dir.filePath(QStringLiteral("agent-session.lock")));
    return !path.isEmpty() && makePrivateFolder(dir.absolutePath()) && openSessionFile(lock, true);
}

QByteArray readAll(QString const& path)
{
    return SafeStateFile::read(path, AgentSessionFile::kMaxFileBytes * 2, true).rawBytes;
}

}

AgentSessionStore::AgentSessionStore(bool, QObject* parent)
    : QObject(parent)
{
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(kDebounceMs);
    connect(&m_saveTimer, &QTimer::timeout, this, &AgentSessionStore::queueSave);
    // Cookies change without telling anyone (background requests), so look now and then too.
    m_refreshTimer.setInterval(kRefreshIntervalMs);
    connect(&m_refreshTimer, &QTimer::timeout, this, &AgentSessionStore::queueSave);
    m_loadDeadline.setSingleShot(true);
    m_loadDeadline.setInterval(kLoadDeadlineMs);
    connect(&m_loadDeadline, &QTimer::timeout, this, [this]() {
        finishLoading(m_loadId, LoadResult { .status = LoadStatus::NoAnswer, .contents = {} });
    });
}

AgentSessionStore::~AgentSessionStore()
{
    shutdown();
}

AgentSessionStore* AgentSessionStore::instance()
{
    static AgentSessionStore* s_instance = new AgentSessionStore(/*standaloneForTesting=*/false, nullptr);
    return s_instance;
}

AgentSessionStore* AgentSessionStore::create(QQmlEngine*, QJSEngine*)
{
    QQmlEngine::setObjectOwnership(instance(), QQmlEngine::CppOwnership);
    return instance();
}

QString AgentSessionStore::defaultFilePath()
{
    // Same folder (0700) as Ladybird.db and the person's session cookies.
    QString const cookiesPath = SessionCookiesStore::defaultSnapshotPath();
    return cookiesPath.isEmpty() ? QString() : QFileInfo(cookiesPath).dir().filePath(kFileName);
}

QMap<QString, QString> AgentSessionStore::keyAttributes(QByteArray const& keyId)
{
    QMap<QString, QString> attributes {
        { QString::fromLatin1(SecretServiceClient::kOwnAppAttribute), QString::fromLatin1(SecretServiceClient::kOwnAppName) },
        { QStringLiteral("purpose"), QStringLiteral("agent-logins") },
    };
    if (!keyId.isEmpty())
        attributes.insert(QStringLiteral("key-id"), QString::fromLatin1(keyId.toHex()));
    return attributes;
}

bool AgentSessionStore::hasLoginsToLoad(RavelConfig const& config, QString const& filePath)
{
    return !filePath.isEmpty() && config.automationEnabled() && config.automationSpaceEnabled()
        && config.spaceAutomationTrust(kAutomationSpaceId) != "off"
        && config.spaceKeepsLogins(kAutomationSpaceId) && (QFileInfo::exists(filePath) || !setAsideFiles(filePath).isEmpty());
}

void AgentSessionStore::start(
    RavelConfig* config,
    TabManager* tabManager,
    QString const& filePath,
    std::shared_ptr<SecretServiceClient> keyring)
{
    if (m_started || m_shutdown || !config || !tabManager)
        return;
    m_started = true;
    m_config = config;
    m_tabManager = tabManager;
    m_filePath = filePath;
    m_keyring = std::move(keyring);

    // Before TabManager moves any page to its new session, so this store sees the change first.
    connect(tabManager, &TabManager::loginsPolicyAboutToApply, this, &AgentSessionStore::refresh);
    connect(tabManager, &TabManager::workspacesChanged, this, &AgentSessionStore::refresh);
    connect(tabManager, &TabManager::privateSessionReset, this, &AgentSessionStore::onPrivateSessionReset);
    connect(tabManager, &TabManager::sessionSavedSync, this, [this]() { queueSave(); });
    connect(tabManager, &TabManager::tabWebViewAttached, this, &AgentSessionStore::watchView);
    connect(tabManager, &TabManager::tabClosed, this, [this](int tabId) {
        for (auto const& connection : m_viewConns.take(tabId))
            disconnect(connection);
    });
    for (auto const& tab : tabManager->tabs()) {
        if (tab.webView)
            watchView(tab.id, tab.webView);
    }
    refresh();
    if (m_mode != Mode::Keep)
        letPagesLoad();
}

void AgentSessionStore::watchView(int tabId, RavelWebViewItem* view)
{
    if (!view || m_shutdown)
        return;
    for (auto const& connection : m_viewConns.take(tabId))
        disconnect(connection);
    QPointer<RavelWebViewItem> safeView(view);
    auto const saveIfPrivate = [this, safeView]() {
        if (safeView && safeView->privateSession())
            saveSoon();
    };
    m_viewConns.insert(tabId,
        {
            connect(view, &RavelWebViewItem::loadFinished, this, saveIfPrivate),
            connect(view, &RavelWebViewItem::pageAdopted, this, saveIfPrivate),
            connect(view, &RavelWebViewItem::userInteracted, this, saveIfPrivate),
        });
}

// ---- What the settings and Spaces ask for ----

AgentSessionStore::Mode AgentSessionStore::wantedMode() const
{
    if (!m_config || !m_tabManager || !m_config->automationEnabled() || !m_config->automationSpaceEnabled()
        || !m_tabManager->hasAutomationSpace() || m_config->spaceAutomationTrust(kAutomationSpaceId) == "off")
        return Mode::Off;
    if (m_config->spaceLoginsMode(kAutomationSpaceId) != QStringLiteral("sandboxed"))
        return Mode::Shared;
    if (!m_config->spaceKeepsLogins(kAutomationSpaceId))
        return Mode::Private;
    return m_tabManager->hasSandboxedSpaceBesidesAutomation() ? Mode::OtherSpace : Mode::Keep;
}

void AgentSessionStore::refresh()
{
    if (!m_started || m_shutdown)
        return;
    // Replacing the session reloads pages, which can bring us back here.
    if (m_refreshing) {
        m_refreshAgain = true;
        return;
    }
    m_refreshing = true;
    do {
        m_refreshAgain = false;
        bool const otherSpaceSandboxed = m_tabManager && m_tabManager->hasSandboxedSpaceBesidesAutomation();
        Mode const next = wantedMode();
        bool const wasMixed = m_sessionMayBeMixed;
        bool const sharesLogins = otherSpaceSandboxed && (next == Mode::OtherSpace || next == Mode::Private);
        AlsoSignsOut const alsoSignsOut = wantedAlsoSignsOut(next, otherSpaceSandboxed);
        bool const sharingChanged = std::exchange(m_sharesLogins, sharesLogins) != sharesLogins;
        bool const warningChanged = std::exchange(m_alsoSignsOut, alsoSignsOut) != alsoSignsOut;
        m_sessionMayBeMixed = m_sessionMayBeMixed || otherSpaceSandboxed;
        if (next != m_mode)
            enterMode(next);
        else if (next == Mode::Private && otherSpaceSandboxed && !wasMixed)
            replaceSession(); // The person's Sandboxed Space doesn't get what agents did.
        else if (next == Mode::Private && !otherSpaceSandboxed && wasMixed)
            replaceSession(); // ... nor the other way round.
        if (!otherSpaceSandboxed && (next == Mode::Private || next == Mode::Keep))
            m_sessionMayBeMixed = false;
        // So a later change to "kept" knows which sites have local storage.
        if (next == Mode::Private && !otherSpaceSandboxed)
            attachToSession();
        if (sharingChanged || warningChanged)
            emit stateChanged();
    } while (m_refreshAgain);
    m_refreshing = false;
}

// While a Space of the person's is Sandboxed, agents and that Space use the same logins, both ways:
// Ladybird has one private session. Erik decided on Dec 22 2026 that this is fine for now, as long as
// Settings says so (RAV-130). The rule and its words are only here: to keep agents out after all, leave
// their pages waiting (AgentSessionGate) in enterMode()'s OtherSpace and Private cases while
// m_sharesLogins, and say so here.
QString AgentSessionStore::sharedLoginsText() const
{
    return m_sharesLogins
        ? tr("Agents and your Sandboxed Spaces use the same logins: signing in to a site in one signs in the other too. Your other Spaces and Essentials are never part of this.")
        : QString();
}

QString AgentSessionStore::switchOffText() const
{
    return m_sharesLogins ? tr("Turning this off also signs you out in your Sandboxed Spaces.") : QString();
}

// What enterMode() does: Private replaces the private session, and a Sandboxed Space of the person's uses it.
AgentSessionStore::AlsoSignsOut AgentSessionStore::wantedAlsoSignsOut(Mode mode, bool otherSpaceSandboxed) const
{
    if (!otherSpaceSandboxed || !m_config)
        return AlsoSignsOut::Nothing;
    if (mode == Mode::Shared)
        return AlsoSignsOut::PickingPrivate;
    bool const isPrivate = m_config->spaceLoginsMode(kAutomationSpaceId) == QStringLiteral("sandboxed")
        && !m_config->spaceKeepsLogins(kAutomationSpaceId);
    bool const ai = m_config->automationEnabled(), space = m_config->automationSpaceEnabled();
    if (mode != Mode::Off || !isPrivate)
        return AlsoSignsOut::Nothing;
    return ai ? AlsoSignsOut::ShowingSpace : space ? AlsoSignsOut::AiOn : AlsoSignsOut::AiAndSpaceOn;
}

QString AgentSessionStore::changeLoginsText() const
{
    if (m_sharesLogins)
        return tr("Changing this also signs you out in your Sandboxed Spaces.");
    return m_alsoSignsOut == AlsoSignsOut::PickingPrivate ? tr("Picking Private also signs you out in your Sandboxed Spaces.") : QString();
}

QString AgentSessionStore::aiOnText() const
{
    return m_alsoSignsOut == AlsoSignsOut::AiOn ? aiAndSpaceOnText() : QString();
}

QString AgentSessionStore::showSpaceText() const
{
    return m_alsoSignsOut == AlsoSignsOut::ShowingSpace ? aiAndSpaceOnText() : QString();
}

QString AgentSessionStore::aiAndSpaceOnText() const
{
    return m_alsoSignsOut == AlsoSignsOut::AiOn || m_alsoSignsOut == AlsoSignsOut::ShowingSpace || m_alsoSignsOut == AlsoSignsOut::AiAndSpaceOn
        ? tr("Turning this on also signs you out in your Sandboxed Spaces.")
        : QString();
}

QString AgentSessionStore::ownLoginsText(QString const& mode, QString const& state)
{
    if (mode == QStringLiteral("sandboxed"))
        return tr("Agents have their own logins here, never yours. They are wiped when Ravel closes.");
    if (mode != QStringLiteral("own"))
        return {};
    // "off" and "loading": AI was only just switched on.
    if (state == QStringLiteral("kept") || state == QStringLiteral("loading") || state == QStringLiteral("off"))
        return tr("Agents have their own logins here, never yours. They stay signed in after Ravel closes, except on some sites that keep logins in a way Ravel can't save yet.");
    return tr("Agents have their own logins here, never yours.");
}

void AgentSessionStore::enterMode(Mode next)
{
    Mode const previous = std::exchange(m_mode, next);
    bool const wasSeparate = previous == Mode::Keep || previous == Mode::Private || previous == Mode::OtherSpace;

    if (previous == Mode::Keep) {
        if (next != Mode::Private)
            queueSave();
        m_loadDeadline.stop();
        ++m_loadId; // a load still under way no longer counts
        m_loaded = false;
        m_saveTimer.stop();
        m_refreshTimer.stop();
        enqueue({ .type = Job::Type::ForgetKey, .contents = {} });
    }
    m_previousUnreadable = false;

    switch (next) {
    case Mode::NotStarted:
    case Mode::Off:
    case Mode::Shared:
        detachFromSession();
        // Or the next Space that becomes Sandboxed would get the agents' logins.
        if (wasSeparate)
            replaceSession();
        setState(next == Mode::Shared ? QStringLiteral("shared") : QStringLiteral("off"));
        letPagesLoad();
        return;
    case Mode::OtherSpace:
        detachFromSession();
        if (wasSeparate)
            replaceSession();
        setState(QStringLiteral("other-space"));
        letPagesLoad();
        return;
    case Mode::Private:
    {
        // Wiped when Ravel closes: nothing from before stays on disk either.
        bool const deleted = deleteSaved();
        if (m_sessionMayBeMixed && previous != Mode::NotStarted)
            replaceSession();
        setState(deleted ? QStringLiteral("private") : QStringLiteral("not-deleted"));
        letPagesLoad();
        return;
    }
    case Mode::Keep:
        if (m_filePath.isEmpty()) {
            setState(QStringLiteral("not-saving"));
            letPagesLoad();
            return;
        }
        if (hasSavedLogins())
            AgentSessionGate::setPending(true);
        if (m_sessionMayBeMixed)
            replaceSession();
        attachToSession();
        startLoading();
        return;
    }
}

void AgentSessionStore::setState(QString const& state)
{
    m_state = state;
    emit stateChanged();
}

bool AgentSessionStore::hasSavedLogins() const
{
    return !m_filePath.isEmpty() && (QFileInfo::exists(m_filePath) || !setAsideFiles(m_filePath).isEmpty());
}

bool AgentSessionStore::canTryAgain() const
{
    if (m_state == QStringLiteral("not-deleted"))
        return true;
    return m_mode == Mode::Keep && !m_loaded && !m_filePath.isEmpty() && m_state != QStringLiteral("loading");
}

void AgentSessionStore::tryAgain()
{
    if (!canTryAgain())
        return;
    if (m_mode == Mode::Keep)
        startLoading();
    else if (deleteSaved())
        setState(QStringLiteral("private"));
}

void AgentSessionStore::letPagesLoad()
{
    if (!AgentSessionGate::isPending())
        return;
    AgentSessionGate::setPending(false);
    QList<QPointer<RavelWebViewItem>> views;
    for (auto* view : RavelWebViewRegistry::instance()->views())
        views.append(view);
    for (auto const& view : views) {
        if (view && view->privateSession())
            view->flushPendingStartupNavigation();
    }
    emit readyForPages();
}

// ---- The live private session ----

void AgentSessionStore::attachToSession()
{
    if (!WebView::Application::is_initialized())
        return;
    auto session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
    if (m_session.ptr() == session.ptr())
        return;
    detachFromSession();
    // The engine ends a private session for good once its last browsing owner goes, even if something
    // still references it, and gives later pages a new one. So own it, like PrivateSessionKeeper does.
    session->add_browsing_owner();
    m_session = session;
    QPointer<AgentSessionStore> safeThis(this);
    m_session->storage_jar->on_change = [safeThis](WebView::StorageChange const& change) {
        if (!safeThis || change.storage_endpoint != kLocalStorage)
            return;
        safeThis->m_changedSites.insert(qstring_from_ak_string(change.storage_key));
        safeThis->saveSoon();
    };
}

void AgentSessionStore::detachFromSession()
{
    if (m_session)
        m_session->storage_jar->on_change = {};
    for (auto& site : m_sites)
        site.wipe();
    m_sites.clear();
    m_changedSites.clear();
    m_lastQueued.wipe();
    m_hasQueued = false;
    // Owning no session before telling the engine: ending one runs its observers.
    if (auto previous = std::exchange(m_session, nullptr))
        previous->remove_browsing_owner();
}

void AgentSessionStore::replaceSession()
{
    detachFromSession();
    if (!m_tabManager)
        return;
    m_replacingSession = true;
    m_tabManager->replaceSandboxLogins();
    m_replacingSession = false;
}

void AgentSessionStore::onPrivateSessionReset()
{
    if (m_replacingSession || m_shutdown)
        return;
    ++m_loadId;
    m_loadDeadline.stop();
    bool const deleted = deleteSaved();
    detachFromSession();
    if (m_mode == Mode::Keep || m_mode == Mode::Private)
        attachToSession();
    if (!deleted)
        setState(QStringLiteral("not-deleted"));
    else if (m_mode == Mode::Keep && !m_loaded && !m_filePath.isEmpty())
        startLoading();
}

void AgentSessionStore::restore(AgentSessionFile::Contents const& contents)
{
    if (!m_session)
        return;
    qint64 const now = QDateTime::currentMSecsSinceEpoch();
    // What was saved wins over what pages stored while signed out (only possible after "Try again").
    for (SessionCookieRecord const& record : contents.cookies) {
        if (record.expiryTimeMs > now)
            m_session->cookie_jar->update_cookie(SessionCookiesStore::toLadybirdCookie(record));
    }
    for (AgentSessionFile::SiteStorage const& site : contents.localStorage) {
        auto const storageKey = ak_string_from_qstring(site.storageKey);
        for (auto const& [key, value] : site.items)
            (void)m_session->storage_jar->set_item(kLocalStorage, storageKey, utf16_string_from_qstring(key), utf16_string_from_qstring(value));
        m_changedSites.insert(site.storageKey);
    }
}

AgentSessionFile::Contents AgentSessionStore::capture()
{
    AgentSessionFile::Contents contents;
    if (!m_session)
        return contents;
    contents.cookies = SessionCookiesStore::captureFromJar(*m_session->cookie_jar, -1, SessionCookiesStore::Capture::All);
    // Only sites that changed are read again.
    for (QString const& storageKey : std::exchange(m_changedSites, {})) {
        auto items = m_session->storage_jar->get_all_items(kLocalStorage, ak_string_from_qstring(storageKey));
        if (items.is_error()) {
            m_changedSites.insert(storageKey);
            continue;
        }
        AgentSessionFile::SiteStorage site { storageKey, {} };
        for (auto const& item : items.value())
            site.items.append({ qstring_from_utf16_view(item.key.utf16_view()), qstring_from_utf16_view(item.value.utf16_view()) });
        std::sort(site.items.begin(), site.items.end());
        if (site.items.isEmpty())
            m_sites.remove(storageKey);
        else
            m_sites.insert(storageKey, std::move(site));
    }
    contents.localStorage = m_sites.values();
    std::sort(contents.localStorage.begin(), contents.localStorage.end(),
        [](auto const& a, auto const& b) { return a.storageKey < b.storageKey; });
    return contents;
}

// ---- Loading ----

void AgentSessionStore::startLoading()
{
    m_loaded = false;
    setState(QStringLiteral("loading"));
    m_loadDeadline.start();
    enqueue({ .type = Job::Type::Load, .id = ++m_loadId, .contents = {} });
    enqueue({ .type = Job::Type::DeleteOldKeys, .contents = {} });
}

void AgentSessionStore::finishLoading(quint64 id, LoadResult result)
{
    if (id != m_loadId || m_mode != Mode::Keep || m_shutdown)
        return;
    m_loadDeadline.stop();
    ++m_loadId;
    m_previousUnreadable = result.previousUnreadable;
    switch (result.status) {
    case LoadStatus::Ok:
        attachToSession();
        restore(result.contents);
        m_loaded = true;
        m_refreshTimer.start();
        setState(QStringLiteral("kept"));
        saveSoon();
        break;
    case LoadStatus::NoKeyring:
        setState(QStringLiteral("no-keyring"));
        break;
    case LoadStatus::Locked:
        setState(QStringLiteral("locked"));
        break;
    case LoadStatus::NoAnswer:
        setState(QStringLiteral("no-answer"));
        break;
    case LoadStatus::KeyringError:
        setState(QStringLiteral("keyring-error"));
        break;
    case LoadStatus::FileError:
        setState(QStringLiteral("file-error"));
        break;
    }
    letPagesLoad();
}

// ---- Saving ----

void AgentSessionStore::saveSoon()
{
    if (m_mode == Mode::Keep && m_loaded && !m_shutdown && !m_saveTimer.isActive())
        m_saveTimer.start();
}

bool AgentSessionStore::queueSave()
{
    m_saveTimer.stop();
    if (!m_loaded || !m_session || m_shutdown)
        return false;
    AgentSessionFile::Contents contents = capture();
    if (m_hasQueued ? contents.sameAs(m_lastQueued) : (contents.isEmpty() && !QFileInfo::exists(m_filePath)))
        return true;
    m_lastQueued.wipe();
    m_lastQueued = contents;
    m_hasQueued = true;
    enqueue({ .type = Job::Type::Save, .id = m_generation.load(), .contents = std::move(contents) });
    return true;
}

bool AgentSessionStore::saveNow(int waitMs)
{
    return queueSave() && waitForIdle(waitMs);
}

void AgentSessionStore::onSaveFinished(quint64 generation, LoadStatus status)
{
    if (generation != m_generation.load() || m_mode != Mode::Keep || !m_loaded)
        return;
    if (status == LoadStatus::Ok) {
        if (m_state != QStringLiteral("kept"))
            setState(QStringLiteral("kept"));
        return;
    }
    // Not on disk: say so, and let the next look at the session try again.
    m_hasQueued = true;
    m_lastQueued.wipe();
    m_lastQueued.cookies.append(SessionCookieRecord {});
    setState(status == LoadStatus::NoKeyring ? QStringLiteral("no-keyring")
            : status == LoadStatus::Locked   ? QStringLiteral("locked")
            : status == LoadStatus::NoAnswer ? QStringLiteral("no-answer")
            : status == LoadStatus::FileError ? QStringLiteral("file-error")
                                              : QStringLiteral("keyring-error"));
}

// ---- Signing out ----

QStringList AgentSessionStore::setAsideFiles(QString const& filePath)
{
    QDir const dir = QFileInfo(filePath).dir();
    QStringList paths;
    for (QString const& name : dir.entryList({ kSetAsidePrefix + QStringLiteral("*.bin") }, QDir::Files, QDir::Name | QDir::Reversed))
        paths.append(dir.filePath(name));
    return paths;
}

QString AgentSessionStore::oldKeysPath(QString const& filePath)
{
    return QFileInfo(filePath).dir().filePath(kOldKeysName);
}

void AgentSessionStore::listOldKeys(QList<QByteArray> const& keyIds) const
{
    QByteArray list = readAll(oldKeysPath(m_filePath));
    qsizetype const before = list.size();
    for (QByteArray const& keyId : keyIds) {
        if (QByteArray const line = keyId.toHex() + '\n'; !keyId.isEmpty() && !list.contains(line))
            list += line;
    }
    if (list.size() != before)
        SessionStore::saveBytesToFile(oldKeysPath(m_filePath), list, nullptr, SessionStore::DirSync::Yes);
}

bool AgentSessionStore::deleteSaved()
{
    if (m_filePath.isEmpty())
        return true;
    bool ok = true;
    {
        // From here on a save that was already under way writes nothing.
        std::lock_guard lock(m_fileMutex);
        ++m_generation;
        QFile processLock;
        if (!lockSession(processLock, m_filePath))
            return false;
        QStringList paths = setAsideFiles(m_filePath);
        if (QFileInfo::exists(m_filePath))
            paths.prepend(m_filePath);
        // Which keys go is written down before the files that name them are gone. Only this profile's:
        // another one may use the same keyring.
        QList<QByteArray> keyIds;
        for (QString const& path : std::as_const(paths))
            keyIds.append(AgentSessionFile::keyIdOf(readAll(path)).value_or(QByteArray()));
        listOldKeys(keyIds);
        for (QString const& path : std::as_const(paths))
            ok = QFile::remove(path) && ok;
    }
    m_hasQueued = false;
    m_lastQueued.wipe();
    m_previousUnreadable = false;
    if (m_mode == Mode::Keep || QFileInfo::exists(oldKeysPath(m_filePath)))
        enqueue({ .type = Job::Type::DropKey, .contents = {} });
    return ok;
}

bool AgentSessionStore::signOutAgents()
{
    if (!m_started || m_shutdown || !m_tabManager)
        return false;
    ++m_loadId;
    m_loadDeadline.stop();
    bool const ok = deleteSaved();
    m_replacingSession = true;
    m_tabManager->clearSandbox();
    m_replacingSession = false;
    detachFromSession();
    if (m_mode == Mode::Keep || m_mode == Mode::Private)
        attachToSession();
    if (m_mode == Mode::Keep && !m_loaded && !m_filePath.isEmpty())
        startLoading(); // The file that could not be opened is gone; see whether new logins can be kept.
    else
        emit stateChanged();
    return ok;
}

// ---- Worker thread ----

void AgentSessionStore::enqueue(Job job)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_stop || !m_keyring)
            return;
        // Only the newest contents matter.
        if (job.type == Job::Type::Save && !m_jobs.empty() && m_jobs.back().type == Job::Type::Save) {
            m_jobs.back().contents.wipe();
            m_jobs.pop_back();
        }
        m_jobs.push_back(std::move(job));
        if (!m_thread.joinable())
            m_thread = std::thread([this]() { run(); });
    }
    m_wake.notify_one();
}

bool AgentSessionStore::waitForIdle(int timeoutMs)
{
    std::unique_lock lock(m_mutex);
    return m_idle.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this]() { return !m_busy && m_jobs.empty(); });
}

void AgentSessionStore::run()
{
    pthread_setname_np(pthread_self(), "ravel-agentkeep");
    for (;;) {
        Job job;
        {
            std::unique_lock lock(m_mutex);
            m_wake.wait(lock, [this]() { return m_stop || !m_jobs.empty(); });
            if (m_stop)
                break;
            job = std::move(m_jobs.front());
            m_jobs.pop_front();
            m_busy = true;
        }
        switch (job.type) {
        case Job::Type::Load: {
            LoadResult result = load();
            QMetaObject::invokeMethod(this, [this, id = job.id, result = std::move(result)]() { finishLoading(id, result); }, Qt::QueuedConnection);
            break;
        }
        case Job::Type::Save: {
            LoadStatus const status = save(job.id, job.contents);
            QMetaObject::invokeMethod(this, [this, generation = job.id, status]() { onSaveFinished(generation, status); }, Qt::QueuedConnection);
            break;
        }
        case Job::Type::DeleteOldKeys:
            deleteOldKeys();
            break;
        case Job::Type::DropKey:
            dropKey();
            break;
        case Job::Type::ForgetKey:
            m_key.wipe();
            m_keyId.clear();
            break;
        }
        job.contents.wipe();
        {
            std::lock_guard lock(m_mutex);
            m_busy = false;
        }
        m_idle.notify_all();
    }
    m_key.wipe();
}

void AgentSessionStore::dropKey()
{
    {
        std::lock_guard lock(m_fileMutex);
        listOldKeys({ m_keyId });
    }
    m_key.wipe();
    m_keyId.clear();
    deleteOldKeys();
}

void AgentSessionStore::deleteOldKeys()
{
    QString const path = oldKeysPath(m_filePath);
    QByteArray list;
    {
        std::lock_guard lock(m_fileMutex);
        list = readAll(path);
    }
    QList<QByteArray> gone;
    for (QByteArray const& line : list.split('\n')) {
        if (line.isEmpty())
            continue;
        QByteArray const keyId = QByteArray::fromHex(line);
        SecretStoreStatus const status = keyId.size() == AgentSessionFile::kKeyIdBytes && keyId != m_keyId
            ? m_keyring->deleteOwnSecrets(keyAttributes(keyId))
            : SecretStoreStatus::Ok;
        if (status != SecretStoreStatus::Ok)
            break; // the keyring is locked or gone: the next start tries again
        gone.append(line);
    }
    if (gone.isEmpty())
        return;
    std::lock_guard lock(m_fileMutex);
    QByteArray left;
    for (QByteArray const& line : readAll(path).split('\n')) {
        if (!line.isEmpty() && !gone.contains(line))
            left += line + '\n';
    }
    if (left.isEmpty())
        QFile::remove(path);
    else
        SessionStore::saveBytesToFile(path, left);
}

AgentSessionStore::LoadStatus AgentSessionStore::fromKeyring(SecretStoreStatus status)
{
    switch (status) {
    case SecretStoreStatus::Ok:
        return LoadStatus::Ok;
    case SecretStoreStatus::Unavailable:
        return LoadStatus::NoKeyring;
    case SecretStoreStatus::Locked:
        return LoadStatus::Locked;
    case SecretStoreStatus::NoReply:
        return LoadStatus::NoAnswer;
    case SecretStoreStatus::NotFound:
    case SecretStoreStatus::Failed:
        break;
    }
    return LoadStatus::KeyringError;
}

bool AgentSessionStore::setAside(QString const& path) const
{
    QString const stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
    return QFile::rename(path, QFileInfo(path).dir().filePath(kSetAsidePrefix + stamp + QStringLiteral(".bin")));
}

void AgentSessionStore::dropSurplusSetAside(QStringList const& cantOpen) const
{
    QStringList files = setAsideFiles(m_filePath);
    // Those that opened just now go by themselves, once their logins are saved again.
    files.removeIf([this](QString const& path) { return m_openedSetAside.contains(path); });
    std::stable_partition(files.begin(), files.end(), [&](QString const& path) { return !cantOpen.contains(path); });
    auto const keyIdOf = [](QString const& path) { return AgentSessionFile::keyIdOf(readAll(path)).value_or(QByteArray()); };
    QList<QByteArray> dropped;
    while (files.size() > kMaxSetAsideFiles) {
        QString const path = files.takeLast();
        dropped.append(keyIdOf(path));
        QFile::remove(path);
    }
    if (dropped.isEmpty())
        return;
    // A key that no file needs any more goes too.
    for (QString const& path : files + m_openedSetAside)
        dropped.removeAll(keyIdOf(path));
    dropped.removeAll(m_keyId);
    listOldKeys(dropped);
}

AgentSessionStore::LoadResult AgentSessionStore::load()
{
    LoadResult result;
    m_key.wipe();
    m_keyId.clear();
    m_openedSetAside.clear();
    QFile processLock;
    if (!lockSession(processLock, m_filePath)) {
        result.status = LoadStatus::FileError;
        return result;
    }

    // Files set aside earlier are tried every time, also next to a current one or without any: people
    // who switch between desktops with different keyrings get them back.
    QStringList candidates = setAsideFiles(m_filePath);
    if (QFileInfo::exists(m_filePath))
        candidates.prepend(m_filePath);
    if (candidates.isEmpty()) {
        result.status = fromKeyring(m_keyring->defaultKeyringStatus());
        return result;
    }

    bool currentOpened = false;
    QStringList cantOpen; // damaged, or the key is gone from an open keyring
    for (QString const& path : candidates) {
        bool const isCurrent = path == m_filePath;
        auto const file = SafeStateFile::read(path, AgentSessionFile::kMaxFileBytes * 2, true);
        if (file.status != ReadFileStatus::Ok && file.status != ReadFileStatus::TooLarge) {
            if (!isCurrent)
                continue;
            result.status = LoadStatus::FileError;
            return result;
        }
        auto const& sealed = file.rawBytes;

        auto const keyId = AgentSessionFile::keyIdOf(sealed);
        if (!keyId.has_value()) {
            cantOpen.append(path);
            continue;
        }
        QByteArray encodedKey;
        auto clean = qScopeGuard([&] { secureWipeByteArray(encodedKey); });
        SecretStoreStatus const status = m_keyring->readOwnSecret(keyAttributes(*keyId), encodedKey);
        if (status == SecretStoreStatus::NotFound) {
            cantOpen.append(path);
            continue;
        }
        if (status != SecretStoreStatus::Ok) {
            if (!m_key.isEmpty())
                continue;
            // Can't tell now. Leave everything as it is.
            result.status = fromKeyring(status);
            return result;
        }
        QByteArray key = QByteArray::fromBase64(encodedKey);
        secureWipeByteArray(encodedKey);
        auto plaintext = AgentSessionFile::open(sealed, key, m_filePath.toUtf8());
        AgentSessionFile::Contents contents;
        bool const opened = plaintext.has_value() && AgentSessionFile::decodeContents(*plaintext, contents);
        if (plaintext.has_value())
            secureWipeByteArray(*plaintext);
        if (!opened) {
            secureWipeByteArray(key);
            cantOpen.append(path);
            continue;
        }
        if (isCurrent)
            currentOpened = true;
        else
            m_openedSetAside.append(path);
        // The newest that opens is saved again under its own key; older ones add what it lacks.
        if (m_key.isEmpty()) {
            m_key = SecretBytes(key);
            secureWipeByteArray(key);
            m_keyId = *keyId;
            result.contents = std::move(contents);
        } else {
            secureWipeByteArray(key);
            result.contents.addMissingSites(contents);
        }
    }
    std::lock_guard lock(m_fileMutex);
    if (currentOpened) {
        dropSurplusSetAside(cantOpen);
        return result;
    }

    // The current file did not open. Keep it, out of the way, and never write over it.
    if (QFileInfo::exists(m_filePath) && !setAside(m_filePath)) {
        result.contents = {};
        m_openedSetAside.clear();
        m_key.wipe();
        m_keyId.clear();
        result.status = LoadStatus::FileError;
        return result;
    }
    dropSurplusSetAside(cantOpen);
    if (m_key.isEmpty()) {
        std::cerr << "ravel-shell: the agents' saved logins could not be opened; they were set aside and agents start signed out\n";
        result.previousUnreadable = true;
        result.status = fromKeyring(m_keyring->defaultKeyringStatus());
    }
    return result;
}

AgentSessionStore::LoadStatus AgentSessionStore::makeKey()
{
    QByteArray key = AgentSessionFile::randomBytes(AgentSessionFile::kKeyBytes);
    auto clean = qScopeGuard([&] { secureWipeByteArray(key); });
    QByteArray const keyId = AgentSessionFile::randomBytes(AgentSessionFile::kKeyIdBytes);
    if (key.isEmpty() || keyId.isEmpty())
        return LoadStatus::KeyringError;
    QByteArray encoded = key.toBase64();
    SecretStoreStatus status = m_keyring->storeOwnSecret(
        QStringLiteral("Ravel: agents' saved logins"), keyAttributes(keyId), encoded);
    // Only trust a key the keyring gives back.
    QByteArray readBack;
    if (status == SecretStoreStatus::Ok) {
        status = m_keyring->readOwnSecret(keyAttributes(keyId), readBack);
        if (status == SecretStoreStatus::Ok && readBack != encoded)
            status = SecretStoreStatus::Failed;
    }
    secureWipeByteArray(readBack);
    secureWipeByteArray(encoded);
    if (status == SecretStoreStatus::Ok) {
        m_key = SecretBytes(key);
        m_keyId = keyId;
    }
    return fromKeyring(status);
}

AgentSessionStore::LoadStatus AgentSessionStore::save(quint64 generation, AgentSessionFile::Contents const& contents)
{
    if (generation != m_generation.load())
        return LoadStatus::Ok;
    if (!m_key.isEmpty()) {
        auto const access = fromKeyring(m_keyring->defaultKeyringStatus());
        if (access != LoadStatus::Ok) {
            m_key.wipe();
            m_keyId.clear();
            return access;
        }
    }
    if (m_key.isEmpty()) {
        if (LoadStatus const status = makeKey(); status != LoadStatus::Ok)
            return status;
    }
    QByteArray plaintext = AgentSessionFile::encodeContents(contents);
    QByteArray const sealed = AgentSessionFile::seal(plaintext, m_key.borrowed(), m_keyId, m_filePath.toUtf8());
    secureWipeByteArray(plaintext);

    std::lock_guard lock(m_fileMutex);
    if (generation != m_generation.load())
        return LoadStatus::Ok; // signed out meanwhile; the key goes with the job behind this one
    QFile processLock;
    if (!lockSession(processLock, m_filePath))
        return LoadStatus::FileError;
    QString error;
    if (sealed.isEmpty() || !SessionStore::saveBytesToFile(m_filePath, sealed, &error, SessionStore::DirSync::Yes)) {
        // It is tried again every few seconds; once in the log is enough.
        if (!std::exchange(m_saveFailureLogged, true))
            std::cerr << "ravel-shell: could not save the agents' logins (" << error.toStdString() << ")\n";
        return LoadStatus::FileError;
    }
    m_saveFailureLogged = false;
    // What was opened from set-aside files is in the current one now, under its key.
    for (QString const& path : std::exchange(m_openedSetAside, {})) {
        if (auto const keyId = AgentSessionFile::keyIdOf(readAll(path)); keyId.has_value() && *keyId != m_keyId)
            listOldKeys({ *keyId });
        QFile::remove(path);
    }
    return LoadStatus::Ok;
}

void AgentSessionStore::shutdown()
{
    if (m_shutdown)
        return;
    if (m_started && m_mode == Mode::Keep)
        saveNow(kQuitWaitMs);
    m_shutdown = true;
    m_saveTimer.stop();
    m_refreshTimer.stop();
    m_loadDeadline.stop();
    if (m_keyring)
        m_keyring->cancel();
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
        m_jobs.clear();
    }
    m_wake.notify_all();
    if (m_thread.joinable())
        m_thread.join();
    detachFromSession();
}

}
