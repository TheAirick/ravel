#include "config/UpdateWatcher.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <cstdio>
#include <functional>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

namespace {

int g_failures = 0;
int g_passes = 0;

void check(bool condition, char const* label)
{
    if (condition) {
        ++g_passes;
        std::cout << "PASS: " << label << "\n";
    } else {
        ++g_failures;
        std::cerr << "FAIL: " << label << "\n";
    }
}

bool waitUntil(std::function<bool()> const& predicate, int timeoutMs = 1000)
{
    if (predicate())
        return true;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        if (predicate())
            return true;
        ::usleep(10000);
    }
    return predicate();
}

void writeFakeBinary(QString const& path, QByteArray const& bytes, bool executable)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(bytes);
        f.flush();
        f.close();
    }
    ::chmod(QFile::encodeName(path).constData(), executable ? 0755 : 0644);
}

bool createSymlink(QString const& target, QString const& linkPath)
{
    QDir().mkpath(QFileInfo(linkPath).absolutePath());
    ::unlink(QFile::encodeName(linkPath).constData());
    return ::symlink(QFile::encodeName(target).constData(), QFile::encodeName(linkPath).constData()) == 0;
}

bool atomicSwapSymlink(QString const& target, QString const& linkPath)
{
    QString const tmpLink = linkPath + QStringLiteral(".next");
    ::unlink(QFile::encodeName(tmpLink).constData());
    if (::symlink(QFile::encodeName(target).constData(), QFile::encodeName(tmpLink).constData()) != 0)
        return false;
    return ::rename(QFile::encodeName(tmpLink).constData(), QFile::encodeName(linkPath).constData()) == 0;
}

}

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);

    QByteArray const elfV1 = QByteArray("\x7f""ELF\x02\x01\x01\x00ravel-build-v1", 22);
    QByteArray const elfV2 = QByteArray("\x7f""ELF\x02\x01\x01\x00ravel-build-v2-longer", 29);
    QByteArray const elfV3 = QByteArray("\x7f""ELF\x02\x01\x01\x00ravel-build-v3-even-longer", 34);
    QByteArray const shellWrapper = QByteArrayLiteral("#!/bin/sh\nexec \"/store/hash-c/bin/.ravel-shell-wrapped\" \"$@\"\n");

    auto* uw = Ravel::UpdateWatcher::instance();
    uw->resetForTesting();

    // -------------------------------------------------------------------------
    // 1. Traditional mutable in-place binary replacement (Arch/Fedora/Ubuntu/dev)
    // -------------------------------------------------------------------------
    {
        QTemporaryDir dir;
        check(dir.isValid(), "Traditional mode: QTemporaryDir valid");
        QString const fakeBin = dir.filePath(QStringLiteral("ravel-shell"));
        writeFakeBinary(fakeBin, elfV1, true);

        uw->setWatchedPathForTesting(fakeBin, /*debounceMs=*/25);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        check(uw->isWatching() && !uw->isSymlinkMode() && !uw->updateAvailable()
                && uw->watchedPath() == fakeBin && uw->restartExecutablePath() == fakeBin,
            "Traditional mode: baseline ELF binary watches cleanly without false alert");

        writeFakeBinary(fakeBin, QByteArrayLiteral("partial-not-elf"), true);
        uw->checkForUpdateNowForTesting();
        check(!uw->updateAvailable(), "Traditional mode: rejects non-ELF partial writes");

        writeFakeBinary(fakeBin, elfV2, false);
        uw->checkForUpdateNowForTesting();
        check(!uw->updateAvailable(), "Traditional mode: rejects non-executable binary writes");

        QString const stagedV2 = dir.filePath(QStringLiteral("ravel-shell.v2"));
        writeFakeBinary(stagedV2, elfV2, true);
        ::rename(QFile::encodeName(stagedV2).constData(), QFile::encodeName(fakeBin).constData());
        check(waitUntil([&]() { return uw->updateAvailable(); }, 800),
            "Traditional mode: atomic ELF replacement flips updateAvailable=true");

        uw->dismissUpdate();
        uw->checkForUpdateNowForTesting();
        check(!uw->updateAvailable(),
            "Traditional mode: dismissUpdate suppresses re-trigger for same build");

        QString const stagedV3 = dir.filePath(QStringLiteral("ravel-shell.v3"));
        writeFakeBinary(stagedV3, elfV3, true);
        ::rename(QFile::encodeName(stagedV3).constData(), QFile::encodeName(fakeBin).constData());
        check(waitUntil([&]() { return uw->updateAvailable(); }, 800),
            "Traditional mode: newer ELF v3 re-triggers updateAvailable=true");

        QStringList order;
        uw->setSaveSessionCallback([&]() { order.append(QStringLiteral("saveSession")); });
        uw->setPreRestartCallback([&]() { order.append(QStringLiteral("preRestart")); });
        bool const restarted = uw->restartToUpdate();
        check(restarted
                && order == QStringList({ QStringLiteral("saveSession"), QStringLiteral("preRestart") })
                && uw->restartRequestedForTesting()
                && uw->lastRestartProgramForTesting() == fakeBin,
            "Traditional mode: restartToUpdate invokes callbacks in order and launches updated binary");

        uw->resetForTesting();
    }

    // -------------------------------------------------------------------------
    // 2. Nix-style atomic parent-directory symlink swap (like /run/current-system)
    //    with makeBinaryWrapper layout: store/hash-X/bin/{ravel-shell,.ravel-shell-wrapped}
    // -------------------------------------------------------------------------
    {
        QTemporaryDir root;
        check(root.isValid(), "Nix symlink mode: QTemporaryDir valid");

        QString const hashAWrapper = root.filePath(QStringLiteral("store/hash-a/bin/ravel-shell"));
        QString const hashAWrapped = root.filePath(QStringLiteral("store/hash-a/bin/.ravel-shell-wrapped"));
        QString const hashBWrapper = root.filePath(QStringLiteral("store/hash-b/bin/ravel-shell"));
        QString const hashBWrapped = root.filePath(QStringLiteral("store/hash-b/bin/.ravel-shell-wrapped"));
        QString const hashCWrapper = root.filePath(QStringLiteral("store/hash-c/bin/ravel-shell"));
        QString const hashCWrapped = root.filePath(QStringLiteral("store/hash-c/bin/.ravel-shell-wrapped"));
        QString const hashBadNonExec = root.filePath(QStringLiteral("store/hash-bad-nonexec/bin/ravel-shell"));
        QString const hashBadGarbage = root.filePath(QStringLiteral("store/hash-bad-garbage/bin/ravel-shell"));
        QString const hashAUnrelated = root.filePath(QStringLiteral("store/hash-a/bin/other-tool"));

        writeFakeBinary(hashAWrapper, elfV1, true);
        writeFakeBinary(hashAWrapped, elfV1, true);
        writeFakeBinary(hashAUnrelated, elfV1, true);
        writeFakeBinary(hashBWrapper, elfV2, true);
        writeFakeBinary(hashBWrapped, elfV2, true);
        writeFakeBinary(hashCWrapper, shellWrapper, true);
        writeFakeBinary(hashCWrapped, elfV3, true);
        writeFakeBinary(hashBadNonExec, elfV2, false);
        writeFakeBinary(hashBadGarbage, QByteArrayLiteral("not-an-elf-or-shebang"), true);

        QString const sys1 = root.filePath(QStringLiteral("profiles/system-1"));
        QString const sys2 = root.filePath(QStringLiteral("profiles/system-2"));
        QString const sys3 = root.filePath(QStringLiteral("profiles/system-3"));
        QString const sysBadNonExec = root.filePath(QStringLiteral("profiles/system-bad-nonexec"));
        QString const sysBadGarbage = root.filePath(QStringLiteral("profiles/system-bad-garbage"));
        check(createSymlink(hashAWrapper, sys1 + QStringLiteral("/sw/bin/ravel-shell"))
                && createSymlink(hashBWrapper, sys2 + QStringLiteral("/sw/bin/ravel-shell"))
                && createSymlink(hashCWrapper, sys3 + QStringLiteral("/sw/bin/ravel-shell"))
                && createSymlink(hashBadNonExec, sysBadNonExec + QStringLiteral("/sw/bin/ravel-shell"))
                && createSymlink(hashBadGarbage, sysBadGarbage + QStringLiteral("/sw/bin/ravel-shell")),
            "Nix symlink mode: profile symlinks created");

        QString const currentLink = root.filePath(QStringLiteral("current"));
        QString const launchPath = currentLink + QStringLiteral("/sw/bin/ravel-shell");
        check(createSymlink(sys1, currentLink), "Nix symlink mode: initial current -> system-1");

        // Startup with matching symlink -> watching, symlinkMode, updateAvailable == false
        uw->setSymlinkWatchForTesting(hashAWrapped, launchPath, /*pollIntervalMs=*/35, /*debounceMs=*/20);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        check(uw->isWatching()
                && uw->isSymlinkMode()
                && !uw->updateAvailable()
                && uw->launchPath() == launchPath
                && uw->watchedPath() == launchPath
                && uw->restartExecutablePath() == launchPath,
            "Nix symlink mode: matching startup symlink enters symlink mode with updateAvailable==false");

        // Atomic parent-dir symlink swap current -> system-2 (hash-b)
        check(atomicSwapSymlink(sys2, currentLink), "Nix symlink mode: atomic swap current -> system-2");
        check(waitUntil([&]() { return uw->updateAvailable(); }, 800),
            "Nix symlink mode: atomic parent-dir swap flips updateAvailable=true");
        check(uw->restartExecutablePath() == launchPath
                && QFileInfo(uw->restartExecutablePath()).canonicalFilePath() == QFileInfo(hashBWrapper).canonicalFilePath()
                && uw->restartExecutablePath() != hashAWrapped,
            "Nix symlink mode: restartExecutablePath() returns launch symlink resolving to hash-b, NOT stale hash-a");

        // Restart launches launchPath (not stale hash-a/.ravel-shell-wrapped) and invokes hooks in order
        QStringList order;
        uw->setSaveSessionCallback([&]() { order.append(QStringLiteral("saveSession")); });
        uw->setPreRestartCallback([&]() { order.append(QStringLiteral("stopSockets")); });
        bool const restarted = uw->restartToUpdate();
        check(restarted
                && order == QStringList({ QStringLiteral("saveSession"), QStringLiteral("stopSockets") })
                && uw->restartRequestedForTesting()
                && uw->lastRestartProgramForTesting() == launchPath,
            "Nix symlink mode: restartToUpdate relaunches launchPath with session save & socket stop");

        // Dismiss hides updateAvailable for hash-b and stays suppressed across polls
        uw->dismissUpdate();
        uw->checkForUpdateNowForTesting();
        check(!uw->updateAvailable(),
            "Nix symlink mode: dismissUpdate suppresses re-trigger for same store generation (hash-b)");

        // Atomic swap to system-3 (hash-c, shell script wrapper) re-triggers updateAvailable
        check(atomicSwapSymlink(sys3, currentLink), "Nix symlink mode: atomic swap current -> system-3");
        check(waitUntil([&]() { return uw->updateAvailable(); }, 800),
            "Nix symlink mode: newer generation hash-c (shebang wrapper) re-triggers updateAvailable=true");

        // Rollback to system-1 (hash-a) clears updateAvailable back to false
        check(atomicSwapSymlink(sys1, currentLink), "Nix symlink mode: rollback current -> system-1");
        check(waitUntil([&]() { return !uw->updateAvailable(); }, 800),
            "Nix symlink mode: rollback to running generation clears updateAvailable=false");

        // Broken / deleted / non-executable / invalid target symlinks must NEVER trigger false positive
        check(atomicSwapSymlink(root.filePath(QStringLiteral("profiles/does-not-exist")), currentLink),
            "Nix symlink mode: swap current to dangling target");
        uw->checkForUpdateNowForTesting();
        check(!uw->updateAvailable(),
            "Nix symlink mode: broken symlink target does NOT trigger false positive");

        ::unlink(QFile::encodeName(currentLink).constData());
        uw->checkForUpdateNowForTesting();
        check(!uw->updateAvailable(),
            "Nix symlink mode: deleted symlink does NOT trigger false positive");

        check(createSymlink(sysBadNonExec, currentLink), "Nix symlink mode: point current to non-executable target");
        uw->checkForUpdateNowForTesting();
        check(!uw->updateAvailable(),
            "Nix symlink mode: non-executable target does NOT trigger false positive");

        check(atomicSwapSymlink(sysBadGarbage, currentLink), "Nix symlink mode: point current to non-ELF/non-shebang target");
        uw->checkForUpdateNowForTesting();
        check(!uw->updateAvailable(),
            "Nix symlink mode: invalid non-ELF/non-shebang target does NOT trigger false positive");

        // Restore current -> system-2 for startup mismatch tests
        check(atomicSwapSymlink(sys2, currentLink), "Nix symlink mode: set current -> system-2 for mismatch test");
        uw->resetForTesting();

        // Startup mismatch: running hash-a, but launchPath already points to hash-b -> must NOT watch or alert
        uw->setSymlinkWatchForTesting(hashAWrapped, launchPath, /*pollIntervalMs=*/35, /*debounceMs=*/20);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        check(!uw->isWatching() && !uw->updateAvailable() && uw->watchedPath().isEmpty(),
            "Nix symlink mode: startup mismatch (launchPath -> hash-b while running hash-a) never falsely alerts");

        // Startup with non-existent launchPath -> must NOT watch or alert
        uw->setSymlinkWatchForTesting(hashAWrapped, root.filePath(QStringLiteral("missing/bin/ravel-shell")), 35, 20);
        check(!uw->isWatching() && !uw->updateAvailable(),
            "Nix symlink mode: non-existent launchPath at startup never falsely alerts");

        // Startup with unrelated binary in same store dir -> must NOT match or watch
        QString const unrelatedLink = root.filePath(QStringLiteral("unrelated-bin/other-tool"));
        check(createSymlink(hashAUnrelated, unrelatedLink), "Nix symlink mode: create unrelated-tool symlink");
        uw->setSymlinkWatchForTesting(hashAWrapped, unrelatedLink, 35, 20);
        check(!uw->isWatching() && !uw->updateAvailable(),
            "Nix symlink mode: unrelated binary in same dir is rejected at startup");

        // Bare argv[0] = "ravel-shell" resolved via PATH (skipping earlier mismatched PATH entry!)
        check(atomicSwapSymlink(sys1, currentLink), "Nix symlink mode: restore current -> system-1 for PATH test");
        QString const otherBinDir = root.filePath(QStringLiteral("other-bin"));
        check(createSymlink(hashBWrapper, otherBinDir + QStringLiteral("/ravel-shell")),
            "Nix symlink mode: create earlier mismatched PATH entry");
        QString const fakePath = otherBinDir + QStringLiteral(":") + currentLink + QStringLiteral("/sw/bin");

        uw->setSymlinkWatchForTesting(hashAWrapped, QStringLiteral("ravel-shell"), 35, 20, fakePath);
        check(uw->isWatching() && uw->isSymlinkMode() && !uw->updateAvailable() && uw->launchPath() == launchPath,
            "Nix symlink mode: bare argv[0]='ravel-shell' skips mismatched PATH entry and matches running generation");

        // Overwritten argv[0] pointing to internal store wrapped binary falls back to PATH
        uw->setSymlinkWatchForTesting(hashAWrapped, hashAWrapped, 35, 20, fakePath);
        check(uw->isWatching() && uw->isSymlinkMode() && !uw->updateAvailable() && uw->launchPath() == launchPath,
            "Nix symlink mode: overwritten store argv[0] falls back to PATH and matches launch symlink");

        // Flip current -> system-2 and confirm detection via PATH-resolved launchPath
        check(atomicSwapSymlink(sys2, currentLink), "Nix symlink mode: swap current -> system-2 after PATH resolution");
        check(waitUntil([&]() { return uw->updateAvailable(); }, 800)
                && uw->restartExecutablePath() == launchPath,
            "Nix symlink mode: PATH-resolved launch symlink detects update and restarts via launchPath");

        // Direct leaf symlink swap (like ~/.local/bin/ravel-shell -> store/hash-a/bin/ravel-shell)
        uw->resetForTesting();
        QString const directLink = root.filePath(QStringLiteral("local-bin/ravel-shell"));
        check(createSymlink(hashAWrapper, directLink), "Nix symlink mode: create direct leaf symlink");
        uw->setSymlinkWatchForTesting(hashAWrapped, directLink, 35, 20);
        check(uw->isWatching() && uw->isSymlinkMode() && !uw->updateAvailable() && uw->launchPath() == directLink,
            "Nix symlink mode: direct leaf symlink watches cleanly");
        check(atomicSwapSymlink(hashBWrapper, directLink), "Nix symlink mode: atomic swap direct leaf symlink -> hash-b");
        check(waitUntil([&]() { return uw->updateAvailable(); }, 800)
                && uw->restartExecutablePath() == directLink,
            "Nix symlink mode: direct leaf symlink swap flips updateAvailable=true");

        uw->resetForTesting();
    }

    // -------------------------------------------------------------------------
    // 3. Unmatched real /nix/store path stays safely idle (zero false alerts)
    // -------------------------------------------------------------------------
    {
        uw->startWatching(
            QStringLiteral("/nix/store/00000000000000000000000000000000-ravel-shell-0.1.0/bin/.ravel-shell-wrapped"),
            /*debounceMs=*/30);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        check(!uw->isWatching() && !uw->updateAvailable() && uw->watchedPath().isEmpty(),
            "Immutable /nix/store binary with no matching profile symlink stays safely idle");
        uw->resetForTesting();
    }

    std::cout << "\nUpdateWatcher tests complete: " << g_passes << " passed, " << g_failures << " failed.\n";
    return g_failures == 0 ? 0 : 1;
}
