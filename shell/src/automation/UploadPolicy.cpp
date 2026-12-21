#include "automation/UploadPolicy.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

namespace {

QString effectiveHomeDir(QString const& overrideDir)
{
    if (!overrideDir.trimmed().isEmpty())
        return QDir::cleanPath(overrideDir.trimmed());
    QString const envHome = QString::fromLocal8Bit(qgetenv("HOME")).trimmed();
    if (!envHome.isEmpty() && envHome.startsWith(QLatin1Char('/')))
        return QDir::cleanPath(envHome);
    return QDir::cleanPath(QDir::homePath());
}

QString expandTildePath(QString const& raw, QString const& homeDir)
{
    QString const trimmed = raw.trimmed();
    if (trimmed == QStringLiteral("~"))
        return homeDir;
    if (trimmed.startsWith(QStringLiteral("~/")))
        return QDir(homeDir).filePath(trimmed.mid(2));
    return trimmed;
}

QString resolveRealPath(QString const& path, int* outErrno = nullptr)
{
    if (outErrno)
        *outErrno = 0;
    QByteArray const encoded = QFile::encodeName(path);
    if (encoded.isEmpty()) {
        if (outErrno)
            *outErrno = EINVAL;
        return {};
    }
    char* resolved = ::realpath(encoded.constData(), nullptr);
    if (!resolved) {
        if (outErrno)
            *outErrno = errno;
        return {};
    }
    QString const result = QFile::decodeName(resolved);
    std::free(resolved);
    return result;
}

bool hasControlOrNul(QString const& value)
{
    for (QChar const ch : value) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f)
            return true;
    }
    return false;
}

bool isInsideDirectory(QString const& canonicalFile, QString const& canonicalDir)
{
    if (canonicalDir.isEmpty() || canonicalDir == QStringLiteral("/"))
        return false;
    QString prefix = canonicalDir;
    while (prefix.endsWith(QLatin1Char('/')))
        prefix.chop(1);
    if (prefix.isEmpty())
        return false;
    return canonicalFile.startsWith(prefix + QLatin1Char('/'));
}

bool isEqualOrInsideDirectory(QString const& canonicalPath, QString const& canonicalDir)
{
    if (canonicalDir.isEmpty() || canonicalDir == QStringLiteral("/"))
        return false;
    QString prefix = canonicalDir;
    while (prefix.endsWith(QLatin1Char('/')))
        prefix.chop(1);
    if (prefix.isEmpty())
        return false;
    return canonicalPath == prefix || canonicalPath.startsWith(prefix + QLatin1Char('/'));
}

// Checks whether a raw (pre-realpath) path explicitly names a hidden file or directory component
// (e.g. `.secret`, `.env`, `.ssh`), ignoring `.` and `..` so `..` escapes are reported accurately
// against the allowlist / resolved path.
bool rawPathHasExplicitHiddenSegment(QString const& expandedPath)
{
    QStringList const parts = expandedPath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (QString const& part : parts) {
        if (part == QStringLiteral(".") || part == QStringLiteral(".."))
            continue;
        if (part.startsWith(QLatin1Char('.')))
            return true;
    }
    return false;
}

} // namespace

bool UploadPolicy::isSystemPath(QString const& canonicalPath)
{
    if (canonicalPath.isEmpty() || !canonicalPath.startsWith(QLatin1Char('/')))
        return true;
    QStringList const parts = canonicalPath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.isEmpty())
        return true;

    static QSet<QString> const kSystemRoots = {
        QStringLiteral("etc"),
        QStringLiteral("proc"),
        QStringLiteral("sys"),
        QStringLiteral("dev"),
        QStringLiteral("boot"),
        QStringLiteral("root"),
        QStringLiteral("usr"),
        QStringLiteral("bin"),
        QStringLiteral("sbin"),
        QStringLiteral("lib"),
        QStringLiteral("lib64"),
        QStringLiteral("var"),
        QStringLiteral("run"),
        QStringLiteral("snap"),
        QStringLiteral("nix"),
    };
    return kSystemRoots.contains(parts.first());
}

bool UploadPolicy::hasHiddenPathComponent(QString const& path)
{
    QStringList const parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (QString const& part : parts) {
        if (part.startsWith(QLatin1Char('.')))
            return true;
    }
    return false;
}

