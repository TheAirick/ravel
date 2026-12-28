#include "model/HistoryStore.h"

#include "config/RavelConfig.h"
#include "engine/ErrorPage.h"
#include "engine/RavelWebViewItem.h"
#include "model/ErrorPageTitle.h"
#include "model/SessionStore.h"
#include "model/TabManager.h"
#include "model/TextMatch.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QJSEngine>
#include <QSet>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <chrono>
#include <iostream>

#include <pthread.h>

namespace Ravel {

namespace {

// Every page is titled with its own address until it gives a name (RAV-250). `normalizedUrl` is that address as
// History keeps it.
bool namesPage(QString const& title, QString const& url, QString const& normalizedUrl)
{
    auto const withoutFragment = [](QString const& address) { return address.section(QLatin1Char('#'), 0, 0); };
    return !title.isEmpty() && title != normalizedUrl && withoutFragment(title) != withoutFragment(url.trimmed());
}

int scoreHistoryQuery(QString const& queryLower, QString const& title, QString const& url)
{
    if (queryLower.isEmpty())
        return 100;

    QString const titleLower = title.toLower();
    QString const urlLower = url.toLower();

    int best = 0;
    if (titleLower == queryLower)
        best = std::max(best, 1000);
    else if (titleLower.startsWith(queryLower))
        best = std::max(best, 800);
    else if (titleLower.contains(queryLower))
        best = std::max(best, 600);

    if (urlLower.contains(queryLower))
        best = std::max(best, 500);

    if (best > 0)
        return best;

    // Multi-term AND substring match across title + url.
    QStringList const terms = queryLower.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (terms.size() > 1) {
        bool allMatch = true;
        for (QString const& term : terms) {
            if (!titleLower.contains(term) && !urlLower.contains(term)) {
                allMatch = false;
                break;
            }
        }
        if (allMatch)
            return 420;
    }

    return 0;
}

}

HistoryStore::HistoryStore(bool standaloneForTesting, QObject* parent)
    : QObject(parent)
{
    Q_UNUSED(standaloneForTesting);
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(400);
    connect(&m_saveTimer, &QTimer::timeout, this, [this]() {
        if (m_persistenceEnabled && m_dirty)
            saveInBackground();
    });
}

HistoryStore::~HistoryStore()
{
    if (m_persistenceEnabled && m_dirty)
        saveNow();
    shutdown();
}

HistoryStore* HistoryStore::instance()
{
    static HistoryStore* s_instance = new HistoryStore(/*standaloneForTesting=*/false);
    return s_instance;
}

HistoryStore* HistoryStore::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

QString HistoryStore::defaultHistoryPath()
{
    QString stateHome = qEnvironmentVariable("XDG_STATE_HOME").trimmed();
    if (stateHome.isEmpty())
        stateHome = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation).trimmed();
    if (stateHome.isEmpty())
        stateHome = QDir::homePath() + QStringLiteral("/.local/state");
    return QDir(stateHome).filePath(QStringLiteral("ravel/history.json"));
}

QString HistoryStore::sanitizeUrlForHistory(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return {};
    QUrl const url(trimmed);
    if (!url.isValid())
        return {};
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    if (url.host().trimmed().isEmpty())
        return {};
    return url.toString(QUrl::RemoveUserInfo | QUrl::RemoveFragment);
}

bool HistoryStore::isRecordableUrl(QString const& rawUrl)
{
    return !sanitizeUrlForHistory(rawUrl).isEmpty();
}

