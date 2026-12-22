#include "config/AppIconOverride.h"
#include "config/PrivateFolders.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace Ravel {

namespace {

struct ScopedFd {
    int fd { -1 };
    ScopedFd() = default;
    explicit ScopedFd(int f) : fd(f) {}
    ~ScopedFd() { reset(); }
    ScopedFd(ScopedFd const&) = delete;
    ScopedFd& operator=(ScopedFd const&) = delete;
    ScopedFd(ScopedFd&& other) noexcept : fd(other.fd) { other.fd = -1; }
    ScopedFd& operator=(ScopedFd&& other) noexcept
    {
        if (this != &other) {
            reset();
            fd = other.fd;
            other.fd = -1;
        }
        return *this;
    }
    void reset(int next = -1)
    {
        if (fd >= 0)
            ::close(fd);
        fd = next;
    }
    bool valid() const { return fd >= 0; }
};

bool pathIsUnderDir(QString const& candidatePath, QString const& baseDirPath)
{
    if (candidatePath.isEmpty() || baseDirPath.isEmpty())
        return false;
    QString const cleanCandidate = QDir::cleanPath(candidatePath);
    QString const cleanBase = QDir::cleanPath(baseDirPath);
    if (cleanCandidate == cleanBase)
        return true;
    QString const prefix = cleanBase.endsWith(QLatin1Char('/')) ? cleanBase : (cleanBase + QLatin1Char('/'));
    return cleanCandidate.startsWith(prefix);
}

QString errnoString(int err)
{
    return QString::fromLocal8Bit(std::strerror(err));
}

QString homeDirectoryFromEnv()
{
    QString const envHome = qEnvironmentVariable("HOME").trimmed();
    if (!envHome.isEmpty() && envHome.startsWith(QLatin1Char('/')))
        return QDir::cleanPath(envHome);
    return QDir::cleanPath(QDir::homePath());
}

QString formatIconsDisplayPath(QString const& dataHome)
{
    QString const iconsDir = QDir(dataHome).filePath(QStringLiteral("icons"));
    QString const home = homeDirectoryFromEnv();
    if (!home.isEmpty() && iconsDir.startsWith(home + QLatin1Char('/')))
        return QStringLiteral("~") + iconsDir.mid(home.size());
    return iconsDir;
}

bool isAllowedManifestFileKey(QString const& key)
{
    static QSet<QString> const kAllowedFiles = {
        QStringLiteral("64x64/apps/ravel.png"),
        QStringLiteral("128x128/apps/ravel.png"),
        QStringLiteral("256x256/apps/ravel.png"),
        QStringLiteral("512x512/apps/ravel.png"),
        QStringLiteral("scalable/apps/ravel.svg"),
    };
    return kAllowedFiles.contains(key);
}

bool isAllowedManifestDirKey(QString const& dir)
{
    static QSet<QString> const kAllowedDirs = {
        QStringLiteral("icons"),
        QStringLiteral("icons/hicolor"),
        QStringLiteral("icons/hicolor/64x64"),
        QStringLiteral("icons/hicolor/64x64/apps"),
        QStringLiteral("icons/hicolor/128x128"),
        QStringLiteral("icons/hicolor/128x128/apps"),
        QStringLiteral("icons/hicolor/256x256"),
        QStringLiteral("icons/hicolor/256x256/apps"),
        QStringLiteral("icons/hicolor/512x512"),
        QStringLiteral("icons/hicolor/512x512/apps"),
        QStringLiteral("icons/hicolor/scalable"),
        QStringLiteral("icons/hicolor/scalable/apps"),
    };
    return kAllowedDirs.contains(dir);
}

struct OverrideManifest {
    int version { 1 };
    QString variant;
    QString dataHome;
    QMap<QString, QString> files; // rel under hicolor -> sha256 hex
    QStringList createdDirs;      // rel under dataHome

