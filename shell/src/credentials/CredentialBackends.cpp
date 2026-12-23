#include "credentials/CredentialBackends.h"

#include "config/HostEnvironment.h"
#include "credentials/CredentialMatcher.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QtLogging>
#include <QUrl>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <initializer_list>
#include <poll.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <vector>

namespace Ravel {

namespace {

void appendNormalizedHost(QStringList& hosts, QString const& raw)
{
    QString const norm = CredentialMatcher::normalizeHost(raw);
    if (!norm.isEmpty() && !hosts.contains(norm))
        hosts.append(norm);
}

char const* logWord(CredentialBackends::ToolProblem problem)
{
    using Problem = CredentialBackends::ToolProblem;
    switch (problem) {
    case Problem::NotInstalled: return "not installed";
    case Problem::NotRunning: return "app not running";
    case Problem::Locked: return "locked";
    case Problem::NotApproved: return "not approved";
    case Problem::NotSetUp: return "not set up";
    case Problem::Refused: return "refused";
    case Problem::TimedOut: return "timed out";
    case Problem::TooMuchOutput: return "too much output";
    case Problem::None:
    case Problem::Other: break;
    }
    return "failed";
}

// runSubprocess for one password manager, with a message for people when it fails. The log gets the
// kind of problem only: the tool's own text can name accounts and logins.
bool runTool(
    QString const& providerId,
    QString const& program,
    QStringList const& args,
    QByteArray& stdoutOut,
    QString& errorOut,
    int timeoutMs,
    qsizetype maxStdoutBytes)
{
    auto problem = CredentialBackends::ToolProblem::None;
    QString toolText;
    if (CredentialBackends::runSubprocess(program, args, stdoutOut, errorOut, timeoutMs, maxStdoutBytes, &problem, &toolText))
        return true;
    if (problem == CredentialBackends::ToolProblem::Other)
        problem = CredentialBackends::problemFromToolText(providerId, toolText);
    secureWipeQString(toolText);
    if (problem != CredentialBackends::ToolProblem::TooMuchOutput)
        errorOut = CredentialBackends::messageForProblem(providerId, problem);
    qWarning("Password manager %s: %s", qUtf8Printable(providerId), logWord(problem));
    return false;
}

}

QString CredentialBackends::extractCleanTotpDigits(QString const& raw)
{
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return {};

    QString digits;
    digits.reserve(10);
    for (QChar const ch : trimmed) {
        if (ch == QLatin1Char(' ') || ch == QLatin1Char('-'))
            continue;
        ushort const u = ch.unicode();
        if (u < '0' || u > '9')
            return {}; // Strictly reject Base32 seeds, otpauth URIs, or any non-digit input!
        digits.append(ch);
        if (digits.size() > 10)
            return {};
    }
    if (digits.size() < 4 || digits.size() > 10)
        return {};
    return digits;
}

QStringList CredentialBackends::systemPathDirs()
{
    QString const rawPath = QString::fromLocal8Bit(qgetenv("PATH"));
    QStringList dirs;
    for (QString const& entry : rawPath.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        QString const trimmed = entry.trimmed();
        if (!trimmed.isEmpty() && !dirs.contains(trimmed))
            dirs.append(trimmed);
    }
    return dirs;
}

QString CredentialBackends::findExecutableInPathDirs(QString const& binaryName, QStringList const& pathDirs)
{
    QString const trimmed = binaryName.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QLatin1Char('/')))
        return {};

    for (QString const& rawDir : pathDirs) {
        QString const dir = rawDir.trimmed();
        if (dir.isEmpty())
            continue;
        QFileInfo const info(QDir(dir).filePath(trimmed));
        // Preserve non-canonical path so NixOS /run/current-system/sw/bin symlinks remain stable.
        if (info.exists() && info.isFile() && info.isExecutable())
            return QDir::cleanPath(info.absoluteFilePath());
    }
    return {};
}

QString CredentialBackends::findOnePasswordTool(QStringList const& pathDirs, uid_t installedBy)
{
    for (QString const& dir : pathDirs) {
        QString const path = findExecutableInPathDirs(QStringLiteral("op"), { dir });
        struct stat info {};
        if (!path.isEmpty() && ::stat(QFile::encodeName(path).constData(), &info) == 0 && (info.st_mode & S_ISGID)
            && info.st_uid == installedBy)
            return path;
    }
    return findExecutableInPathDirs(QStringLiteral("op"), pathDirs);
}

