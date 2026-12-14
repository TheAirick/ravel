#include "config/UpdateWatcher.h"

#include "config/RavelConfig.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QStringList>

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

bool has_executable_magic(QString const& filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    char magic[4] = {};
    qint64 const n = file.read(magic, 4);
    if (n >= 4
        && static_cast<unsigned char>(magic[0]) == 0x7f
        && magic[1] == 'E'
        && magic[2] == 'L'
        && magic[3] == 'F') {
        return true;
    }
    if (n >= 2 && magic[0] == '#' && magic[1] == '!')
        return true;
    return false;
}

bool matches_running_binary_name(QString const& candidateFileName, QString const& runningFileName)
{
    if (candidateFileName.isEmpty() || runningFileName.isEmpty())
        return false;
    if (candidateFileName == runningFileName)
        return true;
    // Standard Nix makeWrapper / makeBinaryWrapper naming:
    //   bin/ravel-shell -> bin/.ravel-shell-wrapped (and double-wrapped variants)
    QString const wrapped = QStringLiteral(".") + candidateFileName + QStringLiteral("-wrapped");
    if (runningFileName == wrapped)
        return true;
    QString const doubleWrapped = QStringLiteral(".") + wrapped + QStringLiteral("-wrapped");
    return runningFileName == doubleWrapped;
}

QString resolve_running_canonical(QString const& explicitBinaryPath)
{
    if (!explicitBinaryPath.trimmed().isEmpty()) {
        QFileInfo const info(explicitBinaryPath.trimmed());
        QString const canonical = info.canonicalFilePath();
        return canonical.isEmpty() ? info.absoluteFilePath() : canonical;
    }
    QFileInfo const procSelf(QStringLiteral("/proc/self/exe"));
    QString const procCanonical = procSelf.canonicalFilePath();
    if (!procCanonical.isEmpty())
        return procCanonical;

    QString const appPath = QCoreApplication::applicationFilePath();
    QFileInfo const appInfo(appPath);
    QString const appCanonical = appInfo.canonicalFilePath();
    return appCanonical.isEmpty() ? appInfo.absoluteFilePath() : appCanonical;
}

bool is_noisy_watch_root(QString const& dirPath)
{
    QString const clean = QDir::cleanPath(dirPath);
    if (clean.isEmpty()
        || clean == QStringLiteral("/")
        || clean == QStringLiteral("/run")
        || clean == QStringLiteral("/etc")
        || clean == QStringLiteral("/var")
        || clean == QStringLiteral("/tmp")) {
        return true;
    }
    QString const home = QDir::cleanPath(QDir::homePath());
    return !home.isEmpty() && clean == home;
}

QStringList find_watchable_mutable_dirs(QString const& launchPath)
{
    QStringList dirs;
    QString cursor = QDir::cleanPath(launchPath);
    for (int depth = 0; depth < 16 && !cursor.isEmpty(); ++depth) {
        QFileInfo const info(cursor);
        QString const parentDir = QDir::cleanPath(info.absolutePath());
        if (parentDir.isEmpty() || parentDir == cursor)
            break;

        if (info.isSymLink()) {
            QFileInfo const parentInfo(parentDir);
            QString const parentCanonical = parentInfo.canonicalFilePath();
            if (parentInfo.exists()
                && parentInfo.isDir()
                && !is_immutable_store_path(parentDir)
                && !is_immutable_store_path(parentCanonical)
                && !is_noisy_watch_root(parentDir)
                && !dirs.contains(parentDir)) {
                dirs.append(parentDir);
            }
        }
        cursor = parentDir;
    }
    return dirs;
}

void append_path_candidates(QStringList& out, QString const& pathEnv, QString const& executableName)
{
    if (pathEnv.isEmpty() || executableName.isEmpty())
        return;
    for (QString const& dir : pathEnv.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        QString const candidate = QDir::cleanPath(dir + QLatin1Char('/') + executableName);
        if (!candidate.isEmpty() && !out.contains(candidate))
            out.append(candidate);
    }
}

}

