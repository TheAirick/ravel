#include "config/LocalTrustStore.h"
#include "config/StrictPath.h"
#include <QSemaphore>
#include <QScopeGuard>
#include "actions/ContextActionsManager.h"
#include "config/HostEnvironment.h"

#include "config/PrivateFolders.h"
#include "config/RavelConfig.h"
#include "config/SafeFileRead.h"
#include "palette/LauncherDiscovery.h"

#include <QClipboard>
#include <QMimeData>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJSEngine>
#include <QMetaObject>
#include <QPointer>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace Ravel {

namespace {

constexpr int kCommandTimeoutMs = 10000;
constexpr int kSocketTimeoutMs = 1000;

QStringList const& videoHostPatterns()
{
    static QStringList const kPatterns = {
        QStringLiteral("youtube.com"),
        QStringLiteral("youtu.be"),
        QStringLiteral("vimeo.com"),
        QStringLiteral("twitch.tv"),
        QStringLiteral("nebula.tv"),
        QStringLiteral("dailymotion.com"),
        QStringLiteral("bilibili.com"),
        QStringLiteral("odysee.com"),
    };
    return kPatterns;
}

QString expandLeadingTilde(QString const& rawPath)
{
    if (rawPath == QStringLiteral("~"))
        return QDir::homePath();
    if (rawPath.startsWith(QStringLiteral("~/")))
        return QDir::homePath() + rawPath.mid(1);
    return rawPath;
}

QSemaphore actionSlots(4);

bool sendPayloadToUnixSocket(QString const& rawSocketPath, QByteArray const& payload, QString& errorOut)
{
    QString const expandedPath = expandLeadingTilde(rawSocketPath.trimmed());
    auto const runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    QFileInfo const target(expandedPath);
    if (runtime.isEmpty() || !target.isAbsolute() || expandedPath.contains(QChar::Null)
        || QDir::cleanPath(expandedPath) != expandedPath || target.canonicalFilePath() != expandedPath
        || expandedPath.startsWith(QDir::cleanPath(runtime) + "/ravel/")) {
        errorOut = QStringLiteral("Unsafe socket path.");
        return false;
    }
    int const parent = openDirectoryChain(target.absolutePath());
    if (parent < 0)
        return false;
    auto closeParent = qScopeGuard([&] { ::close(parent); });
    QByteArray const pathBytes = QFile::encodeName(QStringLiteral("/proc/self/fd/%1/").arg(parent) + target.fileName());
    if (pathBytes.isEmpty()) {
        errorOut = QStringLiteral("Socket path is empty.");
        return false;
    }

    struct sockaddr_un addr {};
    if (static_cast<size_t>(pathBytes.size()) >= sizeof(addr.sun_path)) {
        errorOut = QStringLiteral("Socket path is too long.");
        return false;
    }

    struct stat st {};
    if (::lstat(pathBytes.constData(), &st) != 0) {
        errorOut = QStringLiteral("Socket not found: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }
    if (!S_ISSOCK(st.st_mode)) {
        errorOut = QStringLiteral("Target path is not a Unix domain socket.");
        return false;
    }
    if (st.st_uid != ::geteuid()) {
        errorOut = QStringLiteral("Refusing to write to Unix socket owned by a different user.");
        return false;
    }

    int const fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        errorOut = QStringLiteral("Failed to create Unix socket: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }

    auto closeFd = [fd]() { ::close(fd); };

    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, pathBytes.constData(), static_cast<size_t>(pathBytes.size()) + 1);

    auto remainingMs = [](qint64 deadlineNs) -> int {
        struct timespec now {};
        ::clock_gettime(CLOCK_MONOTONIC, &now);
        qint64 const nowNs = static_cast<qint64>(now.tv_sec) * 1000000000LL + now.tv_nsec;
        qint64 const rem = (deadlineNs - nowNs) / 1000000LL;
        return rem > 0 ? static_cast<int>(rem) : 0;
    };

    struct timespec startTs {};
    ::clock_gettime(CLOCK_MONOTONIC, &startTs);
    qint64 const deadlineNs = static_cast<qint64>(startTs.tv_sec) * 1000000000LL
        + startTs.tv_nsec + static_cast<qint64>(kSocketTimeoutMs) * 1000000LL;

    if (::connect(fd, reinterpret_cast<struct sockaddr const*>(&addr), sizeof(addr)) != 0) {
        if (errno != EINPROGRESS && errno != EAGAIN) {
            errorOut = QStringLiteral("Socket connect failed: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
            closeFd();
            return false;
        }
        struct pollfd pfd { fd, POLLOUT, 0 };
        int const rem = remainingMs(deadlineNs);
        int const pr = rem > 0 ? ::poll(&pfd, 1, rem) : 0;
        if (pr <= 0) {
            errorOut = QStringLiteral("Timed out connecting to Unix socket.");
            closeFd();
            return false;
        }
        int soErr = 0;
        socklen_t soLen = sizeof(soErr);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &soLen) != 0 || soErr != 0) {
            errorOut = QStringLiteral("Socket connect failed: %1")
                           .arg(QString::fromLocal8Bit(std::strerror(soErr != 0 ? soErr : errno)));
            closeFd();
            return false;
        }
    }

    QByteArray frame = payload;
    if (!frame.endsWith('\n'))
        frame.append('\n');

    qsizetype offset = 0;
    while (offset < frame.size()) {
        ssize_t const written = ::send(
            fd,
            frame.constData() + offset,
            static_cast<size_t>(frame.size() - offset),
            MSG_NOSIGNAL);
        if (written > 0) {
            offset += written;
            continue;
        }
        if (written < 0 && errno == EINTR)
            continue;
        if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int const rem = remainingMs(deadlineNs);
            if (rem <= 0) {
                errorOut = QStringLiteral("Timed out writing to Unix socket.");
                closeFd();
                return false;
            }
            struct pollfd pfd { fd, POLLOUT, 0 };
            int const pr = ::poll(&pfd, 1, rem);
            if (pr <= 0) {
                errorOut = QStringLiteral("Timed out writing to Unix socket.");
                closeFd();
                return false;
            }
            continue;
        }
        errorOut = QStringLiteral("Socket write failed: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        closeFd();
        return false;
    }

    closeFd();
    return true;
}

bool runCommandWithStdinJson(
    QString const& program,
    QStringList const& args,
    QByteArray const& jsonBytes,
    int timeoutMs,
    QString& errorOut)
{
    std::vector<QByteArray> argvStorage;
    argvStorage.reserve(static_cast<size_t>(args.size()) + 1);
    argvStorage.push_back(QFile::encodeName(program));
    for (QString const& a : args)
        argvStorage.push_back(a.toUtf8());

    std::vector<char*> argvPtrs;
    argvPtrs.reserve(argvStorage.size() + 1);
    for (QByteArray& item : argvStorage)
        argvPtrs.push_back(item.data());
    argvPtrs.push_back(nullptr);

    int stdinPipe[2] = { -1, -1 };
    int stderrPipe[2] = { -1, -1 };
    if (::pipe2(stdinPipe, O_CLOEXEC) != 0) {
        errorOut = QStringLiteral("Failed to create stdin pipe: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }
    if (::pipe2(stderrPipe, O_CLOEXEC) != 0) {
        ::close(stdinPipe[0]);
        ::close(stdinPipe[1]);
        errorOut = QStringLiteral("Failed to create stderr pipe: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }

    // Block SIGPIPE on this worker thread so a child exiting before draining stdin never kills the browser.
    sigset_t sigpipeSet;
    sigset_t oldSigMask;
    sigemptyset(&sigpipeSet);
    sigaddset(&sigpipeSet, SIGPIPE);
    bool const sigMasked = (::pthread_sigmask(SIG_BLOCK, &sigpipeSet, &oldSigMask) == 0);
    struct SigPipeGuard {
        sigset_t set;
        sigset_t prev;
        bool active { false };
        ~SigPipeGuard()
        {
            if (!active)
                return;
            struct timespec zeroTs { 0, 0 };
            while (::sigtimedwait(&set, nullptr, &zeroTs) == SIGPIPE) { }
            ::pthread_sigmask(SIG_SETMASK, &prev, nullptr);
        }
    } sigPipeGuard { sigpipeSet, oldSigMask, sigMasked };

    posix_spawn_file_actions_t fileActions;
    if (::posix_spawn_file_actions_init(&fileActions) != 0) {
        errorOut = QStringLiteral("Failed to initialize spawn file actions.");
        ::close(stdinPipe[0]);
        ::close(stdinPipe[1]);
        ::close(stderrPipe[0]);
        ::close(stderrPipe[1]);
        return false;
    }
    ::posix_spawn_file_actions_adddup2(&fileActions, stdinPipe[0], STDIN_FILENO);
    ::posix_spawn_file_actions_adddup2(&fileActions, stderrPipe[1], STDERR_FILENO);
    ::posix_spawn_file_actions_addopen(&fileActions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);

    posix_spawnattr_t spawnAttr;
    if (::posix_spawnattr_init(&spawnAttr) != 0) {
        ::posix_spawn_file_actions_destroy(&fileActions);
        errorOut = QStringLiteral("Failed to initialize spawn attributes.");
        ::close(stdinPipe[0]);
        ::close(stdinPipe[1]);
        ::close(stderrPipe[0]);
        ::close(stderrPipe[1]);
        return false;
    }
    // Restore default dispositions (SIGPIPE, and what a restarted Ravel ignores) and an unblocked mask in the child process.
    sigset_t childSigMask;
    sigemptyset(&childSigMask);
    sigset_t childSigDefaults = sigpipeSet;
    for (int const sig : HostEnvironment::terminalSignals)
        sigaddset(&childSigDefaults, sig);
    ::posix_spawnattr_setsigdefault(&spawnAttr, &childSigDefaults);
    ::posix_spawnattr_setsigmask(&spawnAttr, &childSigMask);
    ::posix_spawnattr_setflags(&spawnAttr, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);

    pid_t pid = -1;
    // RAV-58: the host environment, without the Mesa variables Ravel set for itself.
    HostEnvironment::Envp hostEnvp;
    int const spawnErr = ::posix_spawn(&pid, argvPtrs[0], &fileActions, &spawnAttr, argvPtrs.data(), hostEnvp.get());
    ::posix_spawnattr_destroy(&spawnAttr);
    ::posix_spawn_file_actions_destroy(&fileActions);
    if (spawnErr != 0) {
        errorOut = QStringLiteral("Failed to spawn process: %1").arg(QString::fromLocal8Bit(std::strerror(spawnErr)));
        ::close(stdinPipe[0]);
        ::close(stdinPipe[1]);
        ::close(stderrPipe[0]);
        ::close(stderrPipe[1]);
        return false;
    }
    HostEnvironment::restoreFileLimitOf(pid);

    ::close(stdinPipe[0]);
    ::close(stderrPipe[1]);

    int stdinFd = stdinPipe[1];
    int stderrFd = stderrPipe[0];
    ::fcntl(stdinFd, F_SETFL, ::fcntl(stdinFd, F_GETFL, 0) | O_NONBLOCK);
    ::fcntl(stderrFd, F_SETFL, ::fcntl(stderrFd, F_GETFL, 0) | O_NONBLOCK);

    auto monotonicNs = []() -> qint64 {
        struct timespec ts {};
        ::clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<qint64>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
    };
    qint64 const deadlineNs = monotonicNs() + static_cast<qint64>(timeoutMs) * 1000000LL;
    auto remainingMs = [&]() -> int {
        qint64 const rem = (deadlineNs - monotonicNs()) / 1000000LL;
        return rem > 0 ? static_cast<int>(rem) : 0;
    };

    if (jsonBytes.isEmpty()) {
        ::close(stdinFd);
        stdinFd = -1;
    }

    qsizetype writeOffset = 0;
    QByteArray stderrBuf;
    constexpr qsizetype kMaxStderrBytes = 4096;

    while (stdinFd >= 0 || stderrFd >= 0) {
        int const rem = remainingMs();
        if (rem <= 0)
            break;

        struct pollfd pfds[2] {};
        nfds_t nfds = 0;
        int stdinIdx = -1;
        int stderrIdx = -1;
        if (stdinFd >= 0) {
            stdinIdx = static_cast<int>(nfds);
            pfds[nfds++] = { stdinFd, POLLOUT, 0 };
        }
        if (stderrFd >= 0) {
            stderrIdx = static_cast<int>(nfds);
            pfds[nfds++] = { stderrFd, POLLIN, 0 };
        }

        int const pr = ::poll(pfds, nfds, std::min(rem, 50));
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pr == 0)
            continue;

        if (stdinIdx >= 0 && (pfds[stdinIdx].revents & (POLLOUT | POLLERR | POLLHUP))) {
            ssize_t const w = ::write(
                stdinFd,
                jsonBytes.constData() + writeOffset,
                static_cast<size_t>(jsonBytes.size() - writeOffset));
            if (w > 0) {
                writeOffset += static_cast<qsizetype>(w);
                if (writeOffset >= jsonBytes.size()) {
                    ::close(stdinFd);
                    stdinFd = -1;
                }
            } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                // Retry on next poll iteration.
            } else {
                ::close(stdinFd);
                stdinFd = -1;
            }
        }

        if (stderrIdx >= 0 && (pfds[stderrIdx].revents & (POLLIN | POLLERR | POLLHUP))) {
            char chunk[512];
            ssize_t const r = ::read(stderrFd, chunk, sizeof(chunk));
            if (r > 0) {
                qsizetype const room = kMaxStderrBytes - stderrBuf.size();
                if (room > 0)
                    stderrBuf.append(chunk, std::min<qsizetype>(static_cast<qsizetype>(r), room));
            } else if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                ::close(stderrFd);
                stderrFd = -1;
            }
        }
    }

    if (stdinFd >= 0)
        ::close(stdinFd);
    if (stderrFd >= 0)
        ::close(stderrFd);

    int status = 0;
    bool exited = false;
    while (true) {
        pid_t const wr = ::waitpid(pid, &status, WNOHANG);
        if (wr == pid) {
            exited = true;
            break;
        }
        if (wr < 0) {
            if (errno == EINTR)
                continue;
            // Child may have been reaped externally; treat cleanly if no stderr error.
            exited = true;
            status = 0;
            break;
        }
        if (remainingMs() <= 0)
            break;
        ::usleep(5000);
    }

    if (!exited) {
        ::kill(pid, SIGKILL);
        ::waitpid(pid, &status, 0);
        errorOut = QStringLiteral("timed out after 10 s.");
        return false;
    }

    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        return true;

    QByteArray const trimmedErr = stderrBuf.trimmed();
    if (!trimmedErr.isEmpty()) {
        errorOut = ContextActionParser::sanitizeSingleLineText(QString::fromUtf8(trimmedErr), 160);
    } else if (WIFEXITED(status)) {
        errorOut = QStringLiteral("exited with code %1").arg(WEXITSTATUS(status));
    } else if (WIFSIGNALED(status)) {
        errorOut = QStringLiteral("terminated by signal %1").arg(WTERMSIG(status));
    } else {
        errorOut = QStringLiteral("failed unexpectedly");
    }
    return false;
}

}

ContextActionsManager::ContextActionsManager(QObject* parent)
    : QObject(parent)
{
    m_reloadDebounceTimer.setSingleShot(true);
    m_reloadDebounceTimer.setInterval(100);
    connect(&m_reloadDebounceTimer, &QTimer::timeout, this, &ContextActionsManager::reload);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this](QString const&) {
        m_reloadDebounceTimer.start();
    });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this](QString const&) {
        m_reloadDebounceTimer.start();
    });

    if (auto* cfg = RavelConfig::instance()) {
        connect(cfg, &RavelConfig::configChanged, this, &ContextActionsManager::actionsChanged);
    }

    reload();
}

