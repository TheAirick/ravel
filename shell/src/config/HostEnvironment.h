#pragma once

// RAV-58 bug 1: off NixOS, the ravel-portable package points libglvnd, the Vulkan loader, VA-API
// and Mesa at the Mesa it ships (shell/src/main.cpp, apply_gl_driver_env). Those variables are for
// Ravel and its Ladybird helpers only. A program Ravel starts on the host (another browser, a
// context action, a password manager CLI, the rules editor, a file opened with xdg-open, or Ravel
// restarting itself after an update) must get the user's own values back: a host app that loaded
// Nix's Mesa would mix two C libraries and could crash.
//
// Every launch goes through this header: startDetached() and openUrl() for Qt launches, Envp for
// posix_spawn. ravel-actions-tests checks each launch path and that no other spawn call exists.
//
// Header-only on purpose, so every target that compiles a launcher gets it without new sources.

#include "credentials/SecretBytes.h"
#include <map>
#include <QByteArray>
#include <QDesktopServices>
#include <QDir>
#include <QCoreApplication>
#include <QFileInfo>
#include <QFile>
#include <QList>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QString>
#include <QUrl>

#if defined(RAVEL_HAS_QT_DBUS)
#    include <QDBusConnection>
#    include <QDBusMessage>
#    include <QDBusUnixFileDescriptor>
#    include <QVariantMap>
#endif

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <sched.h>
#include <sys/resource.h>
#ifdef __linux__
#    include <sys/prctl.h>
#endif
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

extern "C" char** environ;

namespace Ravel::HostEnvironment {

struct SavedVariable {
    QByteArray name;
    bool wasSet { false };
    QByteArray value;
};

inline QList<SavedVariable>& savedVariables()
{
    // Never destroyed: detached threads (password managers, context actions) may still be starting a
    // program when Ravel exits.
    static auto& saved = *new QList<SavedVariable>;
    return saved;
}

inline void rememberUsersOwn(char const* name)
{
    auto& saved = savedVariables();
    for (auto const& v : saved) {
        if (v.name == name)
            return;
    }
    saved.append({ QByteArray(name), qEnvironmentVariableIsSet(name), qgetenv(name) });
}

// Sets NAME=value for this process (and the Ladybird helpers it starts), remembering what the
// user had. Call before any thread starts (main() does it first thing).
inline void setForRavelOnly(char const* name, QByteArray const& value)
{
    rememberUsersOwn(name);
    qputenv(name, value);
}

// RAV-224: the XDG rules say to ignore a folder variable that isn't a full path. Ravel's engine
// refuses one and Qt uses it, relative to wherever Ravel was started. So take such a variable out of
// this process: Ravel, Qt and the engine then all use the usual folder. Host programs still get the
// user's own value. Says so once per variable, on stderr: files may be waiting in the other folder,
// and Ravel neither looks for them nor moves them. Same calling rule as setForRavelOnly.
inline void ignoreRelativeXdgFolders()
{
    for (auto const& [name, usual] : { std::pair { "XDG_CONFIG_HOME", "/.config" }, { "XDG_DATA_HOME", "/.local/share" },
             { "XDG_STATE_HOME", "/.local/state" }, { "XDG_CACHE_HOME", "/.cache" } }) {
        QByteArray const value = qgetenv(name);
        if (value.isEmpty() || value.startsWith('/'))
            continue;
        QByteArray shown = value;
        std::ranges::replace_if(shown, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; }, '?');
        std::cerr << "ravel-shell: ignored " << name << "=\"" << shown.constData()
                  << "\" because it isn't a full path (one that starts with /). Using "
                  << QFile::encodeName(QDir::homePath()).constData() << usual << " instead.\n";
        rememberUsersOwn(name);
        qunsetenv(name);
    }
}