QString HistoryStore::stableIdForUrl(QString const& rawUrl)
{
    QString const normalized = sanitizeUrlForHistory(rawUrl);
    if (normalized.isEmpty())
        return {};
    QByteArray const digest = QCryptographicHash::hash(normalized.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QString::fromLatin1(digest.constData(), 16);
}

bool HistoryStore::isValidStableId(QString const& stableId)
{
    if (stableId.size() != 16)
        return false;
    for (QChar const ch : stableId) {
        bool const isDigit = ch >= QLatin1Char('0') && ch <= QLatin1Char('9');
        bool const isHexLower = ch >= QLatin1Char('a') && ch <= QLatin1Char('f');
        if (!isDigit && !isHexLower)
            return false;
    }
    return true;
}

QString HistoryStore::displayHostForUrl(QString const& rawUrl)
{
    QUrl const url(rawUrl.trimmed());
    if (!url.isValid())
        return {};
    QString host = url.host().toLower();
    if (host.startsWith(QStringLiteral("www.")))
        host = host.mid(4);
    if (url.port() > 0 && (host == QStringLiteral("localhost") || host == QStringLiteral("127.0.0.1")))
        host += QStringLiteral(":%1").arg(url.port());
    return host;
}

QString HistoryStore::formatRelativeTime(qint64 visitedAtMs, qint64 nowMs)
{
    qint64 const effectiveNow = nowMs > 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();
    qint64 const deltaSec = std::max<qint64>(0, (effectiveNow - visitedAtMs) / 1000);
    if (deltaSec < 60)
        return QStringLiteral("Just now");
    if (deltaSec < 3600)
        return QStringLiteral("%1m ago").arg(deltaSec / 60);
    if (deltaSec < 86400)
        return QStringLiteral("%1h ago").arg(deltaSec / 3600);
    if (deltaSec < 86400 * 7)
        return QStringLiteral("%1d ago").arg(deltaSec / 86400);
    return QDateTime::fromMSecsSinceEpoch(visitedAtMs).toString(QStringLiteral("MMM d"));
}

void HistoryStore::setPersistenceEnabled(bool enabled)
{
    if (m_persistenceEnabled == enabled)
        return;
    m_persistenceEnabled = enabled;
    if (!m_persistenceEnabled) {
        m_saveTimer.stop();
        m_dirty = false;
    }
    emit persistenceEnabledChanged();
}

QString HistoryStore::historyPath() const
{
    if (!m_pathOverride.isEmpty())
        return m_pathOverride;
    return defaultHistoryPath();
}

void HistoryStore::setHistoryPathForTesting(QString const& path)
{
    m_pathOverride = path;
}

void HistoryStore::markDirty()
{
    if (!m_persistenceEnabled)
        return;
    m_dirty = true;
    m_saveTimer.start();
}

int HistoryStore::findIndexByUrl(QString const& normalizedUrl) const
{
    for (int i = 0; i < m_entries.size(); ++i) {
        if (m_entries.at(i).url == normalizedUrl)
            return i;
    }
    return -1;
}

bool HistoryStore::storeHostFavicon(QString const& host, QString const& faviconSource)
{
    QString const cleanHost = host.trimmed().toLower();
    QString const cleanFav = faviconSource.trimmed();
    if (cleanHost.isEmpty() || cleanFav.isEmpty())
        return false;
    // Drop oversized favicon data URLs to keep history.json compact on disk.
    if (cleanFav.toUtf8().size() > kMaxFaviconBytes)
        return false;

    auto it = m_hostFavicons.find(cleanHost);
    bool const changed = (it == m_hostFavicons.end() || it.value() != cleanFav);
    m_hostFavicons.insert(cleanHost, cleanFav);
    m_hostFaviconOrder.removeAll(cleanHost);
    m_hostFaviconOrder.prepend(cleanHost);
    while (m_hostFaviconOrder.size() > kMaxHostFavicons) {
        QString const evicted = m_hostFaviconOrder.takeLast();
        m_hostFavicons.remove(evicted);
    }
    return changed;
}

QString HistoryStore::faviconForUrl(QString const& url) const
{
    QString const host = displayHostForUrl(url);
    if (host.isEmpty())
        return {};
    return m_hostFavicons.value(host);
}

void HistoryStore::recordVisit(
    QString const& url,
    QString const& title,
    QString const& faviconSource,
    QString const& workspaceId,
    qint64 nowMs)
{
    QString const normalizedUrl = sanitizeUrlForHistory(url);
    if (normalizedUrl.isEmpty())
        return;

    m_loadFailedNoBackup = false;
    m_explicitlyCleared = false;

    qint64 const stamp = nowMs > 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();
    QString const host = displayHostForUrl(normalizedUrl);
    QString cleanTitle = title.trimmed();
    if (cleanTitle.isEmpty())
        cleanTitle = host;

    if (!faviconSource.trimmed().isEmpty())
        storeHostFavicon(host, faviconSource);
    QString const resolvedFavicon = m_hostFavicons.value(host);

    int const existingIdx = findIndexByUrl(normalizedUrl);
    if (existingIdx >= 0) {
        HistoryEntry entry = m_entries.at(existingIdx);
        bool const rapidReload = (stamp >= entry.visitedAtMs)
            && ((stamp - entry.visitedAtMs) <= kReloadDedupWindowMs);
        if (!rapidReload)
            entry.visitCount = std::max(1, entry.visitCount) + 1;
        entry.visitedAtMs = std::max(entry.visitedAtMs, stamp);
        // The name it had stays until the page gives one.
        if (entry.title.isEmpty() || namesPage(title.trimmed(), url, normalizedUrl))
            entry.title = cleanTitle;
        entry.faviconSource = resolvedFavicon;
        if (!workspaceId.trimmed().isEmpty())
            entry.workspaceId = workspaceId.trimmed();
        if (entry.stableId.isEmpty())
            entry.stableId = stableIdForUrl(normalizedUrl);

        m_entries.removeAt(existingIdx);
        m_entries.prepend(std::move(entry));
        emit historyChanged();
        markDirty();
        return;
    }

    HistoryEntry next;
    next.stableId = stableIdForUrl(normalizedUrl);
    next.url = normalizedUrl;
    next.title = cleanTitle;
    next.faviconSource = resolvedFavicon;
    next.workspaceId = workspaceId.trimmed();
    next.visitedAtMs = stamp;
    next.visitCount = 1;
    m_entries.prepend(std::move(next));
    if (m_entries.size() > kMaxEntries)
        m_entries.resize(kMaxEntries);

    emit historyChanged();
    markDirty();
}

void HistoryStore::updateMetadataForUrl(QString const& url, QString const& title, QString const& faviconSource)
{
    QString const normalizedUrl = sanitizeUrlForHistory(url);
    if (normalizedUrl.isEmpty())
        return;

    // A late title or icon cannot undo a clear or authorize a write after
    // a failed load. Check the visit before touching the host icon cache.
    int const idx = findIndexByUrl(normalizedUrl);
    if (idx < 0)
        return;

    QString const host = displayHostForUrl(normalizedUrl);
    bool changed = false;
    if (!faviconSource.trimmed().isEmpty()) {
        if (storeHostFavicon(host, faviconSource)) {
            QString const resolved = m_hostFavicons.value(host);
            for (HistoryEntry& e : m_entries) {
                if (displayHostForUrl(e.url) == host && e.faviconSource != resolved)
                    e.faviconSource = resolved;
            }
            changed = true;
        }
    }

    HistoryEntry& entry = m_entries[idx];
    QString const cleanTitle = title.trimmed();
    if (entry.title != cleanTitle && namesPage(cleanTitle, url, normalizedUrl)) {
        entry.title = cleanTitle;
        changed = true;
    }

    if (changed) {
        emit historyChanged();
        markDirty();
    }
}

QVector<HistorySearchMatch> HistoryStore::searchEntries(QString const& query, int limit) const
{
    int const clampedLimit = std::clamp(limit <= 0 ? 50 : limit, 1, kMaxEntries);
    QString const queryLower = query.trimmed().toLower();

    QVector<HistorySearchMatch> matches;
    matches.reserve(std::min<qsizetype>(m_entries.size(), clampedLimit * 2));

    for (int i = 0; i < m_entries.size(); ++i) {
        HistoryEntry const& entry = m_entries.at(i);
        int const score = scoreHistoryQuery(queryLower, entry.title, entry.url);
        if (score <= 0)
            continue;
        matches.append(HistorySearchMatch {
            .entryIndex = i,
            .entry = entry,
            .score = score,
        });
    }

    if (!queryLower.isEmpty()) {
        std::stable_sort(matches.begin(), matches.end(), [](HistorySearchMatch const& a, HistorySearchMatch const& b) {
            if (a.score != b.score)
                return a.score > b.score;
            return a.entry.visitedAtMs > b.entry.visitedAtMs;
        });
    }

    if (matches.size() > clampedLimit)
        matches.resize(clampedLimit);
    return matches;
}

QVariantList HistoryStore::search(QString const& query, int limit) const
{
    return rowsFor(searchEntries(query, limit));
}

QVariantList HistoryStore::suggestions(QString const& typed, int limit) const
{
    TypedMatcher const matcher(typed, RavelConfig::judgeTypedText(typed).url);
    if (matcher.isEmpty())
        return {};
    QVector<HistorySearchMatch> matches;
    for (int i = 0; i < m_entries.size(); ++i) {
        HistoryEntry const& entry = m_entries.at(i);
        int const score = std::max({ matcher.scoreText(entry.title), matcher.scoreAddress(entry.url),
            matcher.scoreText(displayHostForUrl(entry.url)) * 80 / 100 });
        if (score > 0)
            matches.append(HistorySearchMatch { .entryIndex = i, .entry = entry, .score = score });
    }
    std::stable_sort(matches.begin(), matches.end(), [](HistorySearchMatch const& a, HistorySearchMatch const& b) {
        return a.score != b.score ? a.score > b.score : a.entry.visitedAtMs > b.entry.visitedAtMs;
    });
    matches.resize(std::min<qsizetype>(matches.size(), std::clamp(limit, 1, kMaxEntries)));
    return rowsFor(matches);
}

QVariantList HistoryStore::rowsFor(QVector<HistorySearchMatch> const& matches) const
{
    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    QVariantList out;
    out.reserve(matches.size());
    for (HistorySearchMatch const& m : matches) {
        QString const host = displayHostForUrl(m.entry.url);
        QString const fav = m.entry.faviconSource.isEmpty() ? m_hostFavicons.value(host) : m.entry.faviconSource;
        out.append(QVariantMap {
            { QStringLiteral("index"), m.entryIndex },
            { QStringLiteral("id"), m.entry.stableId },
            { QStringLiteral("url"), m.entry.url },
            { QStringLiteral("title"), m.entry.title },
            { QStringLiteral("host"), host },
            { QStringLiteral("faviconSource"), fav },
            { QStringLiteral("workspaceId"), m.entry.workspaceId },
            { QStringLiteral("visitedAtMs"), m.entry.visitedAtMs },
            { QStringLiteral("visitCount"), m.entry.visitCount },
            { QStringLiteral("relativeTime"), formatRelativeTime(m.entry.visitedAtMs, nowMs) },
            { QStringLiteral("exactAddress"), m.score >= TypedMatcher::kSameAddress },
        });
    }
    return out;
}

bool HistoryStore::removeEntry(QString const& url)
{
    QString const normalized = sanitizeUrlForHistory(url);
    int const idx = normalized.isEmpty() ? findIndexByUrl(url.trimmed()) : findIndexByUrl(normalized);
    if (idx < 0)
        return false;
    m_entries.removeAt(idx);
    if (m_entries.isEmpty())
        m_explicitlyCleared = true;
    emit historyChanged();
    markDirty();
    return true;
}

void HistoryStore::clearHistory()
{
    QString const path = historyPath();
    if (m_entries.isEmpty() && m_hostFavicons.isEmpty()
        && !QFileInfo::exists(SessionStore::lastGoodBackupPath(path))
        && SessionStore::listDamagedFiles(path).isEmpty()) {
        return;
    }
    m_entries.clear();
    m_hostFavicons.clear();
    m_hostFaviconOrder.clear();
    m_loadFailedNoBackup = false;
    m_explicitlyCleared = true;
    emit historyChanged();
    markDirty();
}

QString HistoryStore::urlAt(int index) const
{
    if (index < 0 || index >= m_entries.size())
        return {};
    return m_entries.at(index).url;
}

QString HistoryStore::urlForStableId(QString const& stableId) const
{
    if (!isValidStableId(stableId))
        return {};
    for (HistoryEntry const& entry : m_entries) {
        if (entry.stableId == stableId)
            return entry.url;
    }
    return {};
}

void HistoryStore::loadFromJsonObject(QJsonObject const& root)
{
    m_hostFavicons.clear();
    m_hostFaviconOrder.clear();
    QJsonObject const favMapObj = root.value(QStringLiteral("hostFavicons")).toObject();
    for (auto it = favMapObj.constBegin(); it != favMapObj.constEnd(); ++it) {
        if (it.value().isString())
            storeHostFavicon(it.key(), it.value().toString());
    }

    QVector<HistoryEntry> loaded;
    QHash<QString, int> seenUrlIndex;
    QJsonArray const arr = root.value(QStringLiteral("entries")).toArray();
    loaded.reserve(std::min<qsizetype>(arr.size(), kMaxEntries));
    for (QJsonValue const& v : arr) {
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        QString const url = sanitizeUrlForHistory(obj.value(QStringLiteral("url")).toString());
        if (url.isEmpty())
            continue;

        QString const host = displayHostForUrl(url);
        // Backwards-compatible migration: import per-entry faviconSource into bounded per-host map.
        QString const legacyFav = obj.value(QStringLiteral("faviconSource")).toString().trimmed();
        if (!legacyFav.isEmpty() && !m_hostFavicons.contains(host))
            storeHostFavicon(host, legacyFav);

        qint64 const visitedAt = static_cast<qint64>(obj.value(QStringLiteral("visitedAtMs")).toDouble(0));
        int const visitCount = std::max(1, obj.value(QStringLiteral("visitCount")).toInt(1));

        // Deduplicate entries whose URLs collapse after credential/fragment stripping.
        if (auto seenIt = seenUrlIndex.constFind(url); seenIt != seenUrlIndex.constEnd()) {
            HistoryEntry& prev = loaded[seenIt.value()];
            prev.visitCount += visitCount;
            prev.visitedAtMs = std::max(prev.visitedAtMs, visitedAt);
            if (QString const other = obj.value(QStringLiteral("title")).toString().trimmed();
                !other.isEmpty() && isErrorPageTitle(prev.title, url) && !isErrorPageTitle(other, url))
                prev.title = other;
            continue;
        }

        HistoryEntry e;
        e.stableId = stableIdForUrl(url);
        e.url = url;
        e.title = obj.value(QStringLiteral("title")).toString().trimmed();
        if (e.title.isEmpty())
            e.title = host;
        e.faviconSource = m_hostFavicons.value(host);
        e.workspaceId = obj.value(QStringLiteral("workspaceId")).toString();
        e.visitedAtMs = visitedAt;
        e.visitCount = visitCount;
        seenUrlIndex.insert(url, static_cast<int>(loaded.size()));
        loaded.append(std::move(e));
        if (loaded.size() >= kMaxEntries)
            break;
    }

    // RAV-239: until Dec 2026 a visit that failed was saved as "Can't reach ...", and could rename a page
    // that had loaded before. An entry seen only once, on a site that never loaded anything (no icon, no page
    // with a name of its own), never was a page. Any other may have been, so it stays, under its site's name.
    QSet<QString> reachedHosts;
    for (HistoryEntry const& e : std::as_const(loaded)) {
        if (!isErrorPageTitle(e.title, e.url))
            reachedHosts.insert(displayHostForUrl(e.url));
    }
    loaded.removeIf([&](HistoryEntry const& e) {
        return e.visitCount == 1 && e.faviconSource.isEmpty() && isErrorPageTitle(e.title, e.url)
            && !reachedHosts.contains(displayHostForUrl(e.url));
    });
    for (HistoryEntry& e : loaded) {
        if (isErrorPageTitle(e.title, e.url))
            e.title = displayHostForUrl(e.url);
    }

    m_entries = std::move(loaded);
    m_dirty = false;
    emit historyChanged();
}

bool HistoryStore::load()
{
    if (!m_persistenceEnabled && m_pathOverride.isEmpty())
        return false;
    waitForIdle();

    m_restoredFromBackup = false;
    m_writeProtectedForNewerVersion = false;
    m_loadFailedNoBackup = false;
    m_explicitlyCleared = false;

    QString const path = historyPath();
    SessionStore::LoadResult const res = SessionStore::inspectJsonFile(path, kSchemaVersion);
    if (res.status == SessionStore::LoadStatus::Missing)
        return false;

    if (res.status == SessionStore::LoadStatus::Ok) {
        loadFromJsonObject(res.root);
        if (!m_entries.isEmpty() && !QFileInfo::exists(SessionStore::lastGoodBackupPath(path))) {
            QFile rawFile(path);
            if (rawFile.open(QIODevice::ReadOnly))
                SessionStore::saveBackupBytesToFile(SessionStore::lastGoodBackupPath(path), rawFile.readAll());
        }
        return true;
    }

    if (res.status == SessionStore::LoadStatus::NewerVersion) {
        m_writeProtectedForNewerVersion = true;
        std::cerr << "ravel-shell: history file uses newer schema version " << res.schemaVersion
                  << "; keeping file untouched on disk\n";
        if (res.root.value(QStringLiteral("entries")).isArray()) {
            loadFromJsonObject(res.root);
            return true;
        }
        emit historyChanged();
        return false;
    }

    // Damaged or unreadable history.json: move it aside and restore from .last-good when available.
    QString damagedPath;
    bool const quarantined = SessionStore::quarantineDamagedFile(path, &damagedPath);
    std::cerr << "ravel-shell: ignoring damaged history file (" << res.error.toStdString() << ")";
    if (quarantined)
        std::cerr << " — moved aside to " << damagedPath.toStdString();

    QString const backupPath = SessionStore::lastGoodBackupPath(path);
    SessionStore::LoadResult const cand = SessionStore::inspectJsonFile(backupPath, kSchemaVersion);
    if (cand.status == SessionStore::LoadStatus::Ok) {
        QFile candFile(backupPath);
        if (candFile.open(QIODevice::ReadOnly)) {
            QByteArray const candBytes = candFile.readAll();
            m_restoredFromBackup = true;
            loadFromJsonObject(cand.root);
            SessionStore::saveBytesToFile(path, candBytes, nullptr, SessionStore::DirSync::No);
            std::cerr << "; restored from backup " << backupPath.toStdString() << "\n";
            return true;
        }
    }

    m_loadFailedNoBackup = true;
    emit historyChanged();
    std::cerr << "; starting with empty history (existing damaged copy preserved)\n";
    return false;
}

HistoryStore::SaveSnapshot HistoryStore::captureSnapshot(quint64 seq) const
{
    SaveSnapshot snap;
    snap.path = historyPath();
    snap.entries = m_entries;
    snap.hostFavicons = m_hostFavicons;
    snap.hostFaviconOrder = m_hostFaviconOrder;
    snap.explicitlyCleared = m_explicitlyCleared;
    snap.seq = seq;
    return snap;
}

bool HistoryStore::writeSnapshotLocked(SaveSnapshot const& snap)
{
    if (snap.seq < m_lastCommittedSeq)
        return true;

    QJsonArray arr;
    for (HistoryEntry const& e : snap.entries) {
        QJsonObject obj;
        obj.insert(QStringLiteral("url"), e.url);
        obj.insert(QStringLiteral("title"), e.title);
        obj.insert(QStringLiteral("workspaceId"), e.workspaceId);
        obj.insert(QStringLiteral("visitedAtMs"), static_cast<double>(e.visitedAtMs));
        obj.insert(QStringLiteral("visitCount"), e.visitCount);
        arr.append(obj);
    }

    // Deduplicated, bounded per-host favicon table (<= 512 hosts, <= 8 KiB each).
    QJsonObject hostFavObj;
    int savedFavs = 0;
    for (QString const& host : snap.hostFaviconOrder) {
        if (savedFavs >= kMaxHostFavicons)
            break;
        auto it = snap.hostFavicons.constFind(host);
        if (it == snap.hostFavicons.constEnd() || it.value().toUtf8().size() > kMaxFaviconBytes)
            continue;
        hostFavObj.insert(host, it.value());
        ++savedFavs;
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), kSchemaVersion);
    root.insert(QStringLiteral("hostFavicons"), hostFavObj);
    root.insert(QStringLiteral("entries"), arr);

    QByteArray const bytes = SessionStore::encodeSession(root);
    bool const ok = SessionStore::saveBytesToFile(snap.path, bytes, nullptr, SessionStore::DirSync::No);
    if (ok) {
        m_lastCommittedSeq = snap.seq;
        if (!snap.entries.isEmpty()) {
            SessionStore::saveBackupBytesToFile(SessionStore::lastGoodBackupPath(snap.path), bytes);
        } else if (snap.explicitlyCleared) {
            QFile::remove(SessionStore::lastGoodBackupPath(snap.path));
            SessionStore::removeDamagedFiles(snap.path);
        }
    }
    return ok;
}

