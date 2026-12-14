#include "importer/BookmarkParsers.h"

#include "config/SafeFileRead.h"
#include "importer/ImportSafety.h"
#include "importer/ProfileSnapshot.h"

#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>

#include <atomic>

namespace Ravel {

namespace {

std::atomic<quint64> g_parseConnSeq { 1 };

struct ArenaNode {
    ImportNode::Kind kind { ImportNode::Kind::Folder };
    QString title;
    QString url;
    QVector<int> children;
};

// Materializes an arena subtree into an ImportNode iteratively (zero recursion).
ImportNode materializeArenaSubtree(QVector<ArenaNode> const& arena, int rootIdx)
{
    if (rootIdx < 0 || rootIdx >= arena.size())
        return ImportNode { ImportNode::Kind::Folder, {}, {}, {} };

    QVector<ImportNode> built(arena.size());
    QVector<bool> expanded(arena.size(), false);
    QVector<int> stack;
    stack.reserve(64);
    stack.append(rootIdx);

    while (!stack.isEmpty()) {
        int const idx = stack.last();
        if (!expanded[idx]) {
            expanded[idx] = true;
            auto const& kids = arena.at(idx).children;
            for (int i = static_cast<int>(kids.size()) - 1; i >= 0; --i) {
                int const childIdx = kids.at(i);
                if (childIdx >= 0 && childIdx < arena.size())
                    stack.append(childIdx);
            }
        } else {
            stack.removeLast();
            ArenaNode const& src = arena.at(idx);
            ImportNode node;
            node.kind = src.kind;
            node.title = src.title;
            node.url = src.url;
            node.children.reserve(src.children.size());
            for (int childIdx : src.children) {
                if (childIdx >= 0 && childIdx < built.size())
                    node.children.append(std::move(built[childIdx]));
            }
            built[idx] = std::move(node);
        }
    }

    return std::move(built[rootIdx]);
}

bool isVivaldiTrashFolder(QJsonObject const& obj)
{
    QJsonObject const meta = obj.value(QStringLiteral("meta_info")).toObject();
    if (meta.isEmpty())
        return false;
    QString const trash = meta.value(QStringLiteral("Trash")).toString();
    if (trash.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0)
        return true;
    return false;
}

bool parseChromiumRootArray(
    QJsonArray const& rootChildren,
    QVector<ArenaNode>& arena,
    int targetRootIdx,
    int& parsedNodes,
    ImportCounts& counts,
    CancelToken const& cancel,
    QDeadlineTimer deadline,
    bool& cancelledOut,
    bool& timedOutOut)
{
    struct Frame {
        QJsonArray arr;
        int nextIdx { 0 };
        int parentArenaIdx { -1 };
        int depth { 1 }; // direct children of root are at depth 1
    };

    QVector<Frame> stack;
    stack.reserve(32);
    stack.append(Frame { rootChildren, 0, targetRootIdx, 1 });

    while (!stack.isEmpty()) {
        Frame& top = stack.last();
        if (top.nextIdx >= top.arr.size()) {
            stack.removeLast();
            continue;
        }

        if ((parsedNodes & 255) == 0) {
            if (isCancelled(cancel)) {
                cancelledOut = true;
                return false;
            }
            if (deadline.hasExpired()) {
                timedOutOut = true;
                return false;
            }
        }

        if (parsedNodes >= ImportLimits::kMaxParsedNodes) {
            counts.truncated = true;
            return true;
        }

        QJsonValue const val = top.arr.at(top.nextIdx++);
        if (!val.isObject())
            continue;

        QJsonObject const obj = val.toObject();
        QString const type = obj.value(QStringLiteral("type")).toString();

        if (top.depth > ImportLimits::kMaxDepth) {
            ++counts.skippedTooDeep;
            continue;
        }

        if (type == QStringLiteral("url")) {
            ++parsedNodes;
            QString const rawUrl = obj.value(QStringLiteral("url")).toString();
            auto const cleanUrl = sanitizeImportUrlCounting(rawUrl, counts);
            if (!cleanUrl.has_value())
                continue;
            QString const cleanTitle = sanitizeImportTitle(
                obj.value(QStringLiteral("name")).toString(), *cleanUrl);

            int const nodeIdx = static_cast<int>(arena.size());
            arena.append(ArenaNode { ImportNode::Kind::Bookmark, cleanTitle, *cleanUrl, {} });
            arena[top.parentArenaIdx].children.append(nodeIdx);
        } else if (type == QStringLiteral("folder")) {
            if (isVivaldiTrashFolder(obj))
                continue;
            ++parsedNodes;
            QString const cleanName = sanitizeFolderName(obj.value(QStringLiteral("name")).toString());
            int const folderIdx = static_cast<int>(arena.size());
            arena.append(ArenaNode { ImportNode::Kind::Folder, cleanName, {}, {} });
            arena[top.parentArenaIdx].children.append(folderIdx);

            QJsonArray const children = obj.value(QStringLiteral("children")).toArray();
            if (!children.isEmpty()) {
                int const nextDepth = top.depth + 1;
                stack.append(Frame { children, 0, folderIdx, nextDepth });
            }
        }
    }
    return true;
}

bool parseSingleChromiumJsonFile(
    QString const& filePath,
    QVector<ArenaNode>& arena,
    int toolbarIdx,
    int otherIdx,
    int mobileIdx,
    int& parsedNodes,
    ImportCounts& counts,
    CancelToken const& cancel,
    QDeadlineTimer deadline,
    QString& errorOut,
    bool& cancelledOut,
    bool& timedOutOut,
    ImportProbeHook const& probeHook)
{
    if (probeHook)
        probeHook(filePath);

    ReadFileResult const read = readRegularFileUtf8(filePath, ImportLimits::kMaxJsonBytes);
    if (read.status == ReadFileStatus::TooLarge) {
        errorOut = QStringLiteral("This bookmarks file is too large (over 32 MB).");
        return false;
    }
    if (read.status != ReadFileStatus::Ok) {
        errorOut = QStringLiteral("Couldn't read this profile. Nothing was imported.");
        return false;
    }

    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(read.rawBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        errorOut = QStringLiteral("This profile uses a format Ravel doesn't understand yet.");
        return false;
    }

    QJsonValue const rootsVal = doc.object().value(QStringLiteral("roots"));
    if (!rootsVal.isObject()) {
        errorOut = QStringLiteral("This profile uses a format Ravel doesn't understand yet.");
        return false;
    }
    QJsonObject const roots = rootsVal.toObject();

    struct RootMapping {
        QString key;
        int arenaIdx;
    };
    QVector<RootMapping> const mappings = {
        { QStringLiteral("bookmark_bar"), toolbarIdx },
        { QStringLiteral("other"), otherIdx },
        { QStringLiteral("synced"), mobileIdx },
    };

    for (auto const& m : mappings) {
        QJsonValue const v = roots.value(m.key);
        if (!v.isObject())
            continue;
        QJsonArray const children = v.toObject().value(QStringLiteral("children")).toArray();
        if (children.isEmpty())
            continue;
        if (!parseChromiumRootArray(
                children, arena, m.arenaIdx, parsedNodes, counts, cancel, deadline, cancelledOut, timedOutOut)) {
            if (timedOutOut)
                errorOut = QStringLiteral("Reading this profile took too long. Nothing was imported.");
            return false;
        }
        if (counts.truncated)
            break;
    }

    return true;
}

QString decodeHtmlEntities(QStringView raw)
{
    QString out;
    out.reserve(raw.size());

    qsizetype const n = raw.size();
    for (qsizetype i = 0; i < n; ++i) {
        if (raw.at(i) != QLatin1Char('&')) {
            out.append(raw.at(i));
            continue;
        }

        // Look ahead up to 12 chars for ';'.
        qsizetype semi = -1;
        qsizetype const maxScan = std::min(n, i + 13);
        for (qsizetype j = i + 1; j < maxScan; ++j) {
            if (raw.at(j) == QLatin1Char(';')) {
                semi = j;
                break;
            }
            if (raw.at(j) == QLatin1Char('&') || raw.at(j).isSpace())
                break;
        }
        if (semi < 0) {
            out.append(QLatin1Char('&'));
            continue;
        }

        QStringView const ent = raw.mid(i + 1, semi - i - 1);
        bool decoded = false;

        if (ent.compare(QStringLiteral("amp"), Qt::CaseInsensitive) == 0) {
            out.append(QLatin1Char('&'));
            decoded = true;
        } else if (ent.compare(QStringLiteral("lt"), Qt::CaseInsensitive) == 0) {
            out.append(QLatin1Char('<'));
            decoded = true;
        } else if (ent.compare(QStringLiteral("gt"), Qt::CaseInsensitive) == 0) {
            out.append(QLatin1Char('>'));
            decoded = true;
        } else if (ent.compare(QStringLiteral("quot"), Qt::CaseInsensitive) == 0) {
            out.append(QLatin1Char('"'));
            decoded = true;
        } else if (ent.compare(QStringLiteral("apos"), Qt::CaseInsensitive) == 0) {
            out.append(QLatin1Char('\''));
            decoded = true;
        } else if (ent.size() >= 2 && ent.at(0) == QLatin1Char('#')) {
            bool ok = false;
            quint32 cp = 0;
            if (ent.size() >= 3 && (ent.at(1) == QLatin1Char('x') || ent.at(1) == QLatin1Char('X'))) {
                QStringView const hexPart = ent.mid(2);
                if (hexPart.size() <= 6)
                    cp = hexPart.toUInt(&ok, 16);
            } else {
                QStringView const decPart = ent.mid(1);
                if (decPart.size() <= 7)
                    cp = decPart.toUInt(&ok, 10);
            }
            if (ok && cp >= 0x01 && cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF)) {
                if (cp <= 0xFFFF) {
                    out.append(QChar(static_cast<ushort>(cp)));
                } else {
                    out.append(QChar::highSurrogate(cp));
                    out.append(QChar::lowSurrogate(cp));
                }
                decoded = true;
            }
        }

        if (decoded) {
            i = semi;
        } else {
            out.append(QLatin1Char('&'));
        }
    }
    return out;
}

// Extracts an HTML attribute value (case-insensitive attribute name) from the inside of a tag.
QString extractHtmlAttribute(QStringView tagBody, QStringView attrName)
{
    qsizetype const n = tagBody.size();
    qsizetype i = 0;

    // Skip tag name
    while (i < n && !tagBody.at(i).isSpace() && tagBody.at(i) != QLatin1Char('/'))
        ++i;

    while (i < n) {
        while (i < n && (tagBody.at(i).isSpace() || tagBody.at(i) == QLatin1Char('/')))
            ++i;
        if (i >= n)
            break;

        qsizetype const nameStart = i;
        while (i < n && !tagBody.at(i).isSpace() && tagBody.at(i) != QLatin1Char('=') && tagBody.at(i) != QLatin1Char('/'))
            ++i;
        QStringView const name = tagBody.mid(nameStart, i - nameStart);

        while (i < n && tagBody.at(i).isSpace())
            ++i;

        QStringView val;
        if (i < n && tagBody.at(i) == QLatin1Char('=')) {
            ++i;
            while (i < n && tagBody.at(i).isSpace())
                ++i;
            if (i < n && (tagBody.at(i) == QLatin1Char('"') || tagBody.at(i) == QLatin1Char('\''))) {
                QChar const quote = tagBody.at(i++);
                qsizetype const valStart = i;
                while (i < n && tagBody.at(i) != quote)
                    ++i;
                val = tagBody.mid(valStart, i - valStart);
                if (i < n && tagBody.at(i) == quote)
                    ++i;
            } else {
                qsizetype const valStart = i;
                while (i < n && !tagBody.at(i).isSpace())
                    ++i;
                val = tagBody.mid(valStart, i - valStart);
            }
        }

        if (name.compare(attrName, Qt::CaseInsensitive) == 0)
            return val.toString();
    }
    return {};
}

bool verifySqliteTableColumns(QSqlDatabase& db, QString const& tableName, QStringList const& requiredCols)
{
    QSqlQuery q(db);
    if (!q.exec(QStringLiteral("PRAGMA table_info(%1)").arg(tableName)))
        return false;
    QSet<QString> found;
    while (q.next())
        found.insert(q.value(1).toString().toLower());
    for (QString const& col : requiredCols) {
        if (!found.contains(col))
            return false;
    }
    return true;
}

} // namespace

