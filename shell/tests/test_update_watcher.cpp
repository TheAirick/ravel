#include "config/HostEnvironment.h"
#include "config/UpdateWatcher.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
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

// "session terminal parent" of this process, from /proc: what 1Password can tell about who runs its tool.
QByteArray whoAmI()
{
    QFile stat(QStringLiteral("/proc/self/stat"));
    if (!stat.open(QIODevice::ReadOnly))
        return {};
    QByteArray const line = stat.readAll();
    QList<QByteArray> const fields = line.mid(line.lastIndexOf(')') + 2).split(' ');
    return fields.size() < 5 ? QByteArray() : fields.at(3) + ' ' + fields.at(4) + ' ' + fields.at(1);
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

    // The new Ravel in the last test: says where it runs, once the one that started it could have ended.
    if (qEnvironmentVariableIsSet("RAVEL_TEST_RESTARTED_LOG")) {
        ::usleep(100000);
        QFile log(qEnvironmentVariable("RAVEL_TEST_RESTARTED_LOG"));
        return log.open(QIODevice::WriteOnly) && log.write(whoAmI() + '\n') > 0 ? 0 : 1;
    }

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

        auto const permissions = QFile::permissions(fakeBin);
        check(QFile::setPermissions(fakeBin, permissions | QFile::WriteOther)
                && !Ravel::UpdateWatcher::probeBinary(fakeBin).valid
                && !Ravel::UpdateWatcher::probeSymlinkTarget(fakeBin).valid
                && QFile::setPermissions(fakeBin, permissions),
            "RAV-506 rejects world-writable restart targets");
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

        // Restart launches the approved wrapper and invokes hooks in order
        QStringList order;
        uw->setSaveSessionCallback([&]() { order.append(QStringLiteral("saveSession")); });
        uw->setPreRestartCallback([&]() {
            order.append(QStringLiteral("stopSockets"));
            check(atomicSwapSymlink(sys3, currentLink), "RAV-506 moved profile during restart");
        });
        bool const restarted = uw->restartToUpdate();
        check(restarted
                && order == QStringList({ QStringLiteral("saveSession"), QStringLiteral("stopSockets") })
                && uw->restartRequestedForTesting()
                && uw->lastRestartProgramForTesting() == hashBWrapper,
            "Nix symlink mode: restartToUpdate relaunches the canonical wrapper with session save & socket stop");

        check(atomicSwapSymlink(sys2, currentLink), "RAV-506 restored test profile");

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
            "Nix symlink mode: PATH-resolved launch symlink detects update and restarts via canonical wrapper");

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

    // -------------------------------------------------------------------------
    // 4. Restart environment sanitization (FONTCONFIG_FILE + Nix wrapper vars)
    // -------------------------------------------------------------------------
    {
        QString const nixRunningWrapped = QStringLiteral("/nix/store/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-ravel-shell-0.1.0/bin/.ravel-shell-wrapped");
        QString const nixRunningUnwrapped = QStringLiteral("/nix/store/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-ravel-shell-0.1.0/bin/ravel-shell");

        QProcessEnvironment nixEnv;
        nixEnv.insert(QStringLiteral("FONTCONFIG_FILE"), QStringLiteral("/nix/store/wa1w8rvmxaa1v5qzyxlapcbc83swf4rk-fonts.conf"));
        nixEnv.insert(QStringLiteral("LADYBIRD_PREFIX"), QStringLiteral("/nix/store/li4zvml0i52vmwd4a5p03qkkj47fksky-ladybird-wrapped"));
        nixEnv.insert(QStringLiteral("LADYBIRD_LIBEXEC_DIR"), QStringLiteral("/nix/store/li4zvml0i52vmwd4a5p03qkkj47fksky-ladybird-wrapped/libexec"));
        nixEnv.insert(QStringLiteral("RAVEL_LADYBIRD_RUNTIME_PREFIX"), QStringLiteral("/nix/store/li4zvml0i52vmwd4a5p03qkkj47fksky-ladybird-wrapped"));
        nixEnv.insert(QStringLiteral("QT_PLUGIN_PATH"), QStringLiteral("/nix/store/0xijbr6p1cdmzg7qhaf1gmyffjcjarhs-qtbase/lib/qt-6/plugins:/home/user/custom-qt-plugins"));
        nixEnv.insert(QStringLiteral("QML_IMPORT_PATH"), QStringLiteral("/nix/store/632q773prsq0p8rgnkcsvm886dqm38f7-qtdeclarative/lib/qt-6/qml"));
        nixEnv.insert(QStringLiteral("QML2_IMPORT_PATH"), QStringLiteral("/nix/store/632q773prsq0p8rgnkcsvm886dqm38f7-qtdeclarative/lib/qt-6/qml"));
        nixEnv.insert(QStringLiteral("NIXPKGS_QT6_QML_IMPORT_PATH"), QStringLiteral("/nix/store/632q773prsq0p8rgnkcsvm886dqm38f7-qtdeclarative/lib/qt-6/qml"));
        nixEnv.insert(QStringLiteral("RAVEL_BUILD_VERSION"), QStringLiteral("0.1.0-nightly.5"));
        nixEnv.insert(QStringLiteral("RAVEL_BUILD_TIMESTAMP"), QStringLiteral("1797636600"));
        nixEnv.insert(QStringLiteral("RAVEL_BUILD_REV"), QStringLiteral("aaa1111"));
        nixEnv.insert(QStringLiteral("RAVEL_LAUNCH_WRAPPER"), QStringLiteral("/nix/store/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-ravel-0.1.0/bin/ravel-shell"));
        nixEnv.insert(QStringLiteral("RAVEL_CONTENT_BLOCKER_LISTS_DIR"), QStringLiteral("/nix/store/old/lists"));
        nixEnv.insert(QStringLiteral("USER_CUSTOM_VAR"), QStringLiteral("keep-me"));

        QProcessEnvironment const cleaned = Ravel::UpdateWatcher::sanitizedRestartEnvironment(nixEnv, true, nixRunningWrapped);
        check(!cleaned.contains(QStringLiteral("RAVEL_CONTENT_BLOCKER_LISTS_DIR")), "RAV-506 drops stale filter lists");
        check(!cleaned.contains(QStringLiteral("FONTCONFIG_FILE")),
            "Env sanitize: strips /nix/store/ FONTCONFIG_FILE on Nix symlink restart");
        check(!cleaned.contains(QStringLiteral("RAVEL_BUILD_VERSION"))
                && !cleaned.contains(QStringLiteral("RAVEL_BUILD_TIMESTAMP"))
                && !cleaned.contains(QStringLiteral("RAVEL_BUILD_REV"))
                && !cleaned.contains(QStringLiteral("RAVEL_LAUNCH_WRAPPER")),
            "Env sanitize: strips stale RAVEL_BUILD_* and RAVEL_LAUNCH_WRAPPER on Nix symlink restart");
        check(!cleaned.contains(QStringLiteral("LADYBIRD_PREFIX"))
                && !cleaned.contains(QStringLiteral("LADYBIRD_LIBEXEC_DIR"))
                && !cleaned.contains(QStringLiteral("RAVEL_LADYBIRD_RUNTIME_PREFIX")),
            "Env sanitize: strips /nix/store/ Ladybird prefix env vars on Nix symlink restart");
        check(cleaned.value(QStringLiteral("QT_PLUGIN_PATH")) == QStringLiteral("/home/user/custom-qt-plugins")
                && !cleaned.contains(QStringLiteral("QML_IMPORT_PATH"))
                && !cleaned.contains(QStringLiteral("QML2_IMPORT_PATH"))
                && !cleaned.contains(QStringLiteral("NIXPKGS_QT6_QML_IMPORT_PATH"))
                && cleaned.value(QStringLiteral("USER_CUSTOM_VAR")) == QStringLiteral("keep-me"),
            "Env sanitize: strips /nix/store/ Qt/QML entries while preserving non-Nix user entries");

        // Custom /etc/fonts/fonts.conf and user FONTCONFIG_FILE must be preserved intact
        QProcessEnvironment customFontsEnv;
        customFontsEnv.insert(QStringLiteral("FONTCONFIG_FILE"), QStringLiteral("/etc/fonts/fonts.conf"));
        customFontsEnv.insert(QStringLiteral("LADYBIRD_PREFIX"), QStringLiteral("/opt/custom-ladybird"));
        QProcessEnvironment const cleanedCustom = Ravel::UpdateWatcher::sanitizedRestartEnvironment(customFontsEnv, true, nixRunningWrapped);
        check(cleanedCustom.value(QStringLiteral("FONTCONFIG_FILE")) == QStringLiteral("/etc/fonts/fonts.conf")
                && cleanedCustom.value(QStringLiteral("LADYBIRD_PREFIX")) == QStringLiteral("/opt/custom-ladybird"),
            "Env sanitize: preserves custom /etc/fonts/fonts.conf and non-Nix overrides intact");

        QProcessEnvironment userFontsEnv;
        userFontsEnv.insert(QStringLiteral("FONTCONFIG_FILE"), QStringLiteral("/home/user/.config/fontconfig/fonts.conf"));
        QProcessEnvironment const cleanedUser = Ravel::UpdateWatcher::sanitizedRestartEnvironment(userFontsEnv, true, nixRunningUnwrapped);
        check(cleanedUser.value(QStringLiteral("FONTCONFIG_FILE")) == QStringLiteral("/home/user/.config/fontconfig/fonts.conf"),
            "Env sanitize: preserves user-configured FONTCONFIG_FILE");

        // Non-symlink / non-Nix builds leave FONTCONFIG_FILE untouched
        QProcessEnvironment const untouchedMutable = Ravel::UpdateWatcher::sanitizedRestartEnvironment(nixEnv, false, nixRunningWrapped);
        check(untouchedMutable.value(QStringLiteral("FONTCONFIG_FILE")) == nixEnv.value(QStringLiteral("FONTCONFIG_FILE")),
            "Env sanitize: leaves environment untouched when not in symlink mode");

        // Outer ravel wrapper as runningCanonical strips /nix/store/ Qt/QML entries when
        // runningExecutableCanonical is .ravel-shell-wrapped, and leaves them when unwrapped.
        QString const nixOuterWrapper = QStringLiteral("/nix/store/bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb-ravel-0.1.0/bin/ravel-shell");
        QProcessEnvironment const cleanedOuterWrapped = Ravel::UpdateWatcher::sanitizedRestartEnvironment(
            nixEnv, true, nixOuterWrapper, nixRunningWrapped);
        check(!cleanedOuterWrapped.contains(QStringLiteral("FONTCONFIG_FILE"))
                && !cleanedOuterWrapped.contains(QStringLiteral("LADYBIRD_PREFIX"))
                && !cleanedOuterWrapped.contains(QStringLiteral("LADYBIRD_LIBEXEC_DIR"))
                && !cleanedOuterWrapped.contains(QStringLiteral("RAVEL_LADYBIRD_RUNTIME_PREFIX"))
                && cleanedOuterWrapped.value(QStringLiteral("QT_PLUGIN_PATH")) == QStringLiteral("/home/user/custom-qt-plugins")
                && !cleanedOuterWrapped.contains(QStringLiteral("QML_IMPORT_PATH"))
                && !cleanedOuterWrapped.contains(QStringLiteral("QML2_IMPORT_PATH"))
                && !cleanedOuterWrapped.contains(QStringLiteral("NIXPKGS_QT6_QML_IMPORT_PATH"))
                && cleanedOuterWrapped.value(QStringLiteral("USER_CUSTOM_VAR")) == QStringLiteral("keep-me"),
            "Env sanitize: outer ravel wrapper strips /nix/store/ Qt/QML entries via runningExecutableCanonical");

        QProcessEnvironment const cleanedOuterUnwrapped = Ravel::UpdateWatcher::sanitizedRestartEnvironment(
            nixEnv, true, nixOuterWrapper, QString());
        check(cleanedOuterUnwrapped.value(QStringLiteral("QT_PLUGIN_PATH")) == nixEnv.value(QStringLiteral("QT_PLUGIN_PATH")),
            "Env sanitize: outer ravel wrapper without -wrapped runningExecutableCanonical leaves QT_PLUGIN_PATH untouched");
    }

    // -------------------------------------------------------------------------
    // 5. Security: symlink target validation (filename + store prefix + TOCTOU)
    // -------------------------------------------------------------------------
    {
        QTemporaryDir secRoot;
        check(secRoot.isValid(), "Security symlink mode: QTemporaryDir valid");

        QString const storePrefix = secRoot.filePath(QStringLiteral("store"));
        QString const hashAWrapper = secRoot.filePath(QStringLiteral("store/hash-a/bin/ravel-shell"));
        QString const hashAWrapped = secRoot.filePath(QStringLiteral("store/hash-a/bin/.ravel-shell-wrapped"));
        QString const hashBWrapper = secRoot.filePath(QStringLiteral("store/hash-b/bin/ravel-shell"));
        QString const hashBWrapped = secRoot.filePath(QStringLiteral("store/hash-b/bin/.ravel-shell-wrapped"));
        QString const storeOtherTool = secRoot.filePath(QStringLiteral("store/hash-other/bin/some-other-tool"));
        QString const evilScript = secRoot.filePath(QStringLiteral("outside/evil.sh"));
        QString const evilSameName = secRoot.filePath(QStringLiteral("outside/ravel-shell"));
        QString const evilPrefixSibling = secRoot.filePath(QStringLiteral("store-evil/bin/ravel-shell"));

        writeFakeBinary(hashAWrapper, elfV1, true);
        writeFakeBinary(hashAWrapped, elfV1, true);
        writeFakeBinary(hashBWrapper, elfV2, true);
        writeFakeBinary(hashBWrapped, elfV2, true);
        writeFakeBinary(storeOtherTool, elfV2, true);
        writeFakeBinary(evilScript, QByteArrayLiteral("#!/bin/sh\necho pwned\n"), true);
        writeFakeBinary(evilSameName, elfV2, true);
        writeFakeBinary(evilPrefixSibling, elfV2, true);

        QString const launchSym = secRoot.filePath(QStringLiteral("profile/bin/ravel-shell"));
        check(createSymlink(hashAWrapper, launchSym), "Security symlink mode: create initial launch symlink -> hash-a");

        uw->setSymlinkWatchForTesting(hashAWrapped, launchSym, /*pollIntervalMs=*/35, /*debounceMs=*/20, QStringLiteral(""), storePrefix);
        check(uw->isWatching() && uw->isSymlinkMode() && !uw->updateAvailable(),
            "Security symlink mode: starts cleanly with store-prefix confinement");

        int callbackCalls = 0;
        uw->setSaveSessionCallback([&]() { ++callbackCalls; });
        uw->setPreRestartCallback([&]() { ++callbackCalls; });

        // (a) Non-store /tmp/.../evil.sh script target MUST be rejected on both evaluate and restart
        check(atomicSwapSymlink(evilScript, launchSym), "Security symlink mode: swap launch symlink -> outside/evil.sh");
        uw->checkForUpdateNowForTesting();
        check(!uw->updateAvailable() && !uw->restartToUpdate() && callbackCalls == 0 && !uw->restartRequestedForTesting(),
            "Security symlink mode: rejects non-store attacker script evil.sh in both detection and restartToUpdate");

        // (a2) Non-store binary named ravel-shell outside store prefix MUST be rejected
        check(atomicSwapSymlink(evilSameName, launchSym), "Security symlink mode: swap launch symlink -> outside/ravel-shell");
        uw->checkForUpdateNowForTesting();
        check(!uw->updateAvailable() && !uw->restartToUpdate() && callbackCalls == 0,
            "Security symlink mode: rejects non-store binary even with matching filename ravel-shell");

        // (a3) Sibling directory prefix (store-evil/ vs store/) MUST be rejected
        check(atomicSwapSymlink(evilPrefixSibling, launchSym), "Security symlink mode: swap launch symlink -> store-evil/bin/ravel-shell");
        uw->checkForUpdateNowForTesting();
        check(!uw->updateAvailable() && !uw->restartToUpdate() && callbackCalls == 0,
            "Security symlink mode: enforces trailing slash on store prefix (rejects store-evil/)");

        // (b) Unrelated binary INSIDE store (store/hash-other/bin/some-other-tool) MUST be rejected
        check(atomicSwapSymlink(storeOtherTool, launchSym), "Security symlink mode: swap launch symlink -> store/hash-other/bin/some-other-tool");
        uw->checkForUpdateNowForTesting();
        check(!uw->updateAvailable() && !uw->restartToUpdate() && callbackCalls == 0,
            "Security symlink mode: rejects unrelated in-store binary some-other-tool");

        // (c) Legitimate store/hash-b/bin/ravel-shell update passes detection AND restart
        check(atomicSwapSymlink(hashBWrapper, launchSym), "Security symlink mode: swap launch symlink -> store/hash-b/bin/ravel-shell");
        check(waitUntil([&]() { return uw->updateAvailable(); }, 800),
            "Security symlink mode: legitimate in-store ravel-shell update flips updateAvailable=true");

        // (d) TOCTOU attack: after valid detection (updateAvailable==true), attacker swaps symlink
        //     to evil.sh right before user clicks Restart -> restartToUpdate MUST refuse!
        check(atomicSwapSymlink(evilScript, launchSym), "Security symlink mode: TOCTOU swap -> outside/evil.sh before restart click");
        check(!uw->restartToUpdate() && !uw->updateAvailable() && callbackCalls == 0 && !uw->restartRequestedForTesting(),
            "Security symlink mode: TOCTOU swap to evil.sh is blocked right before exec in restartToUpdate");

        // Re-detect hash-b, then test TOCTOU swap to in-store some-other-tool
        check(atomicSwapSymlink(hashBWrapper, launchSym), "Security symlink mode: restore -> store/hash-b/bin/ravel-shell");
        uw->checkForUpdateNowForTesting();
        check(uw->updateAvailable(), "Security symlink mode: re-detected legitimate hash-b update");
        check(atomicSwapSymlink(storeOtherTool, launchSym), "Security symlink mode: TOCTOU swap -> store/hash-other/bin/some-other-tool");
        check(!uw->restartToUpdate() && !uw->updateAvailable() && callbackCalls == 0 && !uw->restartRequestedForTesting(),
            "Security symlink mode: TOCTOU swap to unrelated store binary is blocked right before exec");

        // Direct store/hash-b/bin/.ravel-shell-wrapped target also passes legitimately
        check(atomicSwapSymlink(hashBWrapped, launchSym), "Security symlink mode: swap launch symlink -> store/hash-b/bin/.ravel-shell-wrapped");
        uw->checkForUpdateNowForTesting();
        check(uw->updateAvailable() && uw->restartToUpdate() && callbackCalls == 2 && uw->lastRestartProgramForTesting() == hashBWrapped,
            "Security symlink mode: legitimate in-store .ravel-shell-wrapped update passes detection and restartToUpdate");

        uw->resetForTesting();
    }

    // -------------------------------------------------------------------------
    // 6. Security: non-absolute PATH entries (".", "./bin", "rel/dir") ignored
    // -------------------------------------------------------------------------
    {
        QTemporaryDir pathRoot;
        check(pathRoot.isValid(), "Security PATH mode: QTemporaryDir valid");

        QString const hashAWrapper = pathRoot.filePath(QStringLiteral("store/hash-a/bin/ravel-shell"));
        QString const hashAWrapped = pathRoot.filePath(QStringLiteral("store/hash-a/bin/.ravel-shell-wrapped"));
        writeFakeBinary(hashAWrapper, elfV1, true);
        writeFakeBinary(hashAWrapped, elfV1, true);

        QString const cwdDir = pathRoot.filePath(QStringLiteral("untrusted-cwd"));
        QString const relBinDir = cwdDir + QStringLiteral("/bin");
        QString const relSubDir = cwdDir + QStringLiteral("/rel/dir");
        QString const absValidDir = pathRoot.filePath(QStringLiteral("trusted-abs/bin"));

        check(createSymlink(hashAWrapper, cwdDir + QStringLiteral("/ravel-shell"))
                && createSymlink(hashAWrapper, relBinDir + QStringLiteral("/ravel-shell"))
                && createSymlink(hashAWrapper, relSubDir + QStringLiteral("/ravel-shell"))
                && createSymlink(hashAWrapper, absValidDir + QStringLiteral("/ravel-shell")),
            "Security PATH mode: created relative and absolute ravel-shell symlinks");

        QString const savedCwd = QDir::currentPath();
        check(QDir::setCurrent(cwdDir), "Security PATH mode: chdir to untrusted-cwd");

        QString const resDot = Ravel::UpdateWatcher::resolveLaunchEntryPath(
            hashAWrapped, QStringLiteral("ravel-shell"), QStringLiteral("."), /*includeSystemFallbacks=*/false);
        check(resDot.isEmpty(),
            "Security PATH mode: PATH='.' is ignored and never resolves <cwd>/ravel-shell");

        QString const resRelative = Ravel::UpdateWatcher::resolveLaunchEntryPath(
            hashAWrapped, QStringLiteral("ravel-shell"), QStringLiteral(":.:./bin:rel/dir:"), /*includeSystemFallbacks=*/false);
        check(resRelative.isEmpty(),
            "Security PATH mode: empty and relative PATH entries (./bin, rel/dir) are all ignored");

        uw->setSymlinkWatchForTesting(hashAWrapped, QStringLiteral("ravel-shell"), 35, 20, QStringLiteral(".:./bin:rel/dir"));
        check(!uw->isWatching() && uw->watchedPath().isEmpty(),
            "Security PATH mode: setSymlinkWatchForTesting refuses to watch relative PATH candidates");

        QString const mixedPath = QStringLiteral(".:./bin:rel/dir:") + absValidDir;
        QString const resMixed = Ravel::UpdateWatcher::resolveLaunchEntryPath(
            hashAWrapped, QStringLiteral("ravel-shell"), mixedPath, /*includeSystemFallbacks=*/false);
        check(resMixed == absValidDir + QStringLiteral("/ravel-shell"),
            "Security PATH mode: skips relative PATH entries and resolves absolute PATH entry cleanly");

        QDir::setCurrent(savedCwd);
        uw->resetForTesting();
    }

    // -------------------------------------------------------------------------
    // 7. Outer Nix wrapper layout (RAVEL_LAUNCH_WRAPPER in ravel symlinkJoin)
    // -------------------------------------------------------------------------
    {
        QTemporaryDir wrapRoot;
        check(wrapRoot.isValid(), "Outer wrapper mode: QTemporaryDir valid");

        QString const storePrefix = wrapRoot.filePath(QStringLiteral("store"));
        QString const shellAWrapper = wrapRoot.filePath(QStringLiteral("store/shell-a/bin/ravel-shell"));
        QString const shellAWrapped = wrapRoot.filePath(QStringLiteral("store/shell-a/bin/.ravel-shell-wrapped"));
        QString const shellBWrapper = wrapRoot.filePath(QStringLiteral("store/shell-b/bin/ravel-shell"));
        QString const shellBWrapped = wrapRoot.filePath(QStringLiteral("store/shell-b/bin/.ravel-shell-wrapped"));
        QString const ravelAWrapper = wrapRoot.filePath(QStringLiteral("store/ravel-a/bin/ravel-shell"));
        QString const ravelBWrapper = wrapRoot.filePath(QStringLiteral("store/ravel-b/bin/ravel-shell"));
        QString const outsideWrapper = wrapRoot.filePath(QStringLiteral("outside/ravel-shell"));
        QString const siblingStoreWrapper = wrapRoot.filePath(QStringLiteral("store-evil/bin/ravel-shell"));
        QString const wrongNameInStore = wrapRoot.filePath(QStringLiteral("store/ravel-a/bin/other-tool"));
        QString const nonExecWrapper = wrapRoot.filePath(QStringLiteral("store/ravel-bad/bin/ravel-shell"));
        QString const garbageWrapper = wrapRoot.filePath(QStringLiteral("store/ravel-garbage/bin/ravel-shell"));

        writeFakeBinary(shellAWrapper, elfV1, true);
        writeFakeBinary(shellAWrapped, elfV1, true);
        writeFakeBinary(shellBWrapper, elfV2, true);
        writeFakeBinary(shellBWrapped, elfV2, true);
        writeFakeBinary(ravelAWrapper, elfV1, true);
        writeFakeBinary(ravelBWrapper, elfV2, true);
        writeFakeBinary(outsideWrapper, elfV1, true);
        writeFakeBinary(siblingStoreWrapper, elfV1, true);
        writeFakeBinary(wrongNameInStore, elfV1, true);
        writeFakeBinary(nonExecWrapper, elfV1, false);
        writeFakeBinary(garbageWrapper, QByteArrayLiteral("not-an-elf-or-shebang"), true);

        // (a) validatedLaunchWrapperPath accepts valid in-store ravel-shell and rejects invalid paths
        QString const validatedA = Ravel::UpdateWatcher::validatedLaunchWrapperPath(ravelAWrapper, storePrefix);
        check(validatedA == QFileInfo(ravelAWrapper).canonicalFilePath()
                && Ravel::UpdateWatcher::validatedLaunchWrapperPath(QString(), storePrefix).isEmpty()
                && Ravel::UpdateWatcher::validatedLaunchWrapperPath(outsideWrapper, storePrefix).isEmpty()
                && Ravel::UpdateWatcher::validatedLaunchWrapperPath(siblingStoreWrapper, storePrefix).isEmpty()
                && Ravel::UpdateWatcher::validatedLaunchWrapperPath(wrongNameInStore, storePrefix).isEmpty()
                && Ravel::UpdateWatcher::validatedLaunchWrapperPath(nonExecWrapper, storePrefix).isEmpty()
                && Ravel::UpdateWatcher::validatedLaunchWrapperPath(garbageWrapper, storePrefix).isEmpty()
                && Ravel::UpdateWatcher::validatedLaunchWrapperPath(
                    storePrefix + QStringLiteral("/ravel-a/../../outside/ravel-shell"), storePrefix).isEmpty(),
            "Outer wrapper mode: validatedLaunchWrapperPath accepts store wrapper and rejects invalid/escaped paths");

        QString const genWrapA = wrapRoot.filePath(QStringLiteral("profiles/gen-wrap-a"));
        QString const genWrapB = wrapRoot.filePath(QStringLiteral("profiles/gen-wrap-b"));
        QString const genOldA = wrapRoot.filePath(QStringLiteral("profiles/gen-old-a"));
        QString const genOldB = wrapRoot.filePath(QStringLiteral("profiles/gen-old-b"));
        check(createSymlink(ravelAWrapper, genWrapA + QStringLiteral("/sw/bin/ravel-shell"))
                && createSymlink(ravelBWrapper, genWrapB + QStringLiteral("/sw/bin/ravel-shell"))
                && createSymlink(shellAWrapper, genOldA + QStringLiteral("/sw/bin/ravel-shell"))
                && createSymlink(shellBWrapper, genOldB + QStringLiteral("/sw/bin/ravel-shell")),
            "Outer wrapper mode: profile generations created");

        QString const currentLink = wrapRoot.filePath(QStringLiteral("profiles/current"));
        QString const launchPath = currentLink + QStringLiteral("/sw/bin/ravel-shell");
        QString const fakePath = currentLink + QStringLiteral("/sw/bin");
        check(createSymlink(genWrapA, currentLink), "Outer wrapper mode: current -> gen-wrap-a");

        // (b) Wrapper-to-wrapper: idle on matching generation (including overwritten store argv0 via PATH),
        //     fires on flip to gen-wrap-b
        uw->setSymlinkWatchForTesting(validatedA, shellAWrapped, /*pollIntervalMs=*/35, /*debounceMs=*/20, fakePath, storePrefix);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        check(uw->isWatching()
                && uw->isSymlinkMode()
                && !uw->updateAvailable()
                && uw->launchPath() == launchPath
                && uw->restartExecutablePath() == launchPath,
            "Outer wrapper mode: watches matching outer wrapper generation without false alert");

        check(atomicSwapSymlink(genWrapB, currentLink), "Outer wrapper mode: swap current -> gen-wrap-b");
        check(waitUntil([&]() { return uw->updateAvailable(); }, 800)
                && uw->restartExecutablePath() == launchPath,
            "Outer wrapper mode: wrapper-to-wrapper flip fires updateAvailable=true");

        // (c) Rollback to gen-wrap-a clears updateAvailable back to false
        check(atomicSwapSymlink(genWrapA, currentLink), "Outer wrapper mode: rollback current -> gen-wrap-a");
        check(waitUntil([&]() { return !uw->updateAvailable(); }, 800),
            "Outer wrapper mode: rollback to running wrapper generation clears updateAvailable=false");

        // (d) Wrapper-to-old-layout flip fires and restarts via canonical wrapper; rollback clears
        check(atomicSwapSymlink(genOldB, currentLink), "Outer wrapper mode: swap current -> gen-old-b");
        check(waitUntil([&]() { return uw->updateAvailable(); }, 800)
                && uw->restartToUpdate()
                && uw->lastRestartProgramForTesting() == shellBWrapper,
            "Outer wrapper mode: wrapper-to-old-layout flip fires and restarts via canonical wrapper");
        check(atomicSwapSymlink(genWrapA, currentLink), "Outer wrapper mode: rollback after old-layout flip -> gen-wrap-a");
        check(waitUntil([&]() { return !uw->updateAvailable(); }, 800),
            "Outer wrapper mode: rollback after old-layout flip clears updateAvailable=false");

        // (e) Old-layout running (.ravel-shell-wrapped) -> new wrapper layout fires, rollback clears
        uw->resetForTesting();
        check(createSymlink(genOldA, currentLink), "Outer wrapper mode: current -> gen-old-a");
        uw->setSymlinkWatchForTesting(shellAWrapped, launchPath, 35, 20, QString(), storePrefix);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        check(uw->isWatching() && !uw->updateAvailable(),
            "Outer wrapper mode: old-layout running watches gen-old-a without false alert");
        check(atomicSwapSymlink(genWrapB, currentLink), "Outer wrapper mode: swap old-layout -> gen-wrap-b");
        check(waitUntil([&]() { return uw->updateAvailable(); }, 800)
                && uw->restartExecutablePath() == launchPath,
            "Outer wrapper mode: old-to-wrapper flip fires updateAvailable=true");
        check(atomicSwapSymlink(genOldA, currentLink), "Outer wrapper mode: rollback new wrapper -> gen-old-a");
        check(waitUntil([&]() { return !uw->updateAvailable(); }, 800),
            "Outer wrapper mode: rollback new wrapper to old-layout clears updateAvailable=false");

        // (f) New-layout profile WITHOUT RAVEL_LAUNCH_WRAPPER (runningBinaryPath = shellAWrapped) stays idle
        uw->resetForTesting();
        check(createSymlink(genWrapA, currentLink), "Outer wrapper mode: current -> gen-wrap-a (missing wrapper test)");
        uw->setSymlinkWatchForTesting(shellAWrapped, launchPath, 35, 20, fakePath, storePrefix);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        check(!uw->isWatching() && !uw->updateAvailable() && uw->watchedPath().isEmpty(),
            "Outer wrapper mode: new-layout profile without RAVEL_LAUNCH_WRAPPER stays safely idle");

        uw->resetForTesting();
    }

    // -------------------------------------------------------------------------
    // 8. RAV-73: setPrepareRestartCallback gates restart on beforeunload Stay vs Leave
    // -------------------------------------------------------------------------
    {
        QTemporaryDir prepDir;
        check(prepDir.isValid(), "PrepareRestart: QTemporaryDir valid");
        QString const fakeBin = prepDir.filePath(QStringLiteral("ravel-shell"));
        writeFakeBinary(fakeBin, elfV1, true);
        uw->setWatchedPathForTesting(fakeBin, /*debounceMs=*/20);
        writeFakeBinary(fakeBin, elfV2, true);
        uw->checkForUpdateNowForTesting();

        QStringList order;
        uw->setSaveSessionCallback([&]() { order.append(QStringLiteral("saveSession")); });
        uw->setPreRestartCallback([&]() { order.append(QStringLiteral("preRestart")); });

        std::function<void()> pendingApprove;
        std::function<void()> pendingCancel;
        int prepareCalls = 0;
        uw->setPrepareRestartCallback([&](std::function<void()> onApproved, std::function<void()> onCancelled) {
            ++prepareCalls;
            pendingApprove = std::move(onApproved);
            pendingCancel = std::move(onCancelled);
            return false;
        });

        check(uw->restartToUpdate() && prepareCalls == 1 && order.isEmpty() && !uw->restartRequestedForTesting(),
            "PrepareRestart: defers restart while prepare callback is in flight");
        pendingCancel();
        check(order.isEmpty() && !uw->restartRequestedForTesting(),
            "PrepareRestart: Stay/cancel aborts restart without saving session or launching");

        check(uw->restartToUpdate() && prepareCalls == 2 && order.isEmpty() && !uw->restartRequestedForTesting(),
            "PrepareRestart: second restartToUpdate enters preflight cleanly");
        pendingApprove();
        check(order == QStringList({ QStringLiteral("saveSession"), QStringLiteral("preRestart") })
                && uw->restartRequestedForTesting()
                && uw->lastRestartProgramForTesting() == fakeBin,
            "PrepareRestart: Leave/approve saves session, runs preRestart, and launches updated binary");

        uw->resetForTesting();

        // Failed restart after async approval (target symlink invalidated during wait) emits restartFailed cleanly.
        QTemporaryDir failRoot;
        check(failRoot.isValid(), "PrepareRestart fail: QTemporaryDir valid");
        QString const failStorePrefix = failRoot.filePath(QStringLiteral("store"));
        QString const failBinA = failRoot.filePath(QStringLiteral("store/gen-a/bin/ravel-shell"));
        QString const failBinB = failRoot.filePath(QStringLiteral("store/gen-b/bin/ravel-shell"));
        QString const outsideBad = failRoot.filePath(QStringLiteral("outside/ravel-shell"));
        writeFakeBinary(failBinA, elfV1, true);
        writeFakeBinary(failBinB, elfV2, true);
        writeFakeBinary(outsideBad, elfV2, true);

        QString const failGenA = failRoot.filePath(QStringLiteral("profiles/gen-a"));
        QString const failGenB = failRoot.filePath(QStringLiteral("profiles/gen-b"));
        QString const failGenBad = failRoot.filePath(QStringLiteral("profiles/gen-bad"));
        check(createSymlink(failBinA, failGenA + QStringLiteral("/sw/bin/ravel-shell"))
                && createSymlink(failBinB, failGenB + QStringLiteral("/sw/bin/ravel-shell"))
                && createSymlink(outsideBad, failGenBad + QStringLiteral("/sw/bin/ravel-shell")),
            "PrepareRestart fail: test profile generations created");

        QString const failCurrent = failRoot.filePath(QStringLiteral("profiles/current"));
        QString const failLaunch = failCurrent + QStringLiteral("/sw/bin/ravel-shell");
        check(createSymlink(failGenA, failCurrent), "PrepareRestart fail: current -> gen-a");
        uw->setSymlinkWatchForTesting(failBinA, failLaunch, 35, 20, QString(), failStorePrefix);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        check(atomicSwapSymlink(failGenB, failCurrent)
                && waitUntil([&]() { return uw->updateAvailable(); }, 800),
            "PrepareRestart fail: gen-b flip triggers updateAvailable");

        QStringList failOrder;
        uw->setSaveSessionCallback([&]() { failOrder.append(QStringLiteral("saveSession")); });
        uw->setPreRestartCallback([&]() { failOrder.append(QStringLiteral("preRestart")); });
        std::function<void()> failApprove;
        uw->setPrepareRestartCallback([&](std::function<void()> onApproved, std::function<void()>) {
            failApprove = std::move(onApproved);
            return false;
        });
        int restartFailedCount = 0;
        QString restartFailedMsg;
        QObject::connect(uw, &Ravel::UpdateWatcher::restartFailed, uw, [&](QString const& msg) {
            ++restartFailedCount;
            restartFailedMsg = msg;
        });

        check(uw->restartToUpdate() && failOrder.isEmpty() && !uw->restartRequestedForTesting(),
            "PrepareRestart fail: defers restart while preflight runs");
        check(atomicSwapSymlink(failGenBad, failCurrent), "PrepareRestart fail: target swapped outside store before approve");
        failApprove();
        check(failOrder.isEmpty()
                && !uw->restartRequestedForTesting()
                && restartFailedCount == 1
                && !restartFailedMsg.isEmpty()
                && !uw->updateAvailable(),
            "PrepareRestart fail: aborted launch emits restartFailed without saving/stopping or marking restarted");

        uw->resetForTesting();
    }

    // -------------------------------------------------------------------------
    // 9. RAV-576: SignedOutWorker resolves raveld beside validated RAVEL_LAUNCH_WRAPPER
    //    even after takeForRavel("RAVEL_LAUNCH_WRAPPER") unsets the env var in main().
    // -------------------------------------------------------------------------
    {
        QTemporaryDir pkgRoot;
        check(pkgRoot.isValid(), "RAV-576 worker path: QTemporaryDir valid");
        QString const storePrefix = pkgRoot.filePath(QStringLiteral("store"));
        QString const innerShellDir = pkgRoot.filePath(QStringLiteral("store/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-ravel-shell-0.1.0/bin"));
        QString const innerShellBin = innerShellDir + QStringLiteral("/ravel-shell");
        QString const outerDir = pkgRoot.filePath(QStringLiteral("store/bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb-ravel-0.1.0/bin"));
        QString const outerWrapper = outerDir + QStringLiteral("/ravel-shell");
        QString const outerRaveld = outerDir + QStringLiteral("/raveld");
        QString const archBinDir = pkgRoot.filePath(QStringLiteral("usr/bin"));
        QString const archRaveld = archBinDir + QStringLiteral("/raveld");
        QString const untrustedWrapper = pkgRoot.filePath(QStringLiteral("untrusted/bin/ravel-shell"));
        QString const untrustedRaveld = pkgRoot.filePath(QStringLiteral("untrusted/bin/raveld"));

        writeFakeBinary(innerShellBin, elfV1, true);
        writeFakeBinary(outerWrapper, shellWrapper, true);
        writeFakeBinary(outerRaveld, elfV1, true);
        writeFakeBinary(archRaveld, elfV1, true);
        writeFakeBinary(untrustedWrapper, shellWrapper, true);
        writeFakeBinary(untrustedRaveld, elfV1, true);

        // Exact main.cpp startup sequence: takeForRavel unsets RAVEL_LAUNCH_WRAPPER,
        // validatedLaunchWrapperPath verifies it, setLaunchWrapperPath records it.
        qputenv("RAVEL_LAUNCH_WRAPPER", QFile::encodeName(outerWrapper));
        QString const validated = Ravel::UpdateWatcher::validatedLaunchWrapperPath(
            QString::fromLocal8Bit(Ravel::HostEnvironment::takeForRavel("RAVEL_LAUNCH_WRAPPER")),
            storePrefix);
        Ravel::HostEnvironment::setLaunchWrapperPath(validated);
        QString const resolvedNix = Ravel::HostEnvironment::resolvedSignedOutWorkerPath(innerShellDir);
        QString const expectedOuterRaveld = QFileInfo(outerRaveld).canonicalFilePath();
        check(qEnvironmentVariable("RAVEL_LAUNCH_WRAPPER").isEmpty()
                && !validated.isEmpty()
                && Ravel::HostEnvironment::launchWrapperPath() == QFileInfo(outerWrapper).canonicalFilePath()
                && resolvedNix == expectedOuterRaveld
                && resolvedNix != innerShellDir + QStringLiteral("/raveld"),
            "RAV-576 worker path: finds outer packaged raveld after takeForRavel unsets RAVEL_LAUNCH_WRAPPER");

        // Non-Nix layout (Arch /usr/bin/ravel-shell + /usr/bin/raveld): empty wrapper falls back to appDir/raveld.
        Ravel::HostEnvironment::resetForTesting();
        QString const resolvedArch = Ravel::HostEnvironment::resolvedSignedOutWorkerPath(archBinDir);
        check(Ravel::HostEnvironment::launchWrapperPath().isEmpty()
                && resolvedArch == archRaveld,
            "RAV-576 worker path: falls back to appDir/raveld for non-Nix layouts");

        // Untrusted wrapper outside the Nix store is rejected and never used for worker lookup.
        qputenv("RAVEL_LAUNCH_WRAPPER", QFile::encodeName(untrustedWrapper));
        QString const rejected = Ravel::UpdateWatcher::validatedLaunchWrapperPath(
            QString::fromLocal8Bit(Ravel::HostEnvironment::takeForRavel("RAVEL_LAUNCH_WRAPPER")),
            storePrefix);
        Ravel::HostEnvironment::setLaunchWrapperPath(rejected);
        QString const resolvedAfterReject = Ravel::HostEnvironment::resolvedSignedOutWorkerPath(archBinDir);
        check(rejected.isEmpty()
                && qEnvironmentVariable("RAVEL_LAUNCH_WRAPPER").isEmpty()
                && resolvedAfterReject == archRaveld
                && resolvedAfterReject != untrustedRaveld,
            "RAV-576 worker path: rejects untrusted RAVEL_LAUNCH_WRAPPER outside store prefix");

        Ravel::HostEnvironment::resetForTesting();
    }

    // -------------------------------------------------------------------------
    // RAV-270: a real restart. The new Ravel must look opened the same way as the old one, or 1Password
    // turns it away. Last, because it also asks this program to quit.
    // -------------------------------------------------------------------------
    {
        QTemporaryDir dir;
        QString const newRavel = dir.filePath(QStringLiteral("ravel-shell"));
        QString const logPath = dir.filePath(QStringLiteral("log"));
        check(QFile::copy(QStringLiteral("/proc/self/exe"), newRavel)
                && QFile::setPermissions(newRavel, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner),
            "Real restart: a program to restart into");
        uw->startWatching(newRavel);
        qputenv("RAVEL_TEST_RESTARTED_LOG", QFile::encodeName(logPath));
        check(uw->restartToUpdate(), "Real restart: started");
        QByteArray restarted;
        waitUntil([&]() {
            QFile log(logPath);
            restarted = log.open(QIODevice::ReadOnly) ? log.readAll() : QByteArray();
            return restarted.endsWith('\n');
        }, 10000);
        std::cout << "  this process: " << whoAmI().constData() << ", the restarted one: " << restarted.trimmed().constData() << "\n";
        check(!restarted.isEmpty() && restarted.trimmed() == whoAmI(), "Real restart: same session, terminal and parent as before");
        uw->resetForTesting();
    }

    std::cout << "\nUpdateWatcher tests complete: " << g_passes << " passed, " << g_failures << " failed.\n";
    return g_failures == 0 ? 0 : 1;
}