ContextActionsManager* ContextActionsManager::instance()
{
    static ContextActionsManager* s_instance = new ContextActionsManager(nullptr);
    return s_instance;
}

ContextActionsManager* ContextActionsManager::create(QQmlEngine* qmlEngine, QJSEngine* jsEngine)
{
    Q_UNUSED(qmlEngine);
    Q_UNUSED(jsEngine);
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

QString ContextActionsManager::defaultActionsDir()
{
    QFileInfo const cfgInfo(RavelConfig::defaultConfigPath());
    return QDir(cfgInfo.absolutePath()).filePath(QStringLiteral("actions"));
}

QString ContextActionsManager::findExecutableInPathDirs(QString const& program, QStringList const& pathDirs)
{
    QString const trimmed = program.trimmed();
    if (trimmed.isEmpty())
        return {};

    if (trimmed.contains(QLatin1Char('/'))) {
        QFileInfo const info(expandLeadingTilde(trimmed));
        if (info.exists() && info.isFile() && info.isExecutable())
            return QDir::cleanPath(info.absoluteFilePath());
        return {};
    }

    for (QString const& rawDir : pathDirs) {
        QString const dir = rawDir.trimmed();
        if (dir.isEmpty())
            continue;
        QFileInfo const info(QDir(dir).filePath(trimmed));
        // Preserve non-canonical absolute path so NixOS /run/current-system/sw/bin symlinks stay stable.
        if (info.exists() && info.isFile() && info.isExecutable())
            return QDir::cleanPath(info.absoluteFilePath());
    }
    return {};
}

QString ContextActionsManager::actionsDirPath() const
{
    return m_actionsDirOverride.has_value() ? *m_actionsDirOverride : defaultActionsDir();
}

QString ContextActionsManager::actionsDirDisplayPath() const
{
    QString const path = actionsDirPath();
    QString const home = QDir::homePath();
    if (!home.isEmpty() && path.startsWith(home + QLatin1Char('/')))
        return QStringLiteral("~") + path.mid(home.size());
    return path;
}

QStringList ContextActionsManager::effectivePathDirs() const
{
    return m_searchPathsOverride.has_value() ? *m_searchPathsOverride : LauncherDiscovery::systemPathDirs();
}

QString ContextActionsManager::resolveCommandExecutable(QString const& program) const
{
    return findExecutableInPathDirs(program, effectivePathDirs());
}

void ContextActionsManager::rebuildBuiltins()
{
    m_builtinActions.clear();

    ContextAction copyMdLink;
    copyMdLink.id = QStringLiteral("builtin:copy-markdown-link");
    copyMdLink.label = QStringLiteral("Copy Markdown Link");
    copyMdLink.kind = QStringLiteral("clipboard");
    copyMdLink.scopes = { QStringLiteral("page"), QStringLiteral("link") };
    copyMdLink.clipboardTemplate = QStringLiteral("[{title}]({target_url})");
    copyMdLink.toastMessage = QStringLiteral("Copied Markdown link");
    copyMdLink.enabled = true;
    copyMdLink.isBuiltin = true;
    m_builtinActions.append(copyMdLink);

    ContextAction copySelMd;
    copySelMd.id = QStringLiteral("builtin:copy-selection-markdown");
    copySelMd.label = QStringLiteral("Copy Selection as Markdown");
    copySelMd.kind = QStringLiteral("clipboard");
    copySelMd.scopes = { QStringLiteral("selection") };
    copySelMd.clipboardTemplate = QStringLiteral("{selection_markdown}");
    copySelMd.toastMessage = QStringLiteral("Copied selection as Markdown");
    copySelMd.enabled = true;
    copySelMd.isBuiltin = true;
    m_builtinActions.append(copySelMd);

    QStringList const pathDirs = effectivePathDirs();

    if (QString const mpvPath = findExecutableInPathDirs(QStringLiteral("mpv"), pathDirs); !mpvPath.isEmpty()) {
        ContextAction mpv;
        mpv.id = QStringLiteral("builtin:play-mpv");
        mpv.label = QStringLiteral("Play in mpv");
        mpv.kind = QStringLiteral("command");
        mpv.scopes = { QStringLiteral("video"), QStringLiteral("link") };
        mpv.linkDomains = videoHostPatterns();
        mpv.command = { mpvPath, QStringLiteral("--no-terminal"), QStringLiteral("--"), QStringLiteral("{target_url}") };
        mpv.stdinJson = false;
        mpv.toastMessage = QStringLiteral("Sent to mpv");
        mpv.enabled = true;
        mpv.isBuiltin = true;
        mpv.resolvedProgram = mpvPath;
        m_builtinActions.append(mpv);
    }

    if (QString const ytdlpPath = findExecutableInPathDirs(QStringLiteral("yt-dlp"), pathDirs); !ytdlpPath.isEmpty()) {
        ContextAction ytdlp;
        ytdlp.id = QStringLiteral("builtin:download-yt-dlp");
        ytdlp.label = QStringLiteral("Download with yt-dlp");
        ytdlp.kind = QStringLiteral("command");
        ytdlp.scopes = { QStringLiteral("video"), QStringLiteral("link") };
        ytdlp.linkDomains = videoHostPatterns();
        ytdlp.command = { ytdlpPath, QStringLiteral("--"), QStringLiteral("{target_url}") };
        ytdlp.stdinJson = false;
        ytdlp.toastMessage = QStringLiteral("Started download with yt-dlp");
        ytdlp.enabled = true;
        ytdlp.isBuiltin = true;
        ytdlp.resolvedProgram = ytdlpPath;
        QString downloadsDir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation).trimmed();
        if (downloadsDir.isEmpty() || !QDir(downloadsDir).exists())
            downloadsDir = QDir::homePath();
        ytdlp.workingDirectory = downloadsDir;
        m_builtinActions.append(ytdlp);
    }
}