QStringList parseChromiumPinnedTabsPref(
    QString const& preferencesPath,
    ImportCounts* counts,
    ImportProbeHook const& probeHook)
{
    QStringList out;
    if (preferencesPath.isEmpty())
        return out;
    if (probeHook)
        probeHook(preferencesPath);

    ReadFileResult const read = readRegularFileUtf8(preferencesPath, ImportLimits::kMaxPreferencesBytes);
    if (read.status != ReadFileStatus::Ok)
        return out;

    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(read.rawBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return out;

    QJsonArray const arr = doc.object().value(QStringLiteral("pinned_tabs")).toArray();
    ImportCounts localCounts;
    ImportCounts& targetCounts = counts ? *counts : localCounts;

    for (QJsonValue const& v : arr) {
        if (!v.isObject())
            continue;
        QString const rawUrl = v.toObject().value(QStringLiteral("url")).toString();
        auto const clean = sanitizeImportUrlCounting(rawUrl, targetCounts);
        if (clean.has_value())
            out.append(*clean);
    }
    return out;
}

ImportTree parseChromiumBookmarks(
    ImportProfile const& profile,
    CancelToken const& cancel,
    QDeadlineTimer deadline,
    ImportProbeHook const& probeHook)
{
    ImportTree tree;
    tree.sourceId = profile.sourceId;
    tree.browserName = profile.browserName;
    tree.profileName = profile.profileName;

    if (isCancelled(cancel)) {
        tree.cancelled = true;
        return tree;
    }
    if (deadline.hasExpired()) {
        tree.timedOut = true;
        tree.error = QStringLiteral("Reading this profile took too long. Nothing was imported.");
        return tree;
    }

    QVector<ArenaNode> arena;
    arena.reserve(256);
    int const toolbarIdx = 0;
    int const otherIdx = 1;
    int const mobileIdx = 2;
    arena.append(ArenaNode { ImportNode::Kind::Folder, {}, {}, {} });
    arena.append(ArenaNode { ImportNode::Kind::Folder, {}, {}, {} });
    arena.append(ArenaNode { ImportNode::Kind::Folder, {}, {}, {} });

    int parsedNodes = 0;
    bool parsedAnySource = false;

    if (!profile.bookmarksPath.isEmpty()) {
        parsedAnySource = true;
        if (!parseSingleChromiumJsonFile(
                profile.bookmarksPath,
                arena,
                toolbarIdx,
                otherIdx,
                mobileIdx,
                parsedNodes,
                tree.counts,
                cancel,
                deadline,
                tree.error,
                tree.cancelled,
                tree.timedOut,
                probeHook)) {
            return tree;
        }
    }

    if (!profile.accountBookmarksPath.isEmpty() && !tree.counts.truncated) {
        parsedAnySource = true;
        QString acctErr;
        bool acctCancelled = false;
        bool acctTimedOut = false;
        if (!parseSingleChromiumJsonFile(
                profile.accountBookmarksPath,
                arena,
                toolbarIdx,
                otherIdx,
                mobileIdx,
                parsedNodes,
                tree.counts,
                cancel,
                deadline,
                acctErr,
                acctCancelled,
                acctTimedOut,
                probeHook)) {
            if (acctCancelled) {
                tree.cancelled = true;
                return tree;
            }
            if (acctTimedOut) {
                tree.timedOut = true;
                tree.error = acctErr;
                return tree;
            }
            // If primary Bookmarks was missing, surface account error.
            if (profile.bookmarksPath.isEmpty()) {
                tree.error = acctErr;
                return tree;
            }
        }
    }

    if (!profile.preferencesPath.isEmpty()) {
        tree.pinnedTabUrls = parseChromiumPinnedTabsPref(profile.preferencesPath, &tree.counts, probeHook);
        tree.counts.pinned = static_cast<int>(tree.pinnedTabUrls.size());
        if (!tree.pinnedTabUrls.isEmpty())
            parsedAnySource = true;
    }

    if (!parsedAnySource) {
        tree.error = QStringLiteral("Couldn't read this profile. Nothing was imported.");
        return tree;
    }

    tree.toolbar = materializeArenaSubtree(arena, toolbarIdx);
    tree.other = materializeArenaSubtree(arena, otherIdx);
    tree.mobile = materializeArenaSubtree(arena, mobileIdx);
    return tree;
}

ImportTree parseFirefoxPlaces(
    ImportProfile const& profile,
    ImportEnv const& env,
    CancelToken const& cancel,
    QDeadlineTimer deadline,
    ImportProbeHook const& probeHook)
{
    ImportTree tree;
    tree.sourceId = profile.sourceId;
    tree.browserName = profile.browserName;
    tree.profileName = profile.profileName;

    if (isCancelled(cancel)) {
        tree.cancelled = true;
        return tree;
    }
    if (deadline.hasExpired()) {
        tree.timedOut = true;
        tree.error = QStringLiteral("Reading this profile took too long. Nothing was imported.");
        return tree;
    }

    if (!QSqlDatabase::isDriverAvailable(QStringLiteral("QSQLITE"))) {
        tree.error = QStringLiteral("Firefox-style import needs Qt's SQLite driver, which this build is missing.");
        return tree;
    }

    QString const profDir = !profile.profilePath.isEmpty()
        ? profile.profilePath
        : QFileInfo(profile.bookmarksPath).absolutePath();

    QDeadlineTimer const snapDeadline(std::max<qint64>(deadline.remainingTime(), ImportLimits::kSnapshotDeadlineMs));
    FirefoxSnapshot snap = snapshotFirefoxPlaces(profDir, env, cancel, snapDeadline, -1, probeHook);
    if (snap.cancelled) {
        tree.cancelled = true;
        return tree;
    }
    if (snap.timedOut) {
        tree.timedOut = true;
        tree.error = snap.error.isEmpty()
            ? QStringLiteral("Reading this profile took too long. Nothing was imported.")
            : snap.error;
        return tree;
    }
    if (!snap.isValid()) {
        tree.error = snap.error.isEmpty()
            ? QStringLiteral("Couldn't read this profile. Nothing was imported.")
            : snap.error;
        return tree;
    }
    tree.counts.walFallbackUsed = snap.walFallbackUsed;

    struct RawRow {
        qint64 id { 0 };
        qint64 parent { 0 };
        int type { 0 };
        QString bTitle;
        QString guid;
        QString url;
        QString pTitle;
    };

    QVector<RawRow> rows;
    QString queryError;

    quint64 const seq = g_parseConnSeq.fetch_add(1, std::memory_order_relaxed);
    QString const connName = QStringLiteral("ravel-import-%1").arg(seq);
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connName);
        db.setDatabaseName(snap.placesCopyPath);
        db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=0"));
        if (!db.open()) {
            queryError = QStringLiteral("Couldn't read this profile. Nothing was imported.");
        } else {
            QSqlQuery pragmaQ(db);
            bool const pragmasOk = pragmaQ.exec(QStringLiteral("PRAGMA query_only=ON"))
                && pragmaQ.exec(QStringLiteral("PRAGMA trusted_schema=OFF"))
                && pragmaQ.exec(QStringLiteral("PRAGMA cell_size_check=ON"));

            // Schema probe: moz_bookmarks and moz_places must be real tables (not views)
            // exposing the expected columns.
            bool schemaOk = false;
            if (pragmasOk) {
                QSqlQuery tblQ(db);
                if (tblQ.exec(QStringLiteral(
                        "SELECT name FROM sqlite_master WHERE type='table' "
                        "AND name IN ('moz_bookmarks', 'moz_places')"))) {
                    QSet<QString> tables;
                    while (tblQ.next())
                        tables.insert(tblQ.value(0).toString());
                    if (tables.contains(QStringLiteral("moz_bookmarks"))
                        && tables.contains(QStringLiteral("moz_places"))) {
                        schemaOk = verifySqliteTableColumns(
                                       db, QStringLiteral("moz_bookmarks"),
                                       { QStringLiteral("id"), QStringLiteral("parent"), QStringLiteral("type"),
                                           QStringLiteral("position"), QStringLiteral("title"), QStringLiteral("guid"),
                                           QStringLiteral("fk") })
                            && verifySqliteTableColumns(
                                db, QStringLiteral("moz_places"),
                                { QStringLiteral("id"), QStringLiteral("url"), QStringLiteral("title") });
                    }
                }
            }

            if (!pragmasOk || !schemaOk) {
                queryError = QStringLiteral("This profile uses a format Ravel doesn't understand yet.");
            } else {
                QSqlQuery q(db);
                q.setForwardOnly(true);
                QString const sql = QStringLiteral(
                    "SELECT b.id, b.parent, b.type, b.position, b.title, b.guid, p.url, p.title "
                    "FROM moz_bookmarks b LEFT JOIN moz_places p ON p.id = b.fk "
                    "WHERE b.type IN (1, 2) "
                    "ORDER BY b.parent, b.position "
                    "LIMIT %1")
                                        .arg(ImportLimits::kMaxParsedNodes + 1);
                if (!q.exec(sql)) {
                    queryError = QStringLiteral("This profile uses a format Ravel doesn't understand yet.");
                } else {
                    rows.reserve(256);
                    int fetched = 0;
                    while (q.next()) {
                        if ((fetched & 255) == 0) {
                            if (isCancelled(cancel)) {
                                tree.cancelled = true;
                                break;
                            }
                            if (deadline.hasExpired()) {
                                tree.timedOut = true;
                                queryError = QStringLiteral("Reading this profile took too long. Nothing was imported.");
                                break;
                            }
                        }
                        if (fetched >= ImportLimits::kMaxParsedNodes) {
                            tree.counts.truncated = true;
                            break;
                        }
                        RawRow r;
                        r.id = q.value(0).toLongLong();
                        r.parent = q.value(1).toLongLong();
                        r.type = q.value(2).toInt();
                        r.bTitle = q.value(4).toString();
                        r.guid = q.value(5).toString();
                        r.url = q.value(6).toString();
                        r.pTitle = q.value(7).toString();
                        rows.append(std::move(r));
                        ++fetched;
                    }
                }
            }
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(connName);

    // Snapshot tempDir automatically cleaned up on return.
    if (tree.cancelled)
        return tree;
    if (!queryError.isEmpty()) {
        tree.error = queryError;
        return tree;
    }

    QHash<qint64, QVector<int>> childrenByParent;
    qint64 toolbarId = -1;
    qint64 menuId = -1;
    qint64 unfiledId = -1;
    qint64 mobileId = -1;
    qint64 tagsId = -1;

    for (int i = 0; i < rows.size(); ++i) {
        RawRow const& r = rows.at(i);
        childrenByParent[r.parent].append(i);
        if (r.type == 2) {
            if (r.guid == QStringLiteral("toolbar_____"))
                toolbarId = r.id;
            else if (r.guid == QStringLiteral("menu________"))
                menuId = r.id;
            else if (r.guid == QStringLiteral("unfiled_____"))
                unfiledId = r.id;
            else if (r.guid == QStringLiteral("mobile______"))
                mobileId = r.id;
            else if (r.guid == QStringLiteral("tags________"))
                tagsId = r.id;
        }
    }

    QVector<ArenaNode> arena;
    arena.reserve(rows.size() + 4);
    int const toolbarArenaIdx = 0;
    int const menuArenaIdx = 1;
    int const otherArenaIdx = 2;
    int const mobileArenaIdx = 3;
    arena.append(ArenaNode { ImportNode::Kind::Folder, {}, {}, {} });
    arena.append(ArenaNode { ImportNode::Kind::Folder, {}, {}, {} });
    arena.append(ArenaNode { ImportNode::Kind::Folder, {}, {}, {} });
    arena.append(ArenaNode { ImportNode::Kind::Folder, {}, {}, {} });

    QSet<qint64> visited;
    if (tagsId >= 0)
        visited.insert(tagsId);

    auto walkFirefoxRoot = [&](qint64 rootDbId, int rootArenaIdx) {
        if (rootDbId < 0)
            return;
        if (visited.contains(rootDbId))
            return;
        visited.insert(rootDbId);

        struct Frame {
            QVector<int> const* childRowIndices { nullptr };
            int nextIdx { 0 };
            int parentArenaIdx { -1 };
            int depth { 1 };
        };

        auto rootIt = childrenByParent.constFind(rootDbId);
        if (rootIt == childrenByParent.constEnd())
            return;

        QVector<Frame> stack;
        stack.reserve(32);
        stack.append(Frame { &rootIt.value(), 0, rootArenaIdx, 1 });

        int steps = 0;
        while (!stack.isEmpty()) {
            Frame& top = stack.last();
            if (top.nextIdx >= top.childRowIndices->size()) {
                stack.removeLast();
                continue;
            }
            if ((steps++ & 255) == 0) {
                if (isCancelled(cancel)) {
                    tree.cancelled = true;
                    return;
                }
                if (deadline.hasExpired()) {
                    tree.timedOut = true;
                    tree.error = QStringLiteral("Reading this profile took too long. Nothing was imported.");
                    return;
                }
            }

            RawRow const& r = rows.at(top.childRowIndices->at(top.nextIdx++));
            if (r.id == tagsId || r.guid == QStringLiteral("tags________"))
                continue;
            if (visited.contains(r.id))
                continue;
            visited.insert(r.id);

            if (top.depth > ImportLimits::kMaxDepth) {
                ++tree.counts.skippedTooDeep;
                continue;
            }

            if (r.type == 1) {
                auto const cleanUrl = sanitizeImportUrlCounting(r.url, tree.counts);
                if (!cleanUrl.has_value())
                    continue;
                QString const rawTitle = !r.bTitle.trimmed().isEmpty() ? r.bTitle : r.pTitle;
                QString const cleanTitle = sanitizeImportTitle(rawTitle, *cleanUrl);
                int const nodeIdx = static_cast<int>(arena.size());
                arena.append(ArenaNode { ImportNode::Kind::Bookmark, cleanTitle, *cleanUrl, {} });
                arena[top.parentArenaIdx].children.append(nodeIdx);
            } else if (r.type == 2) {
                QString const cleanName = sanitizeFolderName(r.bTitle);
                int const folderIdx = static_cast<int>(arena.size());
                arena.append(ArenaNode { ImportNode::Kind::Folder, cleanName, {}, {} });
                arena[top.parentArenaIdx].children.append(folderIdx);

                auto subIt = childrenByParent.constFind(r.id);
                if (subIt != childrenByParent.constEnd() && !subIt.value().isEmpty()) {
                    int const nextDepth = top.depth + 1;
                    stack.append(Frame { &subIt.value(), 0, folderIdx, nextDepth });
                }
            }
        }
    };

    walkFirefoxRoot(toolbarId, toolbarArenaIdx);
    if (!tree.cancelled && tree.error.isEmpty())
        walkFirefoxRoot(menuId, menuArenaIdx);
    if (!tree.cancelled && tree.error.isEmpty())
        walkFirefoxRoot(unfiledId, otherArenaIdx);
    if (!tree.cancelled && tree.error.isEmpty())
        walkFirefoxRoot(mobileId, mobileArenaIdx);

    if (tree.cancelled || !tree.error.isEmpty())
        return tree;

    tree.toolbar = materializeArenaSubtree(arena, toolbarArenaIdx);
    tree.menu = materializeArenaSubtree(arena, menuArenaIdx);
    tree.other = materializeArenaSubtree(arena, otherArenaIdx);
    tree.mobile = materializeArenaSubtree(arena, mobileArenaIdx);
    return tree;
}

ImportTree parseNetscapeHtml(
    QString const& filePath,
    CancelToken const& cancel,
    QDeadlineTimer deadline,
    ImportProbeHook const& probeHook)
{
    ImportTree tree;
    tree.sourceId = QStringLiteral("html:%1").arg(filePath);
    tree.browserName = QStringLiteral("bookmarks.html");
    tree.profileName = QFileInfo(filePath).fileName();

    if (isCancelled(cancel)) {
        tree.cancelled = true;
        return tree;
    }
    if (deadline.hasExpired()) {
        tree.timedOut = true;
        tree.error = QStringLiteral("Reading this profile took too long. Nothing was imported.");
        return tree;
    }

    if (probeHook)
        probeHook(filePath);

    ReadFileResult const read = readRegularFileUtf8(filePath, ImportLimits::kMaxHtmlBytes);
    if (read.status == ReadFileStatus::TooLarge) {
        tree.error = QStringLiteral("This bookmarks file is too large (over 32 MB).");
        return tree;
    }
    if (read.status != ReadFileStatus::Ok) {
        tree.error = QStringLiteral("Couldn't read this profile. Nothing was imported.");
        return tree;
    }

    QVector<ArenaNode> arena;
    arena.reserve(256);
    int const toolbarArenaIdx = 0;
    int const otherArenaIdx = 1;
    arena.append(ArenaNode { ImportNode::Kind::Folder, {}, {}, {} });
    arena.append(ArenaNode { ImportNode::Kind::Folder, {}, {}, {} });

    struct StackEntry {
        int arenaIdx { -1 }; // -1 means skipped due to depth limit
        int depth { 0 };     // 0 for roots
    };

    QVector<StackEntry> folderStack;
    folderStack.reserve(32);
    folderStack.append(StackEntry { otherArenaIdx, 0 });

    bool hasPendingFolder = false;
    StackEntry pendingFolder { otherArenaIdx, 0 };

    QStringView const text(read.content);
    qsizetype const n = text.size();
    qsizetype pos = 0;
    int parsedNodes = 0;

    while (pos < n) {
        if ((parsedNodes & 255) == 0) {
            if (isCancelled(cancel)) {
                tree.cancelled = true;
                return tree;
            }
            if (deadline.hasExpired()) {
                tree.timedOut = true;
                tree.error = QStringLiteral("Reading this profile took too long. Nothing was imported.");
                return tree;
            }
        }
        if (parsedNodes >= ImportLimits::kMaxParsedNodes) {
            tree.counts.truncated = true;
            break;
        }

        qsizetype const lt = text.indexOf(QLatin1Char('<'), pos);
        if (lt < 0)
            break;
        qsizetype const gt = text.indexOf(QLatin1Char('>'), lt + 1);
        if (gt < 0)
            break;

        QStringView const tagBody = text.mid(lt + 1, gt - lt - 1).trimmed();
        pos = gt + 1;
        if (tagBody.isEmpty())
            continue;

        bool const isClosing = tagBody.startsWith(QLatin1Char('/'));
        QStringView const afterSlash = isClosing ? tagBody.mid(1).trimmed() : tagBody;

        qsizetype nameEnd = 0;
        while (nameEnd < afterSlash.size() && !afterSlash.at(nameEnd).isSpace() && afterSlash.at(nameEnd) != QLatin1Char('/'))
            ++nameEnd;
        QStringView const tagName = afterSlash.left(nameEnd);

        if (!isClosing && tagName.compare(QStringLiteral("dl"), Qt::CaseInsensitive) == 0) {
            if (hasPendingFolder) {
                folderStack.append(pendingFolder);
                hasPendingFolder = false;
            } else {
                // Top-level <DL> wrapper: push a copy of current top so matching </DL> is balanced.
                folderStack.append(folderStack.last());
            }
            continue;
        }

        if (isClosing && tagName.compare(QStringLiteral("dl"), Qt::CaseInsensitive) == 0) {
            hasPendingFolder = false;
            if (folderStack.size() > 1)
                folderStack.removeLast();
            continue;
        }

        if (!isClosing && tagName.compare(QStringLiteral("h3"), Qt::CaseInsensitive) == 0) {
            // Scan inner text until </h3...> (case-insensitive)
            qsizetype closePos = pos;
            qsizetype textEnd = pos;
            while (closePos < n) {
                qsizetype const nextLt = text.indexOf(QLatin1Char('<'), closePos);
                if (nextLt < 0) {
                    textEnd = n;
                    closePos = n;
                    break;
                }
                qsizetype const nextGt = text.indexOf(QLatin1Char('>'), nextLt + 1);
                if (nextGt < 0) {
                    textEnd = nextLt;
                    closePos = n;
                    break;
                }
                QStringView const innerTag = text.mid(nextLt + 1, nextGt - nextLt - 1).trimmed();
                if (innerTag.startsWith(QLatin1Char('/'))
                    && innerTag.mid(1).trimmed().startsWith(QStringLiteral("h3"), Qt::CaseInsensitive)) {
                    textEnd = nextLt;
                    closePos = nextGt + 1;
                    break;
                }
                closePos = nextGt + 1;
            }
            QString const rawFolderName = decodeHtmlEntities(text.mid(pos, textEnd - pos));
            pos = closePos;

            QString const toolbarAttr = extractHtmlAttribute(tagBody, QStringLiteral("PERSONAL_TOOLBAR_FOLDER"));
            if (toolbarAttr.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0) {
                pendingFolder = StackEntry { toolbarArenaIdx, 0 };
                hasPendingFolder = true;
                continue;
            }

            StackEntry const current = folderStack.last();
            int const nextDepth = current.depth + 1;
            if (current.arenaIdx < 0 || nextDepth > ImportLimits::kMaxDepth) {
                ++tree.counts.skippedTooDeep;
                pendingFolder = StackEntry { -1, nextDepth };
                hasPendingFolder = true;
                continue;
            }

            ++parsedNodes;
            QString const cleanName = sanitizeFolderName(rawFolderName);
            int const folderIdx = static_cast<int>(arena.size());
            arena.append(ArenaNode { ImportNode::Kind::Folder, cleanName, {}, {} });
            arena[current.arenaIdx].children.append(folderIdx);
            pendingFolder = StackEntry { folderIdx, nextDepth };
            hasPendingFolder = true;
            continue;
        }

        if (!isClosing && tagName.compare(QStringLiteral("a"), Qt::CaseInsensitive) == 0) {
            qsizetype closePos = pos;
            qsizetype textEnd = pos;
            while (closePos < n) {
                qsizetype const nextLt = text.indexOf(QLatin1Char('<'), closePos);
                if (nextLt < 0) {
                    textEnd = n;
                    closePos = n;
                    break;
                }
                qsizetype const nextGt = text.indexOf(QLatin1Char('>'), nextLt + 1);
                if (nextGt < 0) {
                    textEnd = nextLt;
                    closePos = n;
                    break;
                }
                QStringView const innerTag = text.mid(nextLt + 1, nextGt - nextLt - 1).trimmed();
                if (innerTag.startsWith(QLatin1Char('/'))) {
                    QStringView const closeName = innerTag.mid(1).trimmed();
                    if (closeName.compare(QStringLiteral("a"), Qt::CaseInsensitive) == 0) {
                        textEnd = nextLt;
                        closePos = nextGt + 1;
                        break;
                    }
                    if (closeName.compare(QStringLiteral("dl"), Qt::CaseInsensitive) == 0) {
                        textEnd = nextLt;
                        closePos = nextLt;
                        break;
                    }
                } else {
                    qsizetype innerNameEnd = 0;
                    while (innerNameEnd < innerTag.size() && !innerTag.at(innerNameEnd).isSpace() && innerTag.at(innerNameEnd) != QLatin1Char('/'))
                        ++innerNameEnd;
                    QStringView const innerName = innerTag.left(innerNameEnd);
                    if (innerName.compare(QStringLiteral("dt"), Qt::CaseInsensitive) == 0
                        || innerName.compare(QStringLiteral("a"), Qt::CaseInsensitive) == 0
                        || innerName.compare(QStringLiteral("dl"), Qt::CaseInsensitive) == 0) {
                        textEnd = nextLt;
                        closePos = nextLt;
                        break;
                    }
                }
                closePos = nextGt + 1;
            }

            QString const rawHref = extractHtmlAttribute(tagBody, QStringLiteral("href"));
            QString const decodedHref = decodeHtmlEntities(rawHref);
            QString const decodedTitle = decodeHtmlEntities(text.mid(pos, textEnd - pos));
            pos = closePos;

            StackEntry const current = folderStack.last();
            int const itemDepth = current.depth + 1;
            if (current.arenaIdx < 0 || itemDepth > ImportLimits::kMaxDepth) {
                ++tree.counts.skippedTooDeep;
                continue;
            }

            ++parsedNodes;
            auto const cleanUrl = sanitizeImportUrlCounting(decodedHref, tree.counts);
            if (!cleanUrl.has_value())
                continue;
            QString const cleanTitle = sanitizeImportTitle(decodedTitle, *cleanUrl);
            int const nodeIdx = static_cast<int>(arena.size());
            arena.append(ArenaNode { ImportNode::Kind::Bookmark, cleanTitle, *cleanUrl, {} });
            arena[current.arenaIdx].children.append(nodeIdx);
            continue;
        }
    }

    tree.toolbar = materializeArenaSubtree(arena, toolbarArenaIdx);
    tree.other = materializeArenaSubtree(arena, otherArenaIdx);
    return tree;
}

} // namespace Ravel