    bool operator==(OverrideManifest const& other) const = default;
};

QString manifestFilePath(QString const& stateHome)
{
    return QDir(stateHome).filePath(QStringLiteral("ravel/app-icon.json"));
}

OverrideManifest loadManifest(QString const& stateHome, QString const& expectedDataHome)
{
    OverrideManifest out;
    QString const path = manifestFilePath(stateHome);
    QFile file(path);
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return out;
    QByteArray const raw = file.read(1024 * 1024);
    QJsonParseError parseErr;
    QJsonDocument const doc = QJsonDocument::fromJson(raw, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject())
        return out;

    QJsonObject const obj = doc.object();
    if (obj.value(QStringLiteral("version")).toInt() != 1)
        return out;
    QString const recordedDataHome = QDir::cleanPath(obj.value(QStringLiteral("dataHome")).toString());
    if (recordedDataHome != QDir::cleanPath(expectedDataHome))
        return out;

    out.version = 1;
    out.variant = obj.value(QStringLiteral("variant")).toString();
    out.dataHome = recordedDataHome;

    QJsonObject const filesObj = obj.value(QStringLiteral("files")).toObject();
    for (auto it = filesObj.constBegin(); it != filesObj.constEnd(); ++it) {
        if (it.value().isString() && isAllowedManifestFileKey(it.key()))
            out.files.insert(it.key(), it.value().toString());
    }
    QJsonArray const dirsArr = obj.value(QStringLiteral("createdDirs")).toArray();
    for (QJsonValue const& v : dirsArr) {
        if (v.isString()) {
            QString const d = v.toString();
            if (isAllowedManifestDirKey(d) && !out.createdDirs.contains(d))
                out.createdDirs.append(d);
        }
    }
    return out;
}

bool saveManifest(QString const& stateHome, OverrideManifest const& manifest, QString& errOut)
{
    QString const path = manifestFilePath(stateHome);
    if (manifest.files.isEmpty() && manifest.createdDirs.isEmpty()) {
        if (QFile::exists(path))
            QFile::remove(path);
        return true;
    }

    QString const dirPath = QFileInfo(path).absolutePath();
    if (!makePrivateFolder(dirPath)) {
        errOut = QStringLiteral("Failed to create state directory");
        return false;
    }
    ::chmod(QFile::encodeName(dirPath).constData(), 0700);

    QJsonObject filesObj;
    for (auto it = manifest.files.constBegin(); it != manifest.files.constEnd(); ++it)
        filesObj.insert(it.key(), it.value());

    QJsonArray dirsArr;
    for (QString const& d : manifest.createdDirs)
        dirsArr.append(d);

    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("variant"), manifest.variant);
    root.insert(QStringLiteral("dataHome"), manifest.dataHome);
    root.insert(QStringLiteral("files"), filesObj);
    root.insert(QStringLiteral("createdDirs"), dirsArr);

    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        errOut = QStringLiteral("Failed to write icon manifest: %1").arg(out.errorString());
        return false;
    }
    out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    QByteArray const json = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (out.write(json) != json.size() || !out.commit()) {
        errOut = QStringLiteral("Failed to save icon manifest: %1").arg(out.errorString());
        return false;
    }
    ::chmod(QFile::encodeName(path).constData(), 0600);
    return true;
}