CredentialBackends::ToolProblem CredentialBackends::problemFromToolText(QString const& providerId, QString const& toolText)
{
    auto const says = [&](std::initializer_list<char const*> phrases) {
        return std::ranges::any_of(phrases, [&](char const* phrase) {
            return toolText.contains(QLatin1String(phrase), Qt::CaseInsensitive);
        });
    };

    if (providerId == QStringLiteral("1password")) {
        // First: op's advice after "connection reset" is long and mentions the other cases.
        if (says({ "connection reset", "LostConnection" }))
            return ToolProblem::Refused;
        if (says({ "timed out", "authorization timeout" }))
            return ToolProblem::TimedOut;
        if (says({ "cannot connect to 1Password app", "make sure it is running" }))
            return ToolProblem::NotRunning;
        if (says({ "prompt dismissed", "authorization denied" }))
            return ToolProblem::NotApproved;
        if (says({ "No accounts configured", "not currently signed in" }))
            return ToolProblem::NotSetUp;
        static QRegularExpression const locked(QStringLiteral("\\blocked\\b"), QRegularExpression::CaseInsensitiveOption);
        if (toolText.contains(locked)) // not "blocked"
            return ToolProblem::Locked;
        return ToolProblem::Other;
    }
    if (providerId == QStringLiteral("bitwarden")) {
        if (says({ "email not set", "failed to find config", "not logged in", "failed to log in" }))
            return ToolProblem::NotSetUp;
        if (says({ "locked", "unlock", "pinentry" }))
            return ToolProblem::Locked;
        return ToolProblem::Other;
    }
    if (providerId == QStringLiteral("keepassxc") && says({ "invalid credentials", "error while reading the database" }))
        return ToolProblem::Locked;
    if (providerId == QStringLiteral("pass") && says({ "decryption failed", "pinentry", "cancelled", "canceled" }))
        return ToolProblem::Locked;
    return ToolProblem::Other;
}

QString CredentialBackends::messageForProblem(QString const& providerId, ToolProblem problem)
{
    bool const onePassword = providerId == QStringLiteral("1password");
    bool const bitwarden = providerId == QStringLiteral("bitwarden");
    bool const keepassxc = providerId == QStringLiteral("keepassxc");
    bool const pass = providerId == QStringLiteral("pass");
    QString const name = onePassword ? QStringLiteral("1Password")
        : bitwarden                  ? QStringLiteral("Bitwarden")
        : keepassxc                  ? QStringLiteral("KeePassXC")
        : pass                       ? QStringLiteral("pass")
                                     : QStringLiteral("Your password manager");

    switch (problem) {
    case ToolProblem::NotInstalled:
        if (onePassword)
            return QStringLiteral("Ravel needs \u201c1Password CLI\u201d to reach 1Password, and it isn't installed. Install it, then try again.");
        if (bitwarden)
            return QStringLiteral("Ravel needs \u201crbw\u201d to reach Bitwarden, and it isn't installed. Install it, then try again.");
        return QStringLiteral("%1 isn't installed. Install it, then try again.").arg(name);
    case ToolProblem::NotRunning:
        return QStringLiteral("%1 isn't running. Open it and unlock it, then try again.").arg(name);
    case ToolProblem::Locked:
        if (keepassxc)
            return QStringLiteral("KeePassXC couldn't open your password file. Check that it opens in KeePassXC, then try again.");
        if (pass)
            return QStringLiteral("pass couldn't unlock this login. Unlock your key, then try again.");
        return QStringLiteral("%1 is locked. Unlock it, then try again.").arg(name);
    case ToolProblem::NotApproved:
        return QStringLiteral("%1 didn't get your OK. Try again, and approve when it asks.").arg(name);
    case ToolProblem::NotSetUp:
        if (onePassword)
            return QStringLiteral("1Password isn't connected yet. In 1Password, open Settings, then Developer, and turn on "
                                  "\u201cIntegrate with 1Password CLI\u201d. Then try again.");
        return QStringLiteral("%1 isn't signed in on this computer. Sign in, then try again.").arg(name);
    case ToolProblem::Refused:
        return QStringLiteral("1Password turned Ravel away. In 1Password, open Settings, then Developer, and check that "
                              "\u201cIntegrate with 1Password CLI\u201d is on. If it is, close Ravel and open it again.");
    case ToolProblem::TimedOut:
        return QStringLiteral("%1 took too long to answer. Unlock it, or approve if it's asking you to, then try again.").arg(name);
    case ToolProblem::None:
    case ToolProblem::TooMuchOutput:
    case ToolProblem::Other:
        break;
    }
    return QStringLiteral("%1 couldn't get your logins. Check that it's open and unlocked, then try again.").arg(name);
}

