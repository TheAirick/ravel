#include "config/UpdateWatcher.h"

#include "config/RavelConfig.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QProcess>

#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

namespace {

bool is_immutable_store_path(QString const& filePath)
{
    return filePath.startsWith(QStringLiteral("/nix/store/"));
}

bool has_elf_magic(QString const& filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    char magic[4] = {};
    if (file.read(magic, 4) != 4)
        return false;
    return static_cast<unsigned char>(magic[0]) == 0x7f
        && magic[1] == 'E'
        && magic[2] == 'L'
        && magic[3] == 'F';
}

}

UpdateWatcher::UpdateWatcher(bool /*standaloneForTesting*/, QObject* parent)
    : QObject(parent)
{
    m_debounceTimer.setSingleShot(true);
    m_debounceTimer.setInterval(600);
    connect(&m_debounceTimer, &QTimer::timeout, this, &UpdateWatcher::evaluateUpdate);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &UpdateWatcher::onWatchedPathChanged);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, &UpdateWatcher::onWatchedPathChanged);
}

UpdateWatcher* UpdateWatcher::instance()
{
    static UpdateWatcher* s_instance = new UpdateWatcher(/*standaloneForTesting=*/false, nullptr);
    return s_instance;
}

UpdateWatcher* UpdateWatcher::create(QQmlEngine* qmlEngine, QJSEngine* /*jsEngine*/)
{
    UpdateWatcher* watcher = instance();
    QQmlEngine::setObjectOwnership(watcher, QQmlEngine::CppOwnership);
    Q_UNUSED(qmlEngine);
    return watcher;
}

UpdateWatcher::BinaryStamp UpdateWatcher::probeBinary(QString const& filePath)
{
    BinaryStamp stamp;
    if (filePath.trimmed().isEmpty())
        return stamp;

    QByteArray const encoded = QFile::encodeName(filePath);
    struct stat st {};
    if (::stat(encoded.constData(), &st) != 0)
        return stamp;

    if (!S_ISREG(st.st_mode))
        return stamp;
    if (st.st_size <= 4)
        return stamp;
    if (::access(encoded.constData(), X_OK) != 0)
        return stamp;
    if (!has_elf_magic(filePath))
        return stamp;

    stamp.valid = true;
    stamp.dev = st.st_dev;
    stamp.ino = st.st_ino;
    stamp.size = st.st_size;
    stamp.mtimeNs = static_cast<qint64>(st.st_mtim.tv_sec) * 1000000000LL
        + static_cast<qint64>(st.st_mtim.tv_nsec);
    return stamp;
}

void UpdateWatcher::startWatching(QString const& binaryPath, int debounceMs)
{
    stopWatching();

    QString const targetPath = binaryPath.trimmed().isEmpty()
        ? QCoreApplication::applicationFilePath()
        : binaryPath.trimmed();
    if (targetPath.isEmpty())
        return;

    QFileInfo const info(targetPath);
    QString const absolutePath = info.absoluteFilePath();
    if (is_immutable_store_path(absolutePath)) {
        // Read-only /nix/store binaries never mutate in place; skip filesystem
        // watches so packaged installs emit zero warnings and zero false prompts.
        return;
    }

    m_watchedPath = absolutePath;
    m_watchedDir = info.absolutePath();
    m_baselineStamp = probeBinary(m_watchedPath);
    m_latestStamp = m_baselineStamp;
    m_dismissedStamp = {};
    m_debounceTimer.setInterval(qMax(10, debounceMs));

    if (!m_watchedDir.isEmpty() && QFileInfo::exists(m_watchedDir))
        m_watcher.addPath(m_watchedDir);
    refreshFileWatch();
    m_watching = true;
}

void UpdateWatcher::stopWatching()
{
    m_debounceTimer.stop();
    QStringList const dirs = m_watcher.directories();
    if (!dirs.isEmpty())
        m_watcher.removePaths(dirs);
    QStringList const files = m_watcher.files();
    if (!files.isEmpty())
        m_watcher.removePaths(files);
    m_watching = false;
    m_watchedPath.clear();
    m_watchedDir.clear();
    m_baselineStamp = {};
    m_latestStamp = {};
    m_dismissedStamp = {};
}