UpdateWatcher::UpdateWatcher(bool /*standaloneForTesting*/, QObject* parent)
    : QObject(parent)
{
    m_debounceTimer.setSingleShot(true);
    m_debounceTimer.setInterval(600);
    m_pollTimer.setSingleShot(false);
    m_pollTimer.setInterval(5000);
    connect(&m_debounceTimer, &QTimer::timeout, this, &UpdateWatcher::evaluateUpdate);
    connect(&m_pollTimer, &QTimer::timeout, this, &UpdateWatcher::evaluateSymlinkUpdate);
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

UpdateWatcher::SymlinkTargetInfo UpdateWatcher::probeSymlinkTarget(QString const& launchPath)
{
    SymlinkTargetInfo info;
    QString const trimmed = launchPath.trimmed();
    if (trimmed.isEmpty())
        return info;

    QFileInfo const launchInfo(trimmed);
    QString const canonical = launchInfo.canonicalFilePath();
    if (canonical.isEmpty())
        return info;

    QByteArray const encoded = QFile::encodeName(canonical);
    struct stat st {};
    if (::stat(encoded.constData(), &st) != 0)
        return info;

    if (!S_ISREG(st.st_mode))
        return info;
    if (st.st_size <= 4)
        return info;
    if (::access(encoded.constData(), X_OK) != 0)
        return info;
    if (!has_executable_magic(canonical))
        return info;

    QFileInfo const canonicalInfo(canonical);
    info.valid = true;
    info.canonicalPath = canonical;
    info.canonicalDir = canonicalInfo.absolutePath();
    info.canonicalFileName = canonicalInfo.fileName();
    info.stamp.valid = true;
    info.stamp.dev = st.st_dev;
    info.stamp.ino = st.st_ino;
    info.stamp.size = st.st_size;
    info.stamp.mtimeNs = static_cast<qint64>(st.st_mtim.tv_sec) * 1000000000LL
        + static_cast<qint64>(st.st_mtim.tv_nsec);
    return info;
}

QString UpdateWatcher::resolveLaunchEntryPath(
    QString const& runningCanonical,
    QString const& launchArg0,
    QString const& searchPathEnv,
    bool includeSystemFallbacks)
{
    QString const runningClean = runningCanonical.trimmed();
    if (runningClean.isEmpty())
        return {};

    QFileInfo const runningInfo(runningClean);
    QString const resolvedRunning = runningInfo.canonicalFilePath().isEmpty()
        ? runningInfo.absoluteFilePath()
        : runningInfo.canonicalFilePath();
    QFileInfo const resolvedInfo(resolvedRunning);
    QString const runningDir = resolvedInfo.absolutePath();
    QString const runningName = resolvedInfo.fileName();
    if (runningDir.isEmpty() || runningName.isEmpty())
        return {};

    auto matchesRunning = [&](QString const& rawCandidate) -> QString {
        QString const trimmed = rawCandidate.trimmed();
        if (trimmed.isEmpty())
            return {};
        QString const candidateAbs = QDir::cleanPath(QFileInfo(trimmed).absoluteFilePath());
        if (candidateAbs.isEmpty() || is_immutable_store_path(candidateAbs))
            return {};
        if (candidateAbs == resolvedRunning || QFileInfo(candidateAbs).absolutePath() == runningDir)
            return {};

        SymlinkTargetInfo const target = probeSymlinkTarget(candidateAbs);
        if (!target.valid)
            return {};
        if (target.canonicalDir != runningDir)
            return {};
        if (!matches_running_binary_name(target.canonicalFileName, runningName))
            return {};
        return candidateAbs;
    };

    QStringList candidates;
    bool const useCustomPathEnv = !searchPathEnv.isNull();
    QString const effectivePathEnv = useCustomPathEnv ? searchPathEnv : qEnvironmentVariable("PATH");

    QString const arg0 = launchArg0.trimmed();
    if (!arg0.isEmpty()) {
        if (arg0.contains(QLatin1Char('/'))) {
            candidates.append(arg0);
        } else {
            append_path_candidates(candidates, effectivePathEnv, arg0);
            if (!useCustomPathEnv) {
                QString const found = QStandardPaths::findExecutable(arg0);
                if (!found.isEmpty() && !candidates.contains(found))
                    candidates.append(found);
            }
        }
    }

    // Fallback PATH scan for "ravel-shell" when argv[0] was overwritten to a store path
    // or passed without a stable external symlink path.
    append_path_candidates(candidates, effectivePathEnv, QStringLiteral("ravel-shell"));
    if (!useCustomPathEnv) {
        QString const found = QStandardPaths::findExecutable(QStringLiteral("ravel-shell"));
        if (!found.isEmpty() && !candidates.contains(found))
            candidates.append(found);
    }

    // Distro-agnostic Nix / Home-Manager / NixOS standard profile fallbacks (guarded strictly
    // by matching the running binary's canonical store directory & executable name).
    if (includeSystemFallbacks && is_immutable_store_path(resolvedRunning)) {
        QString const home = QDir::homePath();
        if (!home.isEmpty())
            candidates.append(QDir::cleanPath(home + QStringLiteral("/.nix-profile/bin/ravel-shell")));
        QString const user = qEnvironmentVariable("USER");
        if (!user.isEmpty())
            candidates.append(QDir::cleanPath(QStringLiteral("/etc/profiles/per-user/") + user + QStringLiteral("/bin/ravel-shell")));
        candidates.append(QStringLiteral("/run/current-system/sw/bin/ravel-shell"));
        candidates.append(QStringLiteral("/nix/var/nix/profiles/default/bin/ravel-shell"));
    }

    for (QString const& candidate : candidates) {
        QString const matched = matchesRunning(candidate);
        if (!matched.isEmpty())
            return matched;
    }
    return {};
}

QString UpdateWatcher::restartExecutablePath() const
{
    if (!m_launchPath.isEmpty())
        return m_launchPath;
    if (!m_watchedPath.isEmpty())
        return m_watchedPath;
    return QCoreApplication::applicationFilePath();
}

void UpdateWatcher::startWatching(
    QString const& binaryPath,
    int debounceMs,
    QString const& launchArg0,
    int pollIntervalMs)
{
    stopWatching();

    QString const runningCanonical = resolve_running_canonical(binaryPath);
    if (runningCanonical.isEmpty())
        return;

    if (is_immutable_store_path(runningCanonical)) {
        QString effectiveArg0 = launchArg0.trimmed();
        if (effectiveArg0.isEmpty() && binaryPath.trimmed().isEmpty() && QCoreApplication::instance()) {
            QStringList const args = QCoreApplication::arguments();
            if (!args.isEmpty())
                effectiveArg0 = args.first();
        }
        startWatchingSymlinkInternal(
            runningCanonical,
            effectiveArg0,
            pollIntervalMs,
            debounceMs,
            /*searchPathEnv=*/QString(),
            /*includeSystemFallbacks=*/true);
        return;
    }

    QString const targetPath = binaryPath.trimmed().isEmpty()
        ? QCoreApplication::applicationFilePath()
        : binaryPath.trimmed();
    if (targetPath.isEmpty())
        return;

    QFileInfo const info(targetPath);
    QString const absolutePath = info.absoluteFilePath();

    m_symlinkMode = false;
    m_watchedPath = absolutePath;
    m_watchedDir = info.absolutePath();
    m_launchPath = absolutePath;
    m_runningCanonical = runningCanonical;
    m_runningCanonicalDir = QFileInfo(runningCanonical).absolutePath();
    m_baselineStamp = probeBinary(m_watchedPath);
    m_latestStamp = m_baselineStamp;
    m_dismissedStamp = {};
    m_debounceTimer.setInterval(qMax(10, debounceMs));

    if (!m_watchedDir.isEmpty() && QFileInfo::exists(m_watchedDir))
        m_watcher.addPath(m_watchedDir);
    refreshFileWatch();
    m_watching = true;
}

void UpdateWatcher::startWatchingSymlinkInternal(
    QString const& runningCanonical,
    QString const& launchArg0,
    int pollIntervalMs,
    int debounceMs,
    QString const& searchPathEnv,
    bool includeSystemFallbacks)
{
    QString const resolvedLaunch = resolveLaunchEntryPath(
        runningCanonical,
        launchArg0,
        searchPathEnv,
        includeSystemFallbacks);
    if (resolvedLaunch.isEmpty()) {
        // No matching external launch symlink points at this running binary's store
        // directory; stay cleanly idle with zero false update prompts.
        return;
    }

    SymlinkTargetInfo const baseline = probeSymlinkTarget(resolvedLaunch);
    if (!baseline.valid)
        return;

    QFileInfo const runningInfo(runningCanonical);
    QString const resolvedRunning = runningInfo.canonicalFilePath().isEmpty()
        ? runningInfo.absoluteFilePath()
        : runningInfo.canonicalFilePath();
    QString const runningDir = QFileInfo(resolvedRunning).absolutePath();
    if (runningDir.isEmpty() || baseline.canonicalDir != runningDir)
        return;

    m_symlinkMode = true;
    m_launchPath = resolvedLaunch;
    m_watchedPath = resolvedLaunch;
    m_watchedDir = QFileInfo(resolvedLaunch).absolutePath();
    m_runningCanonical = resolvedRunning;
    m_runningCanonicalDir = runningDir;
    m_latestCanonicalDir = runningDir;
    m_dismissedCanonicalDir.clear();
    m_baselineStamp = baseline.stamp;
    m_latestStamp = baseline.stamp;
    m_dismissedStamp = {};
    m_debounceTimer.setInterval(qMax(10, debounceMs));
    m_pollTimer.setInterval(qMax(20, pollIntervalMs));

    for (QString const& watchDir : find_watchable_mutable_dirs(m_launchPath))
        m_watcher.addPath(watchDir);

    m_pollTimer.start();
    m_watching = true;
}

void UpdateWatcher::stopWatching()
{
    m_debounceTimer.stop();
    m_pollTimer.stop();
    QStringList const dirs = m_watcher.directories();
    if (!dirs.isEmpty())
        m_watcher.removePaths(dirs);
    QStringList const files = m_watcher.files();
    if (!files.isEmpty())
        m_watcher.removePaths(files);
    m_symlinkMode = false;
    m_watching = false;
    m_watchedPath.clear();
    m_watchedDir.clear();
    m_launchPath.clear();
    m_runningCanonical.clear();
    m_runningCanonicalDir.clear();
    m_latestCanonicalDir.clear();
    m_dismissedCanonicalDir.clear();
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
    if (m_symlinkMode) {
        if (!m_latestCanonicalDir.isEmpty()) {
            m_dismissedCanonicalDir = m_latestCanonicalDir;
        } else if (!m_launchPath.isEmpty()) {
            SymlinkTargetInfo const current = probeSymlinkTarget(m_launchPath);
            if (current.valid)
                m_dismissedCanonicalDir = current.canonicalDir;
        }
    }
    if (m_latestStamp.valid)
        m_dismissedStamp = m_latestStamp;
    else if (!m_watchedPath.isEmpty())
        m_dismissedStamp = m_symlinkMode ? probeSymlinkTarget(m_launchPath).stamp : probeBinary(m_watchedPath);
    setUpdateAvailable(false, m_updateSummary);
}

bool UpdateWatcher::restartToUpdate()
{
    QString const exePath = restartExecutablePath();

    if (!m_testMode) {
        bool const targetValid = m_symlinkMode
            ? probeSymlinkTarget(exePath).valid
            : probeBinary(exePath).valid;
        if (exePath.isEmpty() || !targetValid)
            return false;
    }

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

    QProcess proc;
    proc.setProgram(exePath);
    proc.setArguments(QStringList {});
    if (m_symlinkMode && is_immutable_store_path(m_runningCanonical)
        && QFileInfo(m_runningCanonical).fileName().endsWith(QStringLiteral("-wrapped"))) {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        for (QString const& var : {
                 QStringLiteral("QT_PLUGIN_PATH"),
                 QStringLiteral("QML_IMPORT_PATH"),
                 QStringLiteral("QML2_IMPORT_PATH"),
                 QStringLiteral("NIXPKGS_QT6_QML_IMPORT_PATH"),
             }) {
            if (!env.contains(var))
                continue;
            QStringList kept;
            for (QString const& entry : env.value(var).split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
                if (!is_immutable_store_path(entry))
                    kept.append(entry);
            }
            if (kept.isEmpty())
                env.remove(var);
            else
                env.insert(var, kept.join(QLatin1Char(':')));
        }
        proc.setProcessEnvironment(env);
    }

    if (!proc.startDetached())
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

void UpdateWatcher::setSymlinkWatchForTesting(
    QString const& runningBinaryPath,
    QString const& launchArg0,
    int pollIntervalMs,
    int debounceMs,
    QString const& searchPathEnv)
{
    m_testMode = true;
    stopWatching();
    setUpdateAvailable(false);

    QString const runningCanonical = resolve_running_canonical(runningBinaryPath);
    if (runningCanonical.isEmpty())
        return;

    // Pass an explicit non-null searchPathEnv (empty string when omitted) so tests
    // never accidentally pick up host PATH entries or /run/current-system.
    QString const isolatedPathEnv = searchPathEnv.isNull() ? QStringLiteral("") : searchPathEnv;
    startWatchingSymlinkInternal(
        runningCanonical,
        launchArg0,
        pollIntervalMs,
        debounceMs,
        isolatedPathEnv,
        /*includeSystemFallbacks=*/false);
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
    if (!m_symlinkMode)
        refreshFileWatch();
    m_debounceTimer.start();
}

void UpdateWatcher::refreshFileWatch()
{
    if (m_symlinkMode || m_watchedPath.isEmpty())
        return;
    if (QFileInfo::exists(m_watchedPath) && !m_watcher.files().contains(m_watchedPath))
        m_watcher.addPath(m_watchedPath);
}

void UpdateWatcher::evaluateUpdate()
{
    if (!m_watching)
        return;

    if (m_symlinkMode) {
        evaluateSymlinkUpdate();
        return;
    }

    if (m_watchedPath.isEmpty())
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

void UpdateWatcher::evaluateSymlinkUpdate()
{
    if (!m_watching || !m_symlinkMode || m_launchPath.isEmpty() || m_runningCanonicalDir.isEmpty())
        return;

    // Fast path: single realpath() check when unchanged (zero file opens on idle polls).
    QFileInfo const launchInfo(m_launchPath);
    QString const currentCanonical = launchInfo.canonicalFilePath();
    if (currentCanonical.isEmpty()) {
        if (m_updateAvailable)
            setUpdateAvailable(false, m_updateSummary);
        return;
    }

    QString const currentCanonicalDir = QFileInfo(currentCanonical).absolutePath();
    if (currentCanonicalDir.isEmpty() || currentCanonicalDir == m_runningCanonicalDir) {
        if (m_updateAvailable)
            setUpdateAvailable(false, m_updateSummary);
        return;
    }

    SymlinkTargetInfo const target = probeSymlinkTarget(m_launchPath);
    if (!target.valid || target.canonicalDir == m_runningCanonicalDir) {
        if (m_updateAvailable)
            setUpdateAvailable(false, m_updateSummary);
        return;
    }

    m_latestCanonicalDir = target.canonicalDir;
    m_latestStamp = target.stamp;
    if (!m_dismissedCanonicalDir.isEmpty() && target.canonicalDir == m_dismissedCanonicalDir)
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