void ContextActionsManager::loadCustomActionsFromDisk()
{
    m_customActions.clear();
    m_loadedFilePaths.clear();
    m_loadErrors.clear();

    QString const dirPath = actionsDirPath();
    QDir const dir(dirPath);
    if (!dir.exists())
        return;

    QStringList const entries = dir.entryList(
        { QStringLiteral("*.toml") },
        QDir::Files | QDir::Readable | QDir::NoDotAndDotDot | QDir::System,
        QDir::Name | QDir::IgnoreCase);

    int loadedFiles = 0;
    QSet<QString> seenIds;

    for (QString const& fileName : entries) {
        if (loadedFiles >= ContextActionParser::kMaxActionFiles) {
            m_loadErrors.append(QStringLiteral("Reached maximum of %1 action files in %2.")
                                    .arg(ContextActionParser::kMaxActionFiles)
                                    .arg(dirPath));
            break;
        }

        QString const fullPath = dir.filePath(fileName);
        ReadFileResult const readRes = LocalTrustStore::read(fullPath, ContextActionParser::kMaxActionFileBytes, dirPath);
        if (readRes.status != ReadFileStatus::Ok) {
            m_loadErrors.append(QStringLiteral("%1: %2").arg(fileName, readRes.error));
            continue;
        }

        ++loadedFiles;
        m_loadedFilePaths.append(fullPath);

        ParseActionsResult parsed = ContextActionParser::parseToml(readRes.content, fullPath);
        for (QString const& err : parsed.errors)
            m_loadErrors.append(QStringLiteral("%1: %2").arg(fileName, err));

        for (ContextAction& action : parsed.actions) {
            if (seenIds.contains(action.id)) {
                m_loadErrors.append(QStringLiteral("%1: duplicate action id '%2' skipped").arg(fileName, action.id));
                continue;
            }
            seenIds.insert(action.id);
            if (action.kind == QStringLiteral("command") && !action.command.isEmpty())
                action.resolvedProgram = resolveCommandExecutable(action.command.first());
            if (action.kind != "clipboard") {
                action.sourceDigest = LocalTrustStore::digest(readRes.rawBytes);
                auto const detail = action.kind == "socket" ? action.socketPath : action.command.join(' ');
                LocalTrustStore::check("actions", action.kind + ":" + action.id, fullPath, action.sourceDigest,
                    tr("Allow %1 to send page data to %2. Review %3 first.").arg(action.id, detail, fullPath));
            }
            m_customActions.append(std::move(action));
        }
    }
}

