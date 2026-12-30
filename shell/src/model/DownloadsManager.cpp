#include "model/DownloadsManager.h"
#include "config/PrivateFolders.h"
#include "model/UrlDisplayParts.h"
#include "config/HostEnvironment.h"

#include "engine/RavelWebApplication.h"
#include "engine/StringUtils.h"

#include <LibWebView/Application.h>
#include <LibWebView/FileDownloader.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QPointer>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

namespace {

QString mapNativeStatus(WebView::FileDownloader::DownloadStatus status)
{
    switch (status) {
    case WebView::FileDownloader::DownloadStatus::InProgress:
    case WebView::FileDownloader::DownloadStatus::Paused:
        return QStringLiteral("downloading");
    case WebView::FileDownloader::DownloadStatus::Completed:
        return QStringLiteral("completed");
    case WebView::FileDownloader::DownloadStatus::Canceled:
        return QStringLiteral("cancelled");
    case WebView::FileDownloader::DownloadStatus::Failed:
        return QStringLiteral("failed");
    }
    return QStringLiteral("downloading");
}

QString truncateUtf8Safe(QString const& text, qsizetype maxUtf8Bytes)
{
    if (maxUtf8Bytes <= 0)
        return {};
    if (QFile::encodeName(text).size() <= maxUtf8Bytes)
        return text;

    QString out;
    out.reserve(text.size());
    qsizetype usedBytes = 0;
    for (qsizetype i = 0; i < text.size();) {
        qsizetype step = 1;
        if (text.at(i).isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate())
            step = 2;
        QString const chunk = text.mid(i, step);
        qsizetype const chunkBytes = QFile::encodeName(chunk).size();
        if (usedBytes + chunkBytes > maxUtf8Bytes)
            break;
        out.append(chunk);
        usedBytes += chunkBytes;
        i += step;
    }
    return out;
}

class RavelFileDownloaderObserver final : public WebView::FileDownloaderObserver {
public:
    explicit RavelFileDownloaderObserver(DownloadsManager* manager)
        : m_manager(manager)
    {
    }

    void download_added(WebView::FileDownloader::Download const& download) override
    {
        forward(download);
    }

    void download_updated(WebView::FileDownloader::Download const& download) override
    {
        forward(download);
    }

    void download_removed(u64 id, WebView::IsPrivate) override
    {
        if (!m_manager)
            return;
        // Gone from the engine's list, but still downloading: detached_downloads_changed() follows it.
        if (auto download = WebView::Application::the().file_downloader().download(id); download.has_value() && download->is_detached)
            return;
        m_manager->removeNativeDownload(static_cast<quint64>(id));
    }

    void detached_downloads_changed(bool still_downloading) override
    {
        if (m_manager)
            m_manager->syncDetachedDownloads(still_downloading);
    }

    void forward(WebView::FileDownloader::Download const& download) const
    {
        if (!m_manager)
            return;
        QString const urlStr = qstring_from_ak_string(download.url.serialize());
        auto const destBytes = download.destination.string();
        QString const destPath = QString::fromUtf8(destBytes.characters(), static_cast<qsizetype>(destBytes.length()));
        qint64 const received = static_cast<qint64>(download.downloaded_size);
        qint64 const total = download.total_size.has_value() ? static_cast<qint64>(*download.total_size) : -1;
        QString const state = mapNativeStatus(download.status);
        double progress = download.progress().value_or(state == QStringLiteral("completed") ? 1.0 : 0.0);
        if (!std::isfinite(progress))
            progress = 0.0;
        progress = std::clamp(progress, 0.0, 1.0);
        QString const err = download.error.has_value() ? qstring_from_ak_string(*download.error) : QString();
        qint64 startedAt = static_cast<qint64>(download.created_time.milliseconds_since_epoch());
        if (startedAt <= 0)
            startedAt = QDateTime::currentMSecsSinceEpoch();
        m_manager->syncFromNativeDownload(
            static_cast<quint64>(download.id),
            urlStr,
            destPath,
            received,
            total,
            progress,
            state,
            err,
            startedAt, download.is_private == WebView::IsPrivate::Yes, download.private_session_id.value_or(0));
    }

private:
    QPointer<DownloadsManager> m_manager;
};

QString canonicalizeWithMissingLeaf(QString const& rawPath)
{
    QString const cleaned = QDir::cleanPath(QFileInfo(rawPath).absoluteFilePath());
    QFileInfo const info(cleaned);
    if (info.exists())
        return info.canonicalFilePath();

    QStringList missingParts;
    QString probe = cleaned;
    while (!probe.isEmpty()) {
        QFileInfo const fi(probe);
        if (fi.exists()) {
            QString base = fi.canonicalFilePath();
            for (int i = static_cast<int>(missingParts.size()) - 1; i >= 0; --i)
                base = QDir(base).filePath(missingParts.at(i));
            return QDir::cleanPath(base);
        }
        QString const name = fi.fileName();
        QString const parent = fi.path();
        if (parent == probe || name.isEmpty())
            break;
        missingParts.append(name);
        probe = parent;
    }
    return cleaned;
}

}