bool CredentialBackends::runSubprocess(
    QString const& program,
    QStringList const& args,
    QByteArray& stdoutOut,
    QString& errorOut,
    int timeoutMs,
    qsizetype maxStdoutBytes,
    ToolProblem* problemOut,
    QString* toolTextOut)
{
    secureWipeByteArray(stdoutOut);
    errorOut.clear();
    auto const setProblem = [problemOut](ToolProblem problem) {
        if (problemOut)
            *problemOut = problem;
    };
    setProblem(ToolProblem::Other);
    if (toolTextOut)
        toolTextOut->clear();

    if (program.isEmpty()) {
        setProblem(ToolProblem::NotInstalled);
        errorOut = QStringLiteral("Password manager executable not found.");
        return false;
    }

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

    int stdoutPipe[2] = { -1, -1 };
    int stderrPipe[2] = { -1, -1 };
    if (::pipe2(stdoutPipe, O_CLOEXEC) != 0) {
        errorOut = QStringLiteral("Failed to create stdout pipe.");
        return false;
    }
    if (::pipe2(stderrPipe, O_CLOEXEC) != 0) {
        ::close(stdoutPipe[0]);
        ::close(stdoutPipe[1]);
        errorOut = QStringLiteral("Failed to create stderr pipe.");
        return false;
    }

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
        ::close(stdoutPipe[0]);
        ::close(stdoutPipe[1]);
        ::close(stderrPipe[0]);
        ::close(stderrPipe[1]);
        errorOut = QStringLiteral("Failed to initialize process file actions.");
        return false;
    }
    ::posix_spawn_file_actions_addopen(&fileActions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    ::posix_spawn_file_actions_adddup2(&fileActions, stdoutPipe[1], STDOUT_FILENO);
    ::posix_spawn_file_actions_adddup2(&fileActions, stderrPipe[1], STDERR_FILENO);

    posix_spawnattr_t spawnAttr;
    if (::posix_spawnattr_init(&spawnAttr) != 0) {
        ::posix_spawn_file_actions_destroy(&fileActions);
        ::close(stdoutPipe[0]);
        ::close(stdoutPipe[1]);
        ::close(stderrPipe[0]);
        ::close(stderrPipe[1]);
        errorOut = QStringLiteral("Failed to initialize process attributes.");
        return false;
    }
    sigset_t childSigMask;
    sigemptyset(&childSigMask);
    // Not HostEnvironment::terminalSignals: in the background of a terminal a tool that asks there would
    // stop and wait for nobody. Ignored, as a restarted Ravel does, its question fails at once.
    ::posix_spawnattr_setsigdefault(&spawnAttr, &sigpipeSet);
    ::posix_spawnattr_setsigmask(&spawnAttr, &childSigMask);
    ::posix_spawnattr_setflags(&spawnAttr, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);

    pid_t pid = -1;
    // RAV-58: the host environment, without the Mesa variables Ravel set for itself.
    HostEnvironment::Envp hostEnvp;
    int const spawnErr = ::posix_spawn(&pid, argvPtrs[0], &fileActions, &spawnAttr, argvPtrs.data(), hostEnvp.get());
    ::posix_spawnattr_destroy(&spawnAttr);
    ::posix_spawn_file_actions_destroy(&fileActions);
    if (spawnErr != 0) {
        ::close(stdoutPipe[0]);
        ::close(stdoutPipe[1]);
        ::close(stderrPipe[0]);
        ::close(stderrPipe[1]);
        errorOut = QStringLiteral("Failed to launch password manager command.");
        if (spawnErr == ENOENT)
            setProblem(ToolProblem::NotInstalled);
        return false;
    }
    HostEnvironment::restoreHostLimitsOf(pid); // the user's open-file and core-dump limits, not Ravel's

    ::close(stdoutPipe[1]);
    ::close(stderrPipe[1]);

    int stdoutFd = stdoutPipe[0];
    int stderrFd = stderrPipe[0];
    ::fcntl(stdoutFd, F_SETFL, ::fcntl(stdoutFd, F_GETFL, 0) | O_NONBLOCK);
    ::fcntl(stderrFd, F_SETFL, ::fcntl(stderrFd, F_GETFL, 0) | O_NONBLOCK);

    auto monotonicNs = []() -> qint64 {
        struct timespec ts {};
        ::clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<qint64>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
    };
    int const clampedTimeout = std::clamp(timeoutMs, 100, 30000);
    qint64 const deadlineNs = monotonicNs() + static_cast<qint64>(clampedTimeout) * 1000000LL;
    auto remainingMs = [&]() -> int {
        qint64 const rem = (deadlineNs - monotonicNs()) / 1000000LL;
        return rem > 0 ? static_cast<int>(rem) : 0;
    };

    QByteArray stderrBuf;
    constexpr qsizetype kMaxStderrBytes = 4096;
    bool stdoutExceeded = false;

    while (stdoutFd >= 0 || stderrFd >= 0) {
        int const rem = remainingMs();
        if (rem <= 0)
            break;

        struct pollfd pfds[2] {};
        nfds_t nfds = 0;
        int outIdx = -1;
        int errIdx = -1;
        if (stdoutFd >= 0) {
            outIdx = static_cast<int>(nfds);
            pfds[nfds++] = { stdoutFd, POLLIN, 0 };
        }
        if (stderrFd >= 0) {
            errIdx = static_cast<int>(nfds);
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

        if (outIdx >= 0 && (pfds[outIdx].revents & (POLLIN | POLLERR | POLLHUP))) {
            char chunk[4096];
            ssize_t const r = ::read(stdoutFd, chunk, sizeof(chunk));
            if (r > 0) {
                qsizetype const room = maxStdoutBytes - stdoutOut.size();
                if (r > room) {
                    stdoutExceeded = true;
                    ::close(stdoutFd);
                    stdoutFd = -1;
                } else {
                    stdoutOut.append(chunk, static_cast<qsizetype>(r));
                }
                volatile char* cptr = chunk;
                for (size_t i = 0; i < sizeof(chunk); ++i)
                    cptr[i] = 0;
            } else if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                ::close(stdoutFd);
                stdoutFd = -1;
            }
        }

        if (errIdx >= 0 && (pfds[errIdx].revents & (POLLIN | POLLERR | POLLHUP))) {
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

        if (stdoutExceeded)
            break;
    }

    if (stdoutFd >= 0)
        ::close(stdoutFd);
    if (stderrFd >= 0)
        ::close(stderrFd);

    int status = 0;
    bool exited = false;
    if (!stdoutExceeded) {
        while (true) {
            pid_t const wr = ::waitpid(pid, &status, WNOHANG);
            if (wr == pid) {
                exited = true;
                break;
            }
            if (wr < 0) {
                if (errno == EINTR)
                    continue;
                exited = true;
                status = 0;
                break;
            }
            if (remainingMs() <= 0)
                break;
            ::usleep(5000);
        }
    }

    if (!exited) {
        ::kill(pid, SIGKILL);
        ::waitpid(pid, &status, 0);
        secureWipeByteArray(stdoutOut);
        secureWipeByteArray(stderrBuf);
        setProblem(stdoutExceeded ? ToolProblem::TooMuchOutput : ToolProblem::TimedOut);
        if (stdoutExceeded) {
            QString const limitLabel = (maxStdoutBytes >= 1024 * 1024 && (maxStdoutBytes % (1024 * 1024)) == 0)
                ? QStringLiteral("%1 MiB").arg(maxStdoutBytes / (1024 * 1024))
                : QStringLiteral("%1 KiB").arg(std::max<qsizetype>(1, maxStdoutBytes / 1024));
            errorOut = QStringLiteral("Password manager output exceeded %1 safety limit.").arg(limitLabel);
        } else {
            errorOut = QStringLiteral("Password manager timed out.");
        }
        return false;
    }

    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        secureWipeByteArray(stderrBuf);
        setProblem(ToolProblem::None);
        return true;
    }

    secureWipeByteArray(stdoutOut);
    if (toolTextOut)
        *toolTextOut = QString::fromUtf8(stderrBuf);
    if (WIFEXITED(status))
        errorOut = QStringLiteral("Password manager exited with code %1.").arg(WEXITSTATUS(status));
    else
        errorOut = QStringLiteral("Password manager command failed.");
    secureWipeByteArray(stderrBuf);
    return false;
}