void ContextActionsManager::updateFileWatchers()
{
    if (!m_watcher.files().isEmpty())
        m_watcher.removePaths(m_watcher.files());
    if (!m_watcher.directories().isEmpty())
        m_watcher.removePaths(m_watcher.directories());

    if (!m_watchEnabled)
        return;

    QString const dirPath = actionsDirPath();
    if (QFileInfo::exists(dirPath) && QFileInfo(dirPath).isDir()) {
        m_watcher.addPath(dirPath);
        for (QString const& filePath : m_loadedFilePaths) {
            if (QFileInfo::exists(filePath))
                m_watcher.addPath(filePath);
        }
    } else {
        // Watch parent directory (~/.config/ravel) if it exists so creating actions/ hot-reloads cleanly.
        QString const parentDir = QFileInfo(dirPath).absolutePath();
        if (QFileInfo::exists(parentDir) && QFileInfo(parentDir).isDir())
            m_watcher.addPath(parentDir);
    }
}

void ContextActionsManager::reload()
{
    rebuildBuiltins();
    loadCustomActionsFromDisk();
    updateFileWatchers();
    emit actionsChanged();
}

bool ContextActionsManager::isEffectivelyEnabled(ContextAction const& action) const
{
    if (!action.enabled)
        return false;
    if (!action.isBuiltin && action.kind != "clipboard"
        && !LocalTrustStore::approved("actions", action.kind + ":" + action.id, action.sourceFile, action.sourceDigest))
        return false;
    if (auto* cfg = RavelConfig::instance()) {
        if (!cfg->actionsEnabled())
            return false;
        if (cfg->isActionDisabled(action.id))
            return false;
    }
    return true;
}

