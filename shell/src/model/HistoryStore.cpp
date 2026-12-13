#include "model/HistoryStore.h"

#include "engine/RavelWebViewItem.h"
#include "model/SessionStore.h"
#include "model/TabManager.h"

#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QJSEngine>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>

namespace Ravel {

namespace {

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
            saveNow();
    });
}

HistoryStore::~HistoryStore()
{
    if (m_persistenceEnabled && m_dirty)
        saveNow();
    for (auto const& c : m_tabManagerConns)
        disconnect(c);
    for (auto const& list : m_webViewConns) {
        for (auto const& c : list)
            disconnect(c);
    }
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

bool HistoryStore::isRecordableUrl(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return false;
    QUrl const url(trimmed);
    if (!url.isValid())
        return false;
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return false;
    return !url.host().trimmed().isEmpty();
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

void HistoryStore::recordVisit(
    QString const& url,
    QString const& title,
    QString const& faviconSource,
    QString const& workspaceId,
    qint64 nowMs)
{
    QString const trimmedUrl = url.trimmed();
    if (!isRecordableUrl(trimmedUrl))
        return;

    qint64 const stamp = nowMs > 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();
    QString cleanTitle = title.trimmed();
    if (cleanTitle.isEmpty())
        cleanTitle = displayHostForUrl(trimmedUrl);

    int const existingIdx = findIndexByUrl(trimmedUrl);
    if (existingIdx >= 0) {
        HistoryEntry entry = m_entries.at(existingIdx);
        bool const rapidReload = (stamp >= entry.visitedAtMs)
            && ((stamp - entry.visitedAtMs) <= kReloadDedupWindowMs);
        if (!rapidReload)
            entry.visitCount = std::max(1, entry.visitCount) + 1;
        entry.visitedAtMs = std::max(entry.visitedAtMs, stamp);
        if (!cleanTitle.isEmpty())
            entry.title = cleanTitle;
        if (!faviconSource.trimmed().isEmpty())
            entry.faviconSource = faviconSource.trimmed();
        if (!workspaceId.trimmed().isEmpty())
            entry.workspaceId = workspaceId.trimmed();

        m_entries.removeAt(existingIdx);
        m_entries.prepend(std::move(entry));
        emit historyChanged();
        markDirty();
        return;
    }

    HistoryEntry next;
    next.url = trimmedUrl;
    next.title = cleanTitle;
    next.faviconSource = faviconSource.trimmed();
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
    QString const trimmedUrl = url.trimmed();
    if (!isRecordableUrl(trimmedUrl))
        return;
    int const idx = findIndexByUrl(trimmedUrl);
    if (idx < 0)
        return;
    HistoryEntry& entry = m_entries[idx];
    bool changed = false;
    QString const cleanTitle = title.trimmed();
    if (!cleanTitle.isEmpty() && entry.title != cleanTitle) {
        entry.title = cleanTitle;
        changed = true;
    }
    QString const cleanFav = faviconSource.trimmed();
    if (!cleanFav.isEmpty() && entry.faviconSource != cleanFav) {
        entry.faviconSource = cleanFav;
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
    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    QVector<HistorySearchMatch> const matches = searchEntries(query, limit);
    QVariantList out;
    out.reserve(matches.size());
    for (HistorySearchMatch const& m : matches) {
        out.append(QVariantMap {
            { QStringLiteral("index"), m.entryIndex },
            { QStringLiteral("url"), m.entry.url },
            { QStringLiteral("title"), m.entry.title },
            { QStringLiteral("host"), displayHostForUrl(m.entry.url) },
            { QStringLiteral("faviconSource"), m.entry.faviconSource },
            { QStringLiteral("workspaceId"), m.entry.workspaceId },
            { QStringLiteral("visitedAtMs"), m.entry.visitedAtMs },
            { QStringLiteral("visitCount"), m.entry.visitCount },
            { QStringLiteral("relativeTime"), formatRelativeTime(m.entry.visitedAtMs, nowMs) },
        });
    }
    return out;
}

bool HistoryStore::removeEntry(QString const& url)
{
    int const idx = findIndexByUrl(url.trimmed());
    if (idx < 0)
        return false;
    m_entries.removeAt(idx);
    emit historyChanged();
    markDirty();
    return true;
}

void HistoryStore::clearHistory()
{
    if (m_entries.isEmpty())
        return;
    m_entries.clear();
    emit historyChanged();
    markDirty();
}

QString HistoryStore::urlAt(int index) const
{
    if (index < 0 || index >= m_entries.size())
        return {};
    return m_entries.at(index).url;
}

bool HistoryStore::load()
{
    if (!m_persistenceEnabled && m_pathOverride.isEmpty())
        return false;

    QJsonObject root;
    if (!SessionStore::loadJsonFromFile(historyPath(), root))
        return false;

    QVector<HistoryEntry> loaded;
    QJsonArray const arr = root.value(QStringLiteral("entries")).toArray();
    loaded.reserve(std::min<qsizetype>(arr.size(), kMaxEntries));
    for (QJsonValue const& v : arr) {
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        QString const url = obj.value(QStringLiteral("url")).toString().trimmed();
        if (!isRecordableUrl(url))
            continue;
        HistoryEntry e;
        e.url = url;
        e.title = obj.value(QStringLiteral("title")).toString().trimmed();
        if (e.title.isEmpty())
            e.title = displayHostForUrl(url);
        e.faviconSource = obj.value(QStringLiteral("faviconSource")).toString();
        e.workspaceId = obj.value(QStringLiteral("workspaceId")).toString();
        e.visitedAtMs = static_cast<qint64>(obj.value(QStringLiteral("visitedAtMs")).toDouble(0));
        e.visitCount = std::max(1, obj.value(QStringLiteral("visitCount")).toInt(1));
        loaded.append(std::move(e));
        if (loaded.size() >= kMaxEntries)
            break;
    }

    m_entries = std::move(loaded);
    m_dirty = false;
    emit historyChanged();
    return true;
}

bool HistoryStore::saveNow()
{
    m_saveTimer.stop();
    if (!m_persistenceEnabled && m_pathOverride.isEmpty())
        return false;

    QJsonArray arr;
    for (HistoryEntry const& e : m_entries) {
        QJsonObject obj;
        obj.insert(QStringLiteral("url"), e.url);
        obj.insert(QStringLiteral("title"), e.title);
        obj.insert(QStringLiteral("faviconSource"), e.faviconSource);
        obj.insert(QStringLiteral("workspaceId"), e.workspaceId);
        obj.insert(QStringLiteral("visitedAtMs"), static_cast<double>(e.visitedAtMs));
        obj.insert(QStringLiteral("visitCount"), e.visitCount);
        arr.append(obj);
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), kSchemaVersion);
    root.insert(QStringLiteral("entries"), arr);

    bool const ok = SessionStore::saveJsonToFile(historyPath(), root);
    if (ok)
        m_dirty = false;
    return ok;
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

    conns.append(connect(view, &RavelWebViewItem::loadFinished, this, [this, tabId, safeView](QString const& loadedUrl) {
        if (!safeView)
            return;
        QString wsId;
        if (m_tabManager) {
            if (auto const* tab = m_tabManager->tabById(tabId))
                wsId = tab->workspaceId;
        }
        recordVisit(loadedUrl, safeView->title(), safeView->faviconSource(), wsId);
    }));

    conns.append(connect(view, &RavelWebViewItem::titleChanged, this, [this, safeView]() {
        if (!safeView)
            return;
        updateMetadataForUrl(safeView->url(), safeView->title(), QString());
    }));

    conns.append(connect(view, &RavelWebViewItem::faviconSourceChanged, this, [this, safeView]() {
        if (!safeView)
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
    m_dirty = false;
    m_entries.clear();
    m_pathOverride.clear();
    m_persistenceEnabled = false;
    emit historyChanged();
    emit persistenceEnabledChanged();
}

}
