#include "model/SafeStateFile.h"
#include "model/SessionCookiesStore.h"

#include "engine/RavelWebViewItem.h"
#include "engine/StringUtils.h"
#include "model/SessionStore.h"
#include "model/SitePrefsStore.h"
#include "model/TabManager.h"

#include <AK/Time.h>
#include <LibHTTP/Cookie/Cookie.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/Profile.h>

#include <QAbstractItemModel>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>

#include <algorithm>
#include <iostream>
#include <tuple>

namespace Ravel {

namespace {

struct CookieKey {
    QString name;
    QString domain;
    bool hostOnly { false };
    QString path;
    QString partitionKey;

    bool operator==(CookieKey const&) const = default;
};

size_t qHash(CookieKey const& key, size_t seed = 0)
{
    return qHashMulti(seed, key.name, key.domain, key.hostOnly, key.path, key.partitionKey);
}

QString same_site_to_qstring(HTTP::Cookie::SameSite sameSite)
{
    switch (sameSite) {
    case HTTP::Cookie::SameSite::None:
        return QStringLiteral("none");
    case HTTP::Cookie::SameSite::Strict:
        return QStringLiteral("strict");
    case HTTP::Cookie::SameSite::Lax:
        return QStringLiteral("lax");
    case HTTP::Cookie::SameSite::Default:
        break;
    }
    return QStringLiteral("default");
}

HTTP::Cookie::SameSite same_site_from_qstring(QString const& value)
{
    QString const norm = value.trimmed().toLower();
    if (norm == QStringLiteral("none"))
        return HTTP::Cookie::SameSite::None;
    if (norm == QStringLiteral("strict"))
        return HTTP::Cookie::SameSite::Strict;
    if (norm == QStringLiteral("lax"))
        return HTTP::Cookie::SameSite::Lax;
    return HTTP::Cookie::SameSite::Default;
}

constexpr qsizetype kMaxCookies = 10'000;

qint64 effective_now_ms(qint64 nowMs)
{
    return nowMs >= 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();
}

} // namespace

SessionCookiesStore::SessionCookiesStore(QObject* parent)
    : QObject(parent)
{
    m_debounceTimer.setSingleShot(true);
    m_debounceTimer.setInterval(kDebounceMs);
    connect(&m_debounceTimer, &QTimer::timeout, this, &SessionCookiesStore::saveInBackground);

    m_refreshTimer.setSingleShot(false);
    m_refreshTimer.setInterval(kRefreshIntervalMs);
    connect(&m_refreshTimer, &QTimer::timeout, this, &SessionCookiesStore::saveInBackground);
}

SessionCookiesStore::~SessionCookiesStore()
{
    shutdown();
}

QString SessionCookiesStore::defaultSnapshotPathForProfileData(QString const& profileDataDir)
{
    QString const trimmed = profileDataDir.trimmed();
    if (trimmed.isEmpty())
        return {};
    return QDir(trimmed).filePath(QStringLiteral("session-cookies.json"));
}

QString SessionCookiesStore::defaultSnapshotPath()
{
    if (WebView::Application::is_initialized()) {
        auto const& profile = WebView::Application::profile();
        if (profile.is_temporary())
            return {};
        QString const dataDir = qstring_from_ak_string(profile.paths().data.view());
        if (!dataDir.isEmpty())
            return defaultSnapshotPathForProfileData(dataDir);
    }
    QString const profileRoot = SitePrefsStore::defaultLadybirdProfilePath();
    if (profileRoot.isEmpty())
        return {};
    return defaultSnapshotPathForProfileData(QDir(profileRoot).filePath(QStringLiteral("data")));
}

bool SessionCookiesStore::sessionJsonHasRestorableTabs(QJsonObject const& root)
{
    QJsonValue const tabsVal = root.value(QStringLiteral("tabs"));
    if (!tabsVal.isArray())
        return false;
    QJsonArray const tabsArr = tabsVal.toArray();
    for (QJsonValue const& v : tabsArr) {
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        QString const rawUrl = obj.value(QStringLiteral("url")).toString();
        QString const rawTitle = obj.value(QStringLiteral("title")).toString();
        if (SessionStore::sanitizeSessionUrl(rawUrl).isEmpty()
            || SessionStore::isLegacyBlankSessionTab(rawUrl, rawTitle))
            continue;
        return true;
    }
    return false;
}

bool SessionCookiesStore::shouldRestoreForSession(
    bool sessionPersistenceEnabled,
    bool resetSession,
    QString const& sessionPath)
{
    if (!sessionPersistenceEnabled || resetSession || sessionPath.trimmed().isEmpty())
        return false;

    SessionStore::LoadResult const primary = SessionStore::inspectJsonFile(sessionPath, SessionStore::kSchemaVersion);
    if (primary.status == SessionStore::LoadStatus::Ok || primary.status == SessionStore::LoadStatus::NewerVersion)
        return sessionJsonHasRestorableTabs(primary.root);

    if (primary.status == SessionStore::LoadStatus::Missing)
        return false;

    // Damaged primary session.json: TabManager::loadSession() falls back to the newest good backup.
    QStringList const candidates = SessionStore::listGoodBackupCandidates(sessionPath);
    for (QString const& candPath : candidates) {
        SessionStore::LoadResult const cand = SessionStore::inspectJsonFile(candPath, SessionStore::kSchemaVersion);
        if (cand.status == SessionStore::LoadStatus::Ok)
            return sessionJsonHasRestorableTabs(cand.root);
    }
    return false;
}

SessionCookieRecord SessionCookiesStore::fromLadybirdCookie(HTTP::Cookie::Cookie const& cookie)
{
    SessionCookieRecord rec;
    rec.name = qstring_from_ak_string(cookie.name.bytes_as_string_view());
    rec.value = qstring_from_ak_string(cookie.value.bytes_as_string_view());
    rec.sameSite = same_site_to_qstring(cookie.same_site);
    rec.creationTimeMs = static_cast<qint64>(cookie.creation_time.milliseconds_since_epoch());
    rec.lastAccessTimeMs = static_cast<qint64>(cookie.last_access_time.milliseconds_since_epoch());
    rec.expiryTimeMs = static_cast<qint64>(cookie.expiry_time.milliseconds_since_epoch());
    rec.domain = qstring_from_ak_string(cookie.domain.bytes_as_string_view());
    rec.path = qstring_from_ak_string(cookie.path.bytes_as_string_view());
    rec.secure = cookie.secure;
    rec.httpOnly = cookie.http_only;
    rec.hostOnly = cookie.host_only;
    rec.partitionKey = qstring_from_utf16_view(cookie.partition_key.utf16_view());
    rec.persistent = cookie.persistent;
    return rec;
}

HTTP::Cookie::Cookie SessionCookiesStore::toLadybirdCookie(SessionCookieRecord const& record)
{
    HTTP::Cookie::Cookie cookie;
    cookie.name = ak_string_from_qstring(record.name);
    cookie.value = ak_string_from_qstring(record.value);
    cookie.same_site = same_site_from_qstring(record.sameSite);
    cookie.creation_time = AK::UnixDateTime::from_milliseconds_since_epoch(record.creationTimeMs);
    cookie.last_access_time = AK::UnixDateTime::from_milliseconds_since_epoch(record.lastAccessTimeMs);
    cookie.expiry_time = AK::UnixDateTime::from_milliseconds_since_epoch(record.expiryTimeMs);
    cookie.domain = ak_string_from_qstring(record.domain);
    cookie.path = ak_string_from_qstring(record.path.isEmpty() ? QStringLiteral("/") : record.path);
    cookie.secure = record.secure;
    cookie.http_only = record.httpOnly;
    cookie.host_only = record.hostOnly;
    cookie.persistent = record.persistent;
    cookie.partition_key = utf16_string_from_qstring(record.partitionKey);
    return cookie;
}

QVector<SessionCookieRecord> SessionCookiesStore::captureFromJar(WebView::CookieJar& jar, qint64 nowMs, Capture capture)
{
    qint64 const now = effective_now_ms(nowMs);
    QVector<SessionCookieRecord> records;
    auto const allCookies = jar.get_all_cookies();
    records.reserve(std::min<qsizetype>(allCookies.size(), kMaxCookies));
    for (auto const& cookie : allCookies) {
        if (records.size() >= kMaxCookies)
            break;
        if (cookie.persistent && capture == Capture::SessionOnly)
            continue;
        if (cookie.name.is_empty() || cookie.domain.is_empty())
            continue;
        if (static_cast<qint64>(cookie.expiry_time.milliseconds_since_epoch()) <= now)
            continue;
        records.append(fromLadybirdCookie(cookie));
    }
    std::sort(records.begin(), records.end(), [](SessionCookieRecord const& a, SessionCookieRecord const& b) {
        return std::tie(a.domain, a.path, a.name, a.hostOnly, a.partitionKey)
            < std::tie(b.domain, b.path, b.name, b.hostOnly, b.partitionKey);
    });
    return records;
}

bool SessionCookiesStore::sameSnapshotContent(
    QVector<SessionCookieRecord> const& a,
    QVector<SessionCookieRecord> const& b)
{
    if (a.size() != b.size())
        return false;
    for (qsizetype i = 0; i < a.size(); ++i) {
        SessionCookieRecord const& x = a.at(i);
        SessionCookieRecord const& y = b.at(i);
        // Intentionally ignore lastAccessTimeMs: read-only accesses update last_access_time in
        // Ladybird's memory and should not cause disk rewrites while typing or clicking.
        if (x.name != y.name
            || x.value != y.value
            || x.sameSite != y.sameSite
            || x.creationTimeMs != y.creationTimeMs
            || x.expiryTimeMs != y.expiryTimeMs
            || x.domain != y.domain
            || x.path != y.path
            || x.secure != y.secure
            || x.httpOnly != y.httpOnly
            || x.hostOnly != y.hostOnly
            || x.partitionKey != y.partitionKey
            || x.persistent != y.persistent) {
            return false;
        }
    }
    return true;
}

QByteArray SessionCookiesStore::encodeSnapshot(QVector<SessionCookieRecord> const& cookies)
{
    QJsonArray arr;
    for (SessionCookieRecord const& rec : cookies) {
        if (arr.size() >= kMaxCookies)
            break;
        QJsonObject obj;
        obj.insert(QStringLiteral("name"), rec.name);
        obj.insert(QStringLiteral("value"), rec.value);
        obj.insert(QStringLiteral("sameSite"), rec.sameSite);
        obj.insert(QStringLiteral("creationTimeMs"), static_cast<double>(rec.creationTimeMs));
        obj.insert(QStringLiteral("lastAccessTimeMs"), static_cast<double>(rec.lastAccessTimeMs));
        qint64 const expiry = rec.persistent ? rec.expiryTimeMs : std::min<qint64>(rec.expiryTimeMs, 4102444800000LL);
        obj.insert(QStringLiteral("expiryTimeMs"), static_cast<double>(expiry));
        obj.insert(QStringLiteral("domain"), rec.domain);
        obj.insert(QStringLiteral("path"), rec.path);
        obj.insert(QStringLiteral("secure"), rec.secure);
        obj.insert(QStringLiteral("httpOnly"), rec.httpOnly);
        obj.insert(QStringLiteral("hostOnly"), rec.hostOnly);
        if (!rec.partitionKey.isEmpty())
            obj.insert(QStringLiteral("partitionKey"), rec.partitionKey);
        if (rec.persistent)
            obj.insert(QStringLiteral("persistent"), true);
        arr.append(obj);
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), kSchemaVersion);
    root.insert(QStringLiteral("cookies"), arr);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

bool SessionCookiesStore::decodeSnapshot(
    QByteArray const& bytes,
    QVector<SessionCookieRecord>& outCookies,
    QString* errorOut)
{
    outCookies.clear();
    if (bytes.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("session cookies file is empty");
        return false;
    }

    QJsonParseError parseError {};
    QJsonDocument const doc = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut)
            *errorOut = QStringLiteral("invalid JSON in session cookies file");
        return false;
    }

    QJsonObject const root = doc.object();
    int const version = root.value(QStringLiteral("version")).toInt(-1);
    if (version != kSchemaVersion) {
        if (errorOut)
            *errorOut = QStringLiteral("unsupported session cookies schema version: %1").arg(version);
        return false;
    }

    QJsonValue const arrVal = root.value(QStringLiteral("cookies"));
    if (!arrVal.isArray()) {
        if (errorOut)
            *errorOut = QStringLiteral("missing cookies array in session cookies file");
        return false;
    }

    QJsonArray const arr = arrVal.toArray();
    if (arr.size() > kMaxCookies)
        return false;
    outCookies.reserve(arr.size());
    for (QJsonValue const& v : arr) {
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        SessionCookieRecord rec;
        rec.name = obj.value(QStringLiteral("name")).toString();
        rec.value = obj.value(QStringLiteral("value")).toString();
        rec.domain = obj.value(QStringLiteral("domain")).toString();
        if (rec.name.isEmpty() || rec.domain.isEmpty())
            continue;
        rec.path = obj.value(QStringLiteral("path")).toString();
        if (rec.path.isEmpty())
            rec.path = QStringLiteral("/");
        rec.sameSite = obj.value(QStringLiteral("sameSite")).toString(QStringLiteral("default"));
        rec.creationTimeMs = safeJsonTimestampMs(obj.value(QStringLiteral("creationTimeMs")));
        rec.lastAccessTimeMs = safeJsonTimestampMs(obj.value(QStringLiteral("lastAccessTimeMs")));
        // Older snapshots use Ladybird's year-3000 marker for a session
        // cookie. Keep it session-only and within the supported date range.
        auto const expiry = obj.value(QStringLiteral("expiryTimeMs"));
        rec.persistent = obj.value(QStringLiteral("persistent")).toBool(false);
        rec.expiryTimeMs = !rec.persistent && expiry.toDouble() == 32503680000000.0
            ? 4102444800000LL : safeJsonTimestampMs(expiry);
        rec.secure = obj.value(QStringLiteral("secure")).toBool(false);
        rec.httpOnly = obj.value(QStringLiteral("httpOnly")).toBool(false);
        rec.hostOnly = obj.value(QStringLiteral("hostOnly")).toBool(false);
        rec.partitionKey = obj.value(QStringLiteral("partitionKey")).toString();
        outCookies.append(std::move(rec));
    }
    return true;
}