// Opens a directory child (`icons` or `hicolor`) with symlink follow allowed ONLY if the
// symlink resolves to a user-owned directory outside /nix/store.
bool openTopIconDir(
    int parentFd,
    QString const& parentPath,
    char const* name,
    QString const& relPath,
    bool allowCreate,
    QStringList& createdDirs,
    ScopedFd& outFd,
    QString& outResolvedPath,
    QString& errOut)
{
    int fd = ::openat(parentFd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        outFd.reset(fd);
        outResolvedPath = parentPath + QLatin1Char('/') + QString::fromLatin1(name);
        return true;
    }

    if (errno == ENOENT) {
        if (!allowCreate)
            return false;
        if (::mkdirat(parentFd, name, 0755) != 0) {
            if (errno != EEXIST) {
                errOut = errnoString(errno);
                return false;
            }
        } else if (!createdDirs.contains(relPath)) {
            createdDirs.append(relPath);
        }
        fd = ::openat(parentFd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) {
            outFd.reset(fd);
            outResolvedPath = parentPath + QLatin1Char('/') + QString::fromLatin1(name);
            return true;
        }
    }

    int const openErr = errno;
    bool isSymlink = (openErr == ELOOP);
    if (!isSymlink && openErr == ENOTDIR) {
        struct stat lst {};
        if (::fstatat(parentFd, name, &lst, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(lst.st_mode))
            isSymlink = true;
    }

    if (isSymlink) {
        QByteArray const candidatePath = QFile::encodeName(parentPath + QLatin1Char('/') + QString::fromLatin1(name));
        char resolvedBuf[PATH_MAX];
        char const* resolved = ::realpath(candidatePath.constData(), resolvedBuf);
        if (!resolved) {
            errOut = QStringLiteral("Your icon folder is managed elsewhere");
            return false;
        }
        QString const resolvedStr = QDir::cleanPath(QFile::decodeName(resolved));
        if (resolvedStr == QStringLiteral("/nix/store")
            || resolvedStr.startsWith(QStringLiteral("/nix/store/"))) {
            errOut = QStringLiteral("Your icon folder is managed elsewhere");
            return false;
        }
        int targetFd = ::open(resolved, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (targetFd < 0) {
            errOut = QStringLiteral("Your icon folder is managed elsewhere");
            return false;
        }
        struct stat st {};
        if (::fstat(targetFd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid()) {
            ::close(targetFd);
            errOut = QStringLiteral("Your icon folder is managed elsewhere");
            return false;
        }
        outFd.reset(targetFd);
        outResolvedPath = resolvedStr;
        return true;
    }

    errOut = errnoString(openErr);
    return false;
}

// Opens a subdirectory under hicolor (`<size>` or `apps`) strictly refusing symlinks.
bool openSubdirNoFollow(
    int parentFd,
    QString const& name,
    QString const& relPath,
    bool allowCreate,
    QStringList& createdDirs,
    ScopedFd& outFd,
    QString& errOut)
{
    QByteArray const nameUtf8 = QFile::encodeName(name);
    int fd = ::openat(parentFd, nameUtf8.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        outFd.reset(fd);
        return true;
    }
    if (errno == ENOENT) {
        if (!allowCreate)
            return false;
        if (::mkdirat(parentFd, nameUtf8.constData(), 0755) != 0) {
            if (errno != EEXIST) {
                errOut = errnoString(errno);
                return false;
            }
        } else if (!createdDirs.contains(relPath)) {
            createdDirs.append(relPath);
        }
        fd = ::openat(parentFd, nameUtf8.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) {
            outFd.reset(fd);
            return true;
        }
    }
    if (errno == ELOOP || errno == ENOTDIR) {
        errOut = QStringLiteral("Refused symlink or non-directory at %1").arg(relPath);
        return false;
    }
    errOut = errnoString(errno);
    return false;
}

bool readRegularFileNoFollow(int dirFd, char const* fileName, QByteArray& outBytes)
{
    int fd = ::openat(dirFd, fileName, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return false;
    ScopedFd guard(fd);
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    // Cap at 8 MiB to avoid unbounded reads on unexpected foreign files.
    if (st.st_size < 0 || st.st_size > 8 * 1024 * 1024)
        return false;

    outBytes.clear();
    outBytes.reserve(static_cast<qsizetype>(st.st_size));
    char buf[16384];
    while (true) {
        ssize_t const n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            break;
        outBytes.append(buf, static_cast<qsizetype>(n));
    }
    return true;
}

bool writeFileAtomicInDir(int dirFd, char const* finalName, QByteArray const& bytes, QString& errOut)
{
    QByteArray tmpName;
    int tmpFd = -1;
    for (int attempt = 0; attempt < 32; ++attempt) {
        quint64 const rnd = QRandomGenerator::global()->generate64();
        tmpName = QByteArray(".ravel-icon-") + QByteArray::number(rnd, 16).rightJustified(12, '0');
        tmpFd = ::openat(dirFd, tmpName.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (tmpFd >= 0)
            break;
        if (errno != EEXIST) {
            errOut = errnoString(errno);
            return false;
        }
    }
    if (tmpFd < 0) {
        errOut = QStringLiteral("Could not create temporary icon file");
        return false;
    }

    auto cleanup = [&]() {
        if (tmpFd >= 0) {
            ::close(tmpFd);
            tmpFd = -1;
        }
        ::unlinkat(dirFd, tmpName.constData(), 0);
    };

    char const* ptr = bytes.constData();
    qsizetype remaining = bytes.size();
    while (remaining > 0) {
        ssize_t const written = ::write(tmpFd, ptr, static_cast<size_t>(remaining));
        if (written < 0) {
            if (errno == EINTR)
                continue;
            errOut = errnoString(errno);
            cleanup();
            return false;
        }
        ptr += written;
        remaining -= written;
    }

    if (::fchmod(tmpFd, 0644) != 0) {
        errOut = errnoString(errno);
        cleanup();
        return false;
    }

    if (::fsync(tmpFd) != 0) {
        errOut = errnoString(errno);
        cleanup();
        return false;
    }

    if (::close(tmpFd) != 0) {
        tmpFd = -1;
        errOut = errnoString(errno);
        cleanup();
        return false;
    }
    tmpFd = -1;

    if (::renameat(dirFd, tmpName.constData(), dirFd, finalName) != 0) {
        errOut = errnoString(errno);
        cleanup();
        return false;
    }

    ::fsync(dirFd);
    return true;
}

bool splitRelTarget(QString const& rel, QString& sizeDir, QString& fileName)
{
    if (!isAllowedManifestFileKey(rel))
        return false;
    QStringList const parts = rel.split(QLatin1Char('/'));
    if (parts.size() != 3 || parts[1] != QStringLiteral("apps"))
        return false;
    sizeDir = parts[0];
    fileName = parts[2];
    return !sizeDir.isEmpty() && !fileName.isEmpty();
}

QByteArray loadInstalled512Bytes(QString const& variant, QString const& installedIconsDir)
{
    QString const fileName = QStringLiteral("ravel-%1.png").arg(variant);
    QString path;
    if (!installedIconsDir.isEmpty()) {
        path = QDir(installedIconsDir).filePath(fileName);
    } else {
        path = QStandardPaths::locate(
            QStandardPaths::GenericDataLocation,
            QStringLiteral("ravel/icons/") + fileName);
        if (path.isEmpty() && QCoreApplication::instance()) {
            QString const sibling = QDir::cleanPath(
                QCoreApplication::applicationDirPath() + QStringLiteral("/../share/ravel/icons/") + fileName);
            if (QFileInfo::exists(sibling))
                path = sibling;
        }
    }
    if (path.isEmpty())
        return {};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.read(4 * 1024 * 1024);
}

bool tryRemoveEmptyCreatedDir(int dataHomeFd, QString const& dataHomePath, QString const& relDir, bool& didRemove)
{
    didRemove = false;
    if (!isAllowedManifestDirKey(relDir))
        return false;
    QStringList const parts = relDir.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.isEmpty())
        return true;

    ScopedFd curFd;
    int curRaw = dataHomeFd;
    QString curPath = dataHomePath;
    QStringList dummyCreated;
    QString dummyErr;

    for (int i = 0; i < parts.size() - 1; ++i) {
        QString const& part = parts[i];
        ScopedFd nextFd;
        if (i == 0 && part == QStringLiteral("icons")) {
            QString resolved;
            if (!openTopIconDir(curRaw, curPath, "icons", QStringLiteral("icons"), false, dummyCreated, nextFd, resolved, dummyErr))
                return false;
            curPath = resolved;
        } else if (i == 1 && part == QStringLiteral("hicolor")) {
            QString resolved;
            if (!openTopIconDir(curRaw, curPath, "hicolor", QStringLiteral("icons/hicolor"), false, dummyCreated, nextFd, resolved, dummyErr))
                return false;
            curPath = resolved;
        } else {
            if (!openSubdirNoFollow(curRaw, part, part, false, dummyCreated, nextFd, dummyErr))
                return false;
            curPath = curPath + QLatin1Char('/') + part;
        }
        curFd = std::move(nextFd);
        curRaw = curFd.fd;
    }

    QByteArray const leaf = QFile::encodeName(parts.last());
    if (::unlinkat(curRaw, leaf.constData(), AT_REMOVEDIR) == 0) {
        didRemove = true;
        return true;
    }
    if (errno == ENOENT)
        return true;
    return false;
}

} // namespace

QString AppIconOverrideResult::statusText() const
{
    if (status == QStringLiteral("applied"))
        return QStringLiteral("Your dock and app launcher will use this icon. Some docks update after a restart.");
    if (status == QStringLiteral("partial-custom")) {
        QString const dirLabel = iconsDisplayDir.isEmpty()
            ? QStringLiteral("~/.local/share/icons")
            : iconsDisplayDir;
        return QStringLiteral("Another ravel icon is installed in %1; Ravel left it alone").arg(dirLabel);
    }
    if (status == QStringLiteral("unavailable-flatpak"))
        return QStringLiteral("In the Flatpak version, the dock always shows the default icon.");
    if (status == QStringLiteral("error"))
        return QStringLiteral("Couldn't update the dock icon: %1").arg(errorReason);
    return {};
}

QString AppIconOverride::resolveXdgDataHome()
{
    QString const raw = qEnvironmentVariable("XDG_DATA_HOME").trimmed();
    if (!raw.isEmpty() && raw.startsWith(QLatin1Char('/')))
        return QDir::cleanPath(raw);
    return QDir::cleanPath(homeDirectoryFromEnv() + QStringLiteral("/.local/share"));
}

QString AppIconOverride::resolveXdgStateHome()
{
    QString const raw = qEnvironmentVariable("XDG_STATE_HOME").trimmed();
    if (!raw.isEmpty() && raw.startsWith(QLatin1Char('/')))
        return QDir::cleanPath(raw);
    return QDir::cleanPath(homeDirectoryFromEnv() + QStringLiteral("/.local/state"));
}

bool AppIconOverride::isFlatpakEnvironment()
{
    return QFileInfo::exists(QStringLiteral("/.flatpak-info"))
        || !qEnvironmentVariable("FLATPAK_ID").trimmed().isEmpty();
}

bool AppIconOverride::isPathUnderTempSandbox(QString const& path)
{
    QString const envTmp = QString::fromLocal8Bit(qgetenv("TMPDIR")).trimmed();
    if (!envTmp.isEmpty() && pathIsUnderDir(path, envTmp))
        return true;
    return pathIsUnderDir(path, QDir::tempPath());
}

QByteArray AppIconOverride::scalePngTo128(QByteArray const& png256)
{
    if (png256.isEmpty())
        return {};
    QImage img;
    if (!img.loadFromData(png256, "PNG"))
        return {};
    QImage const scaled = img.scaled(128, 128, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QByteArray out;
    QBuffer buf(&out);
    if (!buf.open(QIODevice::WriteOnly))
        return {};
    if (!scaled.save(&buf, "PNG"))
        return {};
    return out;
}

QByteArray AppIconOverride::buildSvgWrapper(QByteArray const& png256)
{
    if (png256.isEmpty())
        return {};
    QByteArray const b64 = png256.toBase64();
    QByteArray svg;
    svg.reserve(b64.size() + 256);
    svg.append("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
    svg.append("<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" "
               "width=\"256\" height=\"256\" viewBox=\"0 0 256 256\">\n");
    svg.append("  <image width=\"256\" height=\"256\" xlink:href=\"data:image/png;base64,");
    svg.append(b64);
    svg.append("\"/>\n");
    svg.append("</svg>\n");
    return svg;
}

QString AppIconOverride::sha256Hex(QByteArray const& data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

AppIconOverrideResult AppIconOverride::reconcile(AppIconOverrideRequest const& request)
{
    AppIconOverrideResult result;

    // 1. Gate: Flatpak & sandbox & write permission
    if (isFlatpakEnvironment()) {
        result.status = QStringLiteral("unavailable-flatpak");
        return result;
    }

    QString const dataHome = QDir::cleanPath(request.dataHome.isEmpty() ? resolveXdgDataHome() : request.dataHome);
    QString const stateHome = QDir::cleanPath(request.stateHome.isEmpty() ? resolveXdgStateHome() : request.stateHome);
    result.iconsDisplayDir = formatIconsDisplayPath(dataHome);

    if (qEnvironmentVariable("RAVEL_TEST_SANDBOX") == QStringLiteral("1")) {
        if (!isPathUnderTempSandbox(dataHome) || !isPathUnderTempSandbox(stateHome)) {
            result.status = QStringLiteral("unavailable-sandbox");
            return result;
        }
    }

    if (!request.writesAllowed) {
        result.status = !request.desktopEnabled
            ? QStringLiteral("off")
            : QStringLiteral("default");
        return result;
    }

    bool const wantOverride = request.desktopEnabled
        && !request.variant.isEmpty()
        && request.variant != QStringLiteral("carbon");
    QString const desiredVariant = wantOverride ? request.variant : QString();

    // 2. Load manifest (ignored if dataHome differs)
    OverrideManifest manifest = loadManifest(stateHome, dataHome);

    // Prepare desired target map
    QMap<QString, QByteArray> desiredFiles;
    if (wantOverride) {
        if (request.payloads.png64.isEmpty() || request.payloads.png256.isEmpty()) {
            result.status = QStringLiteral("error");
            result.errorReason = QStringLiteral("Missing icon assets for variant %1").arg(desiredVariant);
            return result;
        }
        QByteArray const png128 = request.payloads.png128.isEmpty()
            ? scalePngTo128(request.payloads.png256)
            : request.payloads.png128;
        QByteArray const svgBytes = buildSvgWrapper(request.payloads.png256);
        if (png128.isEmpty() || svgBytes.isEmpty()) {
            result.status = QStringLiteral("error");
            result.errorReason = QStringLiteral("Failed to encode icon sizes");
            return result;
        }

        desiredFiles.insert(QStringLiteral("64x64/apps/ravel.png"), request.payloads.png64);
        desiredFiles.insert(QStringLiteral("128x128/apps/ravel.png"), png128);
        desiredFiles.insert(QStringLiteral("256x256/apps/ravel.png"), request.payloads.png256);
        desiredFiles.insert(QStringLiteral("scalable/apps/ravel.svg"), svgBytes);

        QByteArray const png512 = !request.payloads.png512.isEmpty()
            ? request.payloads.png512
            : loadInstalled512Bytes(desiredVariant, request.installedIconsDir);
        if (!png512.isEmpty())
            desiredFiles.insert(QStringLiteral("512x512/apps/ravel.png"), png512);
    }

    // 3. Fast idempotence check: nothing to write and nothing previously owned
    if (!wantOverride && manifest.files.isEmpty() && manifest.createdDirs.isEmpty()) {
        result.status = request.desktopEnabled ? QStringLiteral("default") : QStringLiteral("off");
        return result;
    }

    // Open base dataHome / icons / hicolor
    if (wantOverride) {
        if (!makePrivateFolder(dataHome)) {
            result.status = QStringLiteral("error");
            result.errorReason = QStringLiteral("Failed to create data directory");
            return result;
        }
    }

    ScopedFd dataHomeFd(::open(QFile::encodeName(dataHome).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!dataHomeFd.valid()) {
        if (!wantOverride && errno == ENOENT) {
            OverrideManifest empty;
            QString ignoredErr;
            saveManifest(stateHome, empty, ignoredErr);
            result.status = request.desktopEnabled ? QStringLiteral("default") : QStringLiteral("off");
            return result;
        }
        result.status = QStringLiteral("error");
        result.errorReason = errnoString(errno);
        return result;
    }

    QStringList createdDirs = manifest.createdDirs;
    ScopedFd iconsFd;
    ScopedFd hicolorFd;
    QString iconsPath;
    QString hicolorPath;
    QString dirErr;

    if (!openTopIconDir(dataHomeFd.fd, dataHome, "icons", QStringLiteral("icons"), wantOverride, createdDirs, iconsFd, iconsPath, dirErr)) {
        if (!wantOverride && dirErr.isEmpty()) {
            OverrideManifest empty;
            QString ignoredErr;
            saveManifest(stateHome, empty, ignoredErr);
            result.status = request.desktopEnabled ? QStringLiteral("default") : QStringLiteral("off");
            return result;
        }
        result.status = QStringLiteral("error");
        result.errorReason = dirErr.isEmpty() ? QStringLiteral("Cannot access icons directory") : dirErr;
        return result;
    }

    if (!openTopIconDir(iconsFd.fd, iconsPath, "hicolor", QStringLiteral("icons/hicolor"), wantOverride, createdDirs, hicolorFd, hicolorPath, dirErr)) {
        if (!wantOverride && dirErr.isEmpty()) {
            OverrideManifest empty;
            QString ignoredErr;
            saveManifest(stateHome, empty, ignoredErr);
            result.status = request.desktopEnabled ? QStringLiteral("default") : QStringLiteral("off");
            return result;
        }
        result.status = QStringLiteral("error");
        result.errorReason = dirErr.isEmpty() ? QStringLiteral("Cannot access hicolor directory") : dirErr;
        return result;
    }

    // 3b. Idempotence check when desired variant matches manifest
    if (wantOverride && manifest.variant == desiredVariant && manifest.files.size() == desiredFiles.size()) {
        bool allMatch = true;
        for (auto it = desiredFiles.constBegin(); it != desiredFiles.constEnd(); ++it) {
            QString const expectedSha = sha256Hex(it.value());
            if (manifest.files.value(it.key()) != expectedSha) {
                allMatch = false;
                break;
            }
            QString sizeDir;
            QString fileName;
            if (!splitRelTarget(it.key(), sizeDir, fileName)) {
                allMatch = false;
                break;
            }
            ScopedFd sizeFd;
            ScopedFd appsFd;
            QStringList dummy;
            QString err;
            if (!openSubdirNoFollow(hicolorFd.fd, sizeDir, QStringLiteral("icons/hicolor/") + sizeDir, false, dummy, sizeFd, err)
                || !openSubdirNoFollow(sizeFd.fd, QStringLiteral("apps"), QStringLiteral("icons/hicolor/") + sizeDir + QStringLiteral("/apps"), false, dummy, appsFd, err)) {
                allMatch = false;
                break;
            }
            struct stat st {};
            QByteArray const fnUtf8 = QFile::encodeName(fileName);
            if (::fstatat(appsFd.fd, fnUtf8.constData(), &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode)) {
                allMatch = false;
                break;
            }
            QByteArray onDisk;
            if (!readRegularFileNoFollow(appsFd.fd, fnUtf8.constData(), onDisk) || sha256Hex(onDisk) != expectedSha) {
                allMatch = false;
                break;
            }
        }
        if (allMatch) {
            result.status = QStringLiteral("applied");
            result.didMutate = false;
            return result;
        }
    }

    bool didMutate = false;
    bool hadCustomCollision = false;
    QMap<QString, QString> newOwnedFiles;

    auto persistPartialOnError = [&]() {
        if (didMutate && hicolorFd.valid())
            ::futimens(hicolorFd.fd, nullptr);
        QMap<QString, QString> mergedFiles = manifest.files;
        for (auto it = newOwnedFiles.constBegin(); it != newOwnedFiles.constEnd(); ++it)
            mergedFiles.insert(it.key(), it.value());
        if (mergedFiles.isEmpty() && createdDirs.isEmpty())
            return;
        OverrideManifest partial;
        partial.version = 1;
        partial.variant = desiredVariant;
        partial.dataHome = dataHome;
        partial.files = mergedFiles;
        partial.createdDirs = createdDirs;
        QString ignoredErr;
        saveManifest(stateHome, partial, ignoredErr);
    };

    // 4 & 5. Pre-validate & open target subdirs, then write/replace each target file
    if (wantOverride) {
        struct OpenedTarget {
            QString rel;
            QString fileName;
            ScopedFd appsFd;
            QByteArray payload;
        };
        std::vector<OpenedTarget> targets;
        targets.reserve(static_cast<size_t>(desiredFiles.size()));

        for (auto it = desiredFiles.constBegin(); it != desiredFiles.constEnd(); ++it) {
            QString sizeDir;
            QString fileName;
            if (!splitRelTarget(it.key(), sizeDir, fileName))
                continue;
            ScopedFd sizeFd;
            ScopedFd appsFd;
            QString const relSize = QStringLiteral("icons/hicolor/") + sizeDir;
            QString const relApps = relSize + QStringLiteral("/apps");
            if (!openSubdirNoFollow(hicolorFd.fd, sizeDir, relSize, true, createdDirs, sizeFd, dirErr)
                || !openSubdirNoFollow(sizeFd.fd, QStringLiteral("apps"), relApps, true, createdDirs, appsFd, dirErr)) {
                persistPartialOnError();
                result.status = QStringLiteral("error");
                result.errorReason = dirErr;
                return result;
            }
            OpenedTarget t;
            t.rel = it.key();
            t.fileName = fileName;
            t.appsFd = std::move(appsFd);
            t.payload = it.value();
            targets.push_back(std::move(t));
        }

        for (auto const& target : targets) {
            QByteArray const fnUtf8 = QFile::encodeName(target.fileName);
            QString const newSha = sha256Hex(target.payload);
            struct stat st {};
            int const statRc = ::fstatat(target.appsFd.fd, fnUtf8.constData(), &st, AT_SYMLINK_NOFOLLOW);

            if (statRc != 0 && errno != ENOENT) {
                persistPartialOnError();
                result.status = QStringLiteral("error");
                result.errorReason = errnoString(errno);
                return result;
            }

            if (statRc == 0) {
                if (!S_ISREG(st.st_mode)) {
                    // Symlink or non-regular file: never touch
                    hadCustomCollision = true;
                    continue;
                }
                if (!manifest.files.contains(target.rel)) {
                    // Foreign regular file: never clobber
                    hadCustomCollision = true;
                    continue;
                }
                QByteArray existingBytes;
                if (!readRegularFileNoFollow(target.appsFd.fd, fnUtf8.constData(), existingBytes)
                    || sha256Hex(existingBytes) != manifest.files.value(target.rel)) {
                    // File was modified externally: never clobber
                    hadCustomCollision = true;
                    continue;
                }
                if (sha256Hex(existingBytes) == newSha) {
                    newOwnedFiles.insert(target.rel, newSha);
                    continue;
                }
            }

            QString writeErr;
            if (!writeFileAtomicInDir(target.appsFd.fd, fnUtf8.constData(), target.payload, writeErr)) {
                persistPartialOnError();
                result.status = QStringLiteral("error");
                result.errorReason = writeErr;
                return result;
            }
            didMutate = true;
            newOwnedFiles.insert(target.rel, newSha);
        }
    }

    // 6. Remove any previously-owned files no longer in the desired write set
    for (auto it = manifest.files.constBegin(); it != manifest.files.constEnd(); ++it) {
        if (desiredFiles.contains(it.key()))
            continue;
        QString sizeDir;
        QString fileName;
        if (!splitRelTarget(it.key(), sizeDir, fileName))
            continue;
        ScopedFd sizeFd;
        ScopedFd appsFd;
        QStringList dummy;
        QString ignoredErr;
        if (!openSubdirNoFollow(hicolorFd.fd, sizeDir, QStringLiteral("icons/hicolor/") + sizeDir, false, dummy, sizeFd, ignoredErr)
            || !openSubdirNoFollow(sizeFd.fd, QStringLiteral("apps"), QStringLiteral("icons/hicolor/") + sizeDir + QStringLiteral("/apps"), false, dummy, appsFd, ignoredErr)) {
            continue;
        }
        QByteArray const fnUtf8 = QFile::encodeName(fileName);
        struct stat st {};
        if (::fstatat(appsFd.fd, fnUtf8.constData(), &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode))
            continue;
        QByteArray onDisk;
        if (!readRegularFileNoFollow(appsFd.fd, fnUtf8.constData(), onDisk))
            continue;
        if (sha256Hex(onDisk) != it.value())
            continue;
        if (::unlinkat(appsFd.fd, fnUtf8.constData(), 0) == 0)
            didMutate = true;
    }

    // 7. Bump hicolor mtime BEFORE attempting to remove hicolor itself so icon-theme.cache invalidates
    if (didMutate && hicolorFd.valid())
        ::futimens(hicolorFd.fd, nullptr);

    // 6b. Clean up empty directories that Ravel created (deepest-first)
    if (!createdDirs.isEmpty()) {
        QStringList sortedDirs = createdDirs;
        std::sort(sortedDirs.begin(), sortedDirs.end(), [](QString const& a, QString const& b) {
            int const depthA = a.count(QLatin1Char('/'));
            int const depthB = b.count(QLatin1Char('/'));
            if (depthA != depthB)
                return depthA > depthB;
            return a > b;
        });

        QStringList remainingDirs;
        for (QString const& relDir : sortedDirs) {
            bool removed = false;
            // Only try removing dirs that aren't actively needed when wantOverride is true,
            // OR try all when reverting (non-empty dirs stay intact via ENOTEMPTY).
            if (tryRemoveEmptyCreatedDir(dataHomeFd.fd, dataHome, relDir, removed)) {
                if (removed)
                    didMutate = true;
            } else {
                remainingDirs.append(relDir);
            }
        }
        createdDirs = remainingDirs;
    }

    // 8. Persist or delete manifest (skip write on steady-state partial-custom startup when unchanged)
    OverrideManifest nextManifest;
    nextManifest.version = 1;
    nextManifest.variant = desiredVariant;
    nextManifest.dataHome = dataHome;
    nextManifest.files = newOwnedFiles;
    nextManifest.createdDirs = newOwnedFiles.isEmpty() ? QStringList {} : createdDirs;

    bool const manifestExistsOnDisk = QFileInfo::exists(manifestFilePath(stateHome));
    bool const shouldExistOnDisk = !nextManifest.files.isEmpty() || !nextManifest.createdDirs.isEmpty();
    bool const manifestUnchanged = !didMutate
        && (manifestExistsOnDisk == shouldExistOnDisk)
        && (nextManifest == manifest);

    if (!manifestUnchanged) {
        QString manifestErr;
        if (!saveManifest(stateHome, nextManifest, manifestErr)) {
            result.status = QStringLiteral("error");
            result.errorReason = manifestErr;
            return result;
        }
    }

    result.didMutate = didMutate;
    if (!wantOverride) {
        result.status = request.desktopEnabled ? QStringLiteral("default") : QStringLiteral("off");
    } else if (hadCustomCollision) {
        result.status = QStringLiteral("partial-custom");
    } else {
        result.status = QStringLiteral("applied");
    }
    return result;
}

}
