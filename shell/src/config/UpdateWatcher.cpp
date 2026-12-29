#include "config/UpdateWatcher.h"
#include "config/HostEnvironment.h"

#include "config/RavelConfig.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QProcessEnvironment>
#include <QStringList>

#include <sys/stat.h>
#include <memory>
#include <unistd.h>

namespace Ravel {

namespace {

bool is_immutable_store_path(QString const& filePath)
{
    return filePath.startsWith(QStringLiteral("/nix/store/"));
}

QString normalize_store_prefix(QString const& rawPrefix)
{
    QString const trimmed = rawPrefix.trimmed();
    if (trimmed.isEmpty())
        return {};
    QFileInfo const info(trimmed);
    QString resolved = info.canonicalFilePath();
    if (resolved.isEmpty())
        resolved = QDir::cleanPath(info.absoluteFilePath());
    if (!resolved.endsWith(QLatin1Char('/')))
        resolved += QLatin1Char('/');
    return resolved;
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
    for (QString const& rawDir : pathEnv.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        QString const dir = rawDir.trimmed();
        // Security: skip empty or relative PATH entries (e.g. ".", "./bin", "rel/dir")
        // so an untrusted working directory can never hijack update discovery.
        if (dir.isEmpty() || !dir.startsWith(QLatin1Char('/')) || !QDir::isAbsolutePath(dir))
            continue;
        QString const candidate = QDir::cleanPath(dir + QLatin1Char('/') + executableName);
        if (!candidate.isEmpty() && candidate.startsWith(QLatin1Char('/')) && !out.contains(candidate))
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

    if (!S_ISREG(st.st_mode) || (st.st_mode & S_IWOTH) || (st.st_uid != 0 && st.st_uid != ::geteuid()))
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
    if (::lstat(encoded.constData(), &st) != 0)
        return info;

    if (!S_ISREG(st.st_mode) || (st.st_mode & S_IWOTH) || (st.st_uid != 0 && st.st_uid != ::geteuid()))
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
        }
    }

    // Fallback PATH scan for "ravel-shell" when argv[0] was overwritten to a store path
    // or passed without a stable external symlink path. Only absolute PATH entries are considered.
    append_path_candidates(candidates, effectivePathEnv, QStringLiteral("ravel-shell"));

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

QString UpdateWatcher::validatedLaunchWrapperPath(
    QString const& rawWrapperPath,
    QString const& requiredStorePrefix)
{
    QString const trimmed = rawWrapperPath.trimmed();
    if (trimmed.isEmpty() || !QDir::isAbsolutePath(trimmed))
        return {};
    QString const prefix = normalize_store_prefix(requiredStorePrefix);
    QString rawPrefix = QDir::cleanPath(requiredStorePrefix.trimmed());
    if (prefix.isEmpty() || rawPrefix.isEmpty())
        return {};
    if (!rawPrefix.endsWith(QLatin1Char('/')))
        rawPrefix += QLatin1Char('/');
    QString const cleanInput = QDir::cleanPath(trimmed);
    if (!cleanInput.startsWith(prefix) && !cleanInput.startsWith(rawPrefix))
        return {};
    SymlinkTargetInfo const target = probeSymlinkTarget(cleanInput);
    if (!target.valid
        || !target.canonicalPath.startsWith(prefix)
        || target.canonicalFileName != QStringLiteral("ravel-shell")) {
        return {};
    }
    return target.canonicalPath;
}

QProcessEnvironment UpdateWatcher::sanitizedRestartEnvironment(
    QProcessEnvironment const& baseEnv,
    bool symlinkMode,
    QString const& runningCanonical,
    QString const& runningExecutableCanonical)
{
    QProcessEnvironment env = baseEnv;
    env.remove(QStringLiteral("RAVEL_CONTENT_BLOCKER_LISTS_DIR"));
    if (!symlinkMode || !is_immutable_store_path(runningCanonical))
        return env;

    // Drop wrapper-injected build stamp vars so a restarted generation always reads its own wrapper stamp.
    for (QString const& var : {
             QStringLiteral("RAVEL_BUILD_VERSION"),
             QStringLiteral("RAVEL_BUILD_TIMESTAMP"),
             QStringLiteral("RAVEL_BUILD_REV"),
             QStringLiteral("RAVEL_LAUNCH_WRAPPER"),
         }) {
        env.remove(var);
    }

    // Drop single-path Nix wrapper env vars (--set-default / --set) when they point
    // into /nix/store/ so relaunch never inherits a stale generation's store paths
    // (e.g. a GC'd fonts.conf), while keeping user-configured non-Nix overrides intact.
    for (QString const& var : {
             QStringLiteral("FONTCONFIG_FILE"),
             QStringLiteral("LADYBIRD_PREFIX"),
             QStringLiteral("LADYBIRD_LIBEXEC_DIR"),
             QStringLiteral("RAVEL_LADYBIRD_RUNTIME_PREFIX"),
         }) {
        if (env.contains(var) && is_immutable_store_path(env.value(var).trimmed()))
            env.remove(var);
    }

    bool const runningIsWrapped = QFileInfo(runningCanonical).fileName().endsWith(QStringLiteral("-wrapped"))
        || (!runningExecutableCanonical.trimmed().isEmpty()
            && QFileInfo(runningExecutableCanonical).fileName().endsWith(QStringLiteral("-wrapped")));
    if (runningIsWrapped) {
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
    }

    return env;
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
            /*includeSystemFallbacks=*/true,
            /*requiredStorePrefix=*/QStringLiteral("/nix/store/"));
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
    m_runningCanonicalFileName = QFileInfo(runningCanonical).fileName();
    m_requiredStorePrefix.clear();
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
    bool includeSystemFallbacks,
    QString const& requiredStorePrefix)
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
    QFileInfo const resolvedRunningInfo(resolvedRunning);
    QString const runningDir = resolvedRunningInfo.absolutePath();
    QString const runningFileName = resolvedRunningInfo.fileName();
    if (runningDir.isEmpty() || runningFileName.isEmpty() || baseline.canonicalDir != runningDir)
        return;