// Reads NAME and removes it from this process, so neither the Ladybird helpers nor host programs
// see it. For RAVEL_FALLBACK_GL_DRIVER_DIR, which ravel-portable's wrapper sets: a Ravel restarted
// through that wrapper after an update must get the new package's Mesa, not this one's.
inline QByteArray takeForRavel(char const* name)
{
    QByteArray const value = qgetenv(name);
    qunsetenv(name);
    return value;
}

// True when Ravel changed its own environment this way.
inline bool changed()
{
    return !savedVariables().isEmpty();
}

// Puts the user's own values back into ENV (removing what they never had).
inline void restore(QProcessEnvironment& env)
{
    for (auto const& v : savedVariables()) {
        QString const name = QString::fromLatin1(v.name);
        if (v.wasSet)
            env.insert(name, QString::fromLocal8Bit(v.value));
        else
            env.remove(name);
    }
}

inline bool secretName(QByteArray const& name)
{
    return name.startsWith("OP_") || name.startsWith("AWS_") || name.endsWith("_API_KEY")
        || name == "BW_SESSION" || name == "GH_TOKEN" || name == "GITHUB_TOKEN"
        || name == "SSH_AUTH_SOCK" || name == "GNUPGHOME" || name == "RAVEL_KEEPASSXC_DB"
        || name == "KEEPASSXC_DB" || name == "PASSWORD_STORE_DIR";
}

inline QByteArray backendFor(QByteArray const& name)
{
    if (name == "OP_SERVICE_ACCOUNT_TOKEN" || name == "OP_CONNECT_TOKEN")
        return "1password";
    if (name == "BW_SESSION")
        return "bitwarden";
    if (name == "RAVEL_KEEPASSXC_DB" || name == "KEEPASSXC_DB")
        return "keepassxc";
    if (name == "PASSWORD_STORE_DIR")
        return "pass";
    return {};
}

inline auto& backendVariables()
{
    static std::map<QByteArray, SecretBytes> vars;
    return vars;
}

inline void scrubSecrets()
{
    QList<QByteArray> remove;
    for (char** entry = environ; *entry; ++entry) {
        auto* eq = std::strchr(*entry, '=');
        if (!eq)
            continue;
        QByteArray name(*entry, eq - *entry);
        if (!secretName(name))
            continue;
        if (!backendFor(name).isEmpty())
            backendVariables().try_emplace(name, QByteArrayView(eq + 1));
        // unsetenv alone leaves the original bytes visible in /proc/self/environ.
        ::explicit_bzero(eq + 1, std::strlen(eq + 1));
        remove.append(name);
    }
    for (auto const& name : remove)
        ::unsetenv(name.constData());
}

inline QByteArray backendPath(QByteArray const& name)
{
    auto const& vars = backendVariables();
    auto const it = vars.find(name);
    return it == vars.end() ? qgetenv(name.constData()) : it->second.borrowed();
}

// The environment for a program started on the host: this process's, minus Ravel's own drivers.
inline QProcessEnvironment forHostPrograms()
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    restore(env);
    for (auto const& key : env.keys()) {
        if (secretName(key.toLatin1()))
            env.remove(key);
    }
    return env;
}

// The envp for posix_spawn/execve of a host program: environ itself when Ravel changed nothing,
// else forHostPrograms(). Keep the object alive until the spawn call returns.
class Envp {
public:
    explicit Envp(QString const& provider = {})
    {
        auto const env = forHostPrograms();
        for (auto const& key : env.keys()) {
            if (!provider.isNull() && key != "HOME" && key != "PATH" && !key.startsWith("XDG_")
                && key != "DISPLAY" && key != "WAYLAND_DISPLAY" && key != "DBUS_SESSION_BUS_ADDRESS")
                continue;
            m_storage.push_back((key + '=' + env.value(key)).toLocal8Bit());
        }
        for (auto const& [name, value] : backendVariables()) {
            if (backendFor(name) == provider.toLatin1()) {
                QByteArray line = name + '=';
                line.append(value.data(), value.size());
                m_storage.push_back(std::move(line));
            }
        }
        m_pointers.reserve(m_storage.size() + 1);
        for (QByteArray& entry : m_storage)
            m_pointers.push_back(entry.data());
        m_pointers.push_back(nullptr);
    }
    ~Envp()
    {
        for (auto& line : m_storage)
            ::explicit_bzero(line.data(), line.size());
    }
    char** get() { return m_pointers.empty() ? environ : m_pointers.data(); }

private:
    std::vector<QByteArray> m_storage;
    std::vector<char*> m_pointers;
};