bool CredentialBackends::parseOnePasswordListJson(QByteArray const& jsonBytes, QVector<CredentialEntry>& out)
{
    out.clear();
    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray())
        return false;

    QJsonArray const arr = doc.array();
    out.reserve(arr.size());
    for (QJsonValue const& val : arr) {
        if (!val.isObject())
            continue;
        QJsonObject const obj = val.toObject();
        QString const id = obj.value(QStringLiteral("id")).toString().trimmed();
        if (!CredentialMatcher::isValidItemId(id))
            continue;

        CredentialEntry entry;
        entry.providerId = QStringLiteral("1password");
        entry.providerName = QStringLiteral("1Password");
        entry.itemId = id;
        entry.title = obj.value(QStringLiteral("title")).toString().trimmed();
        entry.username = obj.value(QStringLiteral("additional_information")).toString().trimmed();

        QJsonArray const urls = obj.value(QStringLiteral("urls")).toArray();
        for (QJsonValue const& uVal : urls) {
            if (uVal.isObject()) {
                QJsonObject const uObj = uVal.toObject();
                QString href = uObj.value(QStringLiteral("href")).toString();
                if (href.isEmpty())
                    href = uObj.value(QStringLiteral("url")).toString();
                appendNormalizedHost(entry.hosts, href);
            } else if (uVal.isString()) {
                appendNormalizedHost(entry.hosts, uVal.toString());
            }
        }

        if (obj.value(QStringLiteral("has_totp")).toBool(false))
            entry.hasTotp = true;
        QJsonArray const tags = obj.value(QStringLiteral("tags")).toArray();
        for (QJsonValue const& tVal : tags) {
            QString const t = tVal.toString().toLower();
            if (t == QStringLiteral("totp") || t == QStringLiteral("otp") || t == QStringLiteral("2fa"))
                entry.hasTotp = true;
        }
        QJsonArray const fields = obj.value(QStringLiteral("fields")).toArray();
        for (QJsonValue const& fVal : fields) {
            QJsonObject const fObj = fVal.toObject();
            if (fObj.value(QStringLiteral("type")).toString().compare(QStringLiteral("OTP"), Qt::CaseInsensitive) == 0)
                entry.hasTotp = true;
        }

        if (entry.hosts.isEmpty() && entry.title.contains(QLatin1Char('.')))
            appendNormalizedHost(entry.hosts, entry.title);
        if (entry.hosts.isEmpty())
            continue;
        if (entry.title.isEmpty())
            entry.title = entry.hosts.first();

        out.append(std::move(entry));
    }
    return true;
}

bool CredentialBackends::parseOnePasswordItemJson(QByteArray const& jsonBytes, CredentialSecret& out, bool includeTotp)
{
    out.wipe();
    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return false;

    QJsonObject const obj = doc.object();
    QJsonArray const fields = obj.value(QStringLiteral("fields")).toArray();
    for (QJsonValue const& fVal : fields) {
        if (!fVal.isObject())
            continue;
        QJsonObject const fObj = fVal.toObject();
        QString const purpose = fObj.value(QStringLiteral("purpose")).toString().toUpper();
        QString const type = fObj.value(QStringLiteral("type")).toString().toUpper();
        QString const id = fObj.value(QStringLiteral("id")).toString().toLower();
        QString const label = fObj.value(QStringLiteral("label")).toString().toLower();
        QString const val = fObj.value(QStringLiteral("value")).toString();

        if (out.username.isEmpty()
            && (purpose == QStringLiteral("USERNAME") || id == QStringLiteral("username") || label == QStringLiteral("username"))) {
            out.username = val;
        } else if (out.password.isEmpty()
            && (purpose == QStringLiteral("PASSWORD") || id == QStringLiteral("password") || label == QStringLiteral("password"))) {
            out.password = val;
        } else if (includeTotp && out.totp.isEmpty() && type == QStringLiteral("OTP")) {
            // Only extract strictly numeric live TOTP code (never the otpauth:// value!).
            QString const totp = extractCleanTotpDigits(fObj.value(QStringLiteral("totp")).toString());
            if (!totp.isEmpty())
                out.totp = totp;
        }
    }
    return out.hasLoginSecret() || (includeTotp && out.hasTotpSecret());
}