bool HistoryStore::saveNow()
{
    m_saveTimer.stop();
    if (!m_persistenceEnabled && m_pathOverride.isEmpty())
        return false;
    if (m_writeProtectedForNewerVersion)
        return false;
    if (m_entries.isEmpty() && !m_explicitlyCleared && m_loadFailedNoBackup) {
        m_dirty = false;
        return false;
    }

    quint64 seq = 0;
    {
        std::lock_guard lock(m_mutex);
        if (m_pending.has_value()) {
            m_pending.reset();
            m_idle.notify_all();
        }
        seq = m_nextSeq++;
    }
    SaveSnapshot const snap = captureSnapshot(seq);
    std::lock_guard writeLock(m_writeMutex);
    bool const ok = writeSnapshotLocked(snap);
    if (ok) {
        m_dirty = false;
        if (snap.entries.isEmpty() && snap.explicitlyCleared)
            m_explicitlyCleared = false;
    }
    return ok;
}

void HistoryStore::saveInBackground()
{
    m_saveTimer.stop();
    if (m_shutdown || (!m_persistenceEnabled && m_pathOverride.isEmpty()))
        return;
    if (m_writeProtectedForNewerVersion)
        return;
    if (m_entries.isEmpty() && !m_explicitlyCleared && m_loadFailedNoBackup) {
        m_dirty = false;
        return;
    }

    quint64 seq = 0;
    {
        std::lock_guard lock(m_mutex);
        if (m_stop)
            return;
        seq = m_nextSeq++;
        SaveSnapshot snap = captureSnapshot(seq);
        m_pending = std::move(snap);
        if (!m_thread.joinable())
            m_thread = std::thread([this]() { workerRun(); });
    }
    m_dirty = false;
    if (m_entries.isEmpty() && m_explicitlyCleared)
        m_explicitlyCleared = false;
    m_wake.notify_one();
}

