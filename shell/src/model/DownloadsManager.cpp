#include "model/DownloadsManager.h"
#include "config/HostEnvironment.h"

#include "engine/RavelWebApplication.h"
#include "engine/StringUtils.h"

#include <LibWebView/Application.h>
#include <LibWebView/FileDownloader.h>

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QPointer>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <cmath>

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

bool isDangerousFilenameChar(QChar ch)
{
    ushort const u = ch.unicode();
    if (u < 0x20 || u == 0x7f)
        return true;
    // Strip Unicode control, format, bidi override/isolate/mark, and line/paragraph separators
    // to prevent filename extension spoofing (e.g. U+202E RLO "invoice<RLO>fdp.exe").
    auto const cat = ch.category();
    if (cat == QChar::Other_Control || cat == QChar::Other_Format)
        return true;
    if ((u >= 0x202A && u <= 0x202E)
        || (u >= 0x2066 && u <= 0x2069)
        || u == 0x200E || u == 0x200F || u == 0x061C
        || u == 0x2028 || u == 0x2029) {
        return true;
    }
    return false;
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
            startedAt);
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

    QString const envDir = qEnvironmentVariable("RAVEL_DOWNLOADS_DIR").trimmed();
    if (!envDir.isEmpty())
        return QDir::cleanPath(envDir);

    if (qEnvironmentVariable("RAVEL_TEST_SANDBOX") == QStringLiteral("1")) {
        QString const stateHome = qEnvironmentVariable("XDG_STATE_HOME").trimmed();
        if (!stateHome.isEmpty())
            return QDir(stateHome).filePath(QStringLiteral("ravel-downloads"));
        return QDir(QDir::tempPath()).filePath(QStringLiteral("ravel-sandbox-downloads"));
    }

    QString dir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation).trimmed();
    if (dir.isEmpty())
        dir = QDir::homePath() + QStringLiteral("/Downloads");
    return QDir::cleanPath(dir);
}

QString DownloadsManager::sanitizeFilename(QString const& rawName)
{
    QString stripped;
    stripped.reserve(rawName.size());
    for (QChar const ch : rawName) {
        if (isDangerousFilenameChar(ch))
            continue;
        stripped.append(ch);
    }

    // Take only the final path component across both POSIX '/' and Windows '\' separators.
    qsizetype const lastSlash = std::max(stripped.lastIndexOf(QLatin1Char('/')), stripped.lastIndexOf(QLatin1Char('\\')));
    QString base = (lastSlash >= 0) ? stripped.mid(lastSlash + 1) : stripped;
    base = base.trimmed();

    // Reject dot-only names before replacement, then strip leading dots and any embedded '..'.
    if (base.isEmpty() || base == QStringLiteral(".") || base == QStringLiteral(".."))
        return QStringLiteral("download");
    while (base.startsWith(QLatin1Char('.')))
        base.remove(0, 1);
    while (base.contains(QStringLiteral("..")))
        base.replace(QStringLiteral(".."), QStringLiteral("_"));
    base = base.trimmed();

    // Remove any remaining unsafe filename characters.
    base.replace(QLatin1Char('/'), QLatin1Char('_'));
    base.replace(QLatin1Char('\\'), QLatin1Char('_'));

    if (base.isEmpty() || base == QStringLiteral(".") || base == QStringLiteral(".."))
        return QStringLiteral("download");

    // Cap encoded UTF-8 byte length to <= 235 bytes (safe headroom inside Linux NAME_MAX=255
    // for " (9999)" collision suffixes), truncating cleanly on UTF-16 code-point boundaries.
    if (QFile::encodeName(base).size() > kMaxSanitizedFilenameUtf8Bytes) {
        qsizetype const dot = base.lastIndexOf(QLatin1Char('.'));
        if (dot > 0) {
            QString const ext = base.mid(dot);
            qsizetype const extBytes = QFile::encodeName(ext).size();
            if (extBytes > 1 && extBytes <= 32 && extBytes < kMaxSanitizedFilenameUtf8Bytes) {
                QString stem = truncateUtf8Safe(base.left(dot), kMaxSanitizedFilenameUtf8Bytes - extBytes).trimmed();
                if (stem.isEmpty())
                    stem = QStringLiteral("download");
                base = stem + ext;
            } else {
                base = truncateUtf8Safe(base, kMaxSanitizedFilenameUtf8Bytes).trimmed();
            }
        } else {
            base = truncateUtf8Safe(base, kMaxSanitizedFilenameUtf8Bytes).trimmed();
        }
    }

    if (base.isEmpty() || base == QStringLiteral(".") || base == QStringLiteral(".."))
        return QStringLiteral("download");

    return base;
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
    QDir().mkpath(cleanDir);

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
            QString const numbered = QStringLiteral("%1 (%2)%3").arg(stem).arg(n).arg(ext);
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
    for (auto const& dl : existing) {
        QString const urlStr = qstring_from_ak_string(dl.url.serialize());
        auto const destBytes = dl.destination.string();
        QString const destPath = QString::fromUtf8(destBytes.characters(), static_cast<qsizetype>(destBytes.length()));
        QString const state = mapNativeStatus(dl.status);
        double progress = dl.progress().value_or(state == QStringLiteral("completed") ? 1.0 : 0.0);
        if (!std::isfinite(progress))
            progress = 0.0;
        syncFromNativeDownload(
            static_cast<quint64>(dl.id),
            urlStr,
            destPath,
            static_cast<qint64>(dl.downloaded_size),
            dl.total_size.has_value() ? static_cast<qint64>(*dl.total_size) : -1,
            std::clamp(progress, 0.0, 1.0),
            state,
            dl.error.has_value() ? qstring_from_ak_string(*dl.error) : QString(),
            static_cast<qint64>(dl.created_time.milliseconds_since_epoch()));
    }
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
    qint64 startedAtMs)
{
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
        if (!m_items.at(i).detached)
            continue;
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
    if (!isPathInsideDirectory(item.destinationPath, downloadsDirectory()))
        return false;
    QFileInfo const dirInfo(QFileInfo(item.destinationPath).absolutePath());
    if (!dirInfo.exists() || !dirInfo.isDir())
        return false;
    QString const canonicalDir = dirInfo.canonicalFilePath();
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
    if (WebView::Application::is_initialized())
        WebView::Application::the().file_downloader().prune_inactive_downloads(WebView::IsPrivate::No);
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