void UpdateWatcher::setSaveSessionCallback(std::function<void()> callback)
{
    m_saveSessionCallback = std::move(callback);
}

void UpdateWatcher::setPreRestartCallback(std::function<void()> callback)
{
    m_preRestartCallback = std::move(callback);
}

void UpdateWatcher::dismissUpdate()
{
    if (m_latestStamp.valid)
        m_dismissedStamp = m_latestStamp;
    else if (!m_watchedPath.isEmpty())
        m_dismissedStamp = probeBinary(m_watchedPath);
    setUpdateAvailable(false, m_updateSummary);
}

bool UpdateWatcher::restartToUpdate()
{
    QString const exePath = m_watchedPath.isEmpty()
        ? QCoreApplication::applicationFilePath()
        : m_watchedPath;

    if (!m_testMode && (exePath.isEmpty() || !probeBinary(exePath).valid))
        return false;

    emit beforeRestartRequested();
    RavelConfig::instance()->flushPendingWrites();
    if (m_saveSessionCallback)
        m_saveSessionCallback();
    if (m_preRestartCallback)
        m_preRestartCallback();

    if (m_testMode) {
        m_lastRestartProgramForTesting = exePath;
        if (!m_restartRequestedForTesting) {
            m_restartRequestedForTesting = true;
            emit restartRequestedForTestingChanged();
        }
        return true;
    }

    if (!QProcess::startDetached(exePath, QStringList {}))
        return false;

    QTimer::singleShot(0, QCoreApplication::instance(), &QCoreApplication::quit);
    return true;
}

void UpdateWatcher::setWatchedPathForTesting(QString const& filePath, int debounceMs)
{
    m_testMode = true;
    setUpdateAvailable(false);
    startWatching(filePath, debounceMs);
}

void UpdateWatcher::triggerUpdateAvailableForTesting(bool available, QString const& summary)
{
    m_testMode = true;
    setUpdateAvailable(available, summary.isEmpty() ? QStringLiteral("Update ready") : summary);
}

void UpdateWatcher::checkForUpdateNowForTesting()
{
    m_debounceTimer.stop();
    evaluateUpdate();
}

void UpdateWatcher::resetForTesting()
{
    stopWatching();
    m_testMode = false;
    m_saveSessionCallback = {};
    m_preRestartCallback = {};
    m_lastRestartProgramForTesting.clear();
    if (m_restartRequestedForTesting) {
        m_restartRequestedForTesting = false;
        emit restartRequestedForTestingChanged();
    }
    setUpdateAvailable(false, QStringLiteral("Update ready"));
}

void UpdateWatcher::onWatchedPathChanged()
{
    if (!m_watching)
        return;
    refreshFileWatch();
    m_debounceTimer.start();
}

void UpdateWatcher::refreshFileWatch()
{
    if (m_watchedPath.isEmpty())
        return;
    if (QFileInfo::exists(m_watchedPath) && !m_watcher.files().contains(m_watchedPath))
        m_watcher.addPath(m_watchedPath);
}

void UpdateWatcher::evaluateUpdate()
{
    if (!m_watching || m_watchedPath.isEmpty())
        return;

    refreshFileWatch();
    BinaryStamp const current = probeBinary(m_watchedPath);
    if (!current.valid)
        return;

    if (!m_baselineStamp.valid) {
        m_baselineStamp = current;
        m_latestStamp = current;
        return;
    }

    if (current == m_baselineStamp)
        return;

    m_latestStamp = current;
    if (m_dismissedStamp.valid && current == m_dismissedStamp)
        return;

    setUpdateAvailable(true, QStringLiteral("Update ready"));
}

void UpdateWatcher::setUpdateAvailable(bool available, QString const& summary)
{
    QString const normalizedSummary = summary.isEmpty() ? QStringLiteral("Update ready") : summary;
    if (m_updateAvailable == available && m_updateSummary == normalizedSummary)
        return;
    m_updateAvailable = available;
    m_updateSummary = normalizedSummary;
    emit updateAvailableChanged();
}

}