QVariantList ContextActionsManager::builtinActions() const
{
    QVariantList out;
    out.reserve(m_builtinActions.size());
    for (ContextAction const& action : m_builtinActions)
        out.append(action.toVariantMap(isEffectivelyEnabled(action)));
    return out;
}

QVariantList ContextActionsManager::customActions() const
{
    QVariantList out;
    out.reserve(m_customActions.size());
    for (ContextAction const& action : m_customActions)
        out.append(action.toVariantMap(isEffectivelyEnabled(action)));
    return out;
}

QVariantList ContextActionsManager::matchingActions(QVariantMap const& context) const
{
    QVariantList out;
    if (auto* cfg = RavelConfig::instance(); cfg && !cfg->actionsEnabled())
        return out;

    ContextActionPayload const payload = ContextActionPayload::fromVariantMap(context);
    if (ContextActionParser::isBlockedInternalPageUrl(payload.url))
        return out;

    QSet<QString> overriddenIds;
    for (ContextAction const& custom : m_customActions)
        overriddenIds.insert(custom.id);

    for (ContextAction const& action : m_builtinActions) {
        if (overriddenIds.contains(action.id))
            continue;
        if (!isEffectivelyEnabled(action))
            continue;
        if (ContextActionParser::matchesContext(action, payload))
            out.append(action.toVariantMap(true));
    }

    for (ContextAction const& action : m_customActions) {
        if (!isEffectivelyEnabled(action))
            continue;
        if (ContextActionParser::matchesContext(action, payload))
            out.append(action.toVariantMap(true));
    }

    if (payload.isPrivate) {
        for (auto& value : out) {
            auto item = value.toMap();
            auto const label = item.value("kind").toString() == "clipboard"
                ? tr("Copy outside private browsing — %1")
                : tr("Send outside private browsing — %1");
            item["label"] = label.arg(item.value("label").toString());
            value = item;
        }
    }
    return out;
}