bool UploadPolicy::isKeyOrCredentialFileName(QString const& fileName)
{
    QString const lower = fileName.trimmed().toLower();
    if (lower.isEmpty())
        return true;

    // SSH / GPG / TLS / password-vault / VPN / keystore extensions.
    static QStringList const kBlockedExtensions = {
        QStringLiteral(".pem"),
        QStringLiteral(".key"),
        QStringLiteral(".p12"),
        QStringLiteral(".pfx"),
        QStringLiteral(".jks"),
        QStringLiteral(".keystore"),
        QStringLiteral(".kdbx"),
        QStringLiteral(".kdb"),
        QStringLiteral(".gpg"),
        QStringLiteral(".pgp"),
        QStringLiteral(".asc"),
        QStringLiteral(".age"),
        QStringLiteral(".ppk"),
        QStringLiteral(".ovpn"),
        QStringLiteral(".pkcs12"),
        QStringLiteral(".pkcs8"),
        QStringLiteral(".der"),
        QStringLiteral(".env"),
        QStringLiteral(".netrc"),
    };
    for (QString const& ext : kBlockedExtensions) {
        if (lower.endsWith(ext))
            return true;
    }

    // SSH key prefixes (id_rsa, id_ed25519, id_ecdsa, id_dsa, id_rsa.pub, etc.)
    if (lower.startsWith(QStringLiteral("id_")))
        return true;

    // Exact or well-known credential/secret filenames.
    static QSet<QString> const kBlockedNames = {
        QStringLiteral("authorized_keys"),
        QStringLiteral("known_hosts"),
        QStringLiteral("credentials"),
        QStringLiteral("credentials.json"),
        QStringLiteral("credentials.toml"),
        QStringLiteral("credentials.yaml"),
        QStringLiteral("credentials.yml"),
        QStringLiteral("secrets.json"),
        QStringLiteral("secrets.toml"),
        QStringLiteral("secrets.yaml"),
        QStringLiteral("secrets.yml"),
        QStringLiteral("token.json"),
        QStringLiteral("auth.json"),
        QStringLiteral("kubeconfig"),
        QStringLiteral("wallet.dat"),
        QStringLiteral("shadow"),
        QStringLiteral("passwd"),
        QStringLiteral("master.key"),
        QStringLiteral("private.key"),
        QStringLiteral("aws_credentials"),
        QStringLiteral("gcloud_credentials"),
        QStringLiteral("netrc"),
        QStringLiteral("env"),
        QStringLiteral("env.local"),
    };
    if (kBlockedNames.contains(lower))
        return true;

    if (lower.startsWith(QStringLiteral("service-account")) && lower.endsWith(QStringLiteral(".json")))
        return true;
    if (lower.startsWith(QStringLiteral("service_account")) && lower.endsWith(QStringLiteral(".json")))
        return true;

    return false;
}

