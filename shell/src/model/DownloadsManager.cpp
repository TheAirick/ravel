#include "model/DownloadsManager.h"

#include "engine/RavelWebApplication.h"
#include "engine/StringUtils.h"

#include <LibWebView/Application.h>
#include <LibWebView/FileDownloader.h>

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QJSEngine>
#include <QPointer>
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
        if (m_manager)
            m_manager->removeNativeDownload(static_cast<quint64>(id));
    }

private:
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
}

DownloadsManager::~DownloadsManager()
{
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
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f)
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

    static constexpr qsizetype kMaxFilenameLen = 200;
    if (base.size() > kMaxFilenameLen) {
        qsizetype const dot = base.lastIndexOf(QLatin1Char('.'));
        if (dot > 0 && (base.size() - dot) <= 24) {
            QString const ext = base.mid(dot);
            base = base.left(kMaxFilenameLen - ext.size()) + ext;
        } else {
            base = base.left(kMaxFilenameLen);
        }
    }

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

QString DownloadsManager::resolveUniqueDestinationPath(QString const& directory, QString const& rawFilename)
{
    QString const cleanDir = QDir::cleanPath(QFileInfo(directory).absoluteFilePath());
    if (cleanDir.isEmpty())
        return {};
    QDir().mkpath(cleanDir);

    QString const safeName = sanitizeFilename(rawFilename);
    QDir const dirObj(cleanDir);
    QString candidate = dirObj.filePath(safeName);

    if (QFileInfo::exists(candidate)) {
        qsizetype const dot = safeName.lastIndexOf(QLatin1Char('.'));
        QString const stem = (dot > 0) ? safeName.left(dot) : safeName;
        QString const ext = (dot > 0) ? safeName.mid(dot) : QString();
        for (int n = 1; n <= 9999; ++n) {
            QString const numbered = QStringLiteral("%1 (%2)%3").arg(stem).arg(n).arg(ext);
            QString const trial = dirObj.filePath(numbered);
            if (!QFileInfo::exists(trial)) {
                candidate = trial;
                break;
            }
        }
    }

    if (!isPathInsideDirectory(candidate, cleanDir))
        return dirObj.filePath(QStringLiteral("download"));
    return QDir::cleanPath(candidate);
}

QString DownloadsManager::resolveDestinationForFilename(QString const& rawFilename) const
{
    return resolveUniqueDestinationPath(downloadsDirectory(), rawFilename);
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
    QString const filename = QFileInfo(destinationPath).fileName();
    int const idx = findIndexByNativeId(nativeId);
    if (idx >= 0) {
        DownloadItem& item = m_items[idx];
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
        emit downloadsChanged();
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
    emit downloadsChanged();
}

void DownloadsManager::removeNativeDownload(quint64 nativeId)
{
    int const idx = findIndexByNativeId(nativeId);
    if (idx < 0)
        return;
    m_items.removeAt(idx);
    emit downloadsChanged();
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
        emit downloadsChanged();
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
    return QDesktopServices::openUrl(QUrl::fromLocalFile(canonical));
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
    return QDesktopServices::openUrl(QUrl::fromLocalFile(canonicalDir));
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
    emit downloadsChanged();
    return true;
}

void DownloadsManager::clearCompleted()
{
    bool changed = false;
    for (int i = static_cast<int>(m_items.size()) - 1; i >= 0; --i) {
        if (m_items.at(i).state != QStringLiteral("downloading")) {
            m_items.removeAt(i);
            changed = true;
        }
    }
    if (WebView::Application::is_initialized())
        WebView::Application::the().file_downloader().prune_inactive_downloads(WebView::IsPrivate::No);
    if (changed)
        emit downloadsChanged();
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
        emit downloadsChanged();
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
    emit downloadsChanged();
    return effectiveId;
}

void DownloadsManager::clearForTesting()
{
    bool const hadItems = !m_items.isEmpty();
    m_items.clear();
    m_downloadsDirOverride.clear();
    m_openUrlOverride = nullptr;
    if (hadItems)
        emit downloadsChanged();
    emit downloadsDirectoryChanged();
}

}