QVariantMap DownloadItem::toVariantMap() const
{
    return {
        { QStringLiteral("id"), id },
        { QStringLiteral("isPrivate"), isPrivate },
        { QStringLiteral("privateSessionId"), QString::number(privateSessionId) },
        { QStringLiteral("filename"), filename },
        { QStringLiteral("url"), url },
        { QStringLiteral("destinationPath"), destinationPath },
        { QStringLiteral("receivedBytes"), receivedBytes },
        { QStringLiteral("totalBytes"), totalBytes },
        { QStringLiteral("progress"), progress },
        { QStringLiteral("state"), state },
        { QStringLiteral("error"), error },
        { QStringLiteral("startedAtMs"), startedAtMs },
        { QStringLiteral("untouched"), untouched },
        { QStringLiteral("isDangerous"), isDangerous },
    };
}

DownloadsManager::DownloadsManager(bool standaloneForTesting, QObject* parent)
    : QObject(parent)
{
    Q_UNUSED(standaloneForTesting);
    m_progressEmitTimer.setSingleShot(true);
    m_progressEmitTimer.setInterval(kProgressCoalesceIntervalMs);
    connect(&m_progressEmitTimer, &QTimer::timeout, this, [this]() {
        if (!m_progressEmitPending)
            return;
        m_progressEmitPending = false;
        emit downloadsChanged();
    });
    m_detachedTimer.setInterval(kDetachedProgressIntervalMs);
    connect(&m_detachedTimer, &QTimer::timeout, this, [this]() { syncDetachedDownloads(true); });
    connect(this, &DownloadsManager::downloadsChanged, this, &DownloadsManager::updateRavelKeeper);
}

void DownloadsManager::setFinishBeforeRavelEnds(bool finish)
{
    if (m_finishBeforeRavelEnds == finish)
        return;
    m_finishBeforeRavelEnds = finish;
    updateRavelKeeper();
    emit finishBeforeRavelEndsChanged();
}

void DownloadsManager::updateRavelKeeper()
{
    bool const keep = m_finishBeforeRavelEnds && activeCount() > 0;
    if (keep && !m_ravelKeeper)
        m_ravelKeeper.emplace();
    else if (!keep)
        m_ravelKeeper.reset();
}

DownloadsManager::~DownloadsManager()
{
    m_progressEmitTimer.stop();
    m_detachedTimer.stop();
    detachFromWebApplication();
}

DownloadsManager* DownloadsManager::instance()
{
    static DownloadsManager* s_instance = new DownloadsManager(/*standaloneForTesting=*/false);
    return s_instance;
}

DownloadsManager* DownloadsManager::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

void DownloadsManager::emitDownloadsChangedImmediate()
{
    // Items are newest first. Retry on completion too, since a burst of
    // simultaneous transfers can temporarily exceed the history limit.
    constexpr qsizetype kMaxDownloadItems = 200;
    for (qsizetype i = m_items.size(); m_items.size() > kMaxDownloadItems && i > 0;) {
        auto const& state = m_items.at(--i).state;
        if (state == QStringLiteral("completed") || state == QStringLiteral("failed")
            || state == QStringLiteral("cancelled"))
            m_items.removeAt(i);
    }
    m_progressEmitTimer.stop();
    m_progressEmitPending = false;
    emit downloadsChanged();
}

void DownloadsManager::scheduleCoalescedProgressEmit()
{
    m_progressEmitPending = true;
    if (!m_progressEmitTimer.isActive())
        m_progressEmitTimer.start();
}