bool UploadPolicy::isBrowserProfilePath(QString const& canonicalPath, QString const& homeDir)
{
    QStringList profileRoots;
    auto addRoot = [&](QString const& rawPath) {
        if (rawPath.trimmed().isEmpty())
            return;
        QString const resolved = resolveRealPath(rawPath);
        if (!resolved.isEmpty())
            profileRoots.append(resolved);
        else
            profileRoots.append(QDir::cleanPath(rawPath));
    };

    QString const xdgConfig = QString::fromLocal8Bit(qgetenv("XDG_CONFIG_HOME")).trimmed();
    QString const xdgData = QString::fromLocal8Bit(qgetenv("XDG_DATA_HOME")).trimmed();
    QString const xdgState = QString::fromLocal8Bit(qgetenv("XDG_STATE_HOME")).trimmed();
    QString const xdgCache = QString::fromLocal8Bit(qgetenv("XDG_CACHE_HOME")).trimmed();

    QString const cfgBase = !xdgConfig.isEmpty() ? xdgConfig : QDir(homeDir).filePath(QStringLiteral(".config"));
    QString const dataBase = !xdgData.isEmpty() ? xdgData : QDir(homeDir).filePath(QStringLiteral(".local/share"));
    QString const stateBase = !xdgState.isEmpty() ? xdgState : QDir(homeDir).filePath(QStringLiteral(".local/state"));
    QString const cacheBase = !xdgCache.isEmpty() ? xdgCache : QDir(homeDir).filePath(QStringLiteral(".cache"));

    addRoot(QDir(cfgBase).filePath(QStringLiteral("ravel")));
    addRoot(QDir(dataBase).filePath(QStringLiteral("ravel")));
    addRoot(QDir(stateBase).filePath(QStringLiteral("ravel")));
    addRoot(QDir(cacheBase).filePath(QStringLiteral("ravel")));
    addRoot(QDir(cfgBase).filePath(QStringLiteral("chromium")));
    addRoot(QDir(cfgBase).filePath(QStringLiteral("google-chrome")));
    addRoot(QDir(cfgBase).filePath(QStringLiteral("BraveSoftware")));
    addRoot(QDir(cfgBase).filePath(QStringLiteral("vivaldi")));
    addRoot(QDir(cfgBase).filePath(QStringLiteral("opera")));
    addRoot(QDir(cfgBase).filePath(QStringLiteral("microsoft-edge")));
    addRoot(QDir(homeDir).filePath(QStringLiteral(".mozilla")));
    addRoot(QDir(homeDir).filePath(QStringLiteral(".librewolf")));
    addRoot(QDir(homeDir).filePath(QStringLiteral(".zen")));
    addRoot(QDir(homeDir).filePath(QStringLiteral(".waterfox")));

    for (QString const& root : profileRoots) {
        if (isEqualOrInsideDirectory(canonicalPath, root))
            return true;
    }

    // Even if someone copied a browser profile DB into an allowed folder, refuse well-known
    // browser cookie/login/key database filenames.
    QString const baseName = QFileInfo(canonicalPath).fileName().toLower();
    static QSet<QString> const kBrowserProfileFiles = {
        QStringLiteral("cookies"),
        QStringLiteral("cookies.sqlite"),
        QStringLiteral("cookies.db"),
        QStringLiteral("login data"),
        QStringLiteral("web data"),
        QStringLiteral("local state"),
        QStringLiteral("logins.json"),
        QStringLiteral("key4.db"),
        QStringLiteral("key3.db"),
        QStringLiteral("cert9.db"),
        QStringLiteral("cert8.db"),
        QStringLiteral("places.sqlite"),
        QStringLiteral("signons.sqlite"),
        QStringLiteral("sessionstore.jsonlz4"),
        QStringLiteral("session.json"),
    };
    if (kBrowserProfileFiles.contains(baseName))
        return true;

    return false;
}