bool SessionCookiesStore::saveSnapshotBytes(
    QString const& path,
    QByteArray const& bytes,
    QString* errorOut,
    SessionStore::DirSync dirSync)
{
    if (SessionStore::inspectJsonFile(path, kSchemaVersion).status == SessionStore::LoadStatus::NewerVersion) {
        if (errorOut)
            *errorOut = QStringLiteral("Cannot replace a newer cookie snapshot.");
        return false;
    }
    return SessionStore::saveBytesToFile(path, bytes, errorOut, dirSync);
}

bool SessionCookiesStore::removeSnapshot(QString const& path)
{
    if (path.trimmed().isEmpty())
        return false;
    auto const status = SessionStore::inspectJsonFile(path, kSchemaVersion).status;
    if (status == SessionStore::LoadStatus::Missing)
        return true;
    if (status == SessionStore::LoadStatus::NewerVersion)
        return false;
    return SafeStateFile::remove(path);
}

int SessionCookiesStore::restoreIntoJar(
    WebView::CookieJar& jar,
    QVector<SessionCookieRecord> const& cookies,
    qint64 nowMs)
{
    if (cookies.isEmpty())
        return 0;

    qint64 const now = effective_now_ms(nowMs);
    struct ExistingTimes {
        qint64 lastAccessMs { 0 };
        qint64 creationMs { 0 };
    };
    QHash<CookieKey, ExistingTimes> existingByKey;
    auto const existingCookies = jar.get_all_cookies();
    existingByKey.reserve(static_cast<qsizetype>(existingCookies.size()));
    for (auto const& c : existingCookies) {
        CookieKey key {
            qstring_from_ak_string(c.name.bytes_as_string_view()),
            qstring_from_ak_string(c.domain.bytes_as_string_view()),
            c.host_only,
            qstring_from_ak_string(c.path.bytes_as_string_view()),
            qstring_from_utf16_view(c.partition_key.utf16_view()),
        };
        existingByKey.insert(
            std::move(key),
            ExistingTimes {
                static_cast<qint64>(c.last_access_time.milliseconds_since_epoch()),
                static_cast<qint64>(c.creation_time.milliseconds_since_epoch()),
            });
    }

    int restored = 0;
    for (SessionCookieRecord const& rec : cookies) {
        if (rec.name.isEmpty() || rec.domain.isEmpty())
            continue;
        if (rec.expiryTimeMs <= now)
            continue;
        CookieKey const key {
            rec.name,
            rec.domain,
            rec.hostOnly,
            rec.path.isEmpty() ? QStringLiteral("/") : rec.path,
            rec.partitionKey,
        };
        if (auto it = existingByKey.constFind(key); it != existingByKey.constEnd()) {
            if (it->lastAccessMs > rec.lastAccessTimeMs)
                continue;
            if (it->lastAccessMs == rec.lastAccessTimeMs && it->creationMs >= rec.creationTimeMs)
                continue;
        }
        jar.update_cookie(toLadybirdCookie(rec));
        ++restored;
    }
    return restored;
}