QVariantList DownloadsManager::items() const
{
    QVariantList out;
    out.reserve(m_items.size());
    for (DownloadItem const& item : m_items)
        out.append(item.toVariantMap());
    return out;
}

int DownloadsManager::activeCount() const
{
    int count = 0;
    for (DownloadItem const& item : m_items) {
        if (item.state == QStringLiteral("downloading"))
            ++count;
    }
    return count;
}

bool DownloadsManager::hasUntouched() const
{
    for (DownloadItem const& item : m_items) {
        if (item.untouched)
            return true;
    }
    return false;
}

QString DownloadsManager::downloadsDirectory() const
{
    if (!m_downloadsDirOverride.isEmpty())
        return QDir::cleanPath(m_downloadsDirOverride);

#if RAVEL_BUILD_TESTS
    QString const envDir = qEnvironmentVariable("RAVEL_DOWNLOADS_DIR").trimmed();
    if (!envDir.isEmpty())
        return QDir::cleanPath(envDir);

    if (qEnvironmentVariable("RAVEL_TEST_SANDBOX") == QStringLiteral("1")) {
        QString const stateHome = qEnvironmentVariable("XDG_STATE_HOME").trimmed();
        if (!stateHome.isEmpty())
            return QDir(stateHome).filePath(QStringLiteral("ravel-downloads"));
        return QDir(QDir::tempPath()).filePath(QStringLiteral("ravel-sandbox-downloads"));
    }

#endif
    QString dir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation).trimmed();
    if (dir.isEmpty())
        dir = QDir::homePath() + QStringLiteral("/Downloads");
    return QDir::cleanPath(dir);
}

QString DownloadsManager::sanitizeFilename(QString const& rawName)
{
    return sanitize_download_filename(rawName, kMaxSanitizedFilenameUtf8Bytes);
}

bool DownloadsManager::isDangerousFilename(QString const& filenameOrPath)
{
    QString const trimmed = filenameOrPath.trimmed();
    if (trimmed.isEmpty())
        return false;

    QFileInfo const info(trimmed);
    QString name = info.fileName().trimmed();
    while (name.endsWith(QLatin1Char('.')) || name.endsWith(QLatin1Char(' ')))
        name.chop(1);
    QString const lowerName = name.toLower();
    qsizetype const dot = lowerName.lastIndexOf(QLatin1Char('.'));
    if (dot > 0 && dot + 1 < lowerName.size()) {
        QString const ext = lowerName.mid(dot);
        static QSet<QString> const kDangerousExtensions = {
            QStringLiteral(".desktop"),
            QStringLiteral(".sh"),
            QStringLiteral(".bash"),
            QStringLiteral(".zsh"),
            QStringLiteral(".fish"),
            QStringLiteral(".csh"),
            QStringLiteral(".ksh"),
            QStringLiteral(".py"),
            QStringLiteral(".pyw"),
            QStringLiteral(".pl"),
            QStringLiteral(".rb"),
            QStringLiteral(".js"),
            QStringLiteral(".mjs"),
            QStringLiteral(".cjs"),
            QStringLiteral(".appimage"),
            QStringLiteral(".jar"),
            QStringLiteral(".jnlp"),
            QStringLiteral(".exe"),
            QStringLiteral(".msi"),
            QStringLiteral(".bat"),
            QStringLiteral(".cmd"),
            QStringLiteral(".com"),
            QStringLiteral(".scr"),
            QStringLiteral(".vbs"),
            QStringLiteral(".vbe"),
            QStringLiteral(".wsf"),
            QStringLiteral(".ps1"),
            QStringLiteral(".flatpakref"),
            QStringLiteral(".flatpakrepo"),
            QStringLiteral(".deb"),
            QStringLiteral(".rpm"),
            QStringLiteral(".run"),
            QStringLiteral(".bin"),
            QStringLiteral(".elf"),
            QStringLiteral(".so"),
            QStringLiteral(".html"),
            QStringLiteral(".htm"),
            QStringLiteral(".xhtml"),
            QStringLiteral(".svg"),
            QStringLiteral(".mhtml"),
            QStringLiteral(".mht"),
            QStringLiteral(".hta"),
            QStringLiteral(".url"),
            QStringLiteral(".webloc"),
        };
        if (kDangerousExtensions.contains(ext))
            return true;
    }
    return false;
}

