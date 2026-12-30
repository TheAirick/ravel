#pragma once

#include "credentials/CredentialTypes.h"
#include "credentials/SecretServiceClient.h"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>
#include <sys/types.h>

namespace Ravel {

// Hardened subprocess runner + pure output parsers + direct QtDBus Secret Service
// client for native Linux password manager backends (1Password op, Linux Secret
// Service org.freedesktop.secrets, Bitwarden rbw, KeePassXC keepassxc-cli, pass).
class CredentialBackends {
public:
    // RAV-270: why a password manager's tool gave Ravel nothing.
    enum class ToolProblem {
        None,
        NotInstalled,
        NotRunning,
        Locked,
        NotApproved, // it asked the person, who closed the question
        NotSetUp, // no account, or its app integration is off
        Refused, // its app hung up on us
        TimedOut,
        TooMuchOutput,
        Other,
    };

    static constexpr int kDefaultTimeoutMs = 10000;
    static constexpr int kOnePasswordTimeoutMs = 25000;
    static constexpr qsizetype kMaxStdoutBytes = 1024 * 1024; // 1 MiB default cap
    static constexpr qsizetype kMaxListStdoutBytes = 8 * 1024 * 1024; // 8 MiB metadata list cap
    static constexpr qsizetype kMaxSecretStdoutBytes = 256 * 1024; // 256 KiB secret fetch cap

    // Runs an executable strictly via posix_spawn argv array (NEVER /bin/sh -c),
    // with stdin redirected to /dev/null, bounded timeout, and bounded stdout cap.
    // On failure, wipes stdoutOut before returning false. errorOut is always Ravel's own words. What the
    // tool itself wrote can name accounts and logins, so it only goes to toolTextOut, to be sorted
    // into a ToolProblem: never show it, never log it.
    static bool runSubprocess(
        QString const& program,
        QStringList const& args,
        QByteArray& stdoutOut,
        QString& errorOut,
        int timeoutMs = kDefaultTimeoutMs,
        qsizetype maxStdoutBytes = kMaxStdoutBytes,
        ToolProblem* problemOut = nullptr,
        QString* toolTextOut = nullptr, QString const& providerId = QStringLiteral("unknown"));

    // What went wrong, from what the tool wrote, and the message a person sees: what happened and
    // what to do next, in plain words.
    static ToolProblem problemFromToolText(QString const& providerId, QString const& toolText);
    static QString messageForProblem(QString const& providerId, ToolProblem problem);

    // Non-canonical PATH resolution (preserves NixOS /run/current-system/sw/bin symlinks).
    static QStringList systemPathDirs();
    static QString findExecutableInPathDirs(QString const& binaryName, QStringList const& pathDirs);
    // 1Password only talks to an op that is set up for its app (set-group-ID onepassword-cli), so the
    // first such copy wins over a plain one earlier in PATH. With no such copy: the first op. Only one
    // that root installed counts: anyone can put a set-group-ID file in a folder of their own.
    static QString findOnePasswordTool(QStringList const& pathDirs, uid_t installedBy = 0);

    // Strictly sanitizes a TOTP code: strips spaces/hyphens and returns "" unless
    // the result is strictly 4..10 ASCII digits (NEVER returns raw seeds or URIs).
    static QString extractCleanTotpDigits(QString const& raw);

    // ---- Pure parsers (unit-tested without touching real vaults/keyrings) ----
    static bool parseOnePasswordListJson(QByteArray const& jsonBytes, QVector<CredentialEntry>& out);
    static bool parseOnePasswordItemJson(QByteArray const& jsonBytes, CredentialSecret& out, bool includeTotp = false);

    static bool entriesFromSecretServiceMetadata(
        QVector<SecretServiceItemMeta> const& items,
        QVector<CredentialEntry>& out);

    static bool parseBitwardenListOutput(QByteArray const& rawBytes, QVector<CredentialEntry>& out);
    static bool parseBitwardenGetOutput(QByteArray const& rawBytes, CredentialSecret& out);

    static bool parseKeepassxcListOutput(QByteArray const& rawBytes, QVector<CredentialEntry>& out);
    static bool parseKeepassxcShowOutput(QByteArray const& rawBytes, CredentialSecret& out, bool includeTotp = false);

    static bool listPassStoreDirectory(QString const& storeDir, QVector<CredentialEntry>& out);
    static bool parsePassShowOutput(QByteArray const& rawBytes, CredentialSecret& out);

    // ---- Live backend operations (always invoked off the GUI thread) ----
    static bool listEntriesForBackend(
        QString const& providerId,
        QString const& programPath,
        QVector<CredentialEntry>& out,
        QString& errorOut,
        std::shared_ptr<SecretServiceClient> const& secretServiceClient = {});

    static bool fetchSecretForBackend(
        QString const& providerId,
        QString const& programPath,
        QString const& itemId,
        bool totpOnly,
        QString const& cachedUsername,
        CredentialSecret& out,
        QString& errorOut,
        std::shared_ptr<SecretServiceClient> const& secretServiceClient = {});

    static QString keepassxcDatabasePath();
    static QString passStoreDirectory();
};

}
