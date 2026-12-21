#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

namespace Ravel {

struct ApprovedUploadFile {
    QString resolvedPath;
    QString fileName;
    qint64 sizeBytes { 0 };
};

struct UploadValidationResult {
    bool ok { false };
    QString status; // "ok" | "denied" | "error"
    QString reason; // e.g. "path_not_allowed", "hidden_file_blocked", "sensitive_file_blocked", ...
    QString message;
    QVector<ApprovedUploadFile> files;
};

// Authoritative local file-upload policy for agent actions (RAV-178).
// Resolves real paths (following all symlinks and '..'), enforces the user's configured
// upload_folders allowlist, and unconditionally refuses hidden files/dirs, key/credential-looking
// files, browser profiles, system paths, non-regular files, and files over kMaxUploadFileBytes.
class UploadPolicy {
public:
    static constexpr qint64 kMaxUploadFileBytes = 100LL * 1024LL * 1024LL; // 100 MiB
    static constexpr int kMaxUploadFileCount = 20;

    static UploadValidationResult validateFiles(
        QStringList const& rawPaths,
        QStringList const& configuredFolders,
        QString const& homeDirOverride = QString());

    static bool isSystemPath(QString const& canonicalPath);
    static bool hasHiddenPathComponent(QString const& path);
    static bool isKeyOrCredentialFileName(QString const& fileName);
    static bool isBrowserProfilePath(QString const& canonicalPath, QString const& homeDir);
};

} // namespace Ravel