std::optional<ContextAction> ContextActionsManager::findActionById(QString const& actionId) const
{
    for (ContextAction const& action : m_customActions) {
        if (action.id == actionId)
            return action;
    }
    for (ContextAction const& action : m_builtinActions) {
        if (action.id == actionId)
            return action;
    }
    return std::nullopt;
}

bool ContextActionsManager::actionNeedsJsonPayload(QString const& actionId) const
{
    auto const optAction = findActionById(actionId);
    if (!optAction.has_value())
        return false;
    ContextAction const& action = *optAction;
    if (action.kind == QStringLiteral("socket"))
        return true;
    return action.kind == QStringLiteral("command") && action.stdinJson;
}

bool ContextActionsManager::actionNeedsDomExtraction(QString const& actionId) const
{
    auto const optAction = findActionById(actionId);
    if (!optAction.has_value())
        return false;
    ContextAction const& action = *optAction;
    if (action.kind == QStringLiteral("socket"))
        return true;
    if (action.kind == QStringLiteral("clipboard"))
        return true;
    if (action.kind == QStringLiteral("command")) {
        if (action.stdinJson)
            return true;
        for (QString const& arg : action.command) {
            if (arg.contains(QStringLiteral("{selection}"))
                || arg.contains(QStringLiteral("{selection_markdown}"))
                || arg.contains(QStringLiteral("{page_markdown}"))
                || arg.contains(QStringLiteral("{link_text}"))) {
                return true;
            }
        }
    }
    return false;
}

void ContextActionsManager::setActionEnabled(QString const& actionId, bool enabled)
{
    if (auto* cfg = RavelConfig::instance()) {
        auto const action = findActionById(actionId);
        if (enabled && action && !action->isBuiltin && action->kind != "clipboard"
            && !LocalTrustStore::approve("actions", action->kind + ":" + actionId, action->sourceFile, action->sourceDigest))
            return;
        cfg->setActionDisabled(actionId, !enabled);
        emit actionsChanged();
    }
}

