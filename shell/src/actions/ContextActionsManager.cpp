#include "actions/ContextActionsManager.h"

#include "config/RavelConfig.h"
#include "config/SafeFileRead.h"
#include "palette/LauncherDiscovery.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJSEngine>
#include <QMetaObject>
#include <QPointer>
#include <QProcess>
#include <QUrl>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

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

bool sendPayloadToUnixSocket(QString const& rawSocketPath, QByteArray const& payload, QString& errorOut)
{
    QString const expandedPath = expandLeadingTilde(rawSocketPath.trimmed());
    QByteArray const pathBytes = QFile::encodeName(expandedPath);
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
    if (::stat(pathBytes.constData(), &st) != 0) {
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
    static ContextActionsManager* s_instance = new ContextActionsManager(QCoreApplication::instance());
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
        mpv.command = { mpvPath, QStringLiteral("--no-terminal"), QStringLiteral("{target_url}") };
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
        ytdlp.command = { ytdlpPath, QStringLiteral("{target_url}") };
        ytdlp.stdinJson = false;
        ytdlp.toastMessage = QStringLiteral("Started download with yt-dlp");
        ytdlp.enabled = true;
        ytdlp.isBuiltin = true;
        ytdlp.resolvedProgram = ytdlpPath;
        m_builtinActions.append(ytdlp);
    }

    if (QString const runicPath = findExecutableInPathDirs(QStringLiteral("runic"), pathDirs); !runicPath.isEmpty()) {
        ContextAction runic;
        runic.id = QStringLiteral("builtin:send-runic-library");
        runic.label = QStringLiteral("Save to Runic Library");
        runic.kind = QStringLiteral("command");
        runic.scopes = { QStringLiteral("page"), QStringLiteral("link"), QStringLiteral("selection") };
        runic.command = { runicPath, QStringLiteral("library"), QStringLiteral("save"), QStringLiteral("--json") };
        runic.stdinJson = true;
        runic.toastMessage = QStringLiteral("Saved to Runic Library");
        runic.enabled = true;
        runic.isBuiltin = true;
        runic.resolvedProgram = runicPath;
        m_builtinActions.append(runic);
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
        ReadFileResult const readRes = readRegularFileUtf8(fullPath, ContextActionParser::kMaxActionFileBytes);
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

void ContextActionsManager::setActionEnabled(QString const& actionId, bool enabled)
{
    if (auto* cfg = RavelConfig::instance()) {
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

    ContextActionPayload const payload = ContextActionPayload::fromVariantMap(payloadMap);
    if (ContextActionParser::isBlockedInternalPageUrl(payload.url)) {
        emit actionFailed(action.id, action.label, QStringLiteral("Web actions are disabled on internal pages."));
        return false;
    }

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
        clipboard->setText(formatted, QClipboard::Clipboard);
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
        if (!QProcess::startDetached(program, args)) {
            emit actionFailed(action.id, action.label, QStringLiteral("Failed to launch %1.").arg(action.label));
            return false;
        }
        emit actionSucceeded(action.id, action.label, successToast);
        return true;
    }

    QByteArray const jsonBytes = ContextActionParser::buildJsonPayload(payload, ContextActionParser::kMaxStdinJsonBytes);

    auto* proc = new QProcess(this);
    auto* timeout = new QTimer(proc);
    timeout->setSingleShot(true);
    timeout->setInterval(kCommandTimeoutMs);

    auto settled = std::make_shared<bool>(false);
    QString const actionId = action.id;
    QString const actionLabel = action.label;

    connect(proc, &QProcess::started, proc, [proc, jsonBytes]() {
        if (!jsonBytes.isEmpty())
            proc->write(jsonBytes);
        proc->closeWriteChannel();
    });

    connect(timeout, &QTimer::timeout, proc, [this, proc, settled, actionId, actionLabel]() {
        if (*settled)
            return;
        *settled = true;
        proc->kill();
        proc->deleteLater();
        emit actionFailed(actionId, actionLabel, QStringLiteral("%1 timed out after 10 s.").arg(actionLabel));
    });

    connect(
        proc,
        qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
        this,
        [this, proc, timeout, settled, actionId, actionLabel, successToast](int exitCode, QProcess::ExitStatus status) {
            timeout->stop();
            if (*settled) {
                proc->deleteLater();
                return;
            }
            *settled = true;
            QByteArray const errBytes = proc->readAllStandardError().trimmed();
            proc->deleteLater();
            if (status == QProcess::NormalExit && exitCode == 0) {
                emit actionSucceeded(actionId, actionLabel, successToast);
            } else {
                QString const detail = !errBytes.isEmpty()
                    ? ContextActionParser::sanitizeSingleLineText(QString::fromUtf8(errBytes), 160)
                    : QStringLiteral("exited with code %1").arg(exitCode);
                emit actionFailed(actionId, actionLabel, QStringLiteral("%1 failed: %2").arg(actionLabel, detail));
            }
        });

    connect(proc, &QProcess::errorOccurred, this, [this, proc, timeout, settled, actionId, actionLabel](QProcess::ProcessError procErr) {
        if (procErr == QProcess::WriteError)
            return; // Child may close stdin early after reading or ignoring it; let finished() decide.
        timeout->stop();
        if (*settled) {
            proc->deleteLater();
            return;
        }
        *settled = true;
        QString const detail = proc->errorString();
        proc->deleteLater();
        emit actionFailed(actionId, actionLabel, QStringLiteral("%1 failed: %2").arg(actionLabel, detail));
    });

    timeout->start();
    proc->start(program, args, QIODevice::ReadWrite);
    return true;
}

bool ContextActionsManager::executeSocketAction(ContextAction const& action, ContextActionPayload const& payload)
{
    QByteArray const jsonBytes = ContextActionParser::buildJsonPayload(payload, ContextActionParser::kMaxSocketJsonBytes);
    QString const sockPath = action.socketPath;
    QString const actionId = action.id;
    QString const actionLabel = action.label;
    QString const successToast = !action.toastMessage.isEmpty()
        ? action.toastMessage
        : QStringLiteral("Sent to %1").arg(action.label);

    QPointer<ContextActionsManager> self(this);
    std::thread([self, sockPath, jsonBytes, actionId, actionLabel, successToast]() {
        QString err;
        bool const ok = sendPayloadToUnixSocket(sockPath, jsonBytes, err);
        if (auto* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [self, ok, actionId, actionLabel, successToast, err]() {
                    if (!self)
                        return;
                    if (ok)
                        emit self->actionSucceeded(actionId, actionLabel, successToast);
                    else
                        emit self->actionFailed(actionId, actionLabel, QStringLiteral("%1 failed: %2").arg(actionLabel, err));
                },
                Qt::QueuedConnection);
        }
    }).detach();
    return true;
}

bool ContextActionsManager::openActionsFolder()
{
    QString const dirPath = actionsDirPath();
    QDir dir(dirPath);
    if (!dir.exists()) {
        if (!dir.mkpath(QStringLiteral(".")))
            return false;
        ::chmod(QFile::encodeName(dirPath).constData(), 0700);
    }

    // Seed a helpful README and commented .toml.example if the folder is empty.
    if (dir.entryList(QDir::Files | QDir::NoDotAndDotDot).isEmpty()) {
        QFile readme(dir.filePath(QStringLiteral("README.txt")));
        if (readme.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            readme.write(
                "Ravel Right-Click Actions (\"Send To Anything\")\n"
                "================================================\n\n"
                "Drop any *.toml file in this folder to add custom right-click actions.\n"
                "Ravel hot-reloads changes automatically. Rename example.toml.example\n"
                "to my-action.toml to try one out.\n\n"
                "Every command runs directly via argv (no shell interpolation) and receives\n"
                "a structured JSON payload on stdin (url, title, link_url, link_text,\n"
                "selection_text, selection_markdown, page_markdown, image_url, media_url, space).\n");
            readme.close();
        }

        QFile example(dir.filePath(QStringLiteral("example.toml.example")));
        if (example.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            example.write(
                "# Rename to *.toml to enable.\n"
                "id = \"send-to-mpv\"\n"
                "label = \"Play in mpv\"\n"
                "scopes = [\"link\", \"video\", \"page\"]\n"
                "domains = [\"youtube.com\", \"*.youtu.be\"]\n"
                "command = [\"mpv\", \"--no-terminal\", \"{target_url}\"]\n"
                "stdin_json = false\n"
                "enabled = true\n");
            example.close();
        }
    }

    updateFileWatchers();

    if (m_openFolderHook)
        return m_openFolderHook(dirPath);
    return QDesktopServices::openUrl(QUrl::fromLocalFile(dirPath));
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
