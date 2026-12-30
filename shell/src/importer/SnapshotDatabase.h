#pragma once

#include "importer/ImportTypes.h"
#include <QDeadlineTimer>
#include <QUrl>
#include <sqlite3.h>

namespace Ravel {

class SnapshotDatabase {
public:
    SnapshotDatabase(QString const& path, bool wal, CancelToken const& cancel, QDeadlineTimer const& deadline)
        : m_cancel(cancel)
        , m_deadline(deadline)
    {
        auto uri = QUrl::fromLocalFile(path).toEncoded() + (wal ? "?mode=ro" : "?mode=ro&immutable=1");
        if (sqlite3_open_v2(uri.constData(), &m_db, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI | SQLITE_OPEN_NOFOLLOW, nullptr) != SQLITE_OK)
            return;
        sqlite3_limit(m_db, SQLITE_LIMIT_LENGTH, 65536);
        sqlite3_limit(m_db, SQLITE_LIMIT_EXPR_DEPTH, 32);
        sqlite3_limit(m_db, SQLITE_LIMIT_COMPOUND_SELECT, 16);
        sqlite3_progress_handler(m_db, 10000, [](void* ctx) -> int {
            auto& db = *static_cast<SnapshotDatabase*>(ctx);
            return isCancelled(db.m_cancel) || db.m_deadline.hasExpired();
        }, this);
        m_ready = sqlite3_db_config(m_db, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr) == SQLITE_OK
            && sqlite3_exec(m_db, "PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; PRAGMA cell_size_check=ON;"
                                  "PRAGMA cache_size=-2048; PRAGMA schema_version", nullptr, nullptr, nullptr) == SQLITE_OK;
    }
    Q_DISABLE_COPY_MOVE(SnapshotDatabase)
    ~SnapshotDatabase() { sqlite3_close(m_db); }
    explicit operator bool() const { return m_ready; }

    // Require an integer rowid key, including for the right side of the join.
    // A composite primary key does not make id unique.
    bool validTable(char const* table)
    {
        sqlite3_stmt* stmt = nullptr;
        if (!m_ready || sqlite3_prepare_v2(m_db,
                "SELECT 1 FROM sqlite_schema WHERE name=?1 AND type='table' AND "
                "(SELECT count(*) FROM pragma_table_info(?1) WHERE pk>0)=1 AND "
                "EXISTS(SELECT 1 FROM pragma_table_info(?1) WHERE name='id' AND upper(type)='INTEGER' AND pk=1)",
                -1, &stmt, nullptr) != SQLITE_OK)
            return false;
        sqlite3_bind_text(stmt, 1, table, -1, SQLITE_STATIC);
        bool ok = sqlite3_step(stmt) == SQLITE_ROW;
        sqlite3_finalize(stmt);
        return ok;
    }

    template<typename Visitor>
    bool readBookmarks(Visitor visit)
    {
        if (!validTable("moz_places") || !validTable("moz_bookmarks"))
            return false;
        sqlite3_stmt* stmt = nullptr;
        // Sort only narrow bookmark keys before fetching potentially repeated fields.
        if (sqlite3_prepare_v3(m_db,
                "WITH selected AS MATERIALIZED (SELECT id FROM moz_bookmarks WHERE type IN (1,2) "
                "ORDER BY parent,position LIMIT ?1) "
                "SELECT b.id,b.parent,b.type,substr(b.title,1,512),substr(b.guid,1,64),"
                "substr(p.url,1,8192),substr(p.title,1,512) FROM selected s "
                "CROSS JOIN moz_bookmarks b ON b.id=s.id LEFT JOIN moz_places p ON p.id=b.fk",
                -1, SQLITE_PREPARE_NO_VTAB, &stmt, nullptr) != SQLITE_OK)
            return false;
        sqlite3_bind_int(stmt, 1, ImportLimits::kMaxParsedNodes + 1);
        int rc;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
            if (!visit(stmt))
                break;
        }
        sqlite3_finalize(stmt);
        return rc == SQLITE_DONE || rc == SQLITE_ROW;
    }

private:
    sqlite3* m_db { nullptr };
    CancelToken m_cancel;
    QDeadlineTimer m_deadline;
    bool m_ready { false };
};

}