bool ContextActionsManager::executeAction(QString const& actionId, QVariantMap const& payloadMap)
{
    auto const optAction = findActionById(actionId);
    if (!optAction.has_value()) {
        emit actionFailed(actionId, actionId, QStringLiteral("Action '%1' not found.").arg(actionId));
        return false;
    }
    ContextAction const& action = *optAction;
    if (!isEffectivelyEnabled(action)) {
        emit actionFailed(action.id, action.label, QStringLiteral("Action '%1' is disabled.").arg(action.label));
        return false;
    }

    if (!action.isBuiltin && action.kind != "clipboard") {
        // Revalidate the cached, parsed bytes before dispatch, even during the watcher debounce.
        auto const file = LocalTrustStore::read(action.sourceFile, ContextActionParser::kMaxActionFileBytes, actionsDirPath());
        if (file.status != ReadFileStatus::Ok || LocalTrustStore::digest(file.rawBytes) != action.sourceDigest)
            return false;
    }
    ContextActionPayload const payload = ContextActionPayload::fromVariantMap(payloadMap);
    if (ContextActionParser::isBlockedInternalPageUrl(payload.url)) {
        emit actionFailed(action.id, action.label, QStringLiteral("Web actions are disabled on internal pages."));
        return false;
    }

    if (!ContextActionParser::matchesContext(action, payload))
        return false;
    if (action.kind == QStringLiteral("clipboard"))
        return executeClipboardAction(action, payload);
    if (action.kind == QStringLiteral("socket"))
        return executeSocketAction(action, payload);
    return executeCommandAction(action, payload);
}

bool ContextActionsManager::executeClipboardAction(ContextAction const& action, ContextActionPayload const& payload)
{
    QString formatted;
    QString err;
    if (!ContextActionParser::expandClipboardTemplate(action.clipboardTemplate, payload, action.scopes, formatted, err)) {
        emit actionFailed(action.id, action.label, err);
        return false;
    }
    if (formatted.isEmpty()) {
        emit actionFailed(action.id, action.label, QStringLiteral("Nothing to copy."));
        return false;
    }

    bool copied = false;
    if (m_clipboardHook) {
        copied = m_clipboardHook(formatted);
    } else if (auto* clipboard = QGuiApplication::clipboard()) {
        auto* mime = new QMimeData;
        mime->setText(formatted);
        if (payload.isPrivate)
            mime->setData("x-kde-passwordManagerHint", "secret");
        clipboard->setMimeData(mime, QClipboard::Clipboard);
        copied = true;
    }

    if (!copied) {
        emit actionFailed(action.id, action.label, QStringLiteral("Clipboard is unavailable."));
        return false;
    }

    QString const toast = !action.toastMessage.isEmpty()
        ? action.toastMessage
        : QStringLiteral("Copied %1").arg(action.label);
    emit actionSucceeded(action.id, action.label, toast);
    return true;
}

bool ContextActionsManager::executeCommandAction(ContextAction const& action, ContextActionPayload const& payload)
{
    QStringList argv;
    QString err;
    if (!ContextActionParser::expandArgvTemplate(action.command, payload, action.scopes, argv, err)) {
        emit actionFailed(action.id, action.label, err);
        return false;
    }

    QString const program = resolveCommandExecutable(argv.first());
    if (program.isEmpty()) {
        emit actionFailed(
            action.id,
            action.label,
            QStringLiteral("Command '%1' not found on PATH.").arg(argv.first()));
        return false;
    }
    QStringList const args = argv.mid(1);
    QString const successToast = !action.toastMessage.isEmpty()
        ? action.toastMessage
        : QStringLiteral("Sent to %1").arg(action.label);

    if (!action.stdinJson) {
        // Long-running external tools (e.g. mpv / yt-dlp) launch detached with zero shell interpolation.
        QString const workDir = (!action.workingDirectory.isEmpty() && QDir(action.workingDirectory).exists())
            ? action.workingDirectory
            : QString();
        if (!HostEnvironment::startDetachedExternalApp(program, args, workDir)) {
            emit actionFailed(action.id, action.label, QStringLiteral("Failed to launch %1.").arg(action.label));
            return false;
        }
        emit actionSucceeded(action.id, action.label, successToast);
        return true;
    }

    QByteArray const jsonBytes = ContextActionParser::buildJsonPayload(payload, ContextActionParser::kMaxStdinJsonBytes);
    if (jsonBytes.isEmpty() || jsonBytes.size() > ContextActionParser::kMaxStdinJsonBytes) {
        emit actionFailed(action.id, action.label, QStringLiteral("%1 failed: payload exceeds 256 KiB limit.").arg(action.label));
        return false;
    }
    QString const actionId = action.id;
    QString const actionLabel = action.label;

    QPointer<ContextActionsManager> self(this);
    if (!actionSlots.tryAcquire())
        return false;
    if (!m_workers.start([self, program, args, jsonBytes, actionId, actionLabel, successToast](auto post) {
        auto release = qScopeGuard([] { actionSlots.release(); });
        QString runErr;
        bool const ok = runCommandWithStdinJson(program, args, jsonBytes, kCommandTimeoutMs, runErr);
        post([self, ok, actionId, actionLabel, successToast, runErr]() {
            if (!self)
                return;
            if (ok)
                emit self->actionSucceeded(actionId, actionLabel, successToast);
            else
                emit self->actionFailed(actionId, actionLabel, QStringLiteral("%1 failed: %2").arg(actionLabel, runErr));
        });
    })) {
        actionSlots.release();
        return false;
    }
    return true;
}

