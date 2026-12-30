#pragma once

#include "importer/ImportTypes.h"

#include <QDeadlineTimer>
#include <QString>
#include <QTemporaryDir>

#include <memory>

namespace Ravel {

void removeAbandonedImportSnapshots();

enum class CopyFileStatus {
    Ok,
    NotFound,
    NotRegularFile,
    TooLarge,
    Cancelled,
    DeadlineExceeded,
    IoError,
};

struct FirefoxSnapshot {
    std::unique_ptr<QTemporaryDir> tempDir;
    QString placesCopyPath;
    bool walCopied { false };
    bool walFallbackUsed { false };
    QString error;
    bool cancelled { false };
    bool timedOut { false };

    bool isValid() const { return tempDir && tempDir->isValid() && !placesCopyPath.isEmpty() && error.isEmpty(); }
};

// Copies srcPath to dstPath in 1 MiB chunks using O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOCTTY
// (no locks, S_ISREG verified on fd, hard size cap). Destination is created with
// O_WRONLY|O_CREAT|O_EXCL (mode 0600). Unlinks dstPath on any failure or cancellation.
CopyFileStatus copyRegularFileBounded(
    QString const& srcPath,
    QString const& dstPath,
    qint64 maxBytes,
    CancelToken const& cancel,
    QDeadlineTimer deadline,
    QString* errorOut = nullptr,
    ImportProbeHook const& probeHook = {});

// Snapshots <profileDir>/places.sqlite and optional <profileDir>/places.sqlite-wal
// into a private 0700 QTemporaryDir under env.cacheHome/ravel (never copying -shm or
// touching the source directory). Retries up to 3 times if source metadata changes
// mid-copy, validates schema_version, and falls back to main-file-only once if WAL
// copy is inconsistent.
// availableSpaceOverride >= 0 overrides QStorageInfo::bytesAvailable() for unit tests.
FirefoxSnapshot snapshotFirefoxPlaces(
    QString const& profileDir,
    ImportEnv const& env,
    CancelToken const& cancel,
    QDeadlineTimer deadline = QDeadlineTimer(ImportLimits::kSnapshotDeadlineMs),
    qint64 availableSpaceOverride = -1,
    ImportProbeHook const& probeHook = {});

} // namespace Ravel