UploadValidationResult UploadPolicy::validateFiles(
    QStringList const& rawPaths,
    QStringList const& configuredFolders,
    QString const& homeDirOverride)
{
    UploadValidationResult out;

    if (rawPaths.isEmpty()) {
        out.status = QStringLiteral("error");
        out.reason = QStringLiteral("invalid_request");
        out.message = QStringLiteral("Choose at least one file to upload.");
        return out;
    }
    if (rawPaths.size() > kMaxUploadFileCount) {
        out.status = QStringLiteral("denied");
        out.reason = QStringLiteral("too_many_files");
        out.message = QStringLiteral("Too many files in one upload (maximum is %1).").arg(kMaxUploadFileCount);
        return out;
    }

    if (configuredFolders.isEmpty()) {
        out.status = QStringLiteral("denied");
        out.reason = QStringLiteral("upload_folders_empty");
        out.message = QStringLiteral("No upload folders are allowed. Add a folder in Settings > Automation > Folders agents may upload from.");
        return out;
    }

    QString const homeDir = effectiveHomeDir(homeDirOverride);

    // Resolve each configured allowed folder to its real canonical directory on disk.
    QStringList allowedRealDirs;
    allowedRealDirs.reserve(configuredFolders.size());
    for (QString const& rawFolder : configuredFolders) {
        QString const expandedFolder = expandTildePath(rawFolder, homeDir);
        if (expandedFolder.isEmpty() || !expandedFolder.startsWith(QLatin1Char('/')))
            continue;
        QString const realFolder = resolveRealPath(expandedFolder);
        if (realFolder.isEmpty())
            continue;
        struct stat dirSt {};
        if (::stat(QFile::encodeName(realFolder).constData(), &dirSt) != 0 || !S_ISDIR(dirSt.st_mode))
            continue;
        if (isSystemPath(realFolder) || hasHiddenPathComponent(realFolder) || isBrowserProfilePath(realFolder, homeDir))
            continue;
        if (!allowedRealDirs.contains(realFolder))
            allowedRealDirs.append(realFolder);
    }

    QStringList const displayFolders = configuredFolders;
    QString const folderListSummary = displayFolders.join(QStringLiteral(", "));

    out.files.reserve(rawPaths.size());
    for (QString const& rawPath : rawPaths) {
        QString const trimmed = rawPath.trimmed();
        if (trimmed.isEmpty() || hasControlOrNul(trimmed)) {
            out.status = QStringLiteral("error");
            out.reason = QStringLiteral("invalid_path");
            out.message = QStringLiteral("File path is empty or contains invalid characters.");
            return out;
        }

        QString const expanded = expandTildePath(trimmed, homeDir);
        if (!expanded.startsWith(QLatin1Char('/'))) {
            out.status = QStringLiteral("error");
            out.reason = QStringLiteral("invalid_path");
            out.message = QStringLiteral("Please provide a full file path (or one starting with ~/ inside an allowed folder).");
            return out;
        }

        int rpErr = 0;
        QString const canonical = resolveRealPath(expanded, &rpErr);
        if (canonical.isEmpty()) {
            out.status = QStringLiteral("error");
            out.reason = (rpErr == ENOENT || rpErr == ENOTDIR) ? QStringLiteral("file_not_found") : QStringLiteral("file_unreadable");
            out.message = (rpErr == ENOENT || rpErr == ENOTDIR)
                ? QStringLiteral("That file could not be found.")
                : QStringLiteral("That file could not be accessed.");
            return out;
        }

        if (isSystemPath(canonical)) {
            out.status = QStringLiteral("denied");
            out.reason = QStringLiteral("system_path_blocked");
            out.message = QStringLiteral("System files and folders cannot be uploaded by agents.");
            return out;
        }

        if (isBrowserProfilePath(canonical, homeDir)) {
            out.status = QStringLiteral("denied");
            out.reason = QStringLiteral("browser_profile_blocked");
            out.message = QStringLiteral("Browser profile and saved data files cannot be uploaded by agents.");
            return out;
        }

        if (rawPathHasExplicitHiddenSegment(expanded) || hasHiddenPathComponent(canonical)) {
            out.status = QStringLiteral("denied");
            out.reason = QStringLiteral("hidden_file_blocked");
            out.message = QStringLiteral("Hidden files and folders (names starting with '.') cannot be uploaded by agents.");
            return out;
        }

        QFileInfo const canonicalInfo(canonical);
        QString const fileName = canonicalInfo.fileName();
        if (isKeyOrCredentialFileName(fileName)) {
            out.status = QStringLiteral("denied");
            out.reason = QStringLiteral("sensitive_file_blocked");
            out.message = QStringLiteral("Key, certificate, password vault, and credential files cannot be uploaded by agents.");
            return out;
        }

        // Enforce allowlist containment on the real resolved path (catches '..' and symlink escapes).
        bool insideAllowed = false;
        for (QString const& allowedDir : allowedRealDirs) {
            if (isInsideDirectory(canonical, allowedDir)) {
                insideAllowed = true;
                break;
            }
        }
        if (!insideAllowed) {
            out.status = QStringLiteral("denied");
            out.reason = QStringLiteral("path_not_allowed");
            out.message = QStringLiteral("Agents may only upload files inside your allowed folders (%1). Change this in Settings > Automation > Folders agents may upload from.")
                              .arg(folderListSummary);
            return out;
        }

        QByteArray const canonicalEncoded = QFile::encodeName(canonical);
        struct stat st {};
        if (::lstat(canonicalEncoded.constData(), &st) != 0) {
            out.status = QStringLiteral("error");
            out.reason = QStringLiteral("file_unreadable");
            out.message = QStringLiteral("Could not inspect the file to upload.");
            return out;
        }
        if (!S_ISREG(st.st_mode)) {
            out.status = QStringLiteral("denied");
            out.reason = QStringLiteral("not_regular_file");
            out.message = QStringLiteral("Only regular files can be uploaded (folders, pipes, devices, and sockets are not allowed).");
            return out;
        }
        if (::access(canonicalEncoded.constData(), R_OK) != 0) {
            out.status = QStringLiteral("error");
            out.reason = QStringLiteral("file_unreadable");
            out.message = QStringLiteral("That file cannot be read.");
            return out;
        }
        qint64 const sizeBytes = static_cast<qint64>(st.st_size);
        if (sizeBytes < 0 || sizeBytes > kMaxUploadFileBytes) {
            out.status = QStringLiteral("denied");
            out.reason = QStringLiteral("file_too_large");
            out.message = QStringLiteral("'%1' is larger than the 100 MB agent upload limit.").arg(fileName);
            return out;
        }

        ApprovedUploadFile entry;
        entry.resolvedPath = canonical;
        entry.fileName = fileName;
        entry.sizeBytes = sizeBytes;
        out.files.append(std::move(entry));
    }

    out.ok = true;
    out.status = QStringLiteral("ok");
    return out;
}

} // namespace Ravel
