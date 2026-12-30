#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <sys/types.h>
#include <ctime>

namespace Ravel {

struct ApprovedUploadFile {
    QString resolvedPath;
    QString fileName;
    qint64 sizeBytes { 0 };
    dev_t deviceId { 0 };
    ino_t inode { 0 };
    timespec modified {};
    qint64 lastModifiedMs { 0 };
};

struct UploadValidationResult {
    bool ok { false };
    QString status; // "ok" | "denied" | "error"
    QString reason; // e.g. "path_not_allowed", "hidden_file_blocked", "sensitive_file_blocked", ...
    QString message;
    QVector<ApprovedUploadFile> files;
};

// Authoritative local file-upload policy for agent actions (RAV-178).
// Checks lexical allowlist containment before touching disk (preventing existence oracles),
// resolves real paths (following all symlinks and '..'), opens with O_NOFOLLOW to record
// dev/inode/size, and verifies the exact same file via O_NOFOLLOW at delivery time.
// Unconditionally refuses hidden files/dirs, key/credential-looking files, browser profiles,
// system paths, bare home directory, non-regular files, and files over kMaxUploadFileBytes.
class UploadPolicy {
public:
    static constexpr qint64 kMaxUploadFileBytes = 100LL * 1024LL * 1024LL; // 100 MiB
    static constexpr int kMaxUploadFileCount = 20;

    static UploadValidationResult validateFiles(
        QStringList const& rawPaths,
        QStringList const& configuredFolders,
        QString const& homeDirOverride = QString());

    // Opens a previously validated file component-by-component with O_NOFOLLOW | O_CLOEXEC,
    // fstats the opened descriptor, and requires S_ISREG + exact (dev, ino, size) match +
    // size <= kMaxUploadFileBytes. Returns an owned read-only fd (>= 0) on success, or -1 on
    // any change/symlink-swap/error (setting outError).
    static int openVerifiedFileForDelivery(ApprovedUploadFile const& file, QString* outError = nullptr);

    static bool isSystemPath(QString const& canonicalPath);
    static bool hasHiddenPathComponent(QString const& path);
    static bool isKeyOrCredentialFileName(QString const& fileName);
    static bool isBrowserProfilePath(QString const& canonicalPath, QString const& homeDir);
};

} // namespace Ravel