bool CredentialBackends::entriesFromSecretServiceMetadata(
    QVector<SecretServiceItemMeta> const& items,
    QVector<CredentialEntry>& out)
{
    out.clear();
    out.reserve(items.size());

    for (SecretServiceItemMeta const& meta : items) {
        if (!SecretServiceClient::isValidSecretServiceObjectPath(meta.objectPath))
            continue;
        if (!CredentialMatcher::isValidItemId(meta.objectPath))
            continue;
        // RAV-130: Ravel's own keys are not logins to offer or fill.
        if (meta.attributes.value(QString::fromLatin1(SecretServiceClient::kOwnAppAttribute)) == QLatin1String(SecretServiceClient::kOwnAppName))
            continue;

        QStringList hosts;
        QString username;

        for (auto it = meta.attributes.constBegin(); it != meta.attributes.constEnd(); ++it) {
            QString const lowerKey = it.key().trimmed().toLower();
            QString const val = it.value().trimmed();
            if (val.isEmpty())
                continue;

            if (lowerKey == QStringLiteral("origin_url")
                || lowerKey == QStringLiteral("url")
                || lowerKey == QStringLiteral("origin")
                || lowerKey == QStringLiteral("server")
                || lowerKey == QStringLiteral("host")
                || lowerKey == QStringLiteral("domain")
                || lowerKey == QStringLiteral("service")) {
                appendNormalizedHost(hosts, val);
            } else if (username.isEmpty()
                && (lowerKey == QStringLiteral("username_value")
                    || lowerKey == QStringLiteral("username")
                    || lowerKey == QStringLiteral("user")
                    || lowerKey == QStringLiteral("account")
                    || lowerKey == QStringLiteral("login"))) {
                username = val;
            }
        }

        if (hosts.isEmpty())
            continue;

        CredentialEntry entry;
        entry.providerId = QStringLiteral("secret-service");
        entry.providerName = QStringLiteral("Linux Secret Store");
        entry.itemId = meta.objectPath;
        entry.title = !meta.label.isEmpty() ? meta.label : hosts.first();
        entry.username = username;
        entry.hosts = std::move(hosts);
        entry.hasTotp = false;
        out.append(std::move(entry));
    }

    return true;
}

bool CredentialBackends::parseBitwardenListOutput(QByteArray const& rawBytes, QVector<CredentialEntry>& out)
{
    out.clear();
    QByteArray const trimmed = rawBytes.trimmed();
    if (trimmed.isEmpty())
        return true;

    // 1. JSON output from `rbw list --raw`
    if (trimmed.startsWith('[')) {
        QJsonParseError err {};
        QJsonDocument const doc = QJsonDocument::fromJson(trimmed, &err);
        if (err.error != QJsonParseError::NoError || !doc.isArray())
            return false;

        for (QJsonValue const& val : doc.array()) {
            if (!val.isObject())
                continue;
            QJsonObject const obj = val.toObject();
            QString const id = obj.value(QStringLiteral("id")).toString().trimmed();
            if (!CredentialMatcher::isValidItemId(id))
                continue;

            CredentialEntry entry;
            entry.providerId = QStringLiteral("bitwarden");
            entry.providerName = QStringLiteral("Bitwarden");
            entry.itemId = id;
            entry.title = obj.value(QStringLiteral("name")).toString().trimmed();
            entry.username = obj.value(QStringLiteral("user")).toString().trimmed();
            entry.hasTotp = obj.value(QStringLiteral("totp")).toBool(false);

            QJsonArray const uris = obj.value(QStringLiteral("uris")).toArray();
            for (QJsonValue const& u : uris) {
                if (u.isString())
                    appendNormalizedHost(entry.hosts, u.toString());
                else if (u.isObject())
                    appendNormalizedHost(entry.hosts, u.toObject().value(QStringLiteral("uri")).toString());
            }
            if (entry.hosts.isEmpty() && entry.title.contains(QLatin1Char('.')))
                appendNormalizedHost(entry.hosts, entry.title);
            if (entry.hosts.isEmpty())
                continue;
            if (entry.title.isEmpty())
                entry.title = entry.hosts.first();
            out.append(std::move(entry));
        }
        return true;
    }

    // 2. Tab-separated fallback (`rbw list --fields id,name,user`)
    QString const text = QString::fromUtf8(trimmed);
    for (QString const& line : text.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        QStringList const cols = line.split(QLatin1Char('\t'));
        if (cols.size() < 2)
            continue;
        QString const id = cols.at(0).trimmed();
        if (!CredentialMatcher::isValidItemId(id))
            continue;
        QString const name = cols.at(1).trimmed();
        QString const user = cols.size() >= 3 ? cols.at(2).trimmed() : QString();

        CredentialEntry entry;
        entry.providerId = QStringLiteral("bitwarden");
        entry.providerName = QStringLiteral("Bitwarden");
        entry.itemId = id;
        entry.title = name;
        entry.username = user;
        appendNormalizedHost(entry.hosts, name);
        if (entry.hosts.isEmpty())
            continue;
        out.append(std::move(entry));
    }
    return true;
}