void HistoryStore::workerRun()
{
    pthread_setname_np(pthread_self(), "ravel-history");
    for (;;) {
        SaveSnapshot snap;
        {
            std::unique_lock lock(m_mutex);
            m_wake.wait(lock, [this]() { return m_stop || m_pending.has_value(); });
            if (!m_pending.has_value())
                return;
            snap = std::move(*m_pending);
            m_pending.reset();
            m_inFlight = true;
        }

        int const testDelayMs = m_writeDelayMsForTesting.load(std::memory_order_relaxed);
        if (testDelayMs > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(testDelayMs));

        bool writeOk = false;
        bool stillRelevantAfterFail = false;
        {
            std::lock_guard writeLock(m_writeMutex);
            writeOk = writeSnapshotLocked(snap);
            if (!writeOk)
                stillRelevantAfterFail = (snap.seq >= m_lastCommittedSeq);
        }
        bool const snapExplicitlyCleared = snap.explicitlyCleared;
        quint64 const snapSeq = snap.seq;
        snap.entries.clear();
        snap.hostFavicons.clear();
        snap.hostFaviconOrder.clear();

        if (!writeOk && stillRelevantAfterFail) {
            QPointer<HistoryStore> self(this);
            QMetaObject::invokeMethod(
                this,
                [self, snapSeq, snapExplicitlyCleared]() {
                    if (!self || self->m_shutdown)
                        return;
                    bool hasNewer = false;
                    {
                        std::lock_guard lock(self->m_mutex);
                        hasNewer = self->m_nextSeq > snapSeq + 1;
                    }
                    if (!hasNewer) {
                        self->m_dirty = true;
                        if (snapExplicitlyCleared && self->m_entries.isEmpty())
                            self->m_explicitlyCleared = true;
                    }
                },
                Qt::QueuedConnection);
        }

        {
            std::lock_guard lock(m_mutex);
            m_inFlight = false;
        }
        m_idle.notify_all();
    }
}

