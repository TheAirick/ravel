#include "automation/UploadPolicy.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <fcntl.h>
#include <sys/stat.h>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

using Ravel::UploadPolicy;
using Ravel::UploadValidationResult;

namespace {

int g_checks = 0;
int g_failures = 0;

void expect(bool cond, QString const& msg)
{
    ++g_checks;
    if (!cond) {
        std::cerr << "FAIL: " << msg.toStdString() << "\n";
        ++g_failures;
    }
}

bool writeFile(QString const& path, QByteArray const& bytes)
{
    QFileInfo const fi(path);
    if (!QDir().mkpath(fi.absolutePath()))
        return false;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return f.write(bytes) == bytes.size();
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    QTemporaryDir temp;
    expect(temp.isValid(), QStringLiteral("temp dir created"));
    QString const home = temp.filePath(QStringLiteral("home"));
    QString const pictures = home + QStringLiteral("/Pictures");
    QString const downloads = home + QStringLiteral("/Downloads");
    QString const outside = home + QStringLiteral("/Documents");
    QDir().mkpath(pictures + QStringLiteral("/sub"));
    QDir().mkpath(downloads);
    QDir().mkpath(outside);

    QStringList const defaultFolders { QStringLiteral("~/Pictures") };

    // 1. Regular files inside ~/Pictures succeed, Downloads needs explicit permission.
    QString const okPng = pictures + QStringLiteral("/logo.png");
    QString const okSub = pictures + QStringLiteral("/sub/icon.svg");
    QString const okDl = downloads + QStringLiteral("/report.pdf");
    expect(writeFile(okPng, "PNGDATA-123"), QStringLiteral("create okPng"));
    expect(writeFile(okSub, "<svg/>"), QStringLiteral("create okSub"));
    expect(writeFile(okDl, "%PDF-1.4"), QStringLiteral("create okDl"));

    {
        UploadValidationResult const r = UploadPolicy::validateFiles(
            { QStringLiteral("~/Pictures/logo.png"), okSub }, defaultFolders, home);
        expect(r.ok && r.files.size() == 2, QStringLiteral("allowed files pass"));
        expect(r.files.size() == 2 && r.files[0].fileName == QStringLiteral("logo.png") && r.files[0].sizeBytes == 11,
            QStringLiteral("file metadata matches"));
    }

    expect(!UploadPolicy::validateFiles({ okDl }, defaultFolders, home).ok, QStringLiteral("Downloads requires explicit access"));
    expect(UploadPolicy::validateFiles({ okDl }, { QStringLiteral("~/Downloads") }, home).ok, QStringLiteral("explicit Downloads works"));

    // 2. Path outside allowlist refused — AND non-existent outside path returns identical denial (no existence oracle).
    QString const outsideFile = outside + QStringLiteral("/private.txt");
    QString const outsideMissing = outside + QStringLiteral("/does-not-exist-9999.txt");
    expect(writeFile(outsideFile, "nope"), QStringLiteral("create outsideFile"));
    {
        UploadValidationResult const rExists = UploadPolicy::validateFiles({ outsideFile }, defaultFolders, home);
        UploadValidationResult const rMissing = UploadPolicy::validateFiles({ outsideMissing }, defaultFolders, home);
        expect(!rExists.ok && rExists.status == QStringLiteral("denied") && rExists.reason == QStringLiteral("path_not_allowed"),
            QStringLiteral("outside allowlist refused (%1)").arg(rExists.reason));
        expect(!rMissing.ok && rMissing.status == rExists.status && rMissing.reason == rExists.reason && rMissing.message == rExists.message,
            QStringLiteral("outside missing file matches existing denial (no existence oracle: %1 vs %2)").arg(rMissing.reason, rExists.reason));
    }

    // 3. '..' traversal escape refused.
    {
        QString const dotDotPath = pictures + QStringLiteral("/../Documents/private.txt");
        UploadValidationResult const r = UploadPolicy::validateFiles({ dotDotPath }, defaultFolders, home);
        expect(!r.ok && r.status == QStringLiteral("denied") && r.reason == QStringLiteral("path_not_allowed"),
            QStringLiteral("'..' escape refused (%1)").arg(r.reason));
    }

    // 4. Symlink escape refused.
    QString const symlinkEscape = pictures + QStringLiteral("/escaped.png");
    expect(::symlink(QFile::encodeName(outsideFile).constData(), QFile::encodeName(symlinkEscape).constData()) == 0,
        QStringLiteral("create symlinkEscape"));
    {
        UploadValidationResult const r = UploadPolicy::validateFiles({ symlinkEscape }, defaultFolders, home);
        expect(!r.ok && r.status == QStringLiteral("denied") && r.reason == QStringLiteral("path_not_allowed"),
            QStringLiteral("symlink escape refused (%1)").arg(r.reason));
    }

    // 5. Hidden file and file in hidden dir refused, even inside allowed folder.
    QString const hiddenFile = pictures + QStringLiteral("/.secret.png");
    QString const hiddenDirFile = pictures + QStringLiteral("/.hidden/photo.png");
    expect(writeFile(hiddenFile, "hidden"), QStringLiteral("create hiddenFile"));
    expect(writeFile(hiddenDirFile, "hidden-dir"), QStringLiteral("create hiddenDirFile"));
    {
        UploadValidationResult const r1 = UploadPolicy::validateFiles({ hiddenFile }, defaultFolders, home);
        expect(!r1.ok && r1.reason == QStringLiteral("hidden_file_blocked"),
            QStringLiteral("hidden file refused (%1)").arg(r1.reason));
        UploadValidationResult const r2 = UploadPolicy::validateFiles({ hiddenDirFile }, defaultFolders, home);
        expect(!r2.ok && r2.reason == QStringLiteral("hidden_file_blocked"),
            QStringLiteral("file inside hidden dir refused (%1)").arg(r2.reason));
    }

    // 6. Key / credential-looking files refused even inside allowed folder; ordinary id_* media allowed.
    for (QString const& name : {
             QStringLiteral("server.pem"),
             QStringLiteral("tls.key"),
             QStringLiteral("id_rsa"),
             QStringLiteral("id_rsa.pub"),
             QStringLiteral("id_ed25519"),
             QStringLiteral("id_ed25519_sk.pub"),
             QStringLiteral("id_ecdsa"),
             QStringLiteral("id_dsa"),
             QStringLiteral("vault.kdbx"),
             QStringLiteral("backup.gpg"),
             QStringLiteral("credentials.json"),
             QStringLiteral("service-account-prod.json"),
         }) {
        QString const p = pictures + QLatin1Char('/') + name;
        expect(writeFile(p, "secret"), QStringLiteral("create %1").arg(name));
        UploadValidationResult const r = UploadPolicy::validateFiles({ p }, defaultFolders, home);
        expect(!r.ok && r.status == QStringLiteral("denied") && r.reason == QStringLiteral("sensitive_file_blocked"),
            QStringLiteral("key/credential %1 refused (%2)").arg(name, r.reason));
    }
    for (QString const& okName : { QStringLiteral("id_photo.png"), QStringLiteral("id_card.jpg") }) {
        QString const p = pictures + QLatin1Char('/') + okName;
        expect(writeFile(p, "IMG"), QStringLiteral("create %1").arg(okName));
        UploadValidationResult const r = UploadPolicy::validateFiles({ p }, defaultFolders, home);
        expect(r.ok && r.files.size() == 1, QStringLiteral("ordinary %1 allowed (%2)").arg(okName, r.reason));
    }

    // 7. Browser profile file refused even inside allowed folder.
    {
        QString const cookiesCopy = pictures + QStringLiteral("/Cookies");
        QString const loginsCopy = pictures + QStringLiteral("/logins.json");
        expect(writeFile(cookiesCopy, "sqlite"), QStringLiteral("create Cookies copy"));
        expect(writeFile(loginsCopy, "{}"), QStringLiteral("create logins.json copy"));
        UploadValidationResult const r1 = UploadPolicy::validateFiles({ cookiesCopy }, defaultFolders, home);
        expect(!r1.ok && r1.reason == QStringLiteral("browser_profile_blocked"),
            QStringLiteral("browser profile Cookies refused (%1)").arg(r1.reason));
        UploadValidationResult const r2 = UploadPolicy::validateFiles({ loginsCopy }, defaultFolders, home);
        expect(!r2.ok && r2.reason == QStringLiteral("browser_profile_blocked"),
            QStringLiteral("browser profile logins.json refused (%1)").arg(r2.reason));
    }

    // 8. System paths refused (direct and via symlink inside allowed folder).
    {
        UploadValidationResult const r1 = UploadPolicy::validateFiles({ QStringLiteral("/etc/hosts") }, defaultFolders, home);
        expect(!r1.ok && r1.reason == QStringLiteral("system_path_blocked"),
            QStringLiteral("/etc/hosts refused (%1)").arg(r1.reason));
        QString const sysLink = pictures + QStringLiteral("/hosts.txt");
        if (QFileInfo::exists(QStringLiteral("/etc/hosts"))) {
            expect(::symlink("/etc/hosts", QFile::encodeName(sysLink).constData()) == 0, QStringLiteral("create sysLink"));
            UploadValidationResult const r2 = UploadPolicy::validateFiles({ sysLink }, defaultFolders, home);
            expect(!r2.ok && r2.reason == QStringLiteral("system_path_blocked"),
                QStringLiteral("symlink to /etc/hosts refused (%1)").arg(r2.reason));
        }
    }

    // 9. Non-regular files (directory, FIFO) refused.
    {
        UploadValidationResult const rDir = UploadPolicy::validateFiles({ pictures + QStringLiteral("/sub") }, defaultFolders, home);
        expect(!rDir.ok && rDir.reason == QStringLiteral("not_regular_file"),
            QStringLiteral("directory refused (%1)").arg(rDir.reason));

        QString const fifoPath = pictures + QStringLiteral("/pipe.fifo");
        expect(::mkfifo(QFile::encodeName(fifoPath).constData(), 0600) == 0, QStringLiteral("create fifo"));
        UploadValidationResult const rFifo = UploadPolicy::validateFiles({ fifoPath }, defaultFolders, home);
        expect(!rFifo.ok && rFifo.reason == QStringLiteral("not_regular_file"),
            QStringLiteral("FIFO refused (%1)").arg(rFifo.reason));
    }

    // 10. File larger than 100 MiB refused (sparse file).
    {
        QString const hugePath = pictures + QStringLiteral("/huge.bin");
        int const fd = ::open(QFile::encodeName(hugePath).constData(), O_CREAT | O_RDWR | O_TRUNC, 0600);
        expect(fd >= 0, QStringLiteral("create sparse huge file"));
        if (fd >= 0) {
            expect(::ftruncate(fd, UploadPolicy::kMaxUploadFileBytes + 1) == 0, QStringLiteral("ftruncate > 100 MiB"));
            ::close(fd);
            UploadValidationResult const rHuge = UploadPolicy::validateFiles({ hugePath }, defaultFolders, home);
            expect(!rHuge.ok && rHuge.reason == QStringLiteral("file_too_large"),
                QStringLiteral(">100 MiB file refused (%1)").arg(rHuge.reason));
        }
    }

    // 11. Empty upload_folders allowlist refuses everything; bare home dir is also refused (Nit g).
    {
        UploadValidationResult const rEmpty = UploadPolicy::validateFiles({ okPng }, QStringList {}, home);
        expect(!rEmpty.ok && rEmpty.reason == QStringLiteral("upload_folders_empty"),
            QStringLiteral("empty allowlist refuses (%1)").arg(rEmpty.reason));

        QString const homeRootFile = home + QStringLiteral("/top.png");
        expect(writeFile(homeRootFile, "TOP"), QStringLiteral("create homeRootFile"));
        UploadValidationResult const rHome = UploadPolicy::validateFiles({ homeRootFile }, QStringList { home }, home);
        expect(!rHome.ok && rHome.reason == QStringLiteral("path_not_allowed"),
            QStringLiteral("bare home folder entry refused (%1)").arg(rHome.reason));
    }

    // 12. Must-fix 3 (TOCTOU): openVerifiedFileForDelivery succeeds on unchanged file, refuses
    // symlink swap and inode/size replacement.
    {
        QString const swapPath = pictures + QStringLiteral("/toctou-target.png");
        expect(writeFile(swapPath, "ORIG-BYTES-1"), QStringLiteral("create swapPath"));
        UploadValidationResult const val = UploadPolicy::validateFiles({ swapPath }, defaultFolders, home);
        expect(val.ok && val.files.size() == 1, QStringLiteral("validate swapPath"));
        if (val.ok && val.files.size() == 1) {
            QString err;
            int const okFd = UploadPolicy::openVerifiedFileForDelivery(val.files.first(), &err);
            expect(okFd >= 0, QStringLiteral("unchanged file opens verified fd (%1)").arg(err));
            if (okFd >= 0) {
                char buf[32] = {};
                ssize_t const n = ::read(okFd, buf, sizeof(buf) - 1);
                ::close(okFd);
                expect(n == 12 && QByteArray(buf, n) == "ORIG-BYTES-1", QStringLiteral("verified fd reads exact bytes"));
            }

            // Replace with symlink to outside file -> MUST be refused!
            QFile::remove(swapPath);
            expect(::symlink(QFile::encodeName(outsideFile).constData(), QFile::encodeName(swapPath).constData()) == 0,
                QStringLiteral("swap in symlink"));
            int const symFd = UploadPolicy::openVerifiedFileForDelivery(val.files.first(), &err);
            expect(symFd < 0 && !err.isEmpty(), QStringLiteral("symlink swap refused at delivery (%1)").arg(err));
            if (symFd >= 0)
                ::close(symFd);

            // Replace with a brand-new regular file (create before rename so tmpfs assigns a new inode) -> MUST be refused!
            QFile::remove(swapPath);
            QString const keepOld = pictures + QStringLiteral("/keep-inode-holder.tmp");
            expect(writeFile(keepOld, "HOLDER"), QStringLiteral("allocate distinct inode"));
            QString const replacement = pictures + QStringLiteral("/toctou-replacement.png");
            expect(writeFile(replacement, "ORIG-BYTES-1"), QStringLiteral("create replacement with distinct inode"));
            expect(::rename(QFile::encodeName(replacement).constData(), QFile::encodeName(swapPath).constData()) == 0,
                QStringLiteral("rename replacement over swapPath"));
            int const repFd = UploadPolicy::openVerifiedFileForDelivery(val.files.first(), &err);
            expect(repFd < 0 && !err.isEmpty(), QStringLiteral("replaced inode refused at delivery (%1)").arg(err));
            if (repFd >= 0)
                ::close(repFd);
            QFile::remove(keepOld);
        }
    }

    for (QString const& name : QStringList { QStringLiteral("cookies.txt"), QStringLiteral("Ladybird.db"),
             QStringLiteral("session-cookies.json"), QStringLiteral("agent-sessions.enc"), QStringLiteral("config.toml"),
             QStringLiteral("prod.tfstate"), QStringLiteral("copy.bak"), QStringLiteral("photo\u202epng"), QStringLiteral("bad\u009d.png") }) {
        QString const path = pictures + QLatin1Char('/') + name;
        expect(writeFile(path, "x") && !UploadPolicy::validateFiles({ path }, defaultFolders, home).ok,
            QStringLiteral("refuse sensitive or misleading filename"));
    }
    QString const changed = pictures + QStringLiteral("/changed.png");
    expect(writeFile(changed, "123"), QStringLiteral("write delivery fixture"));
    auto approved = UploadPolicy::validateFiles({ changed }, defaultFolders, home);
    if (approved.ok) {
        expect(::link(QFile::encodeName(changed).constData(), QFile::encodeName(changed + QStringLiteral(".link")).constData()) == 0
                && !UploadPolicy::validateFiles({ changed }, defaultFolders, home).ok
                && UploadPolicy::openVerifiedFileForDelivery(approved.files.first()) < 0,
            QStringLiteral("reject hard links at approval and delivery"));
        QFile::remove(changed + QStringLiteral(".link"));
        auto stamp = approved.files.first().modified;
        ++stamp.tv_sec;
        timespec times[] { stamp, stamp };
        expect(::utimensat(AT_FDCWD, QFile::encodeName(changed).constData(), times, 0) == 0
                && UploadPolicy::openVerifiedFileForDelivery(approved.files.first()) < 0,
            QStringLiteral("reject same size but different timestamp"));
    } else {
        expect(false, QStringLiteral("delivery fixture accepted"));
    }

    if (g_failures > 0) {
        std::cerr << "ravel-upload-policy-tests: " << g_failures << " of " << g_checks << " checks failed\n";
        return 1;
    }
    std::cout << "ravel-upload-policy-tests: all " << g_checks << " checks passed\n";
    return 0;
}
