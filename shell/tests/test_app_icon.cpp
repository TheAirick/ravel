#include "config/AppIconOverride.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

namespace {

int g_failures = 0;

void expect(bool cond, QString const& msg)
{
    if (!cond) {
        std::cerr << "FAIL: " << msg.toStdString() << '\n';
        ++g_failures;
        return;
    }
    std::cout << "PASS: " << msg.toStdString() << '\n';
}

QByteArray makeSolidPng(int size, QColor const& color)
{
    QImage img(size, size, QImage::Format_ARGB32);
    img.fill(color);
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return bytes;
}

QByteArray readAllBytes(QString const& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}

Ravel::AppIconPayloads makePayloads(QColor const& color)
{
    Ravel::AppIconPayloads p;
    p.png64 = makeSolidPng(64, color);
    p.png256 = makeSolidPng(256, color);
    return p;
}

void writeFileBytes(QString const& path, QByteArray const& bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(bytes);
}

void testFreshApplyIdempotenceSwitchAnd512Missing()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid"));

    QString const dataHome = tmp.filePath(QStringLiteral("data"));
    QString const stateHome = tmp.filePath(QStringLiteral("state"));
    QString const installedDir = tmp.filePath(QStringLiteral("installed"));
    QDir().mkpath(installedDir);

    QByteArray const vapor512 = makeSolidPng(512, QColor(QStringLiteral("#3B82F6")));
    QByteArray const indigo512 = makeSolidPng(512, QColor(QStringLiteral("#6366F1")));
    writeFileBytes(QDir(installedDir).filePath(QStringLiteral("ravel-vapor.png")), vapor512);
    writeFileBytes(QDir(installedDir).filePath(QStringLiteral("ravel-indigo.png")), indigo512);

    // 1. Fresh apply vapor -> 5 files, manifest, createdDirs recorded
    Ravel::AppIconOverrideRequest req;
    req.variant = QStringLiteral("vapor");
    req.desktopEnabled = true;
    req.writesAllowed = true;
    req.dataHome = dataHome;
    req.stateHome = stateHome;
    req.installedIconsDir = installedDir;
    req.payloads = makePayloads(QColor(QStringLiteral("#3B82F6")));

    auto res1 = Ravel::AppIconOverride::reconcile(req);
    expect(res1.status == QStringLiteral("applied") && res1.didMutate, QStringLiteral("fresh apply vapor returns applied + mutated"));

