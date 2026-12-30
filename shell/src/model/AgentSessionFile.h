#pragma once

#include "model/SessionCookiesStore.h"

#include <QByteArray>
#include <QPair>
#include <QString>
#include <QVector>

#include <optional>

namespace Ravel::AgentSessionFile {

// RAV-130: the file that holds the agents' own logins (cookies and local storage), encrypted with
// AES-256-GCM. The key lives in the system keyring, never beside the file. Pure functions, no
// engine, keyring or settings.
//
// Layout: magic (8) | format version (1) | key id (16) | nonce (12) | ciphertext | tag (16).
// The key id is random and not secret; it says which keyring item opens the file. Everything
// before the ciphertext is authenticated too.

inline constexpr int kKeyBytes = 32;
inline constexpr int kKeyIdBytes = 16;
// Local storage kept at most; the biggest sites are left out first.
inline constexpr qsizetype kMaxStorageBytes = 32 * 1024 * 1024;
inline constexpr qint64 kMaxFileBytes = 64 * 1024 * 1024;

struct SiteStorage {
    QString storageKey;
    // Raw UTF-16, as pages may store text that isn't valid Unicode.
    QVector<QPair<QString, QString>> items;

    void wipe();
    qsizetype byteSize() const;
    bool operator==(SiteStorage const&) const = default;
};

struct Contents {
    QVector<SessionCookieRecord> cookies;
    QVector<SiteStorage> localStorage;

    void wipe();
    bool isEmpty() const { return cookies.isEmpty() && localStorage.isEmpty(); }
    // Ignores when cookies were last read, like SessionCookiesStore.
    bool sameAs(Contents const& other) const;
    // Adds what `older` has for sites these contents know nothing about.
    void addMissingSites(Contents const& older);
};

// Empty if the system has no randomness to give.
QByteArray randomBytes(int count);

QByteArray encodeContents(Contents const& contents, qsizetype maxStorageBytes = kMaxStorageBytes);
bool decodeContents(QByteArray const& bytes, Contents& out);

// Empty on failure.
QByteArray seal(QByteArray const& plaintext, QByteArray const& key, QByteArray const& keyId, QByteArray const& profile = {});
// nullopt if this isn't such a file (or a newer format).
std::optional<QByteArray> keyIdOf(QByteArray const& sealed);
// nullopt if the key is wrong or a single byte changed.
std::optional<QByteArray> open(QByteArray const& sealed, QByteArray const& key, QByteArray const& profile = {});

}