DownloadsManager::FileSafety DownloadsManager::classifyDownloadFile(QString const& filePath)
{
    QString const trimmed = filePath.trimmed();
    if (trimmed.isEmpty())
        return FileSafety::Inconclusive;

    if (isDangerousFilename(trimmed))
        return FileSafety::Dangerous;

    // Magic-byte & active-content inspection (L4-113 / UI-05 / UI-13):
    // open non-blocking without following symlinks so FIFOs/symlinks can never hang or escape.
    // Any open/stat/read error or non-regular file returns Inconclusive (fail closed), distinct
    // from a genuinely empty regular file (n == 0 -> Safe).
    QByteArray const encoded = QFile::encodeName(trimmed);
    int const fd = ::open(encoded.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return FileSafety::Inconclusive;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        return FileSafety::Inconclusive;
    }
    std::array<char, 256> buf {};
    ssize_t n = 0;
    do {
        n = ::read(fd, buf.data(), buf.size());
    } while (n < 0 && errno == EINTR);
    ::close(fd);
    if (n < 0)
        return FileSafety::Inconclusive;
    if (n == 0)
        return FileSafety::Safe;

    if (n >= 4 && buf[0] == 0x7f && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F')
        return FileSafety::Dangerous;
    if (n >= 2 && buf[0] == '#' && buf[1] == '!')
        return FileSafety::Dangerous;
    if (n >= 2 && buf[0] == 'M' && buf[1] == 'Z')
        return FileSafety::Dangerous;

    // Skip optional UTF-8 BOM and leading ASCII whitespace before text-header sniffing.
    size_t pos = 0;
    size_t const len = static_cast<size_t>(n);
    if (len >= 3
        && static_cast<unsigned char>(buf[0]) == 0xEF
        && static_cast<unsigned char>(buf[1]) == 0xBB
        && static_cast<unsigned char>(buf[2]) == 0xBF) {
        pos = 3;
    }
    while (pos < len && (buf[pos] == ' ' || buf[pos] == '\t' || buf[pos] == '\r' || buf[pos] == '\n'))
        ++pos;

    constexpr char const kDesktopHeader[] = "[Desktop Entry]";
    constexpr size_t kDesktopHeaderLen = sizeof(kDesktopHeader) - 1;
    if (len - pos >= kDesktopHeaderLen && std::memcmp(buf.data() + pos, kDesktopHeader, kDesktopHeaderLen) == 0)
        return FileSafety::Dangerous;

    // Sniff active HTML / SVG / XHTML payloads (including extensionless or disguised files).
    if (pos < len && buf[pos] == '<') {
        QByteArray const lowerHead = QByteArray(buf.data() + pos, static_cast<qsizetype>(len - pos)).toLower();
        if (lowerHead.startsWith("<!doctype html")
            || lowerHead.startsWith("<html")
            || lowerHead.startsWith("<script")
            || lowerHead.startsWith("<svg")
            || lowerHead.startsWith("<!doctype svg")
            || (lowerHead.startsWith("<?xml")
                && (lowerHead.contains("<svg")
                    || lowerHead.contains("<html")
                    || lowerHead.contains("<!doctype html")
                    || lowerHead.contains("<!doctype svg")
                    || lowerHead.contains("<script")))) {
            return FileSafety::Dangerous;
        }
    }

    return FileSafety::Safe;
}

bool DownloadsManager::isDangerousDownloadFile(QString const& filePath)
{
    return classifyDownloadFile(filePath) != FileSafety::Safe;
}

bool DownloadsManager::isPathInsideDirectory(QString const& filePath, QString const& directory)
{
    if (filePath.trimmed().isEmpty() || directory.trimmed().isEmpty())
        return false;

    QString const canonDir = canonicalizeWithMissingLeaf(directory);
    QString const canonFile = canonicalizeWithMissingLeaf(filePath);
    if (canonDir.isEmpty() || canonFile.isEmpty())
        return false;

    QString dirPrefix = canonDir;
    if (!dirPrefix.endsWith(QLatin1Char('/')))
        dirPrefix.append(QLatin1Char('/'));

    return canonFile.startsWith(dirPrefix) && canonFile.size() > dirPrefix.size();
}

QString DownloadsManager::resolveUniqueDestinationPath(
    QString const& directory,
    QString const& rawFilename,
    QSet<QString> const* reservedPaths)
{
    QString const cleanDir = QDir::cleanPath(QFileInfo(directory).absoluteFilePath());
    if (cleanDir.isEmpty())
        return {};
    if (!makePrivateFolder(cleanDir))
        return {};

    auto isOccupied = [&](QString const& path) -> bool {
        QString const cleaned = QDir::cleanPath(path);
        if (QFileInfo::exists(cleaned))
            return true;
        if (reservedPaths && reservedPaths->contains(cleaned))
            return true;
        return false;
    };

    QString const safeName = sanitizeFilename(rawFilename);
    QDir const dirObj(cleanDir);
    QString candidate = QDir::cleanPath(dirObj.filePath(safeName));

    if (isOccupied(candidate)) {
        qsizetype const dot = safeName.lastIndexOf(QLatin1Char('.'));
        QString const stem = (dot > 0) ? safeName.left(dot) : safeName;
        QString const ext = (dot > 0) ? safeName.mid(dot) : QString();
        bool found = false;
        for (int n = 1; n <= 9999; ++n) {
            // Single-pass concatenation (never chained QString::arg, which expands `%3` placeholders
            // in attacker filenames exponentially) and strict 255-byte UTF-8 NAME_MAX cap (L4-80).
            QString const suffix = QStringLiteral(" (") + QString::number(n) + QLatin1Char(')');
            qsizetype const maxStemBytes = std::max<qsizetype>(
                1, 255 - QFile::encodeName(suffix).size() - QFile::encodeName(ext).size());
            QString const boundedStem = truncateUtf8Safe(stem, maxStemBytes);
            QString const numbered = boundedStem + suffix + ext;
            QString const trial = QDir::cleanPath(dirObj.filePath(numbered));
            if (!isOccupied(trial)) {
                candidate = trial;
                found = true;
                break;
            }
        }
        if (!found) {
            // Fall back to a unique timestamp + random suffix if all 9,999 numbered slots are taken.
            for (int attempt = 0; attempt < 32; ++attempt) {
                quint64 const rnd = QRandomGenerator::global()->generate64();
                QString const suffix = QStringLiteral("-%1-%2")
                                           .arg(QDateTime::currentMSecsSinceEpoch())
                                           .arg(QString::number(rnd, 16).left(8));
                qsizetype const maxStemBytes = std::max<qsizetype>(
                    8,
                    250 - QFile::encodeName(suffix).size() - QFile::encodeName(ext).size());
                QString const trimmedStem = truncateUtf8Safe(stem, maxStemBytes);
                QString const trial = QDir::cleanPath(dirObj.filePath(trimmedStem + suffix + ext));
                if (!isOccupied(trial)) {
                    candidate = trial;
                    break;
                }
            }
        }
    }

    if (!isPathInsideDirectory(candidate, cleanDir))
        return QDir::cleanPath(dirObj.filePath(QStringLiteral("download")));
    return candidate;
}

QString DownloadsManager::resolveDestinationForFilename(QString const& rawFilename)
{
    QString const resolved = resolveUniqueDestinationPath(downloadsDirectory(), rawFilename, &m_reservedPaths);
    if (!resolved.isEmpty())
        m_reservedPaths.insert(QDir::cleanPath(resolved));
    return resolved;
}

void DownloadsManager::releaseReservedPath(QString const& path)
{
    if (path.isEmpty())
        return;
    m_reservedPaths.remove(QDir::cleanPath(path));
}

void DownloadsManager::attachToWebApplication()
{
    if (!WebView::Application::is_initialized())
        return;

    auto& webApp = RavelWebApplication::the();
    QPointer<DownloadsManager> safeThis(this);
    webApp.set_download_path_resolver([safeThis](ByteString const& rawFilename) -> ByteString {
        QString const raw = QString::fromUtf8(rawFilename.characters(), static_cast<qsizetype>(rawFilename.length()));
        QString const resolved = safeThis
            ? safeThis->resolveDestinationForFilename(raw)
            : DownloadsManager::instance()->resolveDestinationForFilename(raw);
        QByteArray const utf8 = resolved.toUtf8();
        return ByteString(utf8.constData(), static_cast<size_t>(utf8.size()));
    });

    if (!m_observer)
        m_observer = std::make_unique<RavelFileDownloaderObserver>(this);

    auto const existing = webApp.file_downloader().downloads();
    for (auto const& dl : existing)
        static_cast<RavelFileDownloaderObserver&>(*m_observer).forward(dl);
}

void DownloadsManager::detachFromWebApplication()
{
    m_detachedTimer.stop();
    m_observer.reset();
    if (WebView::Application::is_initialized())
        RavelWebApplication::the().set_download_path_resolver({});
}

int DownloadsManager::findIndexById(QString const& id) const
{
    for (int i = 0; i < m_items.size(); ++i) {
        if (m_items.at(i).id == id)
            return i;
    }
    return -1;
}

int DownloadsManager::findIndexByNativeId(quint64 nativeId) const
{
    for (int i = 0; i < m_items.size(); ++i) {
        if (m_items.at(i).hasNativeId && m_items.at(i).nativeId == nativeId)
            return i;
    }
    return -1;
}

void DownloadsManager::syncFromNativeDownload(
    quint64 nativeId,
    QString const& url,
    QString const& destinationPath,
    qint64 receivedBytes,
    qint64 totalBytes,
    double progress,
    QString const& state,
    QString const& error,
    qint64 startedAtMs, bool isPrivate, quint64 privateSessionId)
{
    if (isPrivate && privateSessionId && m_forgottenPrivateSessions.contains(privateSessionId))
        return;
    QString const cleanDest = destinationPath.isEmpty() ? QString() : QDir::cleanPath(destinationPath);
    if (!cleanDest.isEmpty()) {
        if (state == QStringLiteral("downloading"))
            m_reservedPaths.insert(cleanDest);
        else
            m_reservedPaths.remove(cleanDest);
    }

    QString const filename = QFileInfo(destinationPath).fileName();
    int const idx = findIndexByNativeId(nativeId);
    if (idx >= 0) {
        DownloadItem& item = m_items[idx];
        item.isPrivate = isPrivate;
        item.privateSessionId = privateSessionId;
        bool const stateChanged = (item.state != state) || (item.error != error) || (item.destinationPath != destinationPath);
        if (item.destinationPath != destinationPath && !item.destinationPath.isEmpty())
            m_reservedPaths.remove(QDir::cleanPath(item.destinationPath));
        item.filename = filename.isEmpty() ? item.filename : filename;
        item.url = url;
        item.destinationPath = destinationPath;
        item.receivedBytes = std::max<qint64>(0, receivedBytes);
        item.totalBytes = totalBytes;
        item.progress = std::clamp(progress, 0.0, 1.0);
        item.state = state;
        item.error = error;
        item.isDangerous = (state == QStringLiteral("completed"))
            ? (classifyDownloadFile(destinationPath) != FileSafety::Safe)
            : isDangerousFilename(item.filename);
        if (startedAtMs > 0)
            item.startedAtMs = startedAtMs;

        if (stateChanged || state != QStringLiteral("downloading"))
            emitDownloadsChangedImmediate();
        else
            scheduleCoalescedProgressEmit();
        return;
    }

    DownloadItem next;
    next.id = QString::number(nativeId);
    next.nativeId = nativeId;
    next.hasNativeId = true;
    next.isPrivate = isPrivate;
    next.privateSessionId = privateSessionId;
    next.filename = filename.isEmpty() ? QStringLiteral("download") : filename;
    next.url = url;
    next.destinationPath = destinationPath;
    next.receivedBytes = std::max<qint64>(0, receivedBytes);
    next.totalBytes = totalBytes;
    next.progress = std::clamp(progress, 0.0, 1.0);
    next.state = state;
    next.error = error;
    next.startedAtMs = startedAtMs > 0 ? startedAtMs : QDateTime::currentMSecsSinceEpoch();
    next.untouched = true;
    next.isDangerous = (state == QStringLiteral("completed"))
        ? (classifyDownloadFile(destinationPath) != FileSafety::Safe)
        : isDangerousFilename(next.filename);
    m_items.prepend(std::move(next));
    emitDownloadsChangedImmediate();
}

void DownloadsManager::removeNativeDownload(quint64 nativeId)
{
    int const idx = findIndexByNativeId(nativeId);
    if (idx < 0)
        return;
    releaseReservedPath(m_items.at(idx).destinationPath);
    m_items.removeAt(idx);
    emitDownloadsChangedImmediate();
}

void DownloadsManager::syncDetachedDownloads(bool stillDownloading)
{
    if (!m_observer || !WebView::Application::is_initialized())
        return;
    if (!stillDownloading)
        m_detachedTimer.stop();
    else if (!m_detachedTimer.isActive())
        m_detachedTimer.start();

    // The engine forgets a detached download right after it ends, so this is also where its end is seen.
    Vector<WebView::FileDownloader::Download> detached;
    for (auto const& download : WebView::Application::the().file_downloader().downloads()) {
        if (download.is_detached)
            detached.append(download);
    }
    for (auto const& download : detached) {
        static_cast<RavelFileDownloaderObserver&>(*m_observer).forward(download);
        if (int const idx = findIndexByNativeId(static_cast<quint64>(download.id)); idx >= 0)
            m_items[idx].detached = true;
    }
}

void DownloadsManager::forgetDetachedDownloads()
{
    bool changed = false;
    for (qsizetype i = m_items.size() - 1; i >= 0; --i) {
        if (!m_items.at(i).isPrivate && !m_items.at(i).detached)
            continue;
        if (m_items.at(i).privateSessionId)
            m_forgottenPrivateSessions.insert(m_items.at(i).privateSessionId);
        releaseReservedPath(m_items.at(i).destinationPath);
        m_items.removeAt(i);
        changed = true;
    }
    if (changed)
        emitDownloadsChangedImmediate();
}

void DownloadsManager::markAllTouched()
{
    bool changed = false;
    for (DownloadItem& item : m_items) {
        if (item.untouched) {
            item.untouched = false;
            changed = true;
        }
    }
    if (changed)
        emitDownloadsChangedImmediate();
}

bool DownloadsManager::openDownload(QString const& id)
{
    int const idx = findIndexById(id);
    if (idx < 0)
        return false;
    DownloadItem const& item = m_items.at(idx);
    if (item.state != QStringLiteral("completed"))
        return false;
    if (!isPathInsideDirectory(item.destinationPath, downloadsDirectory()))
        return false;
    QFileInfo const fi(item.destinationPath);
    if (!fi.exists() || !fi.isFile())
        return false;
    QString const canonical = fi.canonicalFilePath();
    if (!isPathInsideDirectory(canonical, downloadsDirectory()))
        return false;
    // L4-113 / UI-05 / UI-13: Only a positively classified Safe regular file may open
    // directly via HostEnvironment::openUrl(). Dangerous or inconclusive files fall back to
    // revealing the containing folder safely and return false.
    if (classifyDownloadFile(canonical) != FileSafety::Safe) {
        revealDownload(id);
        return false;
    }
    if (m_openUrlOverride)
        return m_openUrlOverride(canonical);
    return HostEnvironment::openUrl(QUrl::fromLocalFile(canonical));
}

bool DownloadsManager::revealDownload(QString const& id)
{
    int const idx = findIndexById(id);
    if (idx < 0)
        return false;
    DownloadItem const& item = m_items.at(idx);
    QString const dlDir = downloadsDirectory();
    if (!isPathInsideDirectory(item.destinationPath, dlDir))
        return false;
    QFileInfo const fileInfo(item.destinationPath);
    // PREFIX-08: Refuse symlink escapes if the file itself resolves outside downloadsDirectory.
    if (fileInfo.exists() || fileInfo.isSymLink()) {
        QString const canonFile = fileInfo.canonicalFilePath();
        if (canonFile.isEmpty() || !isPathInsideDirectory(canonFile, dlDir))
            return false;
    }
    QFileInfo const dirInfo(fileInfo.absolutePath());
    if (!dirInfo.exists() || !dirInfo.isDir())
        return false;
    QString const canonicalDir = dirInfo.canonicalFilePath();
    QString const canonicalDlDir = canonicalizeWithMissingLeaf(dlDir);
    if (canonicalDir.isEmpty() || canonicalDlDir.isEmpty())
        return false;
    if (canonicalDir != canonicalDlDir && !isPathInsideDirectory(canonicalDir, canonicalDlDir))
        return false;
    if (m_openUrlOverride)
        return m_openUrlOverride(canonicalDir);
    return HostEnvironment::openUrl(QUrl::fromLocalFile(canonicalDir));
}

bool DownloadsManager::cancelDownload(QString const& id)
{
    int const idx = findIndexById(id);
    if (idx < 0)
        return false;
    DownloadItem& item = m_items[idx];
    if (item.state != QStringLiteral("downloading"))
        return false;
    if (item.hasNativeId && WebView::Application::is_initialized())
        WebView::Application::the().file_downloader().cancel_download(item.nativeId);
    item.state = QStringLiteral("cancelled");
    releaseReservedPath(item.destinationPath);
    emitDownloadsChangedImmediate();
    return true;
}

void DownloadsManager::clearCompleted()
{
    bool changed = false;
    for (int i = static_cast<int>(m_items.size()) - 1; i >= 0; --i) {
        if (m_items.at(i).state != QStringLiteral("downloading")) {
            releaseReservedPath(m_items.at(i).destinationPath);
            m_items.removeAt(i);
            changed = true;
        }
    }
    if (WebView::Application::is_initialized()) {
        WebView::Application::the().file_downloader().prune_inactive_downloads(WebView::IsPrivate::No);
        WebView::Application::the().file_downloader().prune_inactive_downloads(WebView::IsPrivate::Yes);
    }
    if (changed)
        emitDownloadsChangedImmediate();
}

void DownloadsManager::setDownloadsDirectoryForTesting(QString const& dir)
{
    m_downloadsDirOverride = dir;
    emit downloadsDirectoryChanged();
}

void DownloadsManager::setOpenUrlHandlerForTesting(std::function<bool(QString const&)> handler)
{
    m_openUrlOverride = std::move(handler);
}

QString DownloadsManager::upsertDownloadForTesting(
    QString const& id,
    QString const& filename,
    QString const& url,
    QString const& destinationPath,
    qint64 receivedBytes,
    qint64 totalBytes,
    QString const& state,
    QString const& error)
{
    QString const effectiveId = id.isEmpty() ? QStringLiteral("test-%1").arg(m_items.size() + 1) : id;
    double progress = 0.0;
    if (state == QStringLiteral("completed"))
        progress = 1.0;
    else if (totalBytes > 0)
        progress = std::clamp(static_cast<double>(receivedBytes) / static_cast<double>(totalBytes), 0.0, 1.0);

    if (!destinationPath.isEmpty()) {
        if (state == QStringLiteral("downloading"))
            m_reservedPaths.insert(QDir::cleanPath(destinationPath));
        else
            m_reservedPaths.remove(QDir::cleanPath(destinationPath));
    }

    int const idx = findIndexById(effectiveId);
    if (idx >= 0) {
        DownloadItem& item = m_items[idx];
        item.filename = filename;
        item.url = url;
        item.destinationPath = destinationPath;
        item.receivedBytes = std::max<qint64>(0, receivedBytes);
        item.totalBytes = totalBytes;
        item.progress = progress;
        item.state = state;
        item.error = error;
        item.isDangerous = (state == QStringLiteral("completed"))
            ? (classifyDownloadFile(destinationPath) != FileSafety::Safe)
            : isDangerousFilename(filename);
        emitDownloadsChangedImmediate();
        return effectiveId;
    }

    DownloadItem next;
    next.id = effectiveId;
    next.hasNativeId = false;
    next.filename = filename;
    next.url = url;
    next.destinationPath = destinationPath;
    next.receivedBytes = std::max<qint64>(0, receivedBytes);
    next.totalBytes = totalBytes;
    next.progress = progress;
    next.state = state;
    next.error = error;
    next.startedAtMs = QDateTime::currentMSecsSinceEpoch();
    next.untouched = true;
    next.isDangerous = (state == QStringLiteral("completed"))
        ? (classifyDownloadFile(destinationPath) != FileSafety::Safe)
        : isDangerousFilename(filename);
    m_items.prepend(std::move(next));
    emitDownloadsChangedImmediate();
    return effectiveId;
}

void DownloadsManager::clearForTesting()
{
    bool const hadItems = !m_items.isEmpty();
    m_progressEmitTimer.stop();
    m_progressEmitPending = false;
    m_items.clear();
    m_reservedPaths.clear();
    m_downloadsDirOverride.clear();
    m_openUrlOverride = nullptr;
    if (hadItems)
        emit downloadsChanged();
    emit downloadsDirectoryChanged();
}

}