int SessionCookiesStore::restoreFileIntoJar(WebView::CookieJar& jar, QString const& path, qint64 nowMs)
{
    if (path.trimmed().isEmpty())
        return 0;
    auto const file = SafeStateFile::read(path, SafeStateFile::largeLimit);
    QVector<SessionCookieRecord> records;
    if (file.status != ReadFileStatus::Ok || !decodeSnapshot(file.rawBytes, records))
        return 0;
    // This file only ever holds session-only cookies.
    for (SessionCookieRecord& rec : records)
        rec.persistent = false;
    return restoreIntoJar(jar, records, nowMs);
}

void SessionCookiesStore::setPersistenceEnabled(bool enabled)
{
    m_persistenceEnabled = enabled;
    if (!m_persistenceEnabled)
        m_debounceTimer.stop();
    updateRefreshTimer();
}

void SessionCookiesStore::setSnapshotPath(QString const& path)
{
    m_snapshotPath = path.trimmed();
    m_writeProtectedForNewerVersion = SessionStore::inspectJsonFile(m_snapshotPath, kSchemaVersion).status
        == SessionStore::LoadStatus::NewerVersion;
    updateRefreshTimer();
}

void SessionCookiesStore::setJarProviderForTesting(std::function<WebView::CookieJar*()> provider)
{
    m_jarProviderForTesting = std::move(provider);
}

