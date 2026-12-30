#include "automation/UploadPolicy.h"

#include "config/TomlLite.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <fcntl.h>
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

bool isInsideDirectory(QString const& filePath, QString const& dirPath)
{
    if (dirPath.isEmpty() || dirPath == QStringLiteral("/"))
        return false;
    QString prefix = dirPath;
    while (prefix.endsWith(QLatin1Char('/')))
        prefix.chop(1);
    if (prefix.isEmpty())
        return false;
    return filePath.startsWith(prefix + QLatin1Char('/'));
}

bool isEqualOrInsideDirectory(QString const& path, QString const& dirPath)
{
    if (dirPath.isEmpty() || dirPath == QStringLiteral("/"))
        return false;
    QString prefix = dirPath;
    while (prefix.endsWith(QLatin1Char('/')))
        prefix.chop(1);
    if (prefix.isEmpty())
        return false;
    return path == prefix || path.startsWith(prefix + QLatin1Char('/'));
}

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

// Opens an absolute canonical path component-by-component starting at '/', using O_NOFOLLOW on
// every directory component and on the leaf file (plus O_NONBLOCK so a swapped FIFO never hangs).
// Returns an owned read-only fd (>= 0) with O_NONBLOCK cleared on regular files, or -1 on error.
int openCanonicalNoFollow(QString const& canonicalPath, struct stat* outStat, int* outErrno)
{
    if (outErrno)
        *outErrno = 0;
    if (canonicalPath.isEmpty() || !canonicalPath.startsWith(QLatin1Char('/'))) {
        if (outErrno)
            *outErrno = EINVAL;
        return -1;
    }
    QStringList const segments = canonicalPath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (segments.isEmpty()) {
        if (outErrno)
            *outErrno = EISDIR;
        return -1;
    }

    int dirFd = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirFd < 0) {
        if (outErrno)
            *outErrno = errno;
        return -1;
    }

    for (qsizetype i = 0; i + 1 < segments.size(); ++i) {
        QByteArray const segBytes = QFile::encodeName(segments.at(i));
        int const nextFd = ::openat(dirFd, segBytes.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        int const err = errno;
        ::close(dirFd);
        if (nextFd < 0) {
            if (outErrno)
                *outErrno = err;
            return -1;
        }
        dirFd = nextFd;
    }

    QByteArray const leafBytes = QFile::encodeName(segments.last());
    int const fileFd = ::openat(dirFd, leafBytes.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    int const leafErr = errno;
    ::close(dirFd);
    if (fileFd < 0) {
        if (outErrno)
            *outErrno = leafErr;
        return -1;
    }

    struct stat st {};
    if (::fstat(fileFd, &st) != 0) {
        int const stErr = errno;
        ::close(fileFd);
        if (outErrno)
            *outErrno = stErr;
        return -1;
    }

    if (S_ISREG(st.st_mode)) {
        int const fl = ::fcntl(fileFd, F_GETFL, 0);
        if (fl >= 0 && (fl & O_NONBLOCK))
            (void)::fcntl(fileFd, F_SETFL, fl & ~O_NONBLOCK);
    }

    if (outStat)
        *outStat = st;
    return fileFd;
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
    for (QChar ch : fileName) {
        if (ch.category() == QChar::Other_Control || ch.category() == QChar::Other_Format
            || ch.category() == QChar::Separator_Line || ch.category() == QChar::Separator_Paragraph)
            return true;
    }
    if (lower.isEmpty())
        return true;

    // SSH / GPG / TLS / password-vault / VPN / keystore extensions.
    static QStringList const kBlockedExtensions = {
        QStringLiteral(".tfstate"), QStringLiteral(".bak"),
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

    // Match OpenSSH default key names without blocking ordinary files like id_photo.png or id_card.jpg.
    static QRegularExpression const kSshKeyRe(
        QStringLiteral("^id_(?:rsa|dsa|ecdsa|ed25519)(?:_sk)?(?:-cert\\.pub|\\.pub)?$"));
    if (kSshKeyRe.match(lower).hasMatch())
        return true;

    // Exact or well-known credential/secret filenames.
    static QSet<QString> const kBlockedNames = {
        QStringLiteral("cookies.txt"), QStringLiteral("ladybird.db"), QStringLiteral("config.toml"),
        QStringLiteral("session-cookies.json"), QStringLiteral("agent-sessions.enc"),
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
    if (kBlockedNames.contains(lower) || lower.startsWith(QStringLiteral("env.")))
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

    addRoot(QDir(homeDir).filePath(QStringLiteral("snap")));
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

int UploadPolicy::openVerifiedFileForDelivery(ApprovedUploadFile const& file, QString* outError)
{
    if (outError)
        outError->clear();

    struct stat st {};
    int openErr = 0;
    int const fd = openCanonicalNoFollow(file.resolvedPath, &st, &openErr);
    if (fd < 0) {
        if (outError) {
            if (openErr == ELOOP || openErr == ENOTDIR) {
                *outError = QStringLiteral("Upload cancelled because the file or its folder changed into a link before upload.");
            } else {
                *outError = QStringLiteral("Upload cancelled because the file could no longer be opened safely.");
            }
        }
        return -1;
    }

    if (!S_ISREG(st.st_mode) || st.st_nlink != 1) {
        ::close(fd);
        if (outError)
            *outError = QStringLiteral("Upload cancelled because the target is no longer a regular file.");
        return -1;
    }

    qint64 const sizeNow = static_cast<qint64>(st.st_size);
    if (st.st_mtim.tv_sec != file.modified.tv_sec || st.st_mtim.tv_nsec != file.modified.tv_nsec
        || st.st_dev != file.deviceId || st.st_ino != file.inode || sizeNow != file.sizeBytes || sizeNow < 0 || sizeNow > kMaxUploadFileBytes) {
        ::close(fd);
        if (outError)
            *outError = QStringLiteral("Upload cancelled because the file changed after it was checked.");
        return -1;
    }

    return fd;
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
    QString const realHomeDir = resolveRealPath(homeDir);

    // Resolve each configured allowed folder to its real canonical directory on disk,
    // refusing bare home directory (consistent with rejecting '~'), hidden dirs, system paths,
    // and browser profile dirs.
    QStringList allowedLexicalDirs;
    QStringList allowedRealDirs;
    allowedLexicalDirs.reserve(configuredFolders.size());
    allowedRealDirs.reserve(configuredFolders.size());
    for (QString const& rawFolder : configuredFolders) {
        QString const expandedFolder = QDir::cleanPath(expandTildePath(rawFolder, homeDir));
        if (expandedFolder.isEmpty() || !expandedFolder.startsWith(QLatin1Char('/')) || expandedFolder == QStringLiteral("/"))
            continue;
        if (expandedFolder == homeDir || (!realHomeDir.isEmpty() && expandedFolder == realHomeDir))
            continue;
        if (isSystemPath(expandedFolder) || hasHiddenPathComponent(expandedFolder) || isBrowserProfilePath(expandedFolder, homeDir))
            continue;
        if (!allowedLexicalDirs.contains(expandedFolder))
            allowedLexicalDirs.append(expandedFolder);

        QString const realFolder = resolveRealPath(expandedFolder);
        if (realFolder.isEmpty())
            continue;
        if (realFolder == homeDir || (!realHomeDir.isEmpty() && realFolder == realHomeDir))
            continue;
        struct stat dirSt {};
        if (::stat(QFile::encodeName(realFolder).constData(), &dirSt) != 0 || !S_ISDIR(dirSt.st_mode))
            continue;
        if (isSystemPath(realFolder) || hasHiddenPathComponent(realFolder) || isBrowserProfilePath(realFolder, homeDir))
            continue;
        if (!allowedRealDirs.contains(realFolder))
            allowedRealDirs.append(realFolder);
    }

    QString const folderListSummary = configuredFolders.join(QStringLiteral(", "));
    auto denyOutsideAllowlist = [&]() {
        out.status = QStringLiteral("denied");
        out.reason = QStringLiteral("path_not_allowed");
        out.message = QStringLiteral("Agents may only upload files inside your allowed folders (%1). Change this in Settings > Automation > Folders agents may upload from.")
                          .arg(folderListSummary);
    };

    out.files.reserve(rawPaths.size());
    for (QString const& rawPath : rawPaths) {
        QString const trimmed = rawPath.trimmed();
        if (trimmed.isEmpty() || TomlLite::hasAsciiControlChars(trimmed)) {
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

        // Pre-disk lexical checks: never probe the filesystem for paths outside the allowlist,
        // system paths, browser profiles, hidden paths, or key/credential names (eliminates
        // file-existence oracle outside allowed folders).
        QString const lexical = QDir::cleanPath(expanded);
        if (isSystemPath(lexical)) {
            out.status = QStringLiteral("denied");
            out.reason = QStringLiteral("system_path_blocked");
            out.message = QStringLiteral("System files and folders cannot be uploaded by agents.");
            return out;
        }
        if (isBrowserProfilePath(lexical, homeDir)) {
            out.status = QStringLiteral("denied");
            out.reason = QStringLiteral("browser_profile_blocked");
            out.message = QStringLiteral("Browser profile and saved data files cannot be uploaded by agents.");
            return out;
        }
        if (rawPathHasExplicitHiddenSegment(expanded) || hasHiddenPathComponent(lexical)) {
            out.status = QStringLiteral("denied");
            out.reason = QStringLiteral("hidden_file_blocked");
            out.message = QStringLiteral("Hidden files and folders (names starting with '.') cannot be uploaded by agents.");
            return out;
        }
        if (isKeyOrCredentialFileName(QFileInfo(lexical).fileName())) {
            out.status = QStringLiteral("denied");
            out.reason = QStringLiteral("sensitive_file_blocked");
            out.message = QStringLiteral("Key, certificate, password vault, and credential files cannot be uploaded by agents.");
            return out;
        }
        bool lexicallyInside = false;
        for (QString const& d : allowedLexicalDirs) {
            if (isInsideDirectory(lexical, d)) {
                lexicallyInside = true;
                break;
            }
        }
        if (!lexicallyInside) {
            for (QString const& d : allowedRealDirs) {
                if (isInsideDirectory(lexical, d)) {
                    lexicallyInside = true;
                    break;
                }
            }
        }
        if (!lexicallyInside) {
            denyOutsideAllowlist();
            return out;
        }

        // Now resolve real path to catch symlink escapes inside allowed folders.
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
        if (hasHiddenPathComponent(canonical)) {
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

        bool insideAllowed = false;
        for (QString const& allowedDir : allowedRealDirs) {
            if (isInsideDirectory(canonical, allowedDir)) {
                insideAllowed = true;
                break;
            }
        }
        if (!insideAllowed) {
            denyOutsideAllowlist();
            return out;
        }

        // Open component-by-component with O_NOFOLLOW to inspect the exact inode (dev/ino/size).
        struct stat st {};
        int openErr = 0;
        int const fd = openCanonicalNoFollow(canonical, &st, &openErr);
        if (fd < 0) {
            out.status = QStringLiteral("error");
            out.reason = (openErr == ENOENT || openErr == ENOTDIR) ? QStringLiteral("file_not_found") : QStringLiteral("file_unreadable");
            out.message = (openErr == ENOENT || openErr == ENOTDIR)
                ? QStringLiteral("That file could not be found.")
                : QStringLiteral("That file cannot be read.");
            return out;
        }
        ::close(fd);

        if (!S_ISREG(st.st_mode) || st.st_nlink != 1) {
            out.status = QStringLiteral("denied");
            out.reason = QStringLiteral("not_regular_file");
            out.message = QStringLiteral("Only regular files can be uploaded (folders, pipes, devices, and sockets are not allowed).");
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
        entry.modified = st.st_mtim;
        entry.deviceId = st.st_dev;
        entry.inode = st.st_ino;
        entry.lastModifiedMs = static_cast<qint64>(st.st_mtim.tv_sec) * 1000LL
            + static_cast<qint64>(st.st_mtim.tv_nsec) / 1000000LL;
        out.files.append(std::move(entry));
    }

    out.ok = true;
    out.status = QStringLiteral("ok");
    return out;
}

} // namespace Ravel