bool ContextActionsManager::executeSocketAction(ContextAction const& action, ContextActionPayload const& payload)
{
    // Reserve 1 byte for the trailing NDJSON newline so the transmitted frame never exceeds 16 KiB.
    QByteArray const jsonBytes = ContextActionParser::buildJsonPayload(payload, ContextActionParser::kMaxSocketJsonBytes - 1);
    if (jsonBytes.isEmpty() || jsonBytes.size() + 1 > ContextActionParser::kMaxSocketJsonBytes) {
        emit actionFailed(action.id, action.label, QStringLiteral("%1 failed: payload exceeds 16 KiB socket limit.").arg(action.label));
        return false;
    }
    QString const sockPath = action.socketPath;
    QString const actionId = action.id;
    QString const actionLabel = action.label;
    QString const successToast = !action.toastMessage.isEmpty()
        ? action.toastMessage
        : QStringLiteral("Sent to %1").arg(action.label);

    QPointer<ContextActionsManager> self(this);
    if (!actionSlots.tryAcquire())
        return false;
    if (!m_workers.start([self, sockPath, jsonBytes, actionId, actionLabel, successToast](auto post) {
        auto release = qScopeGuard([] { actionSlots.release(); });
        QString err;
        bool const ok = sendPayloadToUnixSocket(sockPath, jsonBytes, err);
        post([self, ok, actionId, actionLabel, successToast, err]() {
            if (!self)
                return;
            if (ok)
                emit self->actionSucceeded(actionId, actionLabel, successToast);
            else
                emit self->actionFailed(actionId, actionLabel, QStringLiteral("%1 failed: %2").arg(actionLabel, err));
        });
    })) {
        actionSlots.release();
        return false;
    }
    return true;
}

bool ContextActionsManager::openActionsFolder()
{
    QString const dirPath = actionsDirPath();
    QDir const dir(dirPath);
    if (!makePrivateFolder(dirPath)) // on a new account this can be the first thing to make ~/.config/ravel
        return false;

    // Seed a helpful README and commented .toml.example if the folder is empty.
    if (dir.entryList(QDir::Files | QDir::NoDotAndDotDot).isEmpty()) {
        SafeStateFile::write(dir.filePath(QStringLiteral("README.txt")),
                "Ravel Right-Click Actions\n"
                "=========================\n\n"
                "Add any *.toml file in this folder to create custom right-click actions.\n"
                "Ravel reloads changes automatically. Rename example.toml.example\n"
                "to my-action.toml to try one out.\n\n"
                "Every command runs directly via argv (no shell interpolation) and can read\n"
                "page metadata from stdin as JSON (url, title, link_url, link_text,\n"
                "selection_text, selection_markdown, page_markdown, image_url, media_url, space,\n"
                "and optional embedded OpenGraph/meta/canonical/JSON-LD metadata on web pages).\n"
                "Tip: place \"--\" before text placeholders like \"{title}\" or \"{selection}\"\n"
                "so page text starting with '-' is never treated as a command flag.\n", true);

        SafeStateFile::write(dir.filePath(QStringLiteral("example.toml.example")),
                "# Rename to *.toml to enable. Multiple [[action]] entries are supported.\n"
                "\n"
                "[[action]]\n"
                "id = \"send-to-mpv\"\n"
                "label = \"Play in mpv\"\n"
                "scopes = [\"link\", \"video\", \"page\"]\n"
                "domains = [\"youtube.com\", \"*.youtu.be\"]\n"
                "command = [\"mpv\", \"--no-terminal\", \"{target_url}\"]\n"
                "stdin_json = false\n"
                "enabled = true\n"
                "\n"
                "# Example: save pages, links, or selections to an external library CLI or daemon.\n"
                "# [[action]]\n"
                "# id = \"save-to-runic-library\"\n"
                "# label = \"Save to Runic Library\"\n"
                "# scopes = [\"page\", \"link\", \"selection\"]\n"
                "# command = [\"runic\", \"library\", \"save\", \"--json\"]\n"
                "# stdin_json = true\n"
                "# enabled = true\n", true);
    }

    updateFileWatchers();

    if (m_openFolderHook)
        return m_openFolderHook(dirPath);
    return HostEnvironment::openUrl(QUrl::fromLocalFile(dirPath));
}

void ContextActionsManager::setActionsDirForTesting(QString const& dirPath, bool watchDir)
{
    m_actionsDirOverride = dirPath;
    m_watchEnabled = watchDir;
    reload();
}

void ContextActionsManager::setSearchPathsForTesting(QStringList const& pathDirs)
{
    m_searchPathsOverride = pathDirs;
    reload();
}

void ContextActionsManager::setClipboardHookForTesting(std::function<bool(QString const&)> hook)
{
    m_clipboardHook = std::move(hook);
}

void ContextActionsManager::setOpenFolderHookForTesting(std::function<bool(QString const&)> hook)
{
    m_openFolderHook = std::move(hook);
}

void ContextActionsManager::clearTestingOverrides()
{
    m_actionsDirOverride.reset();
    m_searchPathsOverride.reset();
    m_clipboardHook = nullptr;
    m_openFolderHook = nullptr;
    m_watchEnabled = true;
    reload();
}

QStringList ContextActionsManager::watchedPathsForTesting() const
{
    return m_watcher.directories() + m_watcher.files();
}

}