void SessionCookiesStore::setRefreshIntervalForTesting(int intervalMs)
{
    m_refreshTimer.setInterval(std::max(1, intervalMs));
}

WebView::CookieJar* SessionCookiesStore::resolveJar() const
{
    if (m_jarProviderForTesting)
        return m_jarProviderForTesting();
    if (!WebView::Application::is_initialized())
        return nullptr;
    return WebView::Application::default_session().cookie_jar.ptr();
}

bool SessionCookiesStore::hasOpenNonPrivateTab() const
{
    auto const* tabs = m_tabManager.data();
    if (!tabs)
        return false;
    for (auto const& tab : tabs->tabs()) {
        if (!tab.isLoaded || !tab.internalPage.isEmpty())
            continue;
        if (!tab.isEssential && tabs->isWorkspaceSandboxed(tab.workspaceId))
            continue;
        if (tab.webView && tab.webView->privateSession())
            continue;
        return true;
    }
    return false;
}

void SessionCookiesStore::updateRefreshTimer()
{
    bool const want = m_persistenceEnabled
        && !m_shutdown
        && !m_snapshotPath.isEmpty()
        && hasOpenNonPrivateTab();
    if (want) {
        if (!m_refreshTimer.isActive())
            m_refreshTimer.start();
    } else if (m_refreshTimer.isActive()) {
        m_refreshTimer.stop();
    }
}