bool CredentialBackends::parseBitwardenGetOutput(QByteArray const& rawBytes, CredentialSecret& out)
{
    out.wipe();
    QByteArray const trimmed = rawBytes.trimmed();
    if (trimmed.isEmpty())
        return false;

    if (trimmed.startsWith('{')) {
        QJsonParseError err {};
        QJsonDocument const doc = QJsonDocument::fromJson(trimmed, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject())
            return false;
        QJsonObject const root = doc.object();
        QJsonObject const data = root.value(QStringLiteral("data")).isObject()
            ? root.value(QStringLiteral("data")).toObject()
            : root;
        out.username = data.value(QStringLiteral("username")).toString();
        out.password = data.value(QStringLiteral("password")).toString();
        // SECURITY (M3): NEVER populate out.totp from `rbw get --raw` data.totp,
        // which holds the Base32 secret seed rather than a 6-digit TOTP code.
        // Bitwarden TOTP codes come strictly from `rbw code -- <itemId>` on totpOnly.
        return out.hasLoginSecret();
    }

    QString text = QString::fromUtf8(rawBytes);
    while (text.endsWith(QLatin1Char('\n')) || text.endsWith(QLatin1Char('\r')))
        text.chop(1);
    out.password = text;
    secureWipeQString(text);
    return !out.password.isEmpty();
}

bool CredentialBackends::parseKeepassxcListOutput(QByteArray const& rawBytes, QVector<CredentialEntry>& out)
{
    out.clear();
    QString const text = QString::fromUtf8(rawBytes);
    for (QString const& rawLine : text.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        QString const entryPath = rawLine.trimmed();
        if (entryPath.isEmpty() || entryPath.endsWith(QLatin1Char('/')))
            continue;
        if (!CredentialMatcher::isValidItemId(entryPath))
            continue;

        QStringList const segments = entryPath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if (segments.isEmpty())
            continue;

        CredentialEntry entry;
        entry.providerId = QStringLiteral("keepassxc");
        entry.providerName = QStringLiteral("KeePassXC");
        entry.itemId = entryPath;
        entry.title = segments.last();
        for (QString const& seg : segments) {
            if (seg.contains(QLatin1Char('.')))
                appendNormalizedHost(entry.hosts, seg);
        }
        if (entry.hosts.isEmpty())
            continue;
        out.append(std::move(entry));
    }
    return true;
}

bool CredentialBackends::parseKeepassxcShowOutput(QByteArray const& rawBytes, CredentialSecret& out, bool includeTotp)
{
    out.wipe();
    QString text = QString::fromUtf8(rawBytes);
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    for (QString const& line : text.split(QLatin1Char('\n'))) {
        if (line.startsWith(QStringLiteral("UserName:"))) {
            out.username = line.mid(QStringLiteral("UserName:").size()).trimmed();
        } else if (line.startsWith(QStringLiteral("Password:"))) {
            QString val = line.mid(QStringLiteral("Password:").size());
            if (val.startsWith(QLatin1Char(' ')))
                val.remove(0, 1);
            out.password = val;
            secureWipeQString(val);
        } else if (includeTotp && line.startsWith(QStringLiteral("TOTP:"))) {
            out.totp = extractCleanTotpDigits(line.mid(QStringLiteral("TOTP:").size()));
        }
    }
    secureWipeQString(text);
    return out.hasLoginSecret() || (includeTotp && out.hasTotpSecret());
}

bool CredentialBackends::listPassStoreDirectory(QString const& storeDir, QVector<CredentialEntry>& out)
{
    out.clear();
    QDir const root(storeDir);
    if (!root.exists())
        return true;

    QDirIterator it(storeDir, { QStringLiteral("*.gpg") }, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        QString const fullPath = it.next();
        QString rel = root.relativeFilePath(fullPath);
        if (rel.startsWith(QLatin1Char('.')) || rel.contains(QStringLiteral("/.")))
            continue;
        if (!rel.endsWith(QStringLiteral(".gpg")))
            continue;
        rel.chop(4);
        if (!CredentialMatcher::isValidItemId(rel))
            continue;

        QStringList const segs = rel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if (segs.isEmpty())
            continue;

        CredentialEntry entry;
        entry.providerId = QStringLiteral("pass");
        entry.providerName = QStringLiteral("pass");
        entry.itemId = rel;
        entry.title = segs.first();
        if (segs.size() >= 2)
            entry.username = segs.last();
        for (QString const& seg : segs) {
            if (seg.contains(QLatin1Char('.')))
                appendNormalizedHost(entry.hosts, seg);
        }
        if (entry.hosts.isEmpty())
            continue;
        out.append(std::move(entry));
    }
    return true;
}

bool CredentialBackends::parsePassShowOutput(QByteArray const& rawBytes, CredentialSecret& out)
{
    out.wipe();
    QString text = QString::fromUtf8(rawBytes);
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    QStringList const lines = text.split(QLatin1Char('\n'));
    if (lines.isEmpty()) {
        secureWipeQString(text);
        return false;
    }

    out.password = lines.first();
    for (qsizetype i = 1; i < lines.size(); ++i) {
        QString const& line = lines.at(i);
        qsizetype const colon = line.indexOf(QLatin1Char(':'));
        if (colon <= 0)
            continue;
        QString const key = line.left(colon).trimmed().toLower();
        QString const val = line.mid(colon + 1).trimmed();
        if (out.username.isEmpty()
            && (key == QStringLiteral("username")
                || key == QStringLiteral("login")
                || key == QStringLiteral("user")
                || key == QStringLiteral("email"))) {
            out.username = val;
        }
    }
    secureWipeQString(text);
    return out.hasLoginSecret();
}