    QString const hicolor = QDir(dataHome).filePath(QStringLiteral("icons/hicolor"));
    QStringList const allFive = {
        QStringLiteral("64x64/apps/ravel.png"),
        QStringLiteral("128x128/apps/ravel.png"),
        QStringLiteral("256x256/apps/ravel.png"),
        QStringLiteral("512x512/apps/ravel.png"),
        QStringLiteral("scalable/apps/ravel.svg"),
    };
    for (QString const& rel : allFive) {
        QString const full = QDir(hicolor).filePath(rel);
        struct stat st {};
        expect(::lstat(QFile::encodeName(full).constData(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0644,
            QStringLiteral("fresh apply wrote regular 0644 file: %1").arg(rel));
    }

    QString const manifestPath = QDir(stateHome).filePath(QStringLiteral("ravel/app-icon.json"));
    QJsonDocument const mdoc1 = QJsonDocument::fromJson(readAllBytes(manifestPath));
    expect(mdoc1.isObject()
            && mdoc1.object().value(QStringLiteral("variant")).toString() == QStringLiteral("vapor")
            && mdoc1.object().value(QStringLiteral("files")).toObject().size() == 5
            && !mdoc1.object().value(QStringLiteral("createdDirs")).toArray().isEmpty(),
        QStringLiteral("manifest records 5 files and createdDirs"));

    // 2. Second apply, same variant -> 0 writes (inode + mtime unchanged)
    struct stat before64 {};
    QString const path64 = QDir(hicolor).filePath(QStringLiteral("64x64/apps/ravel.png"));
    expect(::lstat(QFile::encodeName(path64).constData(), &before64) == 0, QStringLiteral("lstat 64 before second apply"));

    auto res2 = Ravel::AppIconOverride::reconcile(req);
    struct stat after64 {};
    expect(::lstat(QFile::encodeName(path64).constData(), &after64) == 0, QStringLiteral("lstat 64 after second apply"));
    expect(res2.status == QStringLiteral("applied")
            && !res2.didMutate
            && before64.st_ino == after64.st_ino
            && before64.st_mtim.tv_sec == after64.st_mtim.tv_sec
            && before64.st_mtim.tv_nsec == after64.st_mtim.tv_nsec,
        QStringLiteral("second apply same variant performs 0 writes (inode & mtime unchanged)"));

    // 3. Switch vapor -> indigo -> same paths replaced, sha256 updated
    QString const oldSha64 = mdoc1.object().value(QStringLiteral("files")).toObject().value(QStringLiteral("64x64/apps/ravel.png")).toString();
    req.variant = QStringLiteral("indigo");
    req.payloads = makePayloads(QColor(QStringLiteral("#6366F1")));
    auto res3 = Ravel::AppIconOverride::reconcile(req);
    expect(res3.status == QStringLiteral("applied") && res3.didMutate, QStringLiteral("switch vapor -> indigo succeeds"));
    QJsonDocument const mdoc3 = QJsonDocument::fromJson(readAllBytes(manifestPath));
    QString const newSha64 = mdoc3.object().value(QStringLiteral("files")).toObject().value(QStringLiteral("64x64/apps/ravel.png")).toString();
    expect(mdoc3.object().value(QStringLiteral("variant")).toString() == QStringLiteral("indigo")
            && newSha64 != oldSha64
            && newSha64 == Ravel::AppIconOverride::sha256Hex(readAllBytes(path64)),
        QStringLiteral("switch updates sha256 and file contents"));

    // 4. 512 source missing -> 4 files; previously owned 512 is removed
    QString const emptyInstalledDir = tmp.filePath(QStringLiteral("empty-installed"));
    QDir().mkpath(emptyInstalledDir);
    req.variant = QStringLiteral("slate");
    req.installedIconsDir = emptyInstalledDir;
    req.payloads = makePayloads(QColor(QStringLiteral("#64748B")));
    auto res4 = Ravel::AppIconOverride::reconcile(req);
    expect(res4.status == QStringLiteral("applied") && res4.didMutate, QStringLiteral("512 source missing still applies 4 sizes"));
    expect(!QFileInfo::exists(QDir(hicolor).filePath(QStringLiteral("512x512/apps/ravel.png"))),
        QStringLiteral("previously owned 512x512/apps/ravel.png removed when 512 source missing"));
    QJsonDocument const mdoc4 = QJsonDocument::fromJson(readAllBytes(manifestPath));
    expect(mdoc4.object().value(QStringLiteral("files")).toObject().size() == 4,
        QStringLiteral("manifest records 4 files when 512 missing"));
}

void testForeignFileSymlinkTargetAndRevert()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid for foreign/symlink tests"));

    QString const dataHome = tmp.filePath(QStringLiteral("data"));
    QString const stateHome = tmp.filePath(QStringLiteral("state"));
    QString const installedDir = tmp.filePath(QStringLiteral("installed"));
    QString const hicolor = QDir(dataHome).filePath(QStringLiteral("icons/hicolor"));
    QDir().mkpath(installedDir);
    writeFileBytes(QDir(installedDir).filePath(QStringLiteral("ravel-vapor.png")), makeSolidPng(512, QColor(QStringLiteral("#3B82F6"))));

    // 5. Foreign regular file at 128x128/apps/ravel.png
    QByteArray const foreignBytes("foreign-user-icon-bytes-do-not-overwrite");
    QString const foreignPath = QDir(hicolor).filePath(QStringLiteral("128x128/apps/ravel.png"));
    writeFileBytes(foreignPath, foreignBytes);

    // 6. Symlink at 512x512/apps/ravel.png -> outside.png
    QByteArray const outsideBytes("outside-target-bytes-untouched");
    QString const outsidePath = tmp.filePath(QStringLiteral("outside.png"));
    writeFileBytes(outsidePath, outsideBytes);
    QString const symlinkPath = QDir(hicolor).filePath(QStringLiteral("512x512/apps/ravel.png"));
    QDir().mkpath(QFileInfo(symlinkPath).absolutePath());
    expect(::symlink(QFile::encodeName(outsidePath).constData(), QFile::encodeName(symlinkPath).constData()) == 0,
        QStringLiteral("created target symlink"));

    Ravel::AppIconOverrideRequest req;
    req.variant = QStringLiteral("vapor");
    req.desktopEnabled = true;
    req.writesAllowed = true;
    req.dataHome = dataHome;
    req.stateHome = stateHome;
    req.installedIconsDir = installedDir;
    req.payloads = makePayloads(QColor(QStringLiteral("#3B82F6")));

    auto res = Ravel::AppIconOverride::reconcile(req);
    expect(res.status == QStringLiteral("partial-custom"), QStringLiteral("foreign file + target symlink yields partial-custom"));
    expect(res.statusText().contains(QDir(dataHome).filePath(QStringLiteral("icons"))),
        QStringLiteral("S6: partial-custom statusText uses resolved XDG_DATA_HOME path (got '%1')").arg(res.statusText()));
    expect(readAllBytes(foreignPath) == foreignBytes, QStringLiteral("foreign regular file untouched"));
    struct stat symSt {};
    expect(::lstat(QFile::encodeName(symlinkPath).constData(), &symSt) == 0 && S_ISLNK(symSt.st_mode),
        QStringLiteral("target symlink remains symlink"));
    expect(readAllBytes(outsidePath) == outsideBytes, QStringLiteral("symlink target file untouched"));
    expect(QFileInfo::exists(QDir(hicolor).filePath(QStringLiteral("64x64/apps/ravel.png"))),
        QStringLiteral("non-conflicting 64x64 written"));

    // S3: steady-state partial-custom second reconcile performs 0 writes (manifest inode & mtime unchanged)
    QString const manifestPath = QDir(stateHome).filePath(QStringLiteral("ravel/app-icon.json"));
    struct stat mBefore {};
    expect(::lstat(QFile::encodeName(manifestPath).constData(), &mBefore) == 0, QStringLiteral("S3: lstat manifest before steady partial-custom"));
    auto resSteady = Ravel::AppIconOverride::reconcile(req);
    struct stat mAfter {};
    expect(::lstat(QFile::encodeName(manifestPath).constData(), &mAfter) == 0, QStringLiteral("S3: lstat manifest after steady partial-custom"));
    expect(resSteady.status == QStringLiteral("partial-custom")
            && !resSteady.didMutate
            && mBefore.st_ino == mAfter.st_ino
            && mBefore.st_mtim.tv_sec == mAfter.st_mtim.tv_sec
            && mBefore.st_mtim.tv_nsec == mAfter.st_mtim.tv_nsec,
        QStringLiteral("S3: steady partial-custom startup performs 0 writes (manifest inode & mtime unchanged)"));

    // 9. Revert to carbon -> owned files removed, non-empty dirs kept, manifest gone
    req.variant = QStringLiteral("carbon");
    auto rev = Ravel::AppIconOverride::reconcile(req);
    expect(rev.status == QStringLiteral("default"), QStringLiteral("revert to carbon returns default"));
    expect(!QFileInfo::exists(QDir(hicolor).filePath(QStringLiteral("64x64/apps/ravel.png"))),
        QStringLiteral("owned 64x64 removed on carbon revert"));
    expect(!QFileInfo::exists(QDir(hicolor).filePath(QStringLiteral("64x64"))),
        QStringLiteral("empty created 64x64 dir removed on carbon revert"));
    expect(readAllBytes(foreignPath) == foreignBytes, QStringLiteral("foreign file preserved on carbon revert"));
    expect(::lstat(QFile::encodeName(symlinkPath).constData(), &symSt) == 0 && S_ISLNK(symSt.st_mode),
        QStringLiteral("foreign symlink preserved on carbon revert"));
    expect(!QFileInfo::exists(QDir(stateHome).filePath(QStringLiteral("ravel/app-icon.json"))),
        QStringLiteral("manifest deleted on carbon revert"));
}

void testSymlinkAppsDirAndReadOnlyHicolor()
{
    // 7. apps dir is a symlink -> refused, error, nothing written through it
    {
        QTemporaryDir tmp;
        expect(tmp.isValid(), QStringLiteral("temp dir valid for symlink apps test"));
        QString const dataHome = tmp.filePath(QStringLiteral("data"));
        QString const stateHome = tmp.filePath(QStringLiteral("state"));
        QString const victimDir = tmp.filePath(QStringLiteral("victim"));
        QDir().mkpath(victimDir);
        QString const sizeDir = QDir(dataHome).filePath(QStringLiteral("icons/hicolor/64x64"));
        QDir().mkpath(sizeDir);
        expect(::symlink(QFile::encodeName(victimDir).constData(), QFile::encodeName(QDir(sizeDir).filePath(QStringLiteral("apps"))).constData()) == 0,
            QStringLiteral("created apps symlink"));

        Ravel::AppIconOverrideRequest req;
        req.variant = QStringLiteral("vapor");
        req.desktopEnabled = true;
        req.writesAllowed = true;
        req.dataHome = dataHome;
        req.stateHome = stateHome;
        req.payloads = makePayloads(QColor(QStringLiteral("#3B82F6")));

        auto res = Ravel::AppIconOverride::reconcile(req);
        expect(res.status == QStringLiteral("error"), QStringLiteral("symlink apps dir returns error"));
        expect(QDir(victimDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty(),
            QStringLiteral("nothing written through symlinked apps dir"));
    }

    // 8. read-only hicolor (chmod 0555) -> error, no crash, no temp files left
    {
        QTemporaryDir tmp;
        expect(tmp.isValid(), QStringLiteral("temp dir valid for readonly hicolor test"));
        QString const dataHome = tmp.filePath(QStringLiteral("data"));
        QString const stateHome = tmp.filePath(QStringLiteral("state"));
        QString const hicolor = QDir(dataHome).filePath(QStringLiteral("icons/hicolor"));
        QDir().mkpath(hicolor);
        ::chmod(QFile::encodeName(hicolor).constData(), 0555);

        Ravel::AppIconOverrideRequest req;
        req.variant = QStringLiteral("vapor");
        req.desktopEnabled = true;
        req.writesAllowed = true;
        req.dataHome = dataHome;
        req.stateHome = stateHome;
        req.payloads = makePayloads(QColor(QStringLiteral("#3B82F6")));

        auto res = Ravel::AppIconOverride::reconcile(req);
        // Restore perms so QTemporaryDir cleans up cleanly
        ::chmod(QFile::encodeName(hicolor).constData(), 0755);
        expect(res.status == QStringLiteral("error"), QStringLiteral("read-only hicolor returns error"));
        expect(QDir(hicolor).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty(),
            QStringLiteral("no temp files left in read-only hicolor"));
    }
}

void testManifestDataHomeMismatchAndEnvGates()
{
    // 10. manifest dataHome mismatch -> nothing deleted
    {
        QTemporaryDir tmp;
        expect(tmp.isValid(), QStringLiteral("temp dir valid for dataHome mismatch test"));
        QString const dataHomeA = tmp.filePath(QStringLiteral("dataA"));
        QString const dataHomeB = tmp.filePath(QStringLiteral("dataB"));
        QString const stateHome = tmp.filePath(QStringLiteral("state"));

        Ravel::AppIconOverrideRequest reqA;
        reqA.variant = QStringLiteral("vapor");
        reqA.desktopEnabled = true;
        reqA.writesAllowed = true;
        reqA.dataHome = dataHomeA;
        reqA.stateHome = stateHome;
        reqA.payloads = makePayloads(QColor(QStringLiteral("#3B82F6")));
        auto resA = Ravel::AppIconOverride::reconcile(reqA);
        expect(resA.status == QStringLiteral("applied"), QStringLiteral("applied in dataHomeA"));

        // Reconcile carbon under dataHomeB with same stateHome -> must NOT touch dataHomeA
        Ravel::AppIconOverrideRequest reqB;
        reqB.variant = QStringLiteral("carbon");
        reqB.desktopEnabled = true;
        reqB.writesAllowed = true;
        reqB.dataHome = dataHomeB;
        reqB.stateHome = stateHome;
        auto resB = Ravel::AppIconOverride::reconcile(reqB);
        expect(resB.status == QStringLiteral("default"), QStringLiteral("carbon in dataHomeB returns default"));
        expect(QFileInfo::exists(QDir(dataHomeA).filePath(QStringLiteral("icons/hicolor/64x64/apps/ravel.png"))),
            QStringLiteral("manifest dataHome mismatch does not delete files in dataHomeA"));
    }

    // 11. FLATPAK_ID set -> unavailable-flatpak, nothing written
    {
        QTemporaryDir tmp;
        QByteArray const origFlatpak = qgetenv("FLATPAK_ID");
        qputenv("FLATPAK_ID", "com.ravelbrowser.ravel");
        Ravel::AppIconOverrideRequest req;
        req.variant = QStringLiteral("vapor");
        req.desktopEnabled = true;
        req.writesAllowed = true;
        req.dataHome = tmp.filePath(QStringLiteral("data"));
        req.stateHome = tmp.filePath(QStringLiteral("state"));
        req.payloads = makePayloads(QColor(QStringLiteral("#3B82F6")));
        auto res = Ravel::AppIconOverride::reconcile(req);
        if (origFlatpak.isEmpty())
            qunsetenv("FLATPAK_ID");
        else
            qputenv("FLATPAK_ID", origFlatpak);
        expect(res.status == QStringLiteral("unavailable-flatpak"), QStringLiteral("FLATPAK_ID yields unavailable-flatpak"));
        expect(!QFileInfo::exists(tmp.filePath(QStringLiteral("data/icons"))), QStringLiteral("FLATPAK_ID writes nothing"));
    }

    // 12. RAVEL_TEST_SANDBOX=1 + dataHome outside tmp -> unavailable-sandbox
    {
        QTemporaryDir tmp;
        QByteArray const origSandbox = qgetenv("RAVEL_TEST_SANDBOX");
        qputenv("RAVEL_TEST_SANDBOX", "1");
        Ravel::AppIconOverrideRequest req;
        req.variant = QStringLiteral("vapor");
        req.desktopEnabled = true;
        req.writesAllowed = true;
        req.dataHome = QStringLiteral("/nonexistent-ravel-home-outside-tmp/share");
        req.stateHome = tmp.filePath(QStringLiteral("state"));
        req.payloads = makePayloads(QColor(QStringLiteral("#3B82F6")));
        auto res = Ravel::AppIconOverride::reconcile(req);
        if (origSandbox.isEmpty())
            qunsetenv("RAVEL_TEST_SANDBOX");
        else
            qputenv("RAVEL_TEST_SANDBOX", origSandbox);
        expect(res.status == QStringLiteral("unavailable-sandbox"),
            QStringLiteral("RAVEL_TEST_SANDBOX=1 outside temp dir yields unavailable-sandbox"));
    }

    // 13. relative XDG_DATA_HOME -> ignored -> $HOME/.local/share (HOME pointed at a temp dir)
    {
        QTemporaryDir tmp;
        QByteArray const origHome = qgetenv("HOME");
        QByteArray const origXdgData = qgetenv("XDG_DATA_HOME");
        qputenv("HOME", QFile::encodeName(tmp.path()));
        qputenv("XDG_DATA_HOME", "relative/path/ignored");
        QString const resolved = Ravel::AppIconOverride::resolveXdgDataHome();
        if (origHome.isEmpty())
            qunsetenv("HOME");
        else
            qputenv("HOME", origHome);
        if (origXdgData.isEmpty())
            qunsetenv("XDG_DATA_HOME");
        else
            qputenv("XDG_DATA_HOME", origXdgData);
        expect(resolved == QDir::cleanPath(tmp.filePath(QStringLiteral(".local/share"))),
            QStringLiteral("relative XDG_DATA_HOME ignored in favor of $HOME/.local/share (got '%1')").arg(resolved));
    }
}

void testHardeningProbesB1S1S2()
{
    // Probe P6 (B1): partial write failure (scalable/apps chmod 0555) still tracks written files
    // in manifest so reverting to Carbon after restoring perms cleans up EVERY written file.
    {
        QTemporaryDir tmp;
        expect(tmp.isValid(), QStringLiteral("P6: temp dir valid"));
        QString const dataHome = tmp.filePath(QStringLiteral("data"));
        QString const stateHome = tmp.filePath(QStringLiteral("state"));
        QString const hicolor = QDir(dataHome).filePath(QStringLiteral("icons/hicolor"));
        QString const scalableApps = QDir(hicolor).filePath(QStringLiteral("scalable/apps"));
        QDir().mkpath(scalableApps);
        ::chmod(QFile::encodeName(scalableApps).constData(), 0555);

        Ravel::AppIconOverrideRequest req;
        req.variant = QStringLiteral("vapor");
        req.desktopEnabled = true;
        req.writesAllowed = true;
        req.dataHome = dataHome;
        req.stateHome = stateHome;
        req.payloads = makePayloads(QColor(QStringLiteral("#3B82F6")));

        auto partialErr = Ravel::AppIconOverride::reconcile(req);
        ::chmod(QFile::encodeName(scalableApps).constData(), 0755);
        expect(partialErr.status == QStringLiteral("error"),
            QStringLiteral("P6: chmod 0555 scalable/apps causes partial write error"));
        expect(QFileInfo::exists(QDir(hicolor).filePath(QStringLiteral("64x64/apps/ravel.png"))),
            QStringLiteral("P6: earlier 64x64 icon was written before failure"));
        expect(QFileInfo::exists(QDir(stateHome).filePath(QStringLiteral("ravel/app-icon.json"))),
            QStringLiteral("P6: manifest persisted on partial write failure"));

        req.variant = QStringLiteral("carbon");
        auto rev = Ravel::AppIconOverride::reconcile(req);
        expect(rev.status == QStringLiteral("default"), QStringLiteral("P6: carbon revert succeeds after restoring perms"));
        expect(!QFileInfo::exists(QDir(hicolor).filePath(QStringLiteral("64x64/apps/ravel.png")))
                && !QFileInfo::exists(QDir(hicolor).filePath(QStringLiteral("128x128/apps/ravel.png")))
                && !QFileInfo::exists(QDir(hicolor).filePath(QStringLiteral("256x256/apps/ravel.png")))
                && !QFileInfo::exists(QDir(hicolor).filePath(QStringLiteral("scalable/apps/ravel.svg")))
                && !QFileInfo::exists(QDir(stateHome).filePath(QStringLiteral("ravel/app-icon.json"))),
            QStringLiteral("P6: carbon revert removed every partially written icon and deleted manifest"));
    }

    // Probe P7 (S2): forged manifest with path traversal entries cannot delete outside files/dirs.
    {
        QTemporaryDir tmp;
        expect(tmp.isValid(), QStringLiteral("P7: temp dir valid"));
        QString const dataHome = tmp.filePath(QStringLiteral("data"));
        QString const stateHome = tmp.filePath(QStringLiteral("state"));
        QDir().mkpath(QDir(dataHome).filePath(QStringLiteral("icons/hicolor")));

        QByteArray const victimBytes("precious-user-file-outside-hicolor");
        QString const victimFile = tmp.filePath(QStringLiteral("victim.txt"));
        writeFileBytes(victimFile, victimBytes);
        QString const victimDir = tmp.filePath(QStringLiteral("victim-dir"));
        QDir().mkpath(victimDir);

        QJsonObject filesObj;
        filesObj.insert(QStringLiteral("../../../victim.txt"), Ravel::AppIconOverride::sha256Hex(victimBytes));
        filesObj.insert(QStringLiteral("../escape/apps/ravel.png"), Ravel::AppIconOverride::sha256Hex(victimBytes));
        QJsonArray dirsArr;
        dirsArr.append(QStringLiteral("../victim-dir"));
        dirsArr.append(QStringLiteral("icons/hicolor/../../victim-dir"));
        QJsonObject forged;
        forged.insert(QStringLiteral("version"), 1);
        forged.insert(QStringLiteral("variant"), QStringLiteral("vapor"));
        forged.insert(QStringLiteral("dataHome"), QDir::cleanPath(dataHome));
        forged.insert(QStringLiteral("files"), filesObj);
        forged.insert(QStringLiteral("createdDirs"), dirsArr);
        writeFileBytes(QDir(stateHome).filePath(QStringLiteral("ravel/app-icon.json")),
            QJsonDocument(forged).toJson(QJsonDocument::Indented));

        Ravel::AppIconOverrideRequest req;
        req.variant = QStringLiteral("carbon");
        req.desktopEnabled = true;
        req.writesAllowed = true;
        req.dataHome = dataHome;
        req.stateHome = stateHome;
        auto res = Ravel::AppIconOverride::reconcile(req);
        expect(res.status == QStringLiteral("default"), QStringLiteral("P7: forged manifest revert returns default"));
        expect(readAllBytes(victimFile) == victimBytes, QStringLiteral("P7: traversal file entry rejected and victim untouched"));
        expect(QFileInfo::exists(victimDir) && QFileInfo(victimDir).isDir(),
            QStringLiteral("P7: traversal createdDirs entry rejected and victim-dir untouched"));
    }

    // S1: Each top-level icon link must stay under its own parent, even for user-owned targets.
    {
        QTemporaryDir tmp;
        expect(tmp.isValid(), QStringLiteral("S1: temp dir valid"));
        QString const dataHome = tmp.filePath(QStringLiteral("data"));
        QString const stateHome = tmp.filePath(QStringLiteral("state"));
        QString const stowIcons = tmp.filePath(QStringLiteral("data/stow/icons"));
        QString const stowHicolor = QDir(stowIcons).filePath(QStringLiteral("hicolor-real"));
        QDir().mkpath(dataHome);
        QDir().mkpath(stowIcons);
        QDir().mkpath(stowHicolor);
        expect(::symlink(QFile::encodeName(stowIcons).constData(), QFile::encodeName(QDir(dataHome).filePath(QStringLiteral("icons"))).constData()) == 0,
            QStringLiteral("S1: created user-owned icons symlink"));
        expect(::symlink(QFile::encodeName(stowHicolor).constData(), QFile::encodeName(QDir(stowIcons).filePath(QStringLiteral("hicolor"))).constData()) == 0,
            QStringLiteral("S1: created user-owned hicolor symlink"));

        Ravel::AppIconOverrideRequest req;
        req.variant = QStringLiteral("indigo");
        req.desktopEnabled = true;
        req.writesAllowed = true;
        req.dataHome = dataHome;
        req.stateHome = stateHome;
        req.payloads = makePayloads(QColor(QStringLiteral("#6366F1")));

        auto applied = Ravel::AppIconOverride::reconcile(req);
        expect(applied.status == QStringLiteral("applied"),
            QStringLiteral("S1: user-owned stow symlinks for icons/hicolor succeed (got '%1': '%2')").arg(applied.status, applied.errorReason));
        expect(QFileInfo::exists(QDir(stowHicolor).filePath(QStringLiteral("64x64/apps/ravel.png"))),
            QStringLiteral("S1: icon written inside user-owned symlinked hicolor"));

        req.variant = QStringLiteral("carbon");
        auto reverted = Ravel::AppIconOverride::reconcile(req);
        expect(reverted.status == QStringLiteral("default")
                && !QFileInfo::exists(QDir(stowHicolor).filePath(QStringLiteral("64x64/apps/ravel.png"))),
            QStringLiteral("S1: carbon revert cleans up through user-owned stow symlinks"));

        QString const outside = tmp.filePath(QStringLiteral("data-other"));
        QString const iconsLink = QDir(dataHome).filePath(QStringLiteral("icons"));
        expect(QDir().mkdir(outside) && QFile::remove(iconsLink) && QFile::link(outside, iconsLink),
            QStringLiteral("S1: linked icons to a user-owned sibling of the data folder"));
        req.variant = QStringLiteral("indigo");
        auto const escaped = Ravel::AppIconOverride::reconcile(req);
        expect(escaped.status == QStringLiteral("error") && QDir(outside).isEmpty(),
            QStringLiteral("S1: refused an icon folder outside the data folder without writing there"));

        // Verify /nix/store symlink refusal if /nix/store exists on this machine
        if (QFileInfo::exists(QStringLiteral("/nix/store"))) {
            QString const dataHomeNix = tmp.filePath(QStringLiteral("data-nix"));
            QDir().mkpath(dataHomeNix);
            expect(::symlink("/nix/store", QFile::encodeName(QDir(dataHomeNix).filePath(QStringLiteral("icons"))).constData()) == 0,
                QStringLiteral("S1: created /nix/store symlink"));
            req.variant = QStringLiteral("vapor");
            req.dataHome = dataHomeNix;
            auto blocked = Ravel::AppIconOverride::reconcile(req);
            expect(blocked.status == QStringLiteral("error")
                    && blocked.errorReason == QStringLiteral("Your icon folder is managed elsewhere"),
                QStringLiteral("S1: /nix/store icons symlink refused cleanly"));
        }
    }
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("ravel-app-icon-tests"));

    testFreshApplyIdempotenceSwitchAnd512Missing();
    testForeignFileSymlinkTargetAndRevert();
    testSymlinkAppsDirAndReadOnlyHicolor();
    testManifestDataHomeMismatchAndEnvGates();
    testHardeningProbesB1S1S2();

    if (g_failures > 0) {
        std::cerr << g_failures << " app icon test(s) failed\n";
        return 1;
    }
    std::cout << "All ravel-app-icon-tests passed!\n";
    return 0;
}