// RAV-48 review: Ravel raises its own soft open-file limit to the hard limit (RAV-56, up to about a
// million). A program it starts must get the limit it would have had: programs that use select()
// break on descriptors above 1023, and some close every possible descriptor before they exec.
// main() records the soft limit it found (0 = it changed nothing).
inline rlim_t& originalFileLimit()
{
    static rlim_t soft = 0;
    return soft;
}

inline void rememberOriginalFileLimit(quint64 soft)
{
    originalFileLimit() = static_cast<rlim_t>(soft);
}

// In a child between fork and exec (QProcess's child process modifier): system calls only.
inline void restoreFileLimitInChild() noexcept
{
    rlim_t const soft = originalFileLimit();
    struct rlimit lim {};
    if (soft == 0 || ::getrlimit(RLIMIT_NOFILE, &lim) != 0 || lim.rlim_cur <= soft)
        return;
    lim.rlim_cur = soft;
    ::setrlimit(RLIMIT_NOFILE, &lim);
}

// For a posix_spawn()ed host program (posix_spawn has no limit attribute): lowers its soft limit
// right after the spawn returns, microseconds after it started.
inline void restoreFileLimitOf(pid_t pid)
{
    rlim_t const soft = originalFileLimit();
    struct rlimit lim {};
    if (soft == 0 || pid <= 1 || ::prlimit(pid, RLIMIT_NOFILE, nullptr, &lim) != 0 || lim.rlim_cur <= soft)
        return;
    lim.rlim_cur = soft;
    ::prlimit(pid, RLIMIT_NOFILE, &lim, nullptr);
}

// RAV-98 (S5): Ravel disables core dumps for itself and every Ladybird helper it starts so a
// crashed Sandboxed renderer never leaves session cookies or page text in systemd-coredump.
// We lower RLIMIT_CORE's soft limit to 0 while keeping rlim_max so host programs Ravel launches
// can get the user's original soft limit back. Set RAVEL_ALLOW_CORE_DUMPS=1 to keep dumps on.
struct SavedCoreLimit {
    bool changed { false };
    rlim_t soft { 0 };
};

inline SavedCoreLimit& originalCoreLimit()
{
    static SavedCoreLimit saved;
    return saved;
}

inline void rememberOriginalCoreLimit(rlim_t soft)
{
    originalCoreLimit() = { true, soft };
}

inline void clearOriginalCoreLimit()
{
    originalCoreLimit() = { false, 0 };
}

inline bool disableCoreDumpsForRavel()
{
    char const* allow = std::getenv("RAVEL_ALLOW_CORE_DUMPS");
    if (allow && std::strcmp(allow, "1") == 0)
        return false;
    struct rlimit lim {};
    if (::getrlimit(RLIMIT_CORE, &lim) != 0) {
        struct rlimit const zero { 0, 0 };
        return ::setrlimit(RLIMIT_CORE, &zero) == 0;
    }
    if (lim.rlim_cur == 0)
        return true;
    rlim_t const prevSoft = lim.rlim_cur;
    lim.rlim_cur = 0;
    if (::setrlimit(RLIMIT_CORE, &lim) != 0)
        return false;
    rememberOriginalCoreLimit(prevSoft);
    return true;
}

