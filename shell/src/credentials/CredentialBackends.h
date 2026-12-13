#pragma once

#include "credentials/CredentialTypes.h"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace Ravel {

// Hardened subprocess runner + pure output parsers for native Linux password
// manager backends (1Password op, Linux Secret Service secret-tool, Bitwarden rbw,
// KeePassXC keepassxc-cli, and pass).
class CredentialBackends {
public:
    static constexpr int kDefaultTimeoutMs = 10000;
    static constexpr qsizetype kMaxStdoutBytes = 1024 * 1024; // 1 MiB cap

    // Runs an executable strictly via posix_spawn argv array (NEVER /bin/sh -c),
    // with stdin redirected to /dev/null, bounded timeout, and bounded stdout cap.
    // On failure, wipes stdoutOut before returning false.
    static bool runSubprocess(
        QString const& program,
        QStringList const& args,
        QByteArray& stdoutOut,
        QString& errorOut,
        int timeoutMs = kDefaultTimeoutMs,
        qsizetype maxStdoutBytes = kMaxStdoutBytes);

    // Non-canonical PATH resolution (preserves NixOS /run/current-system/sw/bin symlinks).
    static QStringList systemPathDirs();
    static QString findExecutableInPathDirs(QString const& binaryName, QStringList const& pathDirs);

    // ---- Pure parsers (unit-tested without touching real vaults/keyrings) ----
    static bool parseOnePasswordListJson(QByteArray const& jsonBytes, QVector<CredentialEntry>& out);
    static bool parseOnePasswordItemJson(QByteArray const& jsonBytes, CredentialSecret& out);

    static bool parseSecretToolSearchOutput(QByteArray const& rawBytes, QVector<CredentialEntry>& out);
    static bool parseSecretToolLookupItemId(QString const& itemId, QStringList& attrArgsOut);

    static bool parseBitwardenListOutput(QByteArray const& rawBytes, QVector<CredentialEntry>& out);
    static bool parseBitwardenGetOutput(QByteArray const& rawBytes, CredentialSecret& out);

    static bool parseKeepassxcListOutput(QByteArray const& rawBytes, QVector<CredentialEntry>& out);
    static bool parseKeepassxcShowOutput(QByteArray const& rawBytes, CredentialSecret& out);

    static bool listPassStoreDirectory(QString const& storeDir, QVector<CredentialEntry>& out);
    static bool parsePassShowOutput(QByteArray const& rawBytes, CredentialSecret& out);

    // ---- Live backend operations (always invoked off the GUI thread) ----
    static bool listEntriesForBackend(
        QString const& providerId,
        QString const& programPath,
        QVector<CredentialEntry>& out,
        QString& errorOut);

    static bool fetchSecretForBackend(
        QString const& providerId,
        QString const& programPath,
        QString const& itemId,
        bool totpOnly,
        CredentialSecret& out,
        QString& errorOut);

    static QString keepassxcDatabasePath();
    static QString passStoreDirectory();
};

}