void SessionCookiesStore::bindTabManager(TabManager* tabManager)
{
    if (m_tabManager == tabManager)
        return;
    disconnectAll();
    m_tabManager = tabManager;
    if (!m_tabManager || m_shutdown) {
        updateRefreshTimer();
        return;
    }

    m_tabManagerConns.append(connect(m_tabManager, &TabManager::sessionSavedSync, this, [this]() {
        saveNow();
    }));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::sessionSavedBackground, this, [this]() {
        saveInBackground();
    }));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabWebViewAttached, this, &SessionCookiesStore::attachToWebView));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabClosed, this, &SessionCookiesStore::handleTabClosed));
    m_tabManagerConns.append(connect(m_tabManager, &QAbstractItemModel::rowsInserted, this, &SessionCookiesStore::updateRefreshTimer));
    m_tabManagerConns.append(connect(m_tabManager, &QAbstractItemModel::rowsRemoved, this, &SessionCookiesStore::updateRefreshTimer));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::browsingDataCleared, this, &SessionCookiesStore::saveNow));
    m_tabManagerConns.append(connect(m_tabManager, &QAbstractItemModel::modelReset, this, &SessionCookiesStore::updateRefreshTimer));
    m_tabManagerConns.append(connect(
        m_tabManager,
        &QAbstractItemModel::dataChanged,
        this,
        [this](QModelIndex const&, QModelIndex const&, QList<int> const& roles) {
            if (roles.isEmpty()
                || roles.contains(TabManager::IsLoadedRole)
                || roles.contains(TabManager::InternalPageRole)
                || roles.contains(TabManager::IsEssentialRole)
                || roles.contains(TabManager::WorkspaceSandboxedRole)) {
                updateRefreshTimer();
            }
        }));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::workspacesChanged, this, &SessionCookiesStore::updateRefreshTimer));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabUnloaded, this, &SessionCookiesStore::updateRefreshTimer));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabLifecycleStateChanged, this, &SessionCookiesStore::updateRefreshTimer));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabsMovedToWorkspace, this, &SessionCookiesStore::updateRefreshTimer));

    for (auto const& tab : m_tabManager->tabs()) {
        if (tab.webView)
            attachToWebView(tab.id, tab.webView);
    }
    updateRefreshTimer();
}