// In a child between fork and exec (QProcess's child process modifier): async-signal-safe syscalls only.
inline void restoreCoreLimitInChild() noexcept
{
    SavedCoreLimit const saved = originalCoreLimit();
    struct rlimit lim {};
    if (!saved.changed || ::getrlimit(RLIMIT_CORE, &lim) != 0)
        return;
    rlim_t const target = (saved.soft == RLIM_INFINITY || saved.soft > lim.rlim_max)
        ? lim.rlim_max
        : saved.soft;
    if (lim.rlim_cur == target)
        return;
    lim.rlim_cur = target;
    ::setrlimit(RLIMIT_CORE, &lim);
}

inline void restoreCoreLimitOf(pid_t pid)
{
    SavedCoreLimit const saved = originalCoreLimit();
    struct rlimit lim {};
    if (!saved.changed || pid <= 1 || ::prlimit(pid, RLIMIT_CORE, nullptr, &lim) != 0)
        return;
    rlim_t const target = (saved.soft == RLIM_INFINITY || saved.soft > lim.rlim_max)
        ? lim.rlim_max
        : saved.soft;
    if (lim.rlim_cur == target)
        return;
    lim.rlim_cur = target;
    ::prlimit(pid, RLIMIT_CORE, &lim, nullptr);
}

inline int& originalStderrFdSlot() noexcept
{
    static int fd = -1;
    return fd;
}

inline void rememberOriginalStderrFd(int fd) noexcept
{
    originalStderrFdSlot() = fd;
}

// In a child between fork and exec (QProcess's child process modifier): async-signal-safe syscalls only.
inline void restoreStderrInChild() noexcept
{
    int const fd = originalStderrFdSlot();
    if (fd >= 0 && fd != STDERR_FILENO)
        ::dup2(fd, STDERR_FILENO);
}

// RAV-270: what a terminal sends its programs when the session's first program ends (SIGHUP) and when
// one in the background reads from it or changes it (SIGTTIN, SIGTTOU). The first ends a program, the
// others stop all of Ravel, even if only a tool it runs did it. A restarted Ravel ignores them
// (startReplacement()), and so do its Ladybird helpers. Programs for the user get the usual handling.
inline constexpr int terminalSignals[] = { SIGHUP, SIGTTIN, SIGTTOU };

// In a child between fork and exec (QProcess's child process modifier): async-signal-safe syscalls only.
inline void restoreTerminalSignalsInChild() noexcept
{
    for (int const sig : terminalSignals)
        ::signal(sig, SIG_DFL);
}

inline void restoreHostLimitsInChild() noexcept
{
    restoreFileLimitInChild();
    restoreCoreLimitInChild();
    restoreStderrInChild();
    restoreTerminalSignalsInChild();
}

inline void restoreHostLimitsOf(pid_t pid)
{
    restoreFileLimitOf(pid);
    restoreCoreLimitOf(pid);
}

inline QString& launchWrapperPathStorage()
{
    static auto& stored = *new QString;
    return stored;
}

inline void setLaunchWrapperPath(QString const& path)
{
    launchWrapperPathStorage() = path;
}

inline QString launchWrapperPath()
{
    return launchWrapperPathStorage();
}

// Tests only: put this process's own variables back and forget them.
inline void resetForTesting()
{
    for (auto const& v : savedVariables()) {
        if (v.wasSet)
            qputenv(v.name.constData(), v.value);
        else
            qunsetenv(v.name.constData());
    }
    savedVariables().clear();
    launchWrapperPathStorage().clear();
}

inline void restoreHostLimitsForDetachedAppInChild() noexcept
{
    restoreFileLimitInChild();
    restoreTerminalSignalsInChild();
}