QString CredentialBackends::keepassxcDatabasePath()
{
    QString db = QString::fromLocal8Bit(qgetenv("RAVEL_KEEPASSXC_DB")).trimmed();
    if (db.isEmpty())
        db = QString::fromLocal8Bit(qgetenv("KEEPASSXC_DB")).trimmed();
    if (db.startsWith(QStringLiteral("~/")))
        db = QDir::homePath() + db.mid(1);
    return db;
}

QString CredentialBackends::passStoreDirectory()
{
    QString dir = QString::fromLocal8Bit(qgetenv("PASSWORD_STORE_DIR")).trimmed();
    if (dir.isEmpty())
        dir = QDir::homePath() + QStringLiteral("/.password-store");
    else if (dir.startsWith(QStringLiteral("~/")))
        dir = QDir::homePath() + dir.mid(1);
    return dir;
}

bool CredentialBackends::listEntriesForBackend(
    QString const& providerId,
    QString const& programPath,
    QVector<CredentialEntry>& out,
    QString& errorOut,
    std::shared_ptr<SecretServiceClient> const& secretServiceClient)
{
    out.clear();
    errorOut.clear();

    if (providerId == QStringLiteral("1password")) {
        QByteArray stdoutBuf;
        bool const ok = runTool(
            providerId,
            programPath,
            { QStringLiteral("item"), QStringLiteral("list"), QStringLiteral("--categories"), QStringLiteral("Login"), QStringLiteral("--format"), QStringLiteral("json") },
            stdoutBuf,
            errorOut,
            kOnePasswordTimeoutMs,
            kMaxListStdoutBytes);
        if (!ok)
            return false;
        bool const parsed = parseOnePasswordListJson(stdoutBuf, out);
        secureWipeByteArray(stdoutBuf);
        if (!parsed)
            errorOut = QStringLiteral("Could not read 1Password login list.");
        return parsed;
    }

    if (providerId == QStringLiteral("secret-service")) {
        auto client = secretServiceClient ? secretServiceClient : SecretServiceClient::createDefault();
        QVector<SecretServiceItemMeta> metaItems;
        if (!client->searchAllItemMetadata(metaItems, errorOut))
            return false;
        return entriesFromSecretServiceMetadata(metaItems, out);
    }

    if (providerId == QStringLiteral("bitwarden")) {
        QByteArray stdoutBuf;
        bool const ok = runTool(
            providerId,
            programPath,
            { QStringLiteral("list"), QStringLiteral("--raw") },
            stdoutBuf,
            errorOut,
            kDefaultTimeoutMs,
            kMaxListStdoutBytes);
        if (!ok)
            return false;
        bool const parsed = parseBitwardenListOutput(stdoutBuf, out);
        secureWipeByteArray(stdoutBuf);
        if (!parsed)
            errorOut = QStringLiteral("Could not read Bitwarden login list.");
        return parsed;
    }

    if (providerId == QStringLiteral("keepassxc")) {
        QString const dbPath = keepassxcDatabasePath();
        if (dbPath.isEmpty() || !QFileInfo::exists(dbPath)) {
            errorOut = QStringLiteral("KeePassXC database path not configured (set KEEPASSXC_DB).");
            return false;
        }
        QByteArray stdoutBuf;
        bool const ok = runTool(
            providerId,
            programPath,
            { QStringLiteral("ls"), QStringLiteral("--recursive"), QStringLiteral("--flatten"), QStringLiteral("--"), dbPath },
            stdoutBuf,
            errorOut,
            kDefaultTimeoutMs,
            kMaxStdoutBytes);
        if (!ok)
            return false;
        bool const parsed = parseKeepassxcListOutput(stdoutBuf, out);
        secureWipeByteArray(stdoutBuf);
        return parsed;
    }

    if (providerId == QStringLiteral("pass"))
        return listPassStoreDirectory(passStoreDirectory(), out);

    errorOut = QStringLiteral("Unsupported password manager.");
    return false;
}