void SessionCookiesStore::attachToWebView(int tabId, RavelWebViewItem* view)
{
    if (!view || tabId < 0 || m_shutdown)
        return;
    handleTabClosed(tabId);

    QVector<QMetaObject::Connection> conns;
    QPointer<RavelWebViewItem> safeView(view);
    auto saveAfterLoad = [this, safeView](QString const&) {
        if (!safeView || safeView->privateSession())
            return;
        scheduleSave();
    };
    conns.append(connect(view, &RavelWebViewItem::loadFinished, this, saveAfterLoad));
    conns.append(connect(view, &RavelWebViewItem::pageAdopted, this, saveAfterLoad));
    conns.append(connect(view, &RavelWebViewItem::userInteracted, this, [this, safeView]() {
        if (!safeView || safeView->privateSession())
            return;
        scheduleSave();
    }));
    conns.append(connect(view, &RavelWebViewItem::privateSessionChanged, this, &SessionCookiesStore::updateRefreshTimer));
    conns.append(connect(view, &RavelWebViewItem::destroyed, this, [this, tabId]() {
        m_webViewConns.remove(tabId);
        updateRefreshTimer();
    }));
    m_webViewConns.insert(tabId, std::move(conns));
    updateRefreshTimer();
}

void SessionCookiesStore::handleTabClosed(int tabId)
{
    if (auto it = m_webViewConns.find(tabId); it != m_webViewConns.end()) {
        for (auto const& conn : it.value())
            disconnect(conn);
        m_webViewConns.erase(it);
    }
    updateRefreshTimer();
}