// Resolves the packaged raveld worker binary. Uses the validated launch wrapper path recorded in
// main() (before takeForRavel unsets RAVEL_LAUNCH_WRAPPER) so Nix packages find raveld beside the
// outer wrapper, then falls back to appDir/raveld for non-Nix layouts.
inline QString resolvedSignedOutWorkerPath(QString const& appDir = QCoreApplication::applicationDirPath())
{
    QString const wrapper = launchWrapperPath();
    QString program;
    if (wrapper.startsWith('/')) {
        QString const besideWrapper = QFileInfo(wrapper).absolutePath() + QStringLiteral("/raveld");
        if (QFileInfo::exists(besideWrapper) || !QFileInfo::exists(appDir + QStringLiteral("/raveld")))
            program = besideWrapper;
    }
    if (program.isEmpty())
        program = appDir + QStringLiteral("/raveld");
#if RAVEL_BUILD_TESTS
    if (!QFileInfo::exists(program)) {
        auto const cli = qEnvironmentVariable("RAVEL_CLI_BIN");
        if (cli.startsWith('/')) {
            QString const sibling = QFileInfo(cli).absolutePath() + QStringLiteral("/raveld");
            if (QFileInfo::exists(sibling))
                program = sibling;
        }
    }
    if (!QFileInfo::exists(program)) {
        QString const devDaemon = QDir(appDir).filePath(QStringLiteral("../../target/debug/raveld"));
        if (QFileInfo::exists(devDaemon))
            program = QFileInfo(devDaemon).canonicalFilePath();
    }
#endif
    return program;
}

// Only launch the packaged worker. Never use a caller-supplied executable.
class SignedOutWorker final : public QProcess {
public:
    explicit SignedOutWorker(QObject* owner)
        : QProcess(owner)
    {
        setProgram(resolvedSignedOutWorkerPath());
        setArguments({ "--signed-out-worker" });
        pid_t const parentPid = ::getpid();
        setChildProcessModifier([parentPid]() noexcept {
            restoreFileLimitInChild();
#ifdef __linux__
            if (::prctl(PR_SET_PDEATHSIG, SIGKILL, 0L, 0L, 0L) != 0 || ::getppid() != parentPid)
                ::_exit(127);
#else
            Q_UNUSED(parentPid);
#endif
        });
        auto const host = forHostPrograms();
        QProcessEnvironment env;
        for (auto const& name : { "PATH", "SSL_CERT_FILE", "http_proxy", "https_proxy", "all_proxy", "HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY" }) {
            if (host.contains(name))
                env.insert(name, host.value(name));
        }
#if RAVEL_BUILD_TESTS
        if (QString const testAllow = qEnvironmentVariable("RAVEL_EGRESS_TEST_ALLOW"); !testAllow.isEmpty())
            env.insert("RAVEL_EGRESS_TEST_ALLOW", testAllow);
#endif
        env.insert("RAVEL_SHELL_BIN", QCoreApplication::applicationFilePath());
        setProcessEnvironment(env);
        setStandardErrorFile(nullDevice());
    }
};

// QProcess::startDetached(program, args, workDir) with the host environment.
// The child gets the user's open-file and core-dump limits back (restoreHostLimitsInChild).
// When detachStdio is true (external desktop app launch), stdio is redirected to /dev/null so
// launched apps never inherit Ravel's pipes or block headless callers. When customEnv is
// provided, that explicit child environment is applied directly (zero wrapper re-execution).
inline bool startDetached(
    QString const& program,
    QStringList const& args,
    QString const& workDir = QString(),
    bool detachStdio = false,
    QProcessEnvironment const* customEnv = nullptr)
{
    QProcess proc;
    proc.setProgram(program);
    proc.setArguments(args);
    if (!workDir.isEmpty())
        proc.setWorkingDirectory(workDir);
    if (customEnv)
        proc.setProcessEnvironment(*customEnv);
    else
        proc.setProcessEnvironment(forHostPrograms());
    if (detachStdio) {
        proc.setStandardInputFile(QProcess::nullDevice());
        proc.setStandardOutputFile(QProcess::nullDevice());
        proc.setStandardErrorFile(QProcess::nullDevice());
        proc.setChildProcessModifier(restoreHostLimitsForDetachedAppInChild);
    } else {
        proc.setChildProcessModifier(restoreHostLimitsInChild);
    }
    return proc.startDetached();
}