bool HistoryStore::waitForIdle(int timeoutMs)
{
    std::unique_lock lock(m_mutex);
    return m_idle.wait_for(lock, std::chrono::milliseconds(std::max(0, timeoutMs)), [this]() {
        return !m_inFlight && !m_pending.has_value();
    });
}

void HistoryStore::shutdown()
{
    m_saveTimer.stop();
    // Flush any unsaved dirty state before stopping the worker so standalone callers (not just
    // main.cpp's aboutToQuit which already calls saveNow()) never lose pending entries.
    if (m_dirty)
        saveNow();
    m_shutdown = true;
    for (auto const& c : m_tabManagerConns)
        disconnect(c);
    m_tabManagerConns.clear();
    for (auto const& list : m_webViewConns) {
        for (auto const& c : list)
            disconnect(c);
    }
    m_webViewConns.clear();
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
    }
    m_wake.notify_all();
    if (m_thread.joinable())
        m_thread.join();
}

void HistoryStore::bindTabManager(TabManager* manager)
{
    if (m_tabManager == manager)
        return;

    for (auto const& c : m_tabManagerConns)
        disconnect(c);
    m_tabManagerConns.clear();
    for (auto const& list : m_webViewConns) {
        for (auto const& c : list)
            disconnect(c);
    }
    m_webViewConns.clear();

    m_tabManager = manager;
    if (!m_tabManager)
        return;

    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabWebViewAttached, this, &HistoryStore::attachToWebView));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabClosed, this, &HistoryStore::handleTabClosed));

    for (auto const& tab : m_tabManager->tabs()) {
        if (tab.webView)
            attachToWebView(tab.id, tab.webView);
    }
}