bool CredentialBackends::fetchSecretForBackend(
    QString const& providerId,
    QString const& programPath,
    QString const& itemId,
    bool totpOnly,
    QString const& cachedUsername,
    CredentialSecret& out,
    QString& errorOut,
    std::shared_ptr<SecretServiceClient> const& secretServiceClient)
{
    out.wipe();
    errorOut.clear();

    if (!CredentialMatcher::isValidItemId(itemId)) {
        errorOut = QStringLiteral("Invalid credential identifier.");
        return false;
    }

    if (providerId == QStringLiteral("1password")) {
        QByteArray stdoutBuf;
        if (totpOnly) {
            bool const ok = runTool(
                providerId,
                programPath,
                { QStringLiteral("item"), QStringLiteral("get"), QStringLiteral("--otp"), QStringLiteral("--"), itemId },
                stdoutBuf,
                errorOut,
                kOnePasswordTimeoutMs,
                kMaxSecretStdoutBytes);
            if (!ok)
                return false;
            out.totp = extractCleanTotpDigits(QString::fromUtf8(stdoutBuf));
            secureWipeByteArray(stdoutBuf);
            if (out.totp.isEmpty()) {
                errorOut = QStringLiteral("No one-time code available for this login.");
                return false;
            }
            return true;
        }
        bool const ok = runTool(
            providerId,
            programPath,
            { QStringLiteral("item"), QStringLiteral("get"), QStringLiteral("--format"), QStringLiteral("json"), QStringLiteral("--"), itemId },
            stdoutBuf,
            errorOut,
            kOnePasswordTimeoutMs,
            kMaxSecretStdoutBytes);
        if (!ok)
            return false;
        bool const parsed = parseOnePasswordItemJson(stdoutBuf, out, /*includeTotp=*/false);
        secureWipeByteArray(stdoutBuf);
        if (!parsed)
            errorOut = QStringLiteral("Could not read login secret from 1Password.");
        return parsed;
    }

    if (providerId == QStringLiteral("secret-service")) {
        if (totpOnly) {
            errorOut = QStringLiteral("Linux Secret Store does not provide one-time codes for this item.");
            return false;
        }
        auto client = secretServiceClient ? secretServiceClient : SecretServiceClient::createDefault();
        QByteArray secretBytes;
        bool wasLocked = false;
        bool const ok = client->fetchSingleItemSecret(itemId, secretBytes, wasLocked, errorOut);
        if (!ok) {
            secureWipeByteArray(secretBytes);
            return false;
        }
        QString pw = QString::fromUtf8(secretBytes);
        secureWipeByteArray(secretBytes);
        out.username = cachedUsername;
        out.password = pw;
        secureWipeQString(pw);
        return !out.password.isEmpty();
    }

    if (providerId == QStringLiteral("bitwarden")) {
        QByteArray stdoutBuf;
        if (totpOnly) {
            bool const ok = runTool(
                providerId,
                programPath,
                { QStringLiteral("code"), QStringLiteral("--"), itemId },
                stdoutBuf,
                errorOut,
                kDefaultTimeoutMs,
                kMaxSecretStdoutBytes);
            if (!ok)
                return false;
            out.totp = extractCleanTotpDigits(QString::fromUtf8(stdoutBuf));
            secureWipeByteArray(stdoutBuf);
            if (out.totp.isEmpty()) {
                errorOut = QStringLiteral("No one-time code available for this login.");
                return false;
            }
            return true;
        }
        bool const ok = runTool(
            providerId,
            programPath,
            { QStringLiteral("get"), QStringLiteral("--raw"), QStringLiteral("--"), itemId },
            stdoutBuf,
            errorOut,
            kDefaultTimeoutMs,
            kMaxSecretStdoutBytes);
        if (!ok)
            return false;
        bool const parsed = parseBitwardenGetOutput(stdoutBuf, out);
        secureWipeByteArray(stdoutBuf);
        return parsed;
    }

    if (providerId == QStringLiteral("keepassxc")) {
        QString const dbPath = keepassxcDatabasePath();
        if (dbPath.isEmpty() || !QFileInfo::exists(dbPath)) {
            errorOut = QStringLiteral("KeePassXC database path not configured.");
            return false;
        }
        QByteArray stdoutBuf;
        QStringList const args = totpOnly
            ? QStringList { QStringLiteral("show"), QStringLiteral("--totp"), QStringLiteral("--"), dbPath, itemId }
            : QStringList { QStringLiteral("show"), QStringLiteral("--show-protected"), QStringLiteral("--"), dbPath, itemId };
        bool const ok = runTool(providerId, programPath, args, stdoutBuf, errorOut, kDefaultTimeoutMs, kMaxSecretStdoutBytes);
        if (!ok)
            return false;
        if (totpOnly) {
            out.totp = extractCleanTotpDigits(QString::fromUtf8(stdoutBuf));
            secureWipeByteArray(stdoutBuf);
            if (out.totp.isEmpty()) {
                errorOut = QStringLiteral("No one-time code available for this login.");
                return false;
            }
            return true;
        }
        bool const parsed = parseKeepassxcShowOutput(stdoutBuf, out, /*includeTotp=*/false);
        secureWipeByteArray(stdoutBuf);
        return parsed;
    }

    if (providerId == QStringLiteral("pass")) {
        QByteArray stdoutBuf;
        if (totpOnly) {
            bool const ok = runTool(
                providerId,
                programPath,
                { QStringLiteral("otp"), QStringLiteral("--"), itemId },
                stdoutBuf,
                errorOut,
                kDefaultTimeoutMs,
                kMaxSecretStdoutBytes);
            if (!ok)
                return false;
            out.totp = extractCleanTotpDigits(QString::fromUtf8(stdoutBuf));
            secureWipeByteArray(stdoutBuf);
            if (out.totp.isEmpty()) {
                errorOut = QStringLiteral("No one-time code available for this login.");
                return false;
            }
            return true;
        }
        bool const ok = runTool(
            providerId,
            programPath,
            { QStringLiteral("show"), QStringLiteral("--"), itemId },
            stdoutBuf,
            errorOut,
            kDefaultTimeoutMs,
            kMaxSecretStdoutBytes);
        if (!ok)
            return false;
        bool const parsed = parsePassShowOutput(stdoutBuf, out);
        secureWipeByteArray(stdoutBuf);
        return parsed;
    }

    errorOut = QStringLiteral("Unsupported password manager.");
    return false;
}

}