void SessionCookiesStore::disconnectAll()
{
    for (auto const& conn : m_tabManagerConns)
        disconnect(conn);
    m_tabManagerConns.clear();
    for (auto const& list : m_webViewConns) {
        for (auto const& conn : list)
            disconnect(conn);
    }
    m_webViewConns.clear();
}

void SessionCookiesStore::scheduleSave()
{
    if (!m_persistenceEnabled || m_shutdown || m_writeProtectedForNewerVersion || m_snapshotPath.isEmpty())
        return;
    if (!m_debounceTimer.isActive())
        m_debounceTimer.start();
}

bool SessionCookiesStore::saveNow()
{
    m_debounceTimer.stop();
    if (!m_persistenceEnabled || m_shutdown || m_writeProtectedForNewerVersion || m_snapshotPath.isEmpty())
        return false;
    auto* jar = resolveJar();
    if (!jar)
        return false;

    QVector<SessionCookieRecord> const records = captureFromJar(*jar);

    quint64 const seq = m_writer.reserveSyncWrite();
    std::lock_guard writeLock(m_writeMutex);
    return writeLocked(m_snapshotPath, records, seq, /*skipIfSame=*/true, SessionStore::DirSync::Yes);
}

void SessionCookiesStore::saveInBackground()
{
    m_debounceTimer.stop();
    if (!m_persistenceEnabled || m_shutdown || m_writeProtectedForNewerVersion || m_snapshotPath.isEmpty())
        return;
    auto* jar = resolveJar();
    if (!jar)
        return;

    QVector<SessionCookieRecord> records = captureFromJar(*jar);
    m_writer.submit([&](quint64 seq) { return Job { m_snapshotPath, std::move(records), seq }; });
}

bool SessionCookiesStore::writeLocked(
    QString const& path,
    QVector<SessionCookieRecord> const& records,
    quint64 seq,
    bool skipIfSame,
    SessionStore::DirSync dirSync)
{
    if (seq < m_lastCommittedSeq)
        return true;
    if (skipIfSame && m_hasCommittedRecords && path == m_lastPath
        && QFileInfo::exists(path) && sameSnapshotContent(records, m_lastCommittedRecords)) {
        m_lastCommittedSeq = seq;
        m_skippedWriteCount.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    QByteArray const bytes = encodeSnapshot(records);
    QString err;
    bool const ok = saveSnapshotBytes(path, bytes, &err, dirSync);
    if (ok) {
        m_lastCommittedSeq = seq;
        m_lastPath = path;
        m_lastCommittedRecords = records;
        m_hasCommittedRecords = true;
        m_writeCount.fetch_add(1, std::memory_order_relaxed);
    } else if (!err.isEmpty()) {
        // Never log cookie names or values — only the filesystem error string.
        std::cerr << "ravel-shell: failed to save session cookies (" << err.toStdString() << ")\n";
    }
    return ok;
}

void SessionCookiesStore::writeInBackground(Job job)
{
    std::lock_guard writeLock(m_writeMutex);
    writeLocked(job.path, job.records, job.seq, /*skipIfSame=*/true, SessionStore::DirSync::No);
}

bool SessionCookiesStore::waitForIdle(int timeoutMs)
{
    return m_writer.waitForIdle(timeoutMs);
}

void SessionCookiesStore::shutdown()
{
    m_shutdown = true;
    m_debounceTimer.stop();
    m_refreshTimer.stop();
    disconnectAll();
    m_writer.shutdown(CoalescingWriter<Job>::Shutdown::Discard);
}

} // namespace Ravel