// RAV-471: Detached external desktop app launch with clean host environment (or validated explicit
// child environment), restored limits and terminal signals, and stdio attached to /dev/null.
inline bool startDetachedExternalApp(
    QString const& program,
    QStringList const& args,
    QString const& workDir = QString(),
    QProcessEnvironment const* customEnv = nullptr)
{
    return startDetached(program, args, workDir, /*detachStdio=*/true, customEnv);
}

// RAV-270: starts PROGRAM as this Ravel's replacement (a restart after an update). To everyone else it
// looks as if it was opened the way this one was: same session, process group, terminal and parent
// process, and so does the replacement's own replacement. Not startDetached(): that puts a program in
// the session of a helper that ends at once, with no terminal. 1Password turned every Ravel started
// like that away, until it was opened by hand. Which part it minds is not public; its docs say it goes
// by "the current tty, plus the start time"
// (https://developer.1password.com/docs/cli/app-integration-security/).
//
// Two cases can't stay the same, because the terminal goes when the session's first program ends: this
// Ravel is that program (the replacement gets a session of its own, without a terminal), or a script
// that ends with this Ravel is. 1Password may still refuse the replacement there, but it runs.
//
// False if it didn't start.
inline bool startReplacement(QString const& program, QProcessEnvironment const& env, QString const& argv0 = {})
{
    QByteArray path = QFile::encodeName(program);
    QByteArray launchName = argv0.isEmpty() ? path : QFile::encodeName(argv0);
    char* const argv[] = { launchName.data(), nullptr };
    std::vector<QByteArray> storage;
    for (QString const& name : env.keys()) {
        // A value we didn't change goes on byte for byte: it may not be valid text.
        QByteArray const raw = qgetenv(name.toLocal8Bit().constData());
        QString const value = env.value(name);
        storage.push_back(name.toLocal8Bit() + '=' + (QString::fromLocal8Bit(raw) == value ? raw : value.toLocal8Bit()));
    }
    std::vector<char*> envp;
    envp.reserve(storage.size() + 1);
    for (QByteArray& entry : storage)
        envp.push_back(entry.data());
    envp.push_back(nullptr);

    int errorPipe[2] = { -1, -1 }; // closed by a successful exec, else carries errno
    if (::pipe2(errorPipe, O_CLOEXEC) != 0)
        return false;
    // The first process of a session takes the session down with it, so its replacement needs its own.
    bool const leadsSession = ::getsid(0) == ::getpid();

    // No handler of ours may run in the child before it becomes the new program.
    sigset_t all;
    sigset_t before;
    ::sigfillset(&all);
    ::pthread_sigmask(SIG_SETMASK, &all, &before);
    // Like fork(), but the child gets our parent instead of us. Not allowed for a container's first process.
    auto pid = static_cast<pid_t>(::syscall(SYS_clone, CLONE_PARENT | SIGCHLD, nullptr, nullptr, nullptr, 0));
    bool ourChild = false;
    if (pid < 0) {
        pid = static_cast<pid_t>(::syscall(SYS_clone, SIGCHLD, nullptr, nullptr, nullptr, 0));
        ourChild = pid > 0;
    }
    if (pid == 0) { // system calls only: other threads may have held any lock
        if (leadsSession)
            ::setsid();
        restoreHostLimitsInChild();
        for (int sig = 1; sig < NSIG; ++sig) { // our handlers go before signals are let in again
            struct sigaction action {};
            if (::sigaction(sig, nullptr, &action) == 0 && action.sa_handler != SIG_IGN && action.sa_handler != SIG_DFL)
                ::signal(sig, SIG_DFL);
        }
        ::signal(SIGPIPE, SIG_DFL);
        for (int const sig : terminalSignals)
            ::signal(sig, SIG_IGN);
        ::sigprocmask(SIG_SETMASK, &before, nullptr);
        ::execve(path.constData(), argv, envp.data());
        int const error = errno;
        [[maybe_unused]] ssize_t const written = ::write(errorPipe[1], &error, sizeof(error));
        ::_exit(127);
    }
    ::pthread_sigmask(SIG_SETMASK, &before, nullptr);
    ::close(errorPipe[1]);
    int error = 0;
    ssize_t got = 0;
    if (pid > 0) {
        do {
            got = ::read(errorPipe[0], &error, sizeof(error));
        } while (got < 0 && errno == EINTR);
    }
    ::close(errorPipe[0]);
    if (ourChild && got > 0)
        ::waitpid(pid, nullptr, 0);
    return pid > 0 && got == 0;
}