    QString normalizedPrefix = normalize_store_prefix(requiredStorePrefix);
    if (normalizedPrefix.isEmpty() && is_immutable_store_path(resolvedRunning))
        normalizedPrefix = QStringLiteral("/nix/store/");
    if (!normalizedPrefix.isEmpty()
        && (!resolvedRunning.startsWith(normalizedPrefix) || !baseline.canonicalPath.startsWith(normalizedPrefix))) {
        return;
    }

    m_symlinkMode = true;
    m_launchPath = resolvedLaunch;
    m_watchedPath = resolvedLaunch;
    m_watchedDir = QFileInfo(resolvedLaunch).absolutePath();
    m_runningCanonical = resolvedRunning;
    m_runningCanonicalDir = runningDir;
    m_runningCanonicalFileName = runningFileName;
    m_requiredStorePrefix = normalizedPrefix;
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

UpdateWatcher::SymlinkTargetInfo UpdateWatcher::validatedSymlinkTarget(QString const& launchPath) const
{
    SymlinkTargetInfo const target = probeSymlinkTarget(launchPath);
    if (!target.valid)
        return {};
    if (!matches_running_binary_name(target.canonicalFileName, m_runningCanonicalFileName))
        return {};
    if (!m_requiredStorePrefix.isEmpty() && !target.canonicalPath.startsWith(m_requiredStorePrefix))
        return {};
    return target;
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
    m_runningCanonicalFileName.clear();
    m_requiredStorePrefix.clear();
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

void UpdateWatcher::setPrepareRestartCallback(
    std::function<bool(std::function<void()> onApproved, std::function<void()> onCancelled)> callback)
{
    m_prepareRestartCallback = std::move(callback);
}

void UpdateWatcher::dismissUpdate()
{
    if (m_symlinkMode) {
        if (!m_latestCanonicalDir.isEmpty()) {
            m_dismissedCanonicalDir = m_latestCanonicalDir;
        } else if (!m_launchPath.isEmpty()) {
            SymlinkTargetInfo const current = validatedSymlinkTarget(m_launchPath);
            if (current.valid)
                m_dismissedCanonicalDir = current.canonicalDir;
        }
    }
    if (m_latestStamp.valid)
        m_dismissedStamp = m_latestStamp;
    else if (!m_watchedPath.isEmpty())
        m_dismissedStamp = m_symlinkMode ? validatedSymlinkTarget(m_launchPath).stamp : probeBinary(m_watchedPath);
    setUpdateAvailable(false, m_updateSummary);
}

bool UpdateWatcher::restartToUpdate()
{
    QString const exePath = restartExecutablePath();
    if (exePath.isEmpty())
        return false;

    if (m_symlinkMode) {
        // Security: re-validate the resolved symlink target right before exec
        // (same filename + store-prefix gate as evaluateSymlinkUpdate) to block
        // TOCTOU swaps between update detection and clicking Restart.
        if (!validatedSymlinkTarget(exePath).valid) {
            if (m_updateAvailable)
                setUpdateAvailable(false, m_updateSummary);
            return false;
        }
    } else if (!m_testMode && !probeBinary(exePath).valid) {
        return false;
    }

    if (m_prepareRestartCallback && !m_restartApprovedInFlight) {
        QPointer<UpdateWatcher> safeThis(this);
        auto approvedSync = std::make_shared<bool>(false);
        auto finishedOk = std::make_shared<bool>(true);
        bool const immediate = m_prepareRestartCallback(
            [safeThis, approvedSync, finishedOk]() {
                *approvedSync = true;
                if (!safeThis)
                    return;
                safeThis->m_restartApprovedInFlight = true;
                *finishedOk = safeThis->finishRestartToUpdate();
                safeThis->m_restartApprovedInFlight = false;
            },
            [safeThis]() {
                if (safeThis)
                    safeThis->m_restartApprovedInFlight = false;
            });
        if (!immediate)
            return true;
        if (*approvedSync)
            return *finishedOk;
    }

    return finishRestartToUpdate();
}

bool UpdateWatcher::finishRestartToUpdate()
{
    auto failRestart = [this]() -> bool {
        emit restartFailed(QStringLiteral("Couldn't restart Ravel to finish the update. Your tabs are still open."));
        return false;
    };

    QString const exePath = restartExecutablePath();
    if (exePath.isEmpty())
        return failRestart();

    // Keep the approved target across callbacks that can move the profile
    // symlink. The profile path is only argv[0] for the next update check.
    QString program = QFileInfo(exePath).canonicalFilePath();
    if (m_symlinkMode) {
        auto const target = validatedSymlinkTarget(exePath);
        program = target.canonicalPath;
        if (!target.valid) {
            if (m_updateAvailable)
                setUpdateAvailable(false, m_updateSummary);
            return failRestart();
        }
    }
    // Immutable profiles can contain script wrappers. For a mutable install
    // pin the ELF before callbacks run, and validate the descriptor itself.
    QFile pinned;
    QString executable = program;
    if (!m_symlinkMode) {
        auto const approved = probeBinary(program);
        if (!approved.valid)
            return failRestart();
        int const fd = ::open(QFile::encodeName(program).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0)
            return failRestart();
        if (!pinned.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
            ::close(fd);
            return failRestart();
        }
        executable = QStringLiteral("/proc/self/fd/%1").arg(fd);
        if (probeBinary(executable) != approved)
            return failRestart();
    }

    emit beforeRestartRequested();
    RavelConfig::instance()->flushPendingWrites();
    if (m_saveSessionCallback)
        m_saveSessionCallback();
    if (m_preRestartCallback)
        m_preRestartCallback();

    if (m_testMode) {
        m_lastRestartProgramForTesting = program;
        m_restartRequestedForTesting = true;
        return true;
    }

    QProcessEnvironment restartEnv = QProcessEnvironment::systemEnvironment();
    restartEnv = sanitizedRestartEnvironment(
        restartEnv, m_symlinkMode, m_runningCanonical, resolve_running_canonical(QString()));
    // RAV-58: the new Ravel picks its own drivers (this one's Mesa may be a stale generation).
    HostEnvironment::restore(restartEnv);
    // The new Ravel sets its own open-file and core-dump limits; it starts from the user's, as the first one did.
    if (!HostEnvironment::startReplacement(executable, restartEnv, exePath))
        return failRestart();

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
    QString const& searchPathEnv,
    QString const& requiredStorePrefix)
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
        /*includeSystemFallbacks=*/false,
        requiredStorePrefix);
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
    m_restartApprovedInFlight = false;
    m_saveSessionCallback = {};
    m_preRestartCallback = {};
    m_prepareRestartCallback = {};
    m_lastRestartProgramForTesting.clear();
    m_restartRequestedForTesting = false;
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

    SymlinkTargetInfo const target = validatedSymlinkTarget(m_launchPath);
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