void HistoryStore::attachToWebView(int tabId, RavelWebViewItem* view)
{
    if (!view || tabId < 0)
        return;
    if (auto it = m_webViewConns.find(tabId); it != m_webViewConns.end()) {
        for (auto const& c : it.value())
            disconnect(c);
        m_webViewConns.erase(it);
    }

    QVector<QMetaObject::Connection> conns;
    QPointer<RavelWebViewItem> safeView(view);

    auto recordLoadedPage = [this, tabId, safeView](QString const& loadedUrl) {
        // A visit that failed isn't one (RAV-239). Nor does its page name the site, or have its icon.
        if (!safeView || safeView->privateSession() || showsErrorPage(safeView))
            return;
        QString wsId;
        if (m_tabManager) {
            if (auto const* tab = m_tabManager->tabById(tabId)) {
                wsId = tab->workspaceId;
                if (m_tabManager->isTabSandboxedSession(*tab))
                    return;
            }
        }
        // A page without a name yet may have moved on to another address of its own.
        recordVisit(loadedUrl, safeView->titleIsPageAddress() ? loadedUrl : safeView->title(), safeView->faviconSource(), wsId);
    };
    conns.append(connect(view, &RavelWebViewItem::loadFinished, this, recordLoadedPage));
    // A page that started in Mini Ravel counts as a visit when it becomes a tab.
    conns.append(connect(view, &RavelWebViewItem::pageAdopted, this, recordLoadedPage));

    conns.append(connect(view, &RavelWebViewItem::titleChanged, this, [this, safeView]() {
        if (!safeView || safeView->privateSession() || safeView->titleIsPageAddress() || showsErrorPage(safeView))
            return;
        // The next page's title arrives before the view's own address changes.
        updateMetadataForUrl(shownPageUrl(safeView), safeView->title(), QString());
    }));

    conns.append(connect(view, &RavelWebViewItem::faviconSourceChanged, this, [this, safeView]() {
        if (!safeView || safeView->privateSession() || showsErrorPage(safeView))
            return;
        updateMetadataForUrl(safeView->url(), QString(), safeView->faviconSource());
    }));

    conns.append(connect(view, &RavelWebViewItem::destroyed, this, [this, tabId]() {
        m_webViewConns.remove(tabId);
    }));

    m_webViewConns.insert(tabId, conns);
}

void HistoryStore::handleTabClosed(int tabId)
{
    if (auto it = m_webViewConns.find(tabId); it != m_webViewConns.end()) {
        for (auto const& c : it.value())
            disconnect(c);
        m_webViewConns.erase(it);
    }
}

void HistoryStore::clearForTesting()
{
    m_saveTimer.stop();
    {
        std::lock_guard lock(m_mutex);
        m_pending.reset();
        m_idle.notify_all();
    }
    waitForIdle();
    m_dirty = false;
    m_restoredFromBackup = false;
    m_writeProtectedForNewerVersion = false;
    m_loadFailedNoBackup = false;
    m_explicitlyCleared = false;
    m_entries.clear();
    m_hostFavicons.clear();
    m_hostFaviconOrder.clear();
    m_pathOverride.clear();
    m_persistenceEnabled = false;
    emit historyChanged();
    emit persistenceEnabledChanged();
}

}