// Ravel's environment is the user's own: Qt's launcher (the portal inside Flatpak/Snap, else
// xdg-open, else a browser it starts itself). Only openUrl() calls this, and only then.
// Counts its calls so the tests can check openUrl() never reaches it while Ravel's variables are
// set (headless, Qt's offscreen platform has no launcher, so a browser stub can't show it).
#ifdef RAVEL_UNIT_TESTS
inline int& qtLauncherCallsForTesting()
{
    static int calls = 0;
    return calls;
}
#endif

inline bool openUrlUnchanged(QUrl const& url)
{
#ifdef RAVEL_UNIT_TESTS
    ++qtLauncherCallsForTesting();
#endif
    return QDesktopServices::openUrl(url);
}

// xdg-desktop-portal's OpenURI over D-Bus: the portal service opens the URL or file, so nothing
// Ravel starts inherits its environment. Local files go through OpenFile with a file descriptor
// (OpenURI refuses file: URLs). False when there is no session bus, no portal, or it refused.
inline bool openUrlThroughPortal(QUrl const& url, int timeoutMs = 3000)
{
#if defined(RAVEL_HAS_QT_DBUS)
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return false;
    QString const service = QStringLiteral("org.freedesktop.portal.Desktop");
    QString const path = QStringLiteral("/org/freedesktop/portal/desktop");
    QString const iface = QStringLiteral("org.freedesktop.portal.OpenURI");
    QDBusMessage call;
    if (url.isLocalFile()) {
        int const fd = ::open(QFile::encodeName(url.toLocalFile()).constData(), O_PATH | O_CLOEXEC);
        if (fd < 0)
            return false;
        QDBusUnixFileDescriptor const handle(fd); // dup()s it
        ::close(fd);
        call = QDBusMessage::createMethodCall(service, path, iface, QStringLiteral("OpenFile"));
        call << QString() << QVariant::fromValue(handle) << QVariantMap();
    } else {
        call = QDBusMessage::createMethodCall(service, path, iface, QStringLiteral("OpenURI"));
        call << QString() << url.toString(QUrl::FullyEncoded) << QVariantMap();
    }
    QDBusMessage const reply = bus.call(call, QDBus::Block, timeoutMs);
    return reply.type() == QDBusMessage::ReplyMessage;
#else
    Q_UNUSED(url);
    Q_UNUSED(timeoutMs);
    return false;
#endif
}

// QDesktopServices::openUrl, except when Ravel changed its environment or raised its open-file
// limit. Qt's launcher would then pass Ravel's variables (and limit) on, and with no xdg-open it
// starts firefox or google-chrome itself. So: xdg-open, else `gio open`, both with the host
// environment and the user's limit; else the desktop portal; else false (the caller says it
// couldn't open it). Never Qt's launcher.
inline bool openUrl(QUrl const& url)
{
    QString const target = url.isLocalFile() ? url.toLocalFile() : url.toString(QUrl::FullyEncoded);
    QString const xdgOpen = QStandardPaths::findExecutable(QStringLiteral("xdg-open"));
    if (!xdgOpen.isEmpty() && startDetachedExternalApp(xdgOpen, { target }))
        return true;
    QString const gio = QStandardPaths::findExecutable(QStringLiteral("gio"));
    if (!gio.isEmpty() && startDetachedExternalApp(gio, { QStringLiteral("open"), QStringLiteral("--"), target }))
        return true;
    return openUrlThroughPortal(url);
}

}
