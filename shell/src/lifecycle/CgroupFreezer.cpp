#include "lifecycle/CgroupFreezer.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>

#if defined(RAVEL_HAS_QT_DBUS)
#    include <QDBusArgument>
#    include <QDBusConnection>
#    include <QDBusConnectionInterface>
#    include <QDBusMessage>
#    include <QDBusMetaType>
#    include <QDBusPendingCall>
#    include <QDBusPendingCallWatcher>
#    include <QDBusServiceWatcher>
#    include <QDBusVariant>
#endif

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <iostream>
#include <limits>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

#if defined(RAVEL_HAS_QT_DBUS)
namespace Ravel {

struct SystemdUnitProperty {
    QString name;
    QDBusVariant value;
};

struct SystemdAuxUnit {
    QString name;
    QList<SystemdUnitProperty> properties;
};

}

Q_DECLARE_METATYPE(Ravel::SystemdUnitProperty)
Q_DECLARE_METATYPE(QList<Ravel::SystemdUnitProperty>)
Q_DECLARE_METATYPE(Ravel::SystemdAuxUnit)
Q_DECLARE_METATYPE(QList<Ravel::SystemdAuxUnit>)
Q_DECLARE_METATYPE(QList<quint32>)

inline QDBusArgument& operator<<(QDBusArgument& arg, Ravel::SystemdUnitProperty const& prop)
{
    arg.beginStructure();
    arg << prop.name << prop.value;
    arg.endStructure();
    return arg;
}

inline QDBusArgument const& operator>>(QDBusArgument const& arg, Ravel::SystemdUnitProperty& prop)
{
    arg.beginStructure();
    arg >> prop.name >> prop.value;
    arg.endStructure();
    return arg;
}

inline QDBusArgument& operator<<(QDBusArgument& arg, Ravel::SystemdAuxUnit const& aux)
{
    arg.beginStructure();
    arg << aux.name << aux.properties;
    arg.endStructure();
    return arg;
}

inline QDBusArgument const& operator>>(QDBusArgument const& arg, Ravel::SystemdAuxUnit& aux)
{
    arg.beginStructure();
    arg >> aux.name >> aux.properties;
    arg.endStructure();
    return arg;
}
#endif

namespace Ravel {

namespace {

constexpr char const* kCgroupRoot = "/sys/fs/cgroup";
constexpr char const* kSystemdService = "org.freedesktop.systemd1";
constexpr char const* kSystemdPath = "/org/freedesktop/systemd1";
constexpr char const* kSystemdManagerIface = "org.freedesktop.systemd1.Manager";
constexpr int kMaxScopePollRetries = 30;
constexpr int kScopePollIntervalMs = 15;
constexpr int kMaxPlacementFailuresPerPid = 3;
constexpr int kMaxCpuWeightTries = 3;

#if defined(RAVEL_HAS_QT_DBUS)
void registerSystemdDbusTypesOnce()
{
    static bool s_registered = false;
    if (s_registered)
        return;
    s_registered = true;
    qDBusRegisterMetaType<QList<quint32>>();
    qDBusRegisterMetaType<SystemdUnitProperty>();
    qDBusRegisterMetaType<QList<SystemdUnitProperty>>();
    qDBusRegisterMetaType<SystemdAuxUnit>();
    qDBusRegisterMetaType<QList<SystemdAuxUnit>>();
}
#endif

QByteArray readSmallProcOrSysFile(QString const& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.read(8192);
}

bool writeSingleCharSysfs(QString const& path, char ch)
{
    QByteArray const encoded = QFile::encodeName(path);
    int const fd = ::open(encoded.constData(), O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    ssize_t const written = ::write(fd, &ch, 1);
    int const savedErr = errno;
    ::close(fd);
    errno = savedErr;
    return written == 1;
}

bool writeBytesSysfs(QString const& path, QByteArray const& bytes)
{
    QByteArray const encoded = QFile::encodeName(path);
    int const fd = ::open(encoded.constData(), O_WRONLY | O_TRUNC | O_CLOEXEC);
    if (fd < 0)
        return false;
    ssize_t const written = ::write(fd, bytes.constData(), static_cast<size_t>(bytes.size()));
    int const savedErr = errno;
    ::close(fd);
    errno = savedErr;
    return written == static_cast<ssize_t>(bytes.size());
}

int openPidfd(pid_t pid)
{
#if defined(SYS_pidfd_open)
    long const fd = ::syscall(SYS_pidfd_open, pid, 0);
    return fd >= 0 ? static_cast<int>(fd) : -1;
#else
    Q_UNUSED(pid);
    return -1;
#endif
}

QSet<pid_t> parsePidList(QByteArray const& content)
{
    QSet<pid_t> out;
    for (QByteArray const& raw : content.split('\n')) {
        bool ok = false;
        qint64 const v = raw.trimmed().toLongLong(&ok);
        if (ok && v > 1)
            out.insert(static_cast<pid_t>(v));
    }
    return out;
}

bool isAllowedScopeFile(QString const& name)
{
    static QSet<QString> const allowed {
        QStringLiteral("cgroup.freeze"),
        QStringLiteral("cgroup.events"),
        QStringLiteral("cgroup.procs"),
        QStringLiteral("memory.reclaim"),
        QStringLiteral("memory.current"),
        QStringLiteral("memory.swap.current"),
        QStringLiteral("memory.stat"),
        QStringLiteral("cpu.weight"),
    };
    return allowed.contains(name);
}

}

#if defined(RAVEL_HAS_QT_DBUS)
namespace {

// Qt keeps the first answer of QDBusConnection::sessionBus() for good, so when the bus wasn't there
// yet, Ravel's own connection takes over once it is (RAV-75).
constexpr char kLateBusName[] = "ravel-late-session-bus";
bool lateBusConnected = false;

QDBusConnection sessionBus()
{
    return lateBusConnected ? QDBusConnection(QString::fromLatin1(kLateBusName)) : QDBusConnection::sessionBus();
}

// Where the session bus listens, when that is a socket file we can wait for.
QString sessionBusSocketPath()
{
    QString const address = qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS");
    if (address.isEmpty()) {
        QString const runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR");
        return runtimeDir.isEmpty() ? QString() : runtimeDir + QStringLiteral("/bus");
    }
    for (QString const& one : address.split(QLatin1Char(';'))) {
        if (!one.startsWith(QStringLiteral("unix:")))
            continue;
        for (QString const& pair : one.mid(5).split(QLatin1Char(','))) {
            if (pair.startsWith(QStringLiteral("path=")))
                return QUrl::fromPercentEncoding(pair.mid(5).toUtf8());
        }
    }
    return {};
}

}
#endif

CgroupFreezer::CgroupFreezer(QObject* parent)
    : QObject(parent)
    , m_shellPid(::getpid())
{
    // One memory.reclaim at a time, off the GUI thread.
    m_reclaimPool.setMaxThreadCount(1);
    probeBackend();
}

CgroupFreezer::~CgroupFreezer()
{
    // Finish (or drop, if not started) queued reclaims before anything they point at goes away.
    m_reclaimPool.clear();
    m_reclaimPool.waitForDone();
    // Never leave a tab's processes frozen behind us, even on a crash-free shutdown path.
    m_tabModes.clear();
    for (auto it = m_scopes.begin(); it != m_scopes.end(); ++it) {
        if (it->frozen || it->wantFrozen)
            writeScopeFreeze(it.value(), false);
    }
    for (int fd : std::as_const(m_pidfds)) {
        if (fd >= 0)
            ::close(fd);
    }
    m_pidfds.clear();
}

// ---------------------------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------------------------

QString CgroupFreezer::expectedScopeName(pid_t shellPid, int scopeId)
{
    if (shellPid <= 1 || scopeId < 0)
        return {};
    return QStringLiteral("ravel-tab-process-%1-%2.scope")
        .arg(static_cast<qint64>(shellPid))
        .arg(scopeId);
}

QByteArray CgroupFreezer::tabsLabel(QSet<int> const& tabs)
{
    QList<int> sorted;
    for (int tab : tabs) {
        if (tab >= 0 && tab < kFirstNonTabViewId)
            sorted.append(tab);
    }
    std::sort(sorted.begin(), sorted.end());
    QByteArray out;
    for (int tab : sorted) {
        if (!out.isEmpty())
            out += ',';
        out += QByteArray::number(tab);
    }
    return out;
}

QString CgroupFreezer::parseCgroupV2RelativePath(QByteArray const& procCgroupContent)
{
    QList<QByteArray> const lines = procCgroupContent.split('\n');
    for (QByteArray const& rawLine : lines) {
        QByteArray const line = rawLine.trimmed();
        if (line.startsWith("0::")) {
            return QString::fromUtf8(line.mid(3));
        }
    }
    return {};
}

bool CgroupFreezer::validateScopeCgroupPath(QString const& relativePath, pid_t shellPid, int scopeId)
{
    QString const expectedScope = expectedScopeName(shellPid, scopeId);
    if (expectedScope.isEmpty())
        return false;
    if (relativePath.isEmpty() || !relativePath.startsWith(QLatin1Char('/')))
        return false;
    if (relativePath.contains(QLatin1Char('\0'))
        || relativePath.contains(QLatin1Char('\n'))
        || relativePath.contains(QLatin1Char('\r'))
        || relativePath.contains(QStringLiteral("//"))
        || relativePath.endsWith(QLatin1Char('/'))) {
        return false;
    }

    QStringList const segments = relativePath.mid(1).split(QLatin1Char('/'));
    if (segments.isEmpty())
        return false;
    for (QString const& seg : segments) {
        if (seg.isEmpty() || seg == QStringLiteral(".") || seg == QStringLiteral(".."))
            return false;
        for (QChar const ch : seg) {
            if (ch.unicode() < 0x20 || ch.unicode() == 0x7f)
                return false;
        }
    }

    return segments.last() == expectedScope;
}

bool CgroupFreezer::parseCgroupEventsFrozen(QByteArray const& eventsContent)
{
    QList<QByteArray> const lines = eventsContent.split('\n');
    for (QByteArray const& rawLine : lines) {
        QByteArray const line = rawLine.trimmed();
        if (line == "frozen 1")
            return true;
        if (line == "frozen 0")
            return false;
    }
    return false;
}

bool CgroupFreezer::parseCgroupEventsPopulated(QByteArray const& eventsContent)
{
    for (QByteArray const& rawLine : eventsContent.split('\n')) {
        QByteArray const line = rawLine.trimmed();
        if (line == "populated 0")
            return false;
        if (line == "populated 1")
            return true;
    }
    return true; // unknown: treat as in use
}

bool CgroupFreezer::parseScopeUnitName(QString const& name, pid_t& shellPid, int& tabId)
{
    // ravel-tab-process-<shell>-<n> (one scope per process), or an older shell's ravel-tab-<shell>-<tab>.
    static QRegularExpression const re(QStringLiteral("^ravel-tab-(?:process-)?([0-9]{1,10})-([0-9]{1,10})\\.scope$"));
    QRegularExpressionMatch const m = re.match(name);
    if (!m.hasMatch())
        return false;
    bool okPid = false;
    bool okTab = false;
    qlonglong const pid = m.captured(1).toLongLong(&okPid);
    qlonglong const tab = m.captured(2).toLongLong(&okTab);
    if (!okPid || !okTab || pid <= 1 || pid > std::numeric_limits<pid_t>::max() || tab < 0 || tab > std::numeric_limits<int>::max())
        return false;
    shellPid = static_cast<pid_t>(pid);
    tabId = static_cast<int>(tab);
    return true;
}

bool CgroupFreezer::isNestedPidNamespace(QByteArray const& procSelfStatus)
{
    for (QByteArray const& rawLine : procSelfStatus.split('\n')) {
        if (!rawLine.startsWith("NSpid:"))
            continue;
        QList<QByteArray> const fields = rawLine.mid(6).simplified().split(' ');
        return fields.size() != 1 || fields.first().isEmpty();
    }
    return true; // no NSpid line: can't tell, so assume the worst
}

// Stopping a populated scope kills what is in it, so every process must be proven an orphaned
// Ladybird helper: listed by a PID that means something here (cgroup.procs shows 0 for a process
// outside our PID namespace), a helper by name, and with no running Ravel shell (or this one)
// anywhere up its real parent chain. Anything unreadable or odd keeps the scope.
bool CgroupFreezer::crashedScopeProcessesAreOrphans(QList<QByteArray> const& procs, pid_t selfShellPid,
    std::function<bool(pid_t)> const& isProcessAlive, QString const& procRoot)
{
    if (procs.isEmpty())
        return false; // populated, but we can't see who is inside
    auto procFile = [&](pid_t pid, char const* file) {
        return readSmallProcOrSysFile(procRoot + QLatin1Char('/') + QString::number(pid) + QLatin1Char('/') + QLatin1String(file));
    };
    for (QByteArray const& entry : procs) {
        bool ok = false;
        qlonglong const value = entry.toLongLong(&ok);
        if (!ok || value <= 1 || value > std::numeric_limits<pid_t>::max())
            return false; // 0: a process in another PID namespace
        pid_t const pid = static_cast<pid_t>(value);
        if (pid == selfShellPid || !looksLikeLadybirdHelperComm(procFile(pid, "comm")))
            return false;
        pid_t current = pid;
        for (int depth = 0;; ++depth) {
            if (depth >= 64)
                return false;
            QByteArray const stat = procFile(current, "stat");
            if (stat.isEmpty())
                return false; // gone or unreadable mid-walk: decide next start
            pid_t const parent = parsePpidFromProcStat(stat);
            if (parent < 0)
                return false;
            if (parent <= 1)
                break;
            if (parent == selfShellPid)
                return false;
            if (looksLikeRavelShellComm(procFile(parent, "comm")) && isProcessAlive(parent))
                return false; // its shell is alive, whatever the unit name says
            current = parent;
        }
    }
    return true;
}

bool CgroupFreezer::looksLikeRavelShellComm(QByteArray const& comm)
{
    // comm is at most 15 characters: "ravel-shell", or a Nix wrapper's ".ravel-shell-wr(apped)".
    QByteArray const c = comm.trimmed();
    return c == "ravel-shell" || c.startsWith(".ravel-shell-");
}

bool CgroupFreezer::looksLikeLadybirdHelperComm(QByteArray const& comm)
{
    // Upstream's helpers ("ladybird-render", "ladybird-net", ...; ".ladybird-*" behind a Nix
    // wrapper), and the older names it may still use.
    QByteArray const c = comm.trimmed();
    if (c.startsWith("ladybird-") || c.startsWith(".ladybird-"))
        return true;
    static QList<QByteArray> const legacy { "WebContent", "RequestServer", "ImageDecoder", "WebWorker", "Compositor" };
    return legacy.contains(c);
}

QList<CgroupFreezer::CrashedScope> CgroupFreezer::crashedShellScopes(QString const& appSliceDir, pid_t selfShellPid,
    uid_t uid, std::function<bool(pid_t)> const& isProcessAlive, QString const& procRoot)
{
    QList<CrashedScope> out;
    if (appSliceDir.isEmpty() || !isProcessAlive)
        return out;
    QFileInfo const sliceInfo(appSliceDir);
    QString const slice = sliceInfo.canonicalFilePath();
    if (slice.isEmpty() || !sliceInfo.isDir())
        return out;
    QStringList const entries = QDir(slice).entryList({ QStringLiteral("ravel-tab-*.scope") },
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name);
    for (QString const& name : entries) {
        pid_t shellPid = 0;
        int tabId = -1;
        if (!parseScopeUnitName(name, shellPid, tabId))
            continue;
        // A running shell (this one, or any other, e.g. the browser the user has open) owns its
        // scopes. A process we may not signal (EPERM) counts as running.
        if (shellPid == selfShellPid || isProcessAlive(shellPid))
            continue;
        QString const dir = slice + QLatin1Char('/') + name;
        QFileInfo const info(dir);
        // Only real directories right inside the slice, owned by this user.
        if (!info.isDir() || info.isSymLink() || info.canonicalFilePath() != dir || info.ownerId() != uid)
            continue;
        QByteArray const events = readSmallProcOrSysFile(dir + QStringLiteral("/cgroup.events"));
        if (events.isEmpty())
            continue; // not a cgroup we can read: leave it alone
        QByteArray const freezeFile = readSmallProcOrSysFile(dir + QStringLiteral("/cgroup.freeze")).trimmed();
        QByteArray const procsFile = readSmallProcOrSysFile(dir + QStringLiteral("/cgroup.procs"));
        QList<QByteArray> procs;
        for (QByteArray const& line : procsFile.split('\n')) {
            if (!line.trimmed().isEmpty())
                procs.append(line.trimmed());
        }
        bool const populated = parseCgroupEventsPopulated(events) || !procs.isEmpty();
        if (populated && !crashedScopeProcessesAreOrphans(procs, selfShellPid, isProcessAlive, procRoot))
            continue;
        out.append(CrashedScope { name, dir, populated, parseCgroupEventsFrozen(events) || freezeFile == "1" });
    }
    return out;
}

QStringList CgroupFreezer::cleanUpCrashedShellScopes()
{
    QStringList stopped;
    bool const systemd = m_backendKind == Backend::Systemd && m_available;
    if (!systemd && m_backendKind != Backend::FakeTree)
        return stopped;
    QString const procRoot = m_procRootForTesting.isEmpty() ? QStringLiteral("/proc") : m_procRootForTesting;
    if (isNestedPidNamespace(readSmallProcOrSysFile(procRoot + QStringLiteral("/self/status")))) {
        // Unit names carry PIDs from whichever namespace made them; ours can't judge them.
        std::cerr << "ravel-shell: in a nested PID namespace; not cleaning up other shells' tab scopes\n";
        return stopped;
    }
    auto alive = [](pid_t pid) { return ::kill(pid, 0) == 0 || errno == EPERM; };
    QList<CrashedScope> const scopes = crashedShellScopes(appSliceDir(), m_shellPid, ::getuid(),
        m_isProcessAliveForTesting ? m_isProcessAliveForTesting : std::function<bool(pid_t)>(alive), procRoot);
    for (CrashedScope const& scope : scopes) {
        // Thaw first: a frozen process can't act on the stop signal, and nothing else ever will
        // thaw it now that its shell is gone.
        if (scope.frozen) {
            int const fd = ::open(QFile::encodeName(scope.dir + QStringLiteral("/cgroup.freeze")).constData(),
                O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
            if (fd >= 0) {
                ssize_t const written = ::write(fd, "0", 1);
                ::close(fd);
                if (written != 1)
                    std::cerr << "ravel-shell: could not thaw " << scope.name.toStdString() << " before stopping it\n";
            }
        }
        // Then stop the unit: what is left (the crashed shell's renderers and helpers) exits, since
        // no shell can ever wake or use it again.
        if (m_stopUnitForTesting) {
            m_stopUnitForTesting(scope.name);
        } else if (systemd) {
#if defined(RAVEL_HAS_QT_DBUS)
            QDBusConnection bus = sessionBus();
            if (!bus.isConnected())
                break;
            QDBusMessage msg = QDBusMessage::createMethodCall(
                QString::fromLatin1(kSystemdService), QString::fromLatin1(kSystemdPath),
                QString::fromLatin1(kSystemdManagerIface), QStringLiteral("StopUnit"));
            msg << scope.name << QStringLiteral("replace");
            bus.asyncCall(msg, 5000);
#endif
        }
        stopped.append(scope.name);
    }
    if (!stopped.isEmpty()) {
        std::cerr << "ravel-shell: cleaned up " << stopped.size()
                  << " tab scope(s) left by Ravel shells that are no longer running\n";
    }
    return stopped;
}

void CgroupFreezer::cleanUpCrashedShellScopesOnce()
{
    if (m_staleScopesSwept || m_support == Support::WaitingForSession)
        return; // done, or done when the service manager is there (turnOn)
    m_staleScopesSwept = true;
    cleanUpCrashedShellScopes();
}

void CgroupFreezer::setCrashedScopeHooksForTesting(std::function<bool(pid_t)> isProcessAlive,
    std::function<void(QString const&)> stopUnit, QString const& procRoot)
{
    m_isProcessAliveForTesting = std::move(isProcessAlive);
    m_stopUnitForTesting = std::move(stopUnit);
    m_procRootForTesting = procRoot;
}

bool CgroupFreezer::startScopeForTesting(QString const& unitName, pid_t pid)
{
#if defined(RAVEL_HAS_QT_DBUS)
    pid_t shellPid = 0;
    int tabId = -1;
    if (m_backendKind != Backend::Systemd || !m_available || !parseScopeUnitName(unitName, shellPid, tabId) || pid <= 1)
        return false;
    QDBusConnection bus = sessionBus();
    if (!bus.isConnected())
        return false;
    registerSystemdDbusTypesOnce();
    QList<SystemdUnitProperty> props;
    props.append(SystemdUnitProperty { QStringLiteral("PIDs"), QDBusVariant(QVariant::fromValue(QList<quint32> { static_cast<quint32>(pid) })) });
    props.append(SystemdUnitProperty { QStringLiteral("Delegate"), QDBusVariant(true) });
    props.append(SystemdUnitProperty { QStringLiteral("CollectMode"), QDBusVariant(QStringLiteral("inactive-or-failed")) });
    props.append(SystemdUnitProperty { QStringLiteral("Description"), QDBusVariant(QStringLiteral("Ravel Tab (self-test)")) });
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromLatin1(kSystemdService), QString::fromLatin1(kSystemdPath),
        QString::fromLatin1(kSystemdManagerIface), QStringLiteral("StartTransientUnit"));
    msg << unitName << QStringLiteral("fail") << QVariant::fromValue(props) << QVariant::fromValue(QList<SystemdAuxUnit> {});
    QDBusMessage const reply = bus.call(msg, QDBus::Block, 5000);
    return reply.type() == QDBusMessage::ReplyMessage;
#else
    Q_UNUSED(unitName);
    Q_UNUSED(pid);
    return false;
#endif
}

void CgroupFreezer::releaseScopeUnit(ScopeRecord& rec, bool blocking)
{
    if (rec.released || !rec.created || m_backendKind != Backend::Systemd)
        return;
    rec.released = true;
#if defined(RAVEL_HAS_QT_DBUS)
    QDBusConnection bus = sessionBus();
    if (!bus.isConnected())
        return;
    // Only an empty scope is stopped: stopping a scope kills what is inside it.
    // A scope whose process died before systemd moved it in is born empty and its directory was
    // never learned (that goes through a member's /proc/<pid>/cgroup). systemd never collects
    // such a scope once abandoned (no "became empty" event ever fires), so look at its known
    // place under app.slice instead of guessing "populated".
    QString events = scopeFilePath(rec, QStringLiteral("cgroup.events"));
    if (events.isEmpty() && rec.dir.isEmpty() && rec.name == expectedScopeName(m_shellPid, rec.id)) {
        QString const fallbackDir = appSliceDir() + QLatin1Char('/') + rec.name;
        QFileInfo const info(fallbackDir);
        if (info.isDir() && !info.isSymLink() && info.canonicalFilePath() == fallbackDir)
            events = fallbackDir + QStringLiteral("/cgroup.events");
    }
    bool empty = false;
    if (!events.isEmpty()) {
        QByteArray const content = readSmallProcOrSysFile(events);
        empty = !content.isEmpty() && !parseCgroupEventsPopulated(content);
    }
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromLatin1(kSystemdService), QString::fromLatin1(kSystemdPath),
        QString::fromLatin1(kSystemdManagerIface), empty ? QStringLiteral("StopUnit") : QStringLiteral("AbandonScope"));
    msg << rec.name;
    if (empty)
        msg << QStringLiteral("fail");
    if (blocking)
        bus.call(msg, QDBus::Block, 300);
    else
        bus.asyncCall(msg, 2000);
#else
    Q_UNUSED(blocking);
#endif
}

void CgroupFreezer::releaseAllScopes()
{
    for (auto it = m_scopes.begin(); it != m_scopes.end(); ++it) {
        killPlaceholder(it->placeholder, it->placeholderStack);
        it->placeholder = 0;
        it->placeholderStack = nullptr;
        releaseScopeUnit(it.value(), /*blocking=*/true);
    }
    while (!m_readyScopes.isEmpty())
        dropReadyScope(m_readyScopes.first().id);
}

pid_t CgroupFreezer::parsePpidFromProcStat(QByteArray const& procStatContent)
{
    // Format: pid (comm with spaces/parens) state ppid ...
    qsizetype const closeParen = procStatContent.lastIndexOf(')');
    if (closeParen < 0 || closeParen + 2 >= procStatContent.size())
        return -1;
    QByteArray const rest = procStatContent.mid(closeParen + 2).trimmed();
    QList<QByteArray> const fields = rest.split(' ');
    // fields[0] = state, fields[1] = ppid
    if (fields.size() < 2)
        return -1;
    bool ok = false;
    qint64 const ppid = fields.at(1).toLongLong(&ok);
    return (ok && ppid >= 0) ? static_cast<pid_t>(ppid) : -1;
}

bool CgroupFreezer::isProcessOwnedByShell(pid_t targetPid, pid_t shellPid)
{
    if (shellPid <= 1 || targetPid <= 1 || targetPid == shellPid)
        return false;

    pid_t cur = targetPid;
    for (int depth = 0; depth < 6 && cur > 1; ++depth) {
        QByteArray const statData = readSmallProcOrSysFile(QStringLiteral("/proc/%1/stat").arg(static_cast<qint64>(cur)));
        if (statData.isEmpty())
            return false;
        pid_t const ppid = parsePpidFromProcStat(statData);
        if (ppid == shellPid)
            return true;
        if (ppid <= 1 || ppid == cur)
            return false;
        cur = ppid;
    }
    return false;
}

bool CgroupFreezer::readProcCpuTicks(pid_t targetPid, quint64& outTicks)
{
    outTicks = 0;
    if (targetPid <= 1)
        return false;
    QByteArray const statData = readSmallProcOrSysFile(QStringLiteral("/proc/%1/stat").arg(static_cast<qint64>(targetPid)));
    qsizetype const closeParen = statData.lastIndexOf(')');
    if (closeParen < 0 || closeParen + 2 >= statData.size())
        return false;
    QList<QByteArray> const fields = statData.mid(closeParen + 2).trimmed().split(' ');
    // After ')': index 0=state(3), ..., 11=utime(14), 12=stime(15)
    if (fields.size() < 13)
        return false;
    bool okU = false;
    bool okS = false;
    quint64 const utime = fields.at(11).toULongLong(&okU);
    quint64 const stime = fields.at(12).toULongLong(&okS);
    if (!okU || !okS)
        return false;
    outTicks = utime + stime;
    return true;
}

// ---------------------------------------------------------------------------------------------
// Backend selection
// ---------------------------------------------------------------------------------------------

void CgroupFreezer::probeBackend()
{
    m_backendKind = Backend::Systemd;
    m_cgroupRoot = QString::fromLatin1(kCgroupRoot);
    m_available = false;
    m_backend = QStringLiteral("unavailable");

#if defined(RAVEL_HAS_QT_DBUS)
    // In a nested PID namespace (bwrap --unshare-pid, Flatpak, ...) the PIDs we would hand systemd
    // name other processes in its namespace: never place or freeze anything from there.
    if (!QFileInfo::exists(QStringLiteral("/sys/fs/cgroup/cgroup.controllers"))) {
        markBackendUnavailableOnce(QStringLiteral("no cgroup v2 here"), Support::CantWork);
        return;
    }
    if (isNestedPidNamespace(readSmallProcOrSysFile(QStringLiteral("/proc/self/status")))) {
        markBackendUnavailableOnce(QStringLiteral("in a nested PID namespace"), Support::CantWork);
        return;
    }
    if (!QFileInfo::exists(QStringLiteral("/run/systemd/system"))) { // as sd_booted(3) does
        markBackendUnavailableOnce(QStringLiteral("this system doesn't run systemd"), Support::CantWork);
        return;
    }
    QDBusConnection bus = sessionBus();
    if (!bus.isConnected()) {
        if (sessionBusSocketPath().isEmpty()) // nothing to wait for: don't promise anything
            markBackendUnavailableOnce(QStringLiteral("no session bus"), Support::CantWork);
        else
            waitForSession(QStringLiteral("the session bus isn't there yet"));
        return;
    }
    // Listen first, then ask: a manager that arrives in between is seen either way.
    watchForServiceManager();
    if (bus.interface() && bus.interface()->isServiceRegistered(QString::fromLatin1(kSystemdService)))
        turnOn();
    else
        waitForSession(QStringLiteral("the user's systemd isn't on the session bus yet"));
#else
    markBackendUnavailableOnce(QStringLiteral("built without Qt6::DBus"), Support::CantWork);
#endif
}

void CgroupFreezer::turnOn()
{
#if defined(RAVEL_HAS_QT_DBUS)
    registerSystemdDbusTypesOnce();
#endif
    bool const late = m_support == Support::WaitingForSession;
    m_support = Support::Working;
    if (m_available)
        return;
    m_available = true;
    m_backend = QStringLiteral("systemd-cgroup-v2");
    if (late) {
        std::cerr << "ravel-shell: the user's systemd is there now; tab freezing is on\n";
        // Processes that couldn't be placed before get their tries again, and those already running
        // are placed by systemd before direct placement starts: a shell started outside the user
        // manager's tree can't move them itself.
        for (auto it = m_pidOwner.begin(); it != m_pidOwner.end();)
            it = (it.value() < 0) ? m_pidOwner.erase(it) : std::next(it);
        reconcile();
        if (m_directPlacementWanted)
            prepareDirectPlacement();
        cleanUpCrashedShellScopesOnce();
    }
    emit backendChanged();
}

void CgroupFreezer::waitForSession(QString const& reason)
{
    m_support = Support::WaitingForSession;
    std::cerr << "ravel-shell: tab freezing is off for now (" << reason.toStdString()
              << "); it turns on when the user's systemd is there\n";
    m_available = false;
    m_backend = QStringLiteral("unavailable");
    emit backendChanged();
#if defined(RAVEL_HAS_QT_DBUS)
    if (sessionBus().isConnected())
        watchForServiceManager();
    else
        watchForBusSocket();
#endif
}

void CgroupFreezer::watchForServiceManager()
{
#if defined(RAVEL_HAS_QT_DBUS)
    if (m_serviceWatcher)
        return;
    auto* watcher = new QDBusServiceWatcher(QString::fromLatin1(kSystemdService), sessionBus(),
        QDBusServiceWatcher::WatchForRegistration, this);
    connect(watcher, &QDBusServiceWatcher::serviceRegistered, this, [this]() {
        if (m_backendKind == Backend::Systemd && m_support == Support::WaitingForSession)
            turnOn();
    });
    m_serviceWatcher = watcher;
#endif
}

void CgroupFreezer::watchForBusSocket()
{
#if defined(RAVEL_HAS_QT_DBUS)
    QString const socket = sessionBusSocketPath();
    if (m_busSocketWatcher || socket.isEmpty())
        return;
    m_busSocketWatcher = new QFileSystemWatcher({ QFileInfo(socket).absolutePath() }, this);
    connect(m_busSocketWatcher, &QFileSystemWatcher::directoryChanged, this, [this]() { tryLateBus(0); });
    tryLateBus(0); // it may have appeared just before we started to watch
#endif
}

void CgroupFreezer::tryLateBus(int attempt)
{
#if defined(RAVEL_HAS_QT_DBUS)
    if (m_support != Support::WaitingForSession || (attempt == 0 && m_tryingLateBus))
        return;
    m_tryingLateBus = false;
    if (!lateBusConnected) {
        QString const socket = sessionBusSocketPath();
        if (!QFileInfo::exists(socket))
            return;
        QString const name = QString::fromLatin1(kLateBusName);
        QString const address = QStringLiteral("unix:path=") + QString::fromLatin1(QUrl::toPercentEncoding(socket, "/", "~"));
        if (!QDBusConnection::connectToBus(address, name).isConnected()) {
            QDBusConnection::disconnectFromBus(name);
            // The socket file appears a moment before the bus accepts connections: a few short tries.
            constexpr int kTries = 6;
            if (attempt + 1 < kTries) {
                m_tryingLateBus = true;
                QTimer::singleShot(100 << attempt, this, [this, attempt]() { tryLateBus(attempt + 1); });
            }
            return;
        }
        lateBusConnected = true;
    }
    if (m_busSocketWatcher) {
        m_busSocketWatcher->deleteLater();
        m_busSocketWatcher = nullptr;
    }
    if (m_backendKind == Backend::Systemd)
        probeBackend();
#else
    Q_UNUSED(attempt);
#endif
}

void CgroupFreezer::waitForServiceManagerReply()
{
#if defined(RAVEL_HAS_QT_DBUS)
    // Right after a start the manager can be too busy to answer in time. Its next answer, whenever
    // it comes, turns freezing back on; a manager that keeps failing us is left alone.
    constexpr int kMaxNoReplyWaits = 5;
    if (++m_noReplyWaits > kMaxNoReplyWaits) {
        markBackendUnavailableOnce(QStringLiteral("the user's systemd doesn't answer"), Support::Stopped);
        return;
    }
    waitForSession(QStringLiteral("the user's systemd is too busy to answer"));
    QDBusMessage const ping = QDBusMessage::createMethodCall(QString::fromLatin1(kSystemdService),
        QString::fromLatin1(kSystemdPath), QStringLiteral("org.freedesktop.DBus.Peer"), QStringLiteral("Ping"));
    auto* watcher = new QDBusPendingCallWatcher(sessionBus().asyncCall(ping, std::numeric_limits<int>::max()), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher]() {
        watcher->deleteLater();
        if (!watcher->isError() && m_backendKind == Backend::Systemd && m_support == Support::WaitingForSession)
            turnOn();
    });
#endif
}

void CgroupFreezer::markBackendUnavailableOnce(QString const& reason, Support support)
{
    m_support = support;
    if (!m_loggedUnavailable) {
        m_loggedUnavailable = true;
        std::cerr << "ravel-shell: kernel cgroup v2 tab freezing unavailable ("
                  << reason.toStdString()
                  << "); falling back to discard-only lifecycle\n";
    }
    m_available = false;
    m_backend = QStringLiteral("unavailable");
    emit backendChanged();
}

void CgroupFreezer::setTestBackendHooks(TestBackendHooks hooks)
{
    m_testHooks = std::move(hooks);
    m_backendKind = Backend::Hooks;
    m_available = true;
    m_backend = QStringLiteral("systemd-cgroup-v2");
    emit backendChanged();
}

void CgroupFreezer::clearTestBackendHooks()
{
    m_testHooks = {};
    probeBackend();
}

void CgroupFreezer::setSupportForTesting(Support support)
{
    m_testHooks = {};
    m_backendKind = Backend::Hooks; // nothing real from here on
    m_support = support;
    m_available = support == Support::Working;
    m_backend = m_available ? QStringLiteral("systemd-cgroup-v2") : QStringLiteral("unavailable");
    emit backendChanged();
}

void CgroupFreezer::setFakeCgroupRootForTesting(QString const& root)
{
    m_testHooks = {};
    m_backendKind = Backend::FakeTree;
    m_cgroupRoot = QDir(root).canonicalPath();
    if (m_cgroupRoot.isEmpty())
        m_cgroupRoot = QDir::cleanPath(root);
    QDir().mkpath(m_cgroupRoot + QStringLiteral("/app.slice"));
    m_available = true;
    m_backend = QStringLiteral("fake-cgroup-tree");
    emit backendChanged();
}

// ---------------------------------------------------------------------------------------------
// Process tracking (trust + pidfds)
// ---------------------------------------------------------------------------------------------

bool CgroupFreezer::isPidAlive(pid_t pid) const
{
    if (m_backendKind != Backend::Systemd)
        return !m_pidAliveForTesting || m_pidAliveForTesting(pid);
    int const fd = m_pidfds.value(pid, -1);
    if (fd < 0)
        return ::kill(pid, 0) == 0 || errno == EPERM;
    // A pidfd becomes readable once its process has exited; the fd keeps naming the original
    // process even if the PID number is recycled, so a reused PID is never mistaken for it.
    struct pollfd pfd { fd, POLLIN, 0 };
    int const rc = ::poll(&pfd, 1, 0);
    return !(rc > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR)));
}

bool CgroupFreezer::trackPidIfTrusted(pid_t pid)
{
    if (pid <= 1 || pid == m_shellPid)
        return false;
    if (m_pidfds.contains(pid) || m_pidTabs.contains(pid))
        return true; // trust is decided once per process; the pidfd then pins its identity
    if (m_backendKind != Backend::Systemd)
        return true;
    // Pin the process first, then check that it descends from this shell, then check the pinned
    // process is still alive: a PID number recycled at any point in between can't slip through
    // (a live pidfd means the number still names the process whose ancestry was checked).
    int const fd = openPidfd(pid);
    if (!isProcessOwnedByShell(pid, m_shellPid)) {
        if (fd >= 0)
            ::close(fd);
        return false;
    }
    m_pidfds.insert(pid, fd);
    if (!isPidAlive(pid)) {
        m_pidfds.remove(pid);
        if (fd >= 0)
            ::close(fd);
        return false;
    }
    return true;
}

void CgroupFreezer::trackPid(pid_t pid)
{
    if (m_pidfds.contains(pid) || m_backendKind != Backend::Systemd)
        return;
    m_pidfds.insert(pid, openPidfd(pid));
}

void CgroupFreezer::untrackPid(pid_t pid)
{
    int const fd = m_pidfds.take(pid);
    if (fd >= 0)
        ::close(fd);
    m_pidTabs.remove(pid);
    m_pidOwner.remove(pid);
    m_lastPidFrozen.remove(pid);
    m_helperOwner.remove(pid);
    m_rssAnonAtPlacementKb.remove(pid);
    m_placedDirectly.remove(pid);
    for (auto it = m_scopes.begin(); it != m_scopes.end(); ++it) {
        it->members.remove(pid);
        it->attachInFlight.remove(pid);
    }
}

void CgroupFreezer::prunePidIfUnused(pid_t pid)
{
    if (!m_pidTabs.value(pid).isEmpty())
        return;
    // A process that physically sits in one of our scopes stays tracked until it exits, so a scope
    // is never frozen with an unknown process inside it.
    for (auto const& rec : std::as_const(m_scopes)) {
        if (rec.members.contains(pid) || rec.attachInFlight.contains(pid))
            return;
    }
    untrackPid(pid);
}

void CgroupFreezer::pruneDeadPids()
{
    QList<pid_t> dead;
    if (m_backendKind == Backend::Systemd) {
        for (auto it = m_pidfds.constBegin(); it != m_pidfds.constEnd(); ++it) {
            if (!isPidAlive(it.key()))
                dead.append(it.key());
        }
    } else if (m_pidAliveForTesting) {
        for (auto it = m_pidTabs.constBegin(); it != m_pidTabs.constEnd(); ++it) {
            if (!m_pidAliveForTesting(it.key()))
                dead.append(it.key());
        }
    }
    for (pid_t pid : dead) {
        for (int tabId : m_pidTabs.value(pid)) {
            m_tabPids[tabId].remove(pid);
            if (m_tabMainPid.value(tabId, 0) == pid)
                m_tabMainPid.remove(tabId);
        }
        untrackPid(pid);
    }
}

// ---------------------------------------------------------------------------------------------
// Tab <-> process set
// ---------------------------------------------------------------------------------------------

void CgroupFreezer::setTabPids(int tabId, QSet<pid_t> const& pidsIn, pid_t mainPid)
{
    if (tabId < 0)
        return;

    QSet<pid_t> pids;
    for (pid_t pid : pidsIn) {
        if (!trackPidIfTrusted(pid))
            continue;
        pids.insert(pid);
    }
    if (mainPid > 1 && !pids.contains(mainPid))
        mainPid = 0;

    QSet<pid_t> const previous = m_tabPids.value(tabId);
    bool const mainChanged = m_tabMainPid.value(tabId, 0) != mainPid;
    if (previous == pids && !mainChanged)
        return;

    for (pid_t pid : previous) {
        if (pids.contains(pid))
            continue;
        auto it = m_pidTabs.find(pid);
        if (it != m_pidTabs.end())
            it->remove(tabId);
        prunePidIfUnused(pid);
    }
    for (pid_t pid : pids) {
        trackPid(pid);
        m_pidTabs[pid].insert(tabId);
    }

    if (pids.isEmpty())
        m_tabPids.remove(tabId);
    else
        m_tabPids.insert(tabId, pids);
    if (mainPid > 1)
        m_tabMainPid.insert(tabId, mainPid);
    else
        m_tabMainPid.remove(tabId);

    reconcile();
}

void CgroupFreezer::associateTabWithPid(int tabId, pid_t pid)
{
    if (pid <= 1 || pid == m_shellPid) {
        setTabPids(tabId, {}, 0);
        return;
    }
    setTabPids(tabId, QSet<pid_t> { pid }, pid);
}

void CgroupFreezer::dissociateTab(int tabId)
{
    if (tabId < 0)
        return;

    // Thaw every scope holding one of this tab's processes so close/teardown IPC never stalls.
    QSet<pid_t> const pids = m_tabPids.take(tabId);
    for (pid_t pid : pids) {
        for (auto it = m_scopes.begin(); it != m_scopes.end(); ++it) {
            if (it->members.contains(pid) && (it->frozen || it->wantFrozen))
                syncThawScope(it.value());
        }
    }

    m_tabModes.remove(tabId);
    m_tabMainPid.remove(tabId);
    m_visibleTabs.remove(tabId);

    for (pid_t pid : pids) {
        auto it = m_pidTabs.find(pid);
        if (it != m_pidTabs.end())
            it->remove(tabId);
        prunePidIfUnused(pid);
    }

    // The tab's processes keep their scopes while they live (another tab may use them, or a spare
    // renderer may be kept); a scope is handed back when its process exits (reconcileOnce).
    reconcile();
}

void CgroupFreezer::adoptProcess(pid_t pid)
{
    if (!mayPlaceProcesses() || pid <= 1 || pid == m_shellPid)
        return;
    if (!trackPidIfTrusted(pid))
        return;
    trackPid(pid);
    if (!m_pidTabs.contains(pid))
        m_pidTabs.insert(pid, {}); // tracked; hosts no page yet
    // Into a ready scope right now, before reconcile() does anything else: on a slow machine its
    // other passes take long enough for a starting renderer to touch 15-20 MB meanwhile.
    if (m_earlyPlacement && m_pidOwner.value(pid, -1) < 0 && !m_helperOwner.contains(pid)) {
        int const ready = takeReadyScope();
        if (ready >= 0)
            requestPlacement(ready, { pid });
    }
    reconcile();
}

void CgroupFreezer::adoptHelperProcess(pid_t helper, pid_t ownerRenderer)
{
    if (!mayPlaceProcesses() || helper <= 1 || helper == m_shellPid || ownerRenderer <= 1 || ownerRenderer == helper)
        return;
    if (!trackPidIfTrusted(helper))
        return;
    trackPid(helper);
    m_helperOwner.insert(helper, ownerRenderer);
    m_pidTabs.insert(helper, m_pidTabs.value(ownerRenderer));
    // Straight into its renderer's scope when that exists (see adoptProcess).
    int const rendererScope = m_pidOwner.value(ownerRenderer, -1);
    auto rec = m_scopes.constFind(rendererScope);
    if (m_pidOwner.value(helper, -1) < 0 && rec != m_scopes.constEnd() && rec->created && !rec->dir.isEmpty() && directPlacementActive())
        requestPlacement(rendererScope, { helper });
    reconcile();
}

pid_t CgroupFreezer::pidForTab(int tabId) const
{
    pid_t const main = m_tabMainPid.value(tabId, 0);
    if (main > 1)
        return main;
    QSet<pid_t> const pids = m_tabPids.value(tabId);
    if (pids.isEmpty())
        return 0;
    return *std::min_element(pids.cbegin(), pids.cend());
}

QSet<int> CgroupFreezer::tabsForPid(pid_t pid) const
{
    return m_pidTabs.value(pid);
}

// ---------------------------------------------------------------------------------------------
// Desired state
// ---------------------------------------------------------------------------------------------

void CgroupFreezer::placeInScope(int tabId, QSet<pid_t> const& pids, ScopeMode mode, pid_t mainPid)
{
    if (tabId < 0)
        return;
    if (mode == ScopeMode::None)
        m_tabModes.remove(tabId);
    else
        m_tabModes.insert(tabId, mode);
    setTabPids(tabId, pids, mainPid);
    reconcile();
}

void CgroupFreezer::setTabScopeMode(int tabId, ScopeMode mode)
{
    if (tabId < 0)
        return;
    ScopeMode const previous = tabScopeMode(tabId);
    if (mode == ScopeMode::None)
        cancelQueuedReclaims(tabId);
    if (mode == ScopeMode::None)
        m_tabModes.remove(tabId);
    else
        m_tabModes.insert(tabId, mode);

    // Leaving Frozen must thaw synchronously, before any caller shows the tab.
    if (previous == ScopeMode::Frozen && mode != ScopeMode::Frozen) {
        for (pid_t pid : m_tabPids.value(tabId)) {
            for (auto it = m_scopes.begin(); it != m_scopes.end(); ++it) {
                if (it->members.contains(pid) && (it->frozen || it->wantFrozen))
                    syncThawScope(it.value());
            }
        }
    }
    reconcile();
}

void CgroupFreezer::setTabFreezeEligible(int tabId, bool eligible)
{
    if (tabId < 0)
        return;
    if (eligible) {
        setTabScopeMode(tabId, ScopeMode::Frozen);
        return;
    }
    if (tabScopeMode(tabId) == ScopeMode::Frozen)
        setTabScopeMode(tabId, ScopeMode::None);
    else
        reconcile();
}

void CgroupFreezer::clearAllFreezeEligibility()
{
    QList<int> frozenTabs;
    for (auto it = m_tabModes.constBegin(); it != m_tabModes.constEnd(); ++it) {
        if (it.value() == ScopeMode::Frozen)
            frozenTabs.append(it.key());
    }
    for (int tabId : frozenTabs)
        m_tabModes.remove(tabId);
    for (auto it = m_scopes.begin(); it != m_scopes.end(); ++it) {
        if (it->frozen || it->wantFrozen)
            syncThawScope(it.value());
    }
    reconcile();
}

void CgroupFreezer::setVisibleTabs(QSet<int> const& tabIds)
{
    QSet<int> const newlyVisible = tabIds - m_visibleTabs;
    m_visibleTabs = tabIds;
    // Visible guard: thaw synchronously before reconcile so the first frame is never frozen.
    for (int tabId : newlyVisible) {
        cancelQueuedReclaims(tabId);
        for (pid_t pid : m_tabPids.value(tabId)) {
            for (auto it = m_scopes.begin(); it != m_scopes.end(); ++it) {
                if (it->members.contains(pid) && (it->frozen || it->wantFrozen))
                    syncThawScope(it.value());
            }
        }
    }
    reconcile();
}

void CgroupFreezer::setTabVisible(int tabId, bool visible)
{
    if (tabId < 0)
        return;
    QSet<int> next = m_visibleTabs;
    if (visible)
        next.insert(tabId);
    else
        next.remove(tabId);
    if (next != m_visibleTabs)
        setVisibleTabs(next);
}

bool CgroupFreezer::hostsPartOfVisibleTab(pid_t pid) const
{
    for (int tabId : m_pidTabs.value(pid)) {
        if (m_visibleTabs.contains(tabId))
            return true;
    }
    return false;
}

bool CgroupFreezer::isPidFreezable(pid_t pid) const
{
    QSet<int> const tabs = m_pidTabs.value(pid);
    if (tabs.isEmpty())
        return false;
    for (int tabId : tabs) {
        if (m_visibleTabs.contains(tabId) || tabScopeMode(tabId) != ScopeMode::Frozen)
            return false;
    }
    return true;
}

bool CgroupFreezer::isPidScopable(pid_t pid) const
{
    QSet<int> const tabs = m_pidTabs.value(pid);
    if (tabs.isEmpty())
        return false;
    for (int tabId : tabs) {
        if (m_visibleTabs.contains(tabId) || tabScopeMode(tabId) == ScopeMode::None)
            return false;
    }
    return true;
}

CgroupFreezer::ScopeMode CgroupFreezer::weakestModeForPid(pid_t pid, int* weakestTab) const
{
    QSet<int> const tabs = m_pidTabs.value(pid);
    ScopeMode weakest = ScopeMode::Frozen;
    int bestTab = -1;
    for (int tabId : tabs) {
        ScopeMode const mode = m_visibleTabs.contains(tabId) ? ScopeMode::None : tabScopeMode(tabId);
        // Ties: the lowest tab id (deterministic).
        if (bestTab < 0 || static_cast<int>(mode) < static_cast<int>(weakest)
            || (mode == weakest && tabId < bestTab)) {
            weakest = mode;
            bestTab = tabId;
        }
    }
    if (weakestTab)
        *weakestTab = bestTab;
    return bestTab < 0 ? ScopeMode::None : weakest;
}

bool CgroupFreezer::thawTab(int tabId)
{
    if (tabId < 0)
        return true;
    cancelQueuedReclaims(tabId);
    bool ok = true;
    for (pid_t pid : m_tabPids.value(tabId)) {
        for (auto it = m_scopes.begin(); it != m_scopes.end(); ++it) {
            if (it->members.contains(pid) && (it->frozen || it->wantFrozen))
                ok = syncThawScope(it.value()) && ok;
        }
    }
    m_tabModes.remove(tabId);
    reconcile();
    return ok;
}

bool CgroupFreezer::isTabFrozen(int tabId) const
{
    pid_t const main = m_tabMainPid.value(tabId, 0);
    QSet<pid_t> const pids = main > 1 ? QSet<pid_t> { main } : m_tabPids.value(tabId);
    if (pids.isEmpty())
        return false;
    for (pid_t pid : pids) {
        if (!isPidFreezeRequested(pid))
            return false;
    }
    return true;
}

bool CgroupFreezer::isTabScopeFrozen(int tabId) const
{
    // One scope per process: the process's memory is charged to the scope it sits in.
    return isTabFrozen(tabId);
}

bool CgroupFreezer::hasFrozenScopes() const
{
    for (auto const& rec : m_scopes) {
        if (rec.frozen || rec.wantFrozen)
            return true;
    }
    return false;
}

void CgroupFreezer::setEarlyPlacementEnabled(bool enabled)
{
    if (m_earlyPlacement == enabled)
        return;
    m_earlyPlacement = enabled;
    reconcile();
}

// ---------------------------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------------------------

void CgroupFreezer::thawAll()
{
    m_tabModes.clear();
    for (auto it = m_scopes.begin(); it != m_scopes.end(); ++it) {
        if (it->frozen || it->wantFrozen)
            syncThawScope(it.value());
    }
    emitFrozenDiffs();
}

bool CgroupFreezer::isPidFrozen(pid_t pid) const
{
    if (pid <= 1)
        return false;
    if (m_backendKind == Backend::Hooks && m_testHooks.isPidFrozen)
        return m_testHooks.isPidFrozen(pid);

    for (auto const& rec : m_scopes) {
        if (!rec.members.contains(pid))
            continue;
        if (m_backendKind == Backend::Hooks)
            return rec.frozen;
        QString const events = scopeFilePath(rec, QStringLiteral("cgroup.events"));
        if (!events.isEmpty()) {
            QByteArray const content = readSmallProcOrSysFile(events);
            if (!content.isEmpty())
                return parseCgroupEventsFrozen(content);
        }
        return rec.frozen;
    }
    return false;
}

bool CgroupFreezer::isPidFreezeRequested(pid_t pid) const
{
    if (pid <= 1)
        return false;
    for (auto const& rec : m_scopes) {
        if (rec.members.contains(pid))
            return rec.frozen && rec.wantFrozen;
    }
    return false;
}

int CgroupFreezer::scopeIdHolding(pid_t pid) const
{
    if (pid <= 1)
        return -1;
    int const owner = m_pidOwner.value(pid, -1);
    if (owner >= 0) {
        auto const it = m_scopes.constFind(owner);
        if (it != m_scopes.constEnd() && it->members.contains(pid))
            return owner;
    }
    for (auto it = m_scopes.constBegin(); it != m_scopes.constEnd(); ++it) {
        if (it->members.contains(pid))
            return it.key();
    }
    return -1;
}

int CgroupFreezer::scopeIdOfPid(pid_t pid) const
{
    return scopeIdHolding(pid);
}

QSet<pid_t> CgroupFreezer::placedPidsForTab(int tabId) const
{
    QSet<pid_t> out;
    for (pid_t pid : m_tabPids.value(tabId)) {
        if (scopeIdHolding(pid) >= 0)
            out.insert(pid);
    }
    return out;
}

QString CgroupFreezer::scopeNameForTab(int tabId) const
{
    auto const it = m_scopes.constFind(scopeIdHolding(pidForTab(tabId)));
    return it != m_scopes.constEnd() ? it->name : QString();
}

QString CgroupFreezer::cgroupDirForTab(int tabId) const
{
    auto const it = m_scopes.constFind(scopeIdHolding(pidForTab(tabId)));
    return it != m_scopes.constEnd() ? it->dir : QString();
}

QStringList CgroupFreezer::cgroupDirsForTab(int tabId) const
{
    QStringList out;
    for (pid_t pid : m_tabPids.value(tabId)) {
        auto const it = m_scopes.constFind(scopeIdHolding(pid));
        if (it != m_scopes.constEnd() && !it->dir.isEmpty() && !out.contains(it->dir))
            out.append(it->dir);
    }
    out.sort();
    return out;
}

QString CgroupFreezer::cgroupDirForPid(pid_t pid) const
{
    auto const it = m_scopes.constFind(scopeIdHolding(pid));
    return it != m_scopes.constEnd() ? it->dir : QString();
}

QString CgroupFreezer::appSliceDir() const
{
    if (m_backendKind == Backend::FakeTree)
        return m_cgroupRoot + QStringLiteral("/app.slice");
    uid_t const uid = ::getuid();
    return m_cgroupRoot + QStringLiteral("/user.slice/user-%1.slice/user@%1.service/app.slice").arg(uid);
}

QString CgroupFreezer::scopeFilePath(ScopeRecord const& rec, QString const& fileName) const
{
    if (rec.dir.isEmpty() || !isAllowedScopeFile(fileName))
        return {};
    QString const expected = expectedScopeName(m_shellPid, rec.id);
    if (expected.isEmpty() || rec.name != expected)
        return {};
    // Re-validate containment before every access.
    if (!rec.dir.startsWith(m_cgroupRoot + QLatin1Char('/')) || !rec.dir.endsWith(QLatin1Char('/') + expected))
        return {};
    if (rec.dir.contains(QStringLiteral("/../")) || rec.dir.contains(QStringLiteral("/./")))
        return {};
    return rec.dir + QLatin1Char('/') + fileName;
}

// ---------------------------------------------------------------------------------------------
// Placement
// ---------------------------------------------------------------------------------------------

CgroupFreezer::ScopeRecord& CgroupFreezer::ensureScopeRecord(int scopeId)
{
    auto it = m_scopes.find(scopeId);
    if (it == m_scopes.end()) {
        ScopeRecord rec;
        rec.id = scopeId;
        rec.name = expectedScopeName(m_shellPid, scopeId);
        it = m_scopes.insert(scopeId, rec);
    }
    return it.value();
}

void CgroupFreezer::requestPlacement(int scopeId, QSet<pid_t> const& pids)
{
    if (pids.isEmpty() || !m_available)
        return;
    ScopeRecord& rec = ensureScopeRecord(scopeId);
    for (pid_t pid : pids) {
        m_pidOwner.insert(pid, scopeId);
        rec.attachInFlight.insert(pid);
    }

    switch (m_backendKind) {
    case Backend::Hooks:
        rec.created = true;
        confirmPlacement(scopeId, pids);
        return;
    case Backend::FakeTree:
        if (fakePlace(rec, pids))
            confirmPlacement(scopeId, pids);
        else
            placementFailed(scopeId, pids);
        return;
    case Backend::Systemd:
        if (rec.creationInFlight)
            return; // picked up once the scope exists
        if (rec.created && !rec.dir.isEmpty() && directPlacementActive()) {
            QSet<pid_t> placed;
            QSet<pid_t> rest;
            for (pid_t pid : pids)
                (placeDirectly(rec, pid) ? placed : rest).insert(pid);
            m_placedDirectly.unite(placed);
            if (!placed.isEmpty())
                confirmPlacement(scopeId, placed);
            if (!rest.isEmpty())
                attachProcessesAsync(scopeId, rest);
            return;
        }
        if (!rec.created)
            startTransientScopeAsync(scopeId, pids);
        else
            attachProcessesAsync(scopeId, pids);
        return;
    }
}

void CgroupFreezer::confirmPlacement(int scopeId, QSet<pid_t> const& pids)
{
    auto target = m_scopes.find(scopeId);
    if (target == m_scopes.end())
        return;
    for (pid_t pid : pids) {
        // A process lives in one cgroup. (Processes are never moved between our scopes; this only
        // matters if one was somewhere else of ours, e.g. a retried placement.)
        for (auto it = m_scopes.begin(); it != m_scopes.end(); ++it) {
            if (it.key() == scopeId || !it->members.contains(pid))
                continue;
            it->members.remove(pid);
            // In-memory backend: emulate the kernel, where moving a task out of a frozen cgroup into
            // a thawed one thaws it (and the other way round).
            if (m_backendKind == Backend::Hooks && it->frozen && !target->frozen && m_testHooks.thawPid)
                m_testHooks.thawPid(pid);
        }
        if (m_backendKind == Backend::Hooks && target->frozen && !target->members.contains(pid) && m_testHooks.freezePid)
            m_testHooks.freezePid(pid);
        target->members.insert(pid);
        target->attachInFlight.remove(pid);
        m_pidOwner.insert(pid, scopeId);
        if (m_backendKind == Backend::Systemd && !m_rssAnonAtPlacementKb.contains(pid)) {
            // Read just after the kernel moved it: an upper bound for what stays charged outside.
            QByteArray const status = readSmallProcOrSysFile(QStringLiteral("/proc/%1/status").arg(pid));
            for (QByteArray const& line : status.split('\n')) {
                if (line.startsWith("RssAnon:")) {
                    bool ok = false;
                    qint64 const kb = line.mid(8).trimmed().split(' ').value(0).toLongLong(&ok);
                    if (ok)
                        m_rssAnonAtPlacementKb.insert(pid, kb);
                    break;
                }
            }
        }
    }
    if (target->placeholder > 0 && !target->members.isEmpty()) {
        killPlaceholder(target->placeholder, target->placeholderStack);
        target->placeholder = 0;
        target->placeholderStack = nullptr;
    }
    // Scopes left empty are handed back by reconcileOnce().
    reconcile();
}

void CgroupFreezer::placementFailed(int scopeId, QSet<pid_t> const& pids)
{
    auto target = m_scopes.find(scopeId);
    for (pid_t pid : pids) {
        if (target != m_scopes.end())
            target->attachInFlight.remove(pid);
        int actualOwner = -1;
        for (auto it = m_scopes.constBegin(); it != m_scopes.constEnd(); ++it) {
            if (it->members.contains(pid)) {
                actualOwner = it.key();
                break;
            }
        }
        if (actualOwner >= 0) {
            m_pidOwner.insert(pid, actualOwner);
        } else {
            // Remember the failure (as a negative owner) so a process that can't be moved isn't
            // retried on every reconcile; it gets kMaxPlacementFailuresPerPid tries.
            int const previousOwner = m_pidOwner.value(pid, -1);
            int const failures = (previousOwner <= -2 ? -previousOwner - 1 : 0) + 1;
            m_pidOwner.insert(pid, -(failures + 1));
        }
    }
}

bool CgroupFreezer::fakePlace(ScopeRecord& rec, QSet<pid_t> const& pids)
{
    QString const dir = m_cgroupRoot + QStringLiteral("/app.slice/") + rec.name;
    if (!QDir().mkpath(dir))
        return false;
    auto ensureFile = [&](QString const& name, QByteArray const& content) {
        QFile f(dir + QLatin1Char('/') + name);
        if (f.exists())
            return;
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            f.write(content);
    };
    ensureFile(QStringLiteral("cgroup.freeze"), "0\n");
    ensureFile(QStringLiteral("cgroup.events"), "populated 1\nfrozen 0\n");
    ensureFile(QStringLiteral("cgroup.procs"), QByteArray());
    ensureFile(QStringLiteral("cpu.weight"), "100\n");
    ensureFile(QStringLiteral("memory.reclaim"), QByteArray());
    ensureFile(QStringLiteral("memory.current"), "0\n");
    ensureFile(QStringLiteral("memory.swap.current"), "0\n");
    ensureFile(QStringLiteral("memory.stat"), "anon 0\nfile 0\nworkingset_refault_anon 0\n");

    // Emulate migration: a process lives in exactly one cgroup.
    QDir slice(m_cgroupRoot + QStringLiteral("/app.slice"));
    for (QString const& other : slice.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (other == rec.name)
            continue;
        QString const procsPath = slice.filePath(other) + QStringLiteral("/cgroup.procs");
        QSet<pid_t> procs = parsePidList(readSmallProcOrSysFile(procsPath));
        if (!procs.intersects(pids))
            continue;
        procs.subtract(pids);
        QByteArray out;
        for (pid_t p : procs)
            out += QByteArray::number(static_cast<qint64>(p)) + '\n';
        QFile f(procsPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            f.write(out);
    }

    QString const procsPath = dir + QStringLiteral("/cgroup.procs");
    QSet<pid_t> procs = parsePidList(readSmallProcOrSysFile(procsPath));
    procs.unite(pids);
    QList<pid_t> sorted(procs.cbegin(), procs.cend());
    std::sort(sorted.begin(), sorted.end());
    QByteArray out;
    for (pid_t p : sorted)
        out += QByteArray::number(static_cast<qint64>(p)) + '\n';
    QFile f(procsPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    f.write(out);
    f.close();

    rec.dir = QDir(dir).canonicalPath();
    rec.created = true;
    return !rec.dir.isEmpty();
}

bool CgroupFreezer::resolveScopeDir(ScopeRecord& rec)
{
    if (m_backendKind != Backend::Systemd)
        return !rec.dir.isEmpty();

    QSet<pid_t> candidates = rec.members;
    candidates.unite(rec.attachInFlight);
    for (pid_t pid : candidates) {
        QByteArray const cgroupRaw = readSmallProcOrSysFile(
            QStringLiteral("/proc/%1/cgroup").arg(static_cast<qint64>(pid)));
        QString const relPath = parseCgroupV2RelativePath(cgroupRaw);
        if (!validateScopeCgroupPath(relPath, m_shellPid, rec.id))
            continue;

        QString const fullDir = m_cgroupRoot + relPath;
        QFileInfo const dirInfo(fullDir);
        if (!dirInfo.exists() || !dirInfo.isDir())
            continue;
        QString const canonical = dirInfo.canonicalFilePath();
        QString const expectedLeaf = QLatin1Char('/') + rec.name;
        if (!canonical.startsWith(m_cgroupRoot + QLatin1Char('/')) || !canonical.endsWith(expectedLeaf))
            continue;
        if (::access(QFile::encodeName(canonical + QStringLiteral("/cgroup.freeze")).constData(), W_OK) != 0)
            continue;
        rec.dir = canonical;
        return true;
    }
    return false;
}

void CgroupFreezer::startTransientScopeAsync(int scopeId, QSet<pid_t> const& pidsIn)
{
#if defined(RAVEL_HAS_QT_DBUS)
    QDBusConnection bus = sessionBus();
    if (!bus.isConnected()) {
        markBackendUnavailableOnce(QStringLiteral("session D-Bus disconnected"), Support::Stopped);
        placementFailed(scopeId, pidsIn);
        return;
    }

    auto it = m_scopes.find(scopeId);
    if (it == m_scopes.end())
        return;

    QSet<pid_t> pids;
    for (pid_t pid : pidsIn) {
        if (isPidAlive(pid))
            pids.insert(pid);
    }
    if (pids.isEmpty()) {
        placementFailed(scopeId, pidsIn);
        return;
    }

    registerSystemdDbusTypesOnce();
    cleanUpCrashedShellScopesOnce();

    ScopeRecord& rec = it.value();
    rec.creationInFlight = true;
    rec.released = false;
    rec.resolveRetries = 0;

    QList<quint32> pidList;
    for (pid_t pid : pids)
        pidList.append(static_cast<quint32>(pid));
    QList<SystemdUnitProperty> props;
    props.append(SystemdUnitProperty { QStringLiteral("PIDs"), QDBusVariant(QVariant::fromValue(pidList)) });
    props.append(SystemdUnitProperty { QStringLiteral("Delegate"), QDBusVariant(true) });
    props.append(SystemdUnitProperty { QStringLiteral("CollectMode"), QDBusVariant(QStringLiteral("inactive-or-failed")) });
    props.append(SystemdUnitProperty { QStringLiteral("Description"), QDBusVariant(QStringLiteral("Ravel tab process")) });

    QList<SystemdAuxUnit> aux;

    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromLatin1(kSystemdService),
        QString::fromLatin1(kSystemdPath),
        QString::fromLatin1(kSystemdManagerIface),
        QStringLiteral("StartTransientUnit"));
    msg << rec.name
        << QStringLiteral("fail")
        << QVariant::fromValue(props)
        << QVariant::fromValue(aux);

    QDBusPendingCall pending = bus.asyncCall(msg, 2000);
    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, scopeId, pids, watcher]() {
        watcher->deleteLater();
        auto recIt = m_scopes.find(scopeId);
        if (recIt == m_scopes.end())
            return;

        if (watcher->isError()) {
            QString const errName = watcher->error().name();
            QString const errMsg = watcher->error().message();
            recIt->creationInFlight = false;
            if (errName == QStringLiteral("org.freedesktop.systemd1.UnitExists")) {
                // The tab's earlier scope is still around: add the processes to it instead.
                recIt->created = true;
                attachProcessesAsync(scopeId, recIt->attachInFlight);
                return;
            }
            std::cerr << "ravel-shell: StartTransientUnit(" << recIt->name.toStdString()
                      << ") failed: " << errName.toStdString() << ": " << errMsg.toStdString() << "\n";
            QSet<pid_t> const failed = recIt->attachInFlight;
            placementFailed(scopeId, failed);
            // A process that exited meanwhile ("NoSuchProcess") must not disable the backend globally.
            if (!m_available)
                return;
            if (errName == QStringLiteral("org.freedesktop.DBus.Error.AccessDenied"))
                markBackendUnavailableOnce(errName + QStringLiteral(": ") + errMsg, Support::CantWork);
            else if (errName == QStringLiteral("org.freedesktop.DBus.Error.ServiceUnknown"))
                waitForSession(QStringLiteral("the user's systemd left the session bus"));
            else if (errName == QStringLiteral("org.freedesktop.DBus.Error.NoReply"))
                waitForServiceManagerReply();
            return;
        }

        m_noReplyWaits = 0;
        recIt->created = true;
        Q_UNUSED(pids);
        pollScopeReady(scopeId);
    });
#else
    Q_UNUSED(scopeId);
    markBackendUnavailableOnce(QStringLiteral("built without Qt6::DBus"), Support::CantWork);
    placementFailed(scopeId, pidsIn);
#endif
}

void CgroupFreezer::pollScopeReady(int scopeId)
{
    auto recIt = m_scopes.find(scopeId);
    if (recIt == m_scopes.end())
        return;
    ScopeRecord& rec = recIt.value();

    if (resolveScopeDir(rec)) {
        rec.creationInFlight = false;
        // Confirm the processes that really are inside now; attach the ones requested meanwhile.
        QSet<pid_t> inside;
        QSet<pid_t> stillOutside;
        QSet<pid_t> const actual = parsePidList(readSmallProcOrSysFile(rec.dir + QStringLiteral("/cgroup.procs")));
        for (pid_t pid : std::as_const(rec.attachInFlight)) {
            if (actual.contains(pid))
                inside.insert(pid);
            else
                stillOutside.insert(pid);
        }
        if (!inside.isEmpty())
            confirmPlacement(scopeId, inside);
        if (!stillOutside.isEmpty())
            attachProcessesAsync(scopeId, stillOutside);
        return;
    }

    if (rec.resolveRetries >= kMaxScopePollRetries) {
        rec.creationInFlight = false;
        placementFailed(scopeId, rec.attachInFlight);
        return;
    }

    ++rec.resolveRetries;
    QTimer::singleShot(kScopePollIntervalMs, this, [this, scopeId]() {
        pollScopeReady(scopeId);
    });
}

void CgroupFreezer::attachProcessesAsync(int scopeId, QSet<pid_t> const& pidsIn)
{
#if defined(RAVEL_HAS_QT_DBUS)
    QDBusConnection bus = sessionBus();
    auto it = m_scopes.find(scopeId);
    if (it == m_scopes.end() || pidsIn.isEmpty())
        return;
    if (!bus.isConnected()) {
        placementFailed(scopeId, pidsIn);
        return;
    }

    QSet<pid_t> pids;
    for (pid_t pid : pidsIn) {
        if (isPidAlive(pid))
            pids.insert(pid);
    }
    if (pids.isEmpty()) {
        placementFailed(scopeId, pidsIn);
        return;
    }

    QList<quint32> pidList;
    for (pid_t pid : pids)
        pidList.append(static_cast<quint32>(pid));

    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromLatin1(kSystemdService),
        QString::fromLatin1(kSystemdPath),
        QString::fromLatin1(kSystemdManagerIface),
        QStringLiteral("AttachProcessesToUnit"));
    msg << it->name << QString() << QVariant::fromValue(pidList);

    QDBusPendingCall pending = bus.asyncCall(msg, 2000);
    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, scopeId, pids, watcher]() {
        watcher->deleteLater();
        auto recIt = m_scopes.find(scopeId);
        if (recIt == m_scopes.end())
            return;
        if (watcher->isError()) {
            QString const errName = watcher->error().name();
            if (errName == QStringLiteral("org.freedesktop.systemd1.NoSuchUnit")
                || errName == QStringLiteral("org.freedesktop.systemd1.UnitInactive")) {
                // The empty scope was collected; create it again next time.
                recIt->created = false;
                recIt->dir.clear();
            } else {
                std::cerr << "ravel-shell: AttachProcessesToUnit(" << recIt->name.toStdString()
                          << ") failed: " << errName.toStdString() << ": "
                          << watcher->error().message().toStdString() << "\n";
            }
            placementFailed(scopeId, pids);
            return;
        }
        if (recIt->dir.isEmpty())
            resolveScopeDir(recIt.value());
        confirmPlacement(scopeId, pids);
    });
#else
    Q_UNUSED(scopeId);
    Q_UNUSED(pidsIn);
#endif
}

// ---------------------------------------------------------------------------------------------
// RAV-48 step 2: memory squeeze and CPU priority
// ---------------------------------------------------------------------------------------------

QHash<QString, quint64> CgroupFreezer::parseMemoryStat(QByteArray const& content)
{
    QHash<QString, quint64> out;
    for (QByteArray const& raw : content.split('\n')) {
        QByteArray const line = raw.trimmed();
        qsizetype const space = line.indexOf(' ');
        if (space <= 0)
            continue;
        bool ok = false;
        quint64 const value = line.mid(space + 1).trimmed().toULongLong(&ok);
        if (ok)
            out.insert(QString::fromLatin1(line.left(space)), value);
    }
    return out;
}

QList<int> CgroupFreezer::sleepingScopeIdsForTab(int tabId) const
{
    QList<int> out;
    for (pid_t pid : m_tabPids.value(tabId)) {
        // Only a process no awake or visible tab uses: squeezing one would page out what the user
        // is looking at (or will be, any moment).
        if (!isPidScopable(pid))
            continue;
        int const id = scopeIdHolding(pid);
        if (id >= 0 && !out.contains(id))
            out.append(id);
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool CgroupFreezer::startReclaim(int tabId, quint64 bytes, ReclaimDone done)
{
    if (bytes == 0)
        return false;
    // The containment check happens here, on the owning thread; the worker only writes.
    struct Job {
        QString path;
        quint64 weight { 0 };
    };
    QList<Job> jobs;
    quint64 totalWeight = 0;
    for (int id : sleepingScopeIdsForTab(tabId)) {
        auto const it = m_scopes.constFind(id);
        if (it == m_scopes.constEnd())
            continue;
        QString const path = scopeFilePath(it.value(), QStringLiteral("memory.reclaim"));
        if (path.isEmpty())
            continue;
        bool ok = false;
        quint64 const current = readSmallProcOrSysFile(scopeFilePath(it.value(), QStringLiteral("memory.current"))).trimmed().toULongLong(&ok);
        Job job { path, ok ? current : 0 };
        totalWeight += job.weight;
        jobs.append(job);
    }
    if (jobs.isEmpty())
        return false;
    // Split `bytes` by what each scope holds (evenly when nothing could be read).
    static quint64 const pageSize = static_cast<quint64>(std::max<long>(4096, ::sysconf(_SC_PAGESIZE)));
    QList<QPair<QString, QByteArray>> writes;
    for (Job const& job : std::as_const(jobs)) {
        long double const share = totalWeight > 0
            ? static_cast<long double>(job.weight) / static_cast<long double>(totalWeight)
            : 1.0L / static_cast<long double>(jobs.size());
        quint64 const part = static_cast<quint64>(static_cast<long double>(bytes) * share);
        if (part < pageSize && totalWeight > 0 && jobs.size() > 1)
            continue; // holds next to nothing: nothing worth asking for in this one
        writes.append({ job.path, QByteArray::number(std::max(part, pageSize)) });
    }
    if (writes.isEmpty())
        return false;

    auto writer = m_reclaimWriterForTesting;
    // Set when the tab wakes before the worker gets to this job: then it is skipped, so a tab the
    // user is looking at never has its memory pushed out.
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    m_reclaimCancels[tabId].append(cancelled);
    // `done` runs once, after the last of this request's writes.
    struct Outcome {
        int left { 0 };
        bool anyOk { false };
        ReclaimDone done;
    };
    auto outcome = std::make_shared<Outcome>();
    outcome->left = writes.size();
    outcome->done = std::move(done);
    for (auto const& write : std::as_const(writes)) {
        ++m_reclaimsInFlight;
        m_reclaimPool.start([this, tabId, path = write.first, payload = write.second, writer, cancelled, outcome]() {
            bool ok = false;
            if (cancelled->load()) {
                ok = false;
            } else if (writer) {
                ok = writer(path, payload);
            } else {
                // The kernel reclaims what it can and returns EAGAIN when it fell short of the full
                // amount; that still counts as done.
                ok = writeBytesSysfs(path, payload) || errno == EAGAIN;
            }
            // Report back on the owner's thread. The destructor waits for this pool, so `this` is
            // alive here; a result still queued when it is destroyed is dropped with it.
            QMetaObject::invokeMethod(this, [this, tabId, cancelled, ok, outcome]() {
                --m_reclaimsInFlight;
                outcome->anyOk = outcome->anyOk || ok;
                if (--outcome->left > 0)
                    return;
                if (auto it = m_reclaimCancels.find(tabId); it != m_reclaimCancels.end()) {
                    it->removeAll(cancelled);
                    if (it->isEmpty())
                        m_reclaimCancels.erase(it);
                }
                if (outcome->done)
                    outcome->done(outcome->anyOk);
            }, Qt::QueuedConnection);
        });
    }
    return true;
}

void CgroupFreezer::cancelQueuedReclaims(int tabId)
{
    for (auto const& flag : m_reclaimCancels.value(tabId))
        flag->store(true);
}

void CgroupFreezer::setReclaimWriterForTesting(std::function<bool(QString const&, QByteArray const&)> writer)
{
    m_reclaimPool.waitForDone();
    m_reclaimWriterForTesting = std::move(writer);
}

bool CgroupFreezer::waitForReclaimsForTesting(int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (m_reclaimsInFlight > 0 && timer.elapsed() < timeoutMs) {
        m_reclaimPool.waitForDone(10);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    return m_reclaimsInFlight == 0;
}

std::optional<quint64> CgroupFreezer::readMemoryCurrent(int tabId) const
{
    std::optional<quint64> total;
    for (int id : sleepingScopeIdsForTab(tabId)) {
        auto const it = m_scopes.constFind(id);
        if (it == m_scopes.constEnd())
            continue;
        QString const path = scopeFilePath(it.value(), QStringLiteral("memory.current"));
        if (path.isEmpty())
            continue;
        bool ok = false;
        quint64 const value = readSmallProcOrSysFile(path).trimmed().toULongLong(&ok);
        if (ok)
            total = total.value_or(0) + value;
    }
    return total;
}

QHash<QString, quint64> CgroupFreezer::readMemoryStat(int tabId) const
{
    QHash<QString, quint64> total;
    for (int id : sleepingScopeIdsForTab(tabId)) {
        auto const it = m_scopes.constFind(id);
        if (it == m_scopes.constEnd())
            continue;
        QString const path = scopeFilePath(it.value(), QStringLiteral("memory.stat"));
        if (path.isEmpty())
            continue;
        QHash<QString, quint64> const one = parseMemoryStat(readSmallProcOrSysFile(path));
        for (auto kv = one.constBegin(); kv != one.constEnd(); ++kv)
            total[kv.key()] += kv.value();
    }
    return total;
}

std::optional<quint64> CgroupFreezer::readTabMemoryBytes(int tabId) const
{
    if (m_backendKind == Backend::Hooks)
        return std::nullopt;
    QSet<int> seenScopes;
    std::optional<quint64> total;
    for (pid_t pid : m_tabPids.value(tabId)) {
        int const id = scopeIdHolding(pid);
        if (id < 0 || seenScopes.contains(id))
            continue;
        seenScopes.insert(id);
        auto const it = m_scopes.constFind(id);
        if (it == m_scopes.constEnd() || it->released)
            continue;
        QString const curPath = scopeFilePath(it.value(), QStringLiteral("memory.current"));
        if (curPath.isEmpty())
            continue;
        bool okCur = false;
        quint64 const cur = readSmallProcOrSysFile(curPath).trimmed().toULongLong(&okCur);
        if (!okCur)
            continue;
        // Subtract reclaimable disk page cache (active_file + inactive_file) so file reads/writes
        // never inflate a tab's memory footprint; shmem sits on anon lists and stays counted.
        quint64 fileCache = 0;
        QString const statPath = scopeFilePath(it.value(), QStringLiteral("memory.stat"));
        if (!statPath.isEmpty()) {
            QHash<QString, quint64> const stat = parseMemoryStat(readSmallProcOrSysFile(statPath));
            fileCache = stat.value(QStringLiteral("active_file"), 0) + stat.value(QStringLiteral("inactive_file"), 0);
        }
        quint64 const resident = cur > fileCache ? (cur - fileCache) : 0;
        quint64 swap = 0;
        QString const swapPath = scopeFilePath(it.value(), QStringLiteral("memory.swap.current"));
        if (!swapPath.isEmpty()) {
            bool okSwap = false;
            quint64 const s = readSmallProcOrSysFile(swapPath).trimmed().toULongLong(&okSwap);
            if (okSwap)
                swap = s;
        }
        total = total.value_or(0) + resident + swap;
    }
    return total;
}

CgroupFreezer::CgroupMemoryFootprint CgroupFreezer::readBrowserMemoryFootprint() const
{
    CgroupMemoryFootprint out;
    if (m_backendKind == Backend::Hooks)
        return out;

    // Count only memory that unloading can actually free: subtract reclaimable disk page cache
    // (active_file + inactive_file from memory.stat) from memory.current. shmem stays on anon
    // lists so renderer and GPU shared bitmaps remain counted.
    auto readCgroupPair = [](QString const& dir, quint64& resident, quint64& swap) -> bool {
        bool okCur = false;
        quint64 const cur = readSmallProcOrSysFile(dir + QStringLiteral("/memory.current")).trimmed().toULongLong(&okCur);
        if (!okCur)
            return false;
        QHash<QString, quint64> const stat = parseMemoryStat(readSmallProcOrSysFile(dir + QStringLiteral("/memory.stat")));
        quint64 const fileCache = stat.value(QStringLiteral("active_file"), 0) + stat.value(QStringLiteral("inactive_file"), 0);
        resident += (cur > fileCache) ? (cur - fileCache) : 0;
        bool okSwap = false;
        quint64 const sw = readSmallProcOrSysFile(dir + QStringLiteral("/memory.swap.current")).trimmed().toULongLong(&okSwap);
        if (okSwap)
            swap += sw;
        return true;
    };

    // 1. All active tab process scopes (unique per scopeId, so shared processes are never double-counted).
    QSet<QString> countedDirs;
    for (auto it = m_scopes.constBegin(); it != m_scopes.constEnd(); ++it) {
        if (it->released || it->dir.isEmpty())
            continue;
        QString const curPath = scopeFilePath(it.value(), QStringLiteral("memory.current"));
        if (curPath.isEmpty())
            continue;
        if (readCgroupPair(it->dir, out.residentBytes, out.swapBytes)) {
            out.valid = true;
            countedDirs.insert(it->dir);
        }
    }

    // 2. Shell cgroup (holds ravel-shell, GPU, network, image and audio helpers).
    if (m_backendKind == Backend::FakeTree) {
        QString const fakeShellDir = m_cgroupRoot + QStringLiteral("/app.slice/ravel-shell-%1.scope").arg(static_cast<qint64>(m_shellPid));
        if (!countedDirs.contains(fakeShellDir)
            && readCgroupPair(fakeShellDir, out.shellResidentBytes, out.shellSwapBytes)) {
            out.residentBytes += out.shellResidentBytes;
            out.swapBytes += out.shellSwapBytes;
            out.valid = true;
        }
        return out;
    }

    static constexpr qint64 kShellCgroupCacheTtlMs = 60LL * 1000LL;
    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    bool const cacheFresh = !m_cachedShellCgroupDir.isEmpty() && (nowMs - m_cachedShellCgroupAtMs) < kShellCgroupCacheTtlMs;

    QString shellDir = cacheFresh ? m_cachedShellCgroupDir : QString();
    if (shellDir.isEmpty()) {
        QString const relPath = parseCgroupV2RelativePath(readSmallProcOrSysFile(QStringLiteral("/proc/self/cgroup")));
        if (relPath.isEmpty())
            return out;
        shellDir = QFileInfo(m_cgroupRoot + relPath).canonicalFilePath();
        if (shellDir.isEmpty() || !shellDir.startsWith(m_cgroupRoot + QLatin1Char('/')))
            return out;
    }
    if (countedDirs.contains(shellDir))
        return out;

    // Only read the shell cgroup's memory.current directly when it contains exclusively this
    // Ravel shell and its descendants. If Ravel was started inside a shared scope (e.g. a
    // terminal, desktop session, or test runner), summing that scope would bill unrelated apps
    // to Ravel; fall back to /proc/<pid>/status only for Ravel's own unscoped processes there.
    bool dedicated = false;
    QList<pid_t> ravelShellProcs;
    if (cacheFresh && m_cachedShellCgroupDedicated) {
        dedicated = true;
    } else {
        QSet<pid_t> const procs = parsePidList(readSmallProcOrSysFile(shellDir + QStringLiteral("/cgroup.procs")));
        QSet<pid_t> const placeholders = placeholderPids();
        dedicated = !procs.isEmpty();
        QSet<pid_t> foreignPids;
        for (pid_t pid : procs) {
            if (placeholders.contains(pid))
                continue;
            if (cacheFresh && m_cachedForeignShellPids.contains(pid)) {
                dedicated = false;
                foreignPids.insert(pid);
                continue;
            }
            if (pid == m_shellPid || isProcessOwnedByShell(pid, m_shellPid)) {
                ravelShellProcs.append(pid);
            } else {
                dedicated = false;
                foreignPids.insert(pid);
            }
        }
        m_cachedShellCgroupDir = shellDir;
        m_cachedShellCgroupDedicated = dedicated;
        m_cachedForeignShellPids = std::move(foreignPids);
        m_cachedShellCgroupAtMs = nowMs;
    }

    if (dedicated) {
        if (readCgroupPair(shellDir, out.shellResidentBytes, out.shellSwapBytes)) {
            out.residentBytes += out.shellResidentBytes;
            out.swapBytes += out.shellSwapBytes;
            out.valid = true;
        }
    } else {
        for (pid_t pid : ravelShellProcs) {
            QByteArray const status = readSmallProcOrSysFile(QStringLiteral("/proc/%1/status").arg(static_cast<qint64>(pid)));
            if (status.isEmpty())
                continue;
            bool sawAny = false;
            for (QByteArray const& line : status.split('\n')) {
                if (line.startsWith("RssAnon:")) {
                    bool ok = false;
                    quint64 const kb = line.mid(8).trimmed().split(' ').value(0).toULongLong(&ok);
                    if (ok) {
                        out.shellResidentBytes += kb * 1024ULL;
                        sawAny = true;
                    }
                } else if (line.startsWith("VmSwap:")) {
                    bool ok = false;
                    quint64 const kb = line.mid(7).trimmed().split(' ').value(0).toULongLong(&ok);
                    if (ok) {
                        out.shellSwapBytes += kb * 1024ULL;
                        sawAny = true;
                    }
                }
            }
            if (sawAny)
                out.valid = true;
        }
        out.residentBytes += out.shellResidentBytes;
        out.swapBytes += out.shellSwapBytes;
    }
    return out;
}

int CgroupFreezer::appliedCpuWeight(int tabId) const
{
    auto const it = m_scopes.constFind(scopeIdHolding(pidForTab(tabId)));
    return it != m_scopes.constEnd() ? it->cpuWeight : kDefaultCpuWeight;
}

void CgroupFreezer::applyCpuWeight(ScopeRecord& rec, int weight)
{
    if (rec.cpuWeight == weight || m_backendKind == Backend::Hooks) {
        rec.cpuWeight = weight;
        return;
    }
    if (rec.dir.isEmpty())
        return; // applied once the scope exists
    if (!rec.cpuWeightViaSystemd) {
        QString const path = scopeFilePath(rec, QStringLiteral("cpu.weight"));
        if (!path.isEmpty() && writeBytesSysfs(path, QByteArray::number(weight))) {
            rec.cpuWeight = weight;
            return;
        }
        if (m_backendKind != Backend::Systemd)
            return;
        // The cpu controller isn't enabled for the scope yet; systemd enables it on request.
        rec.cpuWeightViaSystemd = true;
    }
    rec.cpuWeight = weight;
    if (rec.cpuWeightTarget != weight) {
        rec.cpuWeightTarget = weight;
        rec.cpuWeightFailures = 0;
    }
    setCpuWeightViaSystemdAsync(rec.id, weight);
}

void CgroupFreezer::setCpuWeightViaSystemdAsync(int scopeId, int weight)
{
#if defined(RAVEL_HAS_QT_DBUS)
    QDBusConnection bus = sessionBus();
    auto it = m_scopes.find(scopeId);
    if (!bus.isConnected() || it == m_scopes.end())
        return;
    registerSystemdDbusTypesOnce();
    QList<SystemdUnitProperty> props;
    props.append(SystemdUnitProperty { QStringLiteral("CPUWeight"), QDBusVariant(QVariant::fromValue(static_cast<quint64>(weight))) });
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromLatin1(kSystemdService),
        QString::fromLatin1(kSystemdPath),
        QString::fromLatin1(kSystemdManagerIface),
        QStringLiteral("SetUnitProperties"));
    msg << it->name << true << QVariant::fromValue(props);
    QDBusPendingCall pending = bus.asyncCall(msg, 2000);
    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, scopeId, weight, watcher]() {
        watcher->deleteLater();
        if (!watcher->isError())
            return;
        auto recIt = m_scopes.find(scopeId);
        if (recIt == m_scopes.end() || recIt->cpuWeightTarget != weight)
            return; // the scope is gone, or a newer weight was asked for meanwhile
        // Retry on a later reconcile, but only a few times: reconcile runs many times a second
        // while tabs change, and a failing call must not turn into a D-Bus storm.
        if (++recIt->cpuWeightFailures < kMaxCpuWeightTries) {
            recIt->cpuWeight = -1;
            return;
        }
        std::cerr << "ravel-shell: could not set CPUWeight=" << weight << " on " << recIt->name.toStdString()
                  << " (gave up after " << kMaxCpuWeightTries << " tries): "
                  << watcher->error().name().toStdString() << "\n";
    });
#else
    Q_UNUSED(scopeId);
    Q_UNUSED(weight);
#endif
}

// ---------------------------------------------------------------------------------------------
// Applying state
// ---------------------------------------------------------------------------------------------

bool CgroupFreezer::writeScopeFreeze(ScopeRecord& rec, bool freeze)
{
    rec.wantFrozen = freeze;
    if (m_backendKind == Backend::Hooks) {
        if (rec.frozen == freeze)
            return true;
        QElapsedTimer timer;
        timer.start();
        bool ok = true;
        for (pid_t pid : std::as_const(rec.members)) {
            if (freeze)
                ok = (m_testHooks.freezePid ? m_testHooks.freezePid(pid) : true) && ok;
            else
                ok = (m_testHooks.thawPid ? m_testHooks.thawPid(pid) : true) && ok;
        }
        if (!freeze)
            m_lastThawLatencyMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;
        if (ok)
            rec.frozen = freeze;
        return ok;
    }

    QString const freezePath = scopeFilePath(rec, QStringLiteral("cgroup.freeze"));
    if (freezePath.isEmpty()) {
        if (!freeze)
            rec.frozen = false;
        return !freeze;
    }

    QElapsedTimer timer;
    if (!freeze)
        timer.start();
    bool const ok = writeSingleCharSysfs(freezePath, freeze ? '1' : '0');
    if (!ok)
        return false;
    if (!freeze)
        m_lastThawLatencyMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;

    if (m_backendKind == Backend::FakeTree) {
        // The kernel flips cgroup.events itself; the fake tree mirrors it.
        writeBytesSysfs(scopeFilePath(rec, QStringLiteral("cgroup.events")),
            freeze ? QByteArray("populated 1\nfrozen 1\n") : QByteArray("populated 1\nfrozen 0\n"));
    }
    rec.frozen = freeze;
    return true;
}

bool CgroupFreezer::syncThawScope(ScopeRecord& rec)
{
    return writeScopeFreeze(rec, false);
}

void CgroupFreezer::reconcile()
{
    if (m_inReconcile) {
        m_reconcileAgain = true;
        return;
    }
    m_inReconcile = true;
    // Never freeze on a stale picture of what the user sees: let the owner re-collect the process
    // sets of visible tabs and views first (it may call setTabPids; that just asks for another round).
    if (m_beforeFreezeHook && !m_inBeforeFreezeHook && aScopeMayFreezeSoon()) {
        m_inBeforeFreezeHook = true;
        m_beforeFreezeHook();
        m_inBeforeFreezeHook = false;
    }
    int rounds = 0;
    do {
        m_reconcileAgain = false;
        reconcileOnce();
        emitFrozenDiffs();
    } while (m_reconcileAgain && ++rounds < 8);
    m_inReconcile = false;
}

bool CgroupFreezer::aScopeMayFreezeSoon() const
{
    if (!m_available)
        return false;
    for (auto const& rec : m_scopes) {
        if (rec.frozen && rec.wantFrozen)
            continue;
        for (pid_t pid : rec.members) {
            if (isPidFreezable(pid))
                return true;
        }
    }
    return false;
}

void CgroupFreezer::reconcileOnce()
{
    pruneDeadPids();

    // A helper serves exactly its renderer's tabs (whatever the tabs' own process sets say, which
    // may lag a moment behind), so its scope's decisions are the renderer's.
    for (auto it = m_helperOwner.constBegin(); it != m_helperOwner.constEnd(); ++it) {
        if (m_pidTabs.contains(it.key()))
            m_pidTabs.insert(it.key(), m_pidTabs.value(it.value()));
    }

    // Scopes whose process exited (or never arrived) hold nothing any more: hand them back to
    // systemd now, so they don't pile up until exit.
    for (auto it = m_scopes.begin(); it != m_scopes.end();) {
        if (it->members.isEmpty() && it->attachInFlight.isEmpty() && !it->creationInFlight) {
            if (it->frozen || it->wantFrozen)
                syncThawScope(it.value());
            killPlaceholder(it->placeholder, it->placeholderStack); // a ready scope whose process died first
            releaseScopeUnit(it.value(), /*blocking=*/false);
            it = m_scopes.erase(it);
        } else {
            ++it;
        }
    }

    auto scopeMayFreeze = [&](ScopeRecord const& rec) -> bool {
        if (!m_available || rec.members.isEmpty())
            return false;
        for (pid_t pid : rec.members) {
            if (!isPidFreezable(pid))
                return false;
        }
        return true;
    };

    // Pass A: thaw every scope that must not be frozen (synchronously, first).
    for (auto it = m_scopes.begin(); it != m_scopes.end(); ++it) {
        if ((it->frozen || it->wantFrozen) && !scopeMayFreeze(it.value()))
            syncThawScope(it.value());
    }

    // Pass B: give every known process that has no scope yet one of its own. A placed process is
    // never moved again: cgroup v2 leaves what it allocated charged where it was.
    if (m_available) {
        QList<pid_t> unplaced;
        QList<pid_t> helpers;
        for (auto it = m_pidTabs.constBegin(); it != m_pidTabs.constEnd(); ++it) {
            pid_t const pid = it.key();
            int const owner = m_pidOwner.value(pid, -1);
            if (owner >= 0)
                continue; // placed, or its placement is in flight
            if (owner <= -2 && -owner - 1 >= kMaxPlacementFailuresPerPid)
                continue; // gave up on this process
            if (m_helperOwner.contains(pid)) {
                helpers.append(pid); // joins its renderer's scope, below
                continue;
            }
            // Early placement: a process goes into its scope as soon as it is known, so what it
            // allocates is charged there and can be reclaimed when its tabs sleep. Otherwise only
            // once every tab it hosts sleeps.
            if (!m_earlyPlacement && !isPidScopable(pid))
                continue;
            unplaced.append(pid);
        }
        std::sort(unplaced.begin(), unplaced.end());
        for (pid_t pid : unplaced) {
            int const ready = takeReadyScope();
            requestPlacement(ready >= 0 ? ready : m_nextScopeId++, { pid });
        }
        // Helpers go where their renderer is (or is going); one whose renderer has no scope (yet,
        // or ever) waits in the shell's cgroup rather than get a scope of its own.
        std::sort(helpers.begin(), helpers.end());
        for (pid_t pid : helpers) {
            int const rendererScope = m_pidOwner.value(m_helperOwner.value(pid), -1);
            if (rendererScope >= 0 && m_scopes.contains(rendererScope))
                requestPlacement(rendererScope, { pid });
        }
    }

    // Pass C: freeze scopes whose every process hosts only hidden, freeze-eligible tabs.
    for (auto it = m_scopes.begin(); it != m_scopes.end(); ++it) {
        ScopeRecord& rec = it.value();
        if (!scopeMayFreeze(rec)) {
            rec.wantFrozen = false;
            continue;
        }
        if (rec.frozen && rec.wantFrozen)
            continue;
        if (m_backendKind != Backend::Hooks) {
            if (rec.dir.isEmpty() && !resolveScopeDir(rec))
                continue;
            // Safety: never freeze a scope that holds a process we don't know about.
            QSet<pid_t> const actual = parsePidList(readSmallProcOrSysFile(scopeFilePath(rec, QStringLiteral("cgroup.procs"))));
            bool unknown = false;
            for (pid_t pid : actual) {
                if (!rec.members.contains(pid)) {
                    unknown = true;
                    trackPid(pid);
                    m_pidTabs.insert(pid, m_pidTabs.value(pid)); // tracked, hosts no known tab
                    rec.members.insert(pid);
                    m_pidOwner.insert(pid, rec.id);
                }
            }
            if (unknown)
                continue;
        }
        writeScopeFreeze(rec, true);
    }

    // Pass D: Doze lowers CPU priority (cpu.weight 25) of a process whose every tab is hidden and
    // dozes (or is frozen); everything else runs at the default.
    for (auto it = m_scopes.begin(); it != m_scopes.end(); ++it) {
        ScopeRecord& rec = it.value();
        bool dozing = !rec.members.isEmpty();
        for (pid_t pid : rec.members) {
            if (m_pidTabs.value(pid).isEmpty() || weakestModeForPid(pid) != ScopeMode::Scoped) {
                dozing = false;
                break;
            }
        }
        applyCpuWeight(rec, dozing ? kDozeCpuWeight : kDefaultCpuWeight);
        syncTabsLabel(rec);
    }
}

void CgroupFreezer::syncTabsLabel(ScopeRecord& rec)
{
    if (m_backendKind == Backend::Hooks || rec.dir.isEmpty())
        return;
    QSet<int> tabs;
    for (pid_t pid : std::as_const(rec.members))
        tabs.unite(m_pidTabs.value(pid));
    QByteArray const label = tabsLabel(tabs);
    if (label == rec.tabsLabel && !rec.tabsLabel.isNull())
        return;
    // Same containment check as every control file (cgroup.procs is on the allowed list).
    QString const procs = scopeFilePath(rec, QStringLiteral("cgroup.procs"));
    if (procs.isEmpty())
        return;
    QByteArray const dir = QFile::encodeName(rec.dir);
    // user.* extended attributes on cgroupfs (Linux 5.7+): best effort, for tools reading the tree.
    ::setxattr(dir.constData(), "user.ravel.tabs", label.constData(), static_cast<size_t>(label.size()), 0);
    rec.tabsLabel = label.isNull() ? QByteArray("") : label;
}

void CgroupFreezer::emitFrozenDiffs()
{
    QSet<pid_t> pids;
    for (auto const& rec : std::as_const(m_scopes))
        pids.unite(rec.members);
    for (auto it = m_lastPidFrozen.constBegin(); it != m_lastPidFrozen.constEnd(); ++it)
        pids.insert(it.key());
    QList<QPair<pid_t, bool>> pidChanges;
    for (pid_t pid : pids) {
        bool const now = isPidFreezeRequested(pid);
        if (m_lastPidFrozen.value(pid, false) != now)
            pidChanges.append({ pid, now });
        if (now)
            m_lastPidFrozen.insert(pid, true);
        else
            m_lastPidFrozen.remove(pid);
    }

    QSet<int> tabs;
    for (auto it = m_tabPids.constBegin(); it != m_tabPids.constEnd(); ++it)
        tabs.insert(it.key());
    for (auto it = m_lastTabFrozen.constBegin(); it != m_lastTabFrozen.constEnd(); ++it)
        tabs.insert(it.key());
    QList<QPair<int, bool>> tabChanges;
    for (int tabId : tabs) {
        bool const now = isTabFrozen(tabId);
        if (m_lastTabFrozen.value(tabId, false) != now)
            tabChanges.append({ tabId, now });
        if (now)
            m_lastTabFrozen.insert(tabId, true);
        else
            m_lastTabFrozen.remove(tabId);
    }

    for (auto const& change : pidChanges)
        emit pidFrozenChanged(static_cast<qint64>(change.first), change.second);
    for (auto const& change : tabChanges)
        emit tabFrozenChanged(change.first, change.second);
}


// ---- Direct placement ---------------------------------------------------------------------------

namespace {

constexpr size_t kPlaceholderStackBytes = 64 * 1024;

// The placeholder runs in the shell's address space (CLONE_VM) on its own small stack, so it costs
// no memory and no copy-on-write: raw system calls only, no libc state. It blocks every signal it
// can, dies with the shell's main thread (PR_SET_PDEATHSIG), and sleeps until it is killed.
int placeholderMain(void* arg)
{
    pid_t const parent = static_cast<pid_t>(reinterpret_cast<intptr_t>(arg));
    unsigned long allSignals = ~0UL;
    ::syscall(SYS_rt_sigprocmask, SIG_BLOCK, &allSignals, nullptr, sizeof(allSignals));
    ::syscall(SYS_prctl, PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0);
    // Its own name (comm is per task, so the shell keeps its own): `pgrep -x ravel-shell` finds
    // only the shell, and anyone reading /proc can tell what it is.
    ::syscall(SYS_prctl, PR_SET_NAME, reinterpret_cast<unsigned long>(CgroupFreezer::kPlaceholderComm), 0, 0, 0);
    if (::syscall(SYS_getppid) != parent)
        ::syscall(SYS_exit, 0);
    for (;;)
        ::syscall(SYS_ppoll, nullptr, 0, nullptr, nullptr, 0);
    return 0;
}

} // namespace

QSet<pid_t> CgroupFreezer::placeholderPids() const
{
    QSet<pid_t> out;
    for (auto const& r : m_readyScopes) {
        if (r.placeholder > 1)
            out.insert(r.placeholder);
    }
    for (auto it = m_scopes.cbegin(); it != m_scopes.cend(); ++it) {
        if (it->placeholder > 1)
            out.insert(it->placeholder);
    }
    return out;
}

pid_t CgroupFreezer::spawnPlaceholder(void** stackOut)
{
    *stackOut = nullptr;
    void* stack = ::mmap(nullptr, kPlaceholderStackBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    if (stack == MAP_FAILED)
        return -1;
    // CLONE_FILES: shares the fd table, so the placeholder never holds a copy of an IPC socket.
    pid_t const pid = ::clone(placeholderMain, static_cast<char*>(stack) + kPlaceholderStackBytes,
        CLONE_VM | CLONE_FILES | SIGCHLD, reinterpret_cast<void*>(static_cast<intptr_t>(::getpid())));
    if (pid <= 0) {
        ::munmap(stack, kPlaceholderStackBytes);
        return -1;
    }
    *stackOut = stack;
    return pid;
}

void CgroupFreezer::killPlaceholder(pid_t pid, void* stack)
{
    if (pid <= 1)
        return;
    ::kill(pid, SIGKILL);
    // Reap it (Ladybird's SIGCHLD handler may get there first: ECHILD). Its stack is ours to free
    // only once it is gone.
    int status = 0;
    pid_t r;
    do {
        r = ::waitpid(pid, &status, __WALL);
    } while (r < 0 && errno == EINTR);
    bool const gone = r == pid || (r < 0 && errno == ECHILD);
    if (gone && stack)
        ::munmap(stack, kPlaceholderStackBytes);
}

bool CgroupFreezer::moveShellUnderUserManager()
{
#if defined(RAVEL_HAS_QT_DBUS)
    QString const userManager = QStringLiteral("/user@%1.service/").arg(::getuid());
    auto inUserTree = []() {
        return parseCgroupV2RelativePath(readSmallProcOrSysFile(QStringLiteral("/proc/self/cgroup")));
    };
    if (inUserTree().contains(userManager))
        return true;
    QDBusConnection bus = sessionBus();
    if (!bus.isConnected())
        return false;
    registerSystemdDbusTypesOnce();
    QList<SystemdUnitProperty> props;
    props.append(SystemdUnitProperty { QStringLiteral("PIDs"), QDBusVariant(QVariant::fromValue(QList<quint32> { static_cast<quint32>(::getpid()) })) });
    props.append(SystemdUnitProperty { QStringLiteral("CollectMode"), QDBusVariant(QStringLiteral("inactive-or-failed")) });
    props.append(SystemdUnitProperty { QStringLiteral("Description"), QDBusVariant(QStringLiteral("Ravel")) });
    QDBusMessage msg = QDBusMessage::createMethodCall(QString::fromLatin1(kSystemdService), QString::fromLatin1(kSystemdPath),
        QString::fromLatin1(kSystemdManagerIface), QStringLiteral("StartTransientUnit"));
    msg << QStringLiteral("ravel-shell-%1.scope").arg(::getpid()) << QStringLiteral("fail")
        << QVariant::fromValue(props) << QVariant::fromValue(QList<SystemdAuxUnit> {});
    QDBusMessage const reply = bus.call(msg, QDBus::Block, 2000);
    if (reply.type() == QDBusMessage::ErrorMessage)
        return false;
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 1000) {
        if (inUserTree().contains(userManager)) {
            std::cerr << "ravel-shell: moved into ravel-shell-" << ::getpid() << ".scope so tab processes can be placed directly\n";
            return true;
        }
        ::usleep(10 * 1000);
    }
#endif
    return false;
}

void CgroupFreezer::prepareDirectPlacement()
{
    m_directPlacementWanted = true;
    if (m_backendKind != Backend::Systemd || !m_available || m_directPlacement || m_loggedDirectOff)
        return;
    if (!moveShellUnderUserManager()) {
        disableDirectPlacement(QStringLiteral("the shell is outside the user manager's cgroup tree"));
        return;
    }
    m_cachedShellCgroupDir.clear();
    m_cachedShellCgroupAtMs = 0;
    m_directPlacement = true;
    if (m_directPlacementListener)
        m_directPlacementListener(true);
    while (m_readyScopes.size() < kReadyScopes && m_directPlacement)
        startReadyScope();
}

int CgroupFreezer::readyScopeCount() const
{
    int n = 0;
    for (auto const& r : m_readyScopes)
        n += r.dir.isEmpty() ? 0 : 1;
    return n;
}

void CgroupFreezer::disableDirectPlacement(QString const& reason)
{
    m_directPlacement = false;
    if (m_directPlacementListener)
        m_directPlacementListener(false);
    if (!m_loggedDirectOff) {
        m_loggedDirectOff = true;
        std::cerr << "ravel-shell: placing tab processes through systemd (" << reason.toStdString() << ")\n";
    }
    QList<int> ids;
    for (auto const& r : std::as_const(m_readyScopes))
        ids.append(r.id);
    for (int id : ids)
        dropReadyScope(id);
}

void CgroupFreezer::dropReadyScope(int scopeId)
{
    for (qsizetype i = 0; i < m_readyScopes.size(); ++i) {
        if (m_readyScopes[i].id != scopeId)
            continue;
        ReadyScope const r = m_readyScopes.takeAt(i);
        killPlaceholder(r.placeholder, r.placeholderStack); // the scope empties; systemd collects it
        return;
    }
}

void CgroupFreezer::startReadyScope()
{
#if defined(RAVEL_HAS_QT_DBUS)
    QDBusConnection bus = sessionBus();
    if (!bus.isConnected()) {
        disableDirectPlacement(QStringLiteral("session D-Bus disconnected"));
        return;
    }
    registerSystemdDbusTypesOnce();
    cleanUpCrashedShellScopesOnce();
    ReadyScope ready;
    ready.id = m_nextScopeId++;
    ready.placeholder = spawnPlaceholder(&ready.placeholderStack);
    if (ready.placeholder <= 0) {
        disableDirectPlacement(QStringLiteral("could not start a placeholder process"));
        return;
    }
    m_readyScopes.append(ready);
    QList<SystemdUnitProperty> props;
    props.append(SystemdUnitProperty { QStringLiteral("PIDs"), QDBusVariant(QVariant::fromValue(QList<quint32> { static_cast<quint32>(ready.placeholder) })) });
    props.append(SystemdUnitProperty { QStringLiteral("Delegate"), QDBusVariant(true) });
    props.append(SystemdUnitProperty { QStringLiteral("CollectMode"), QDBusVariant(QStringLiteral("inactive-or-failed")) });
    props.append(SystemdUnitProperty { QStringLiteral("Description"), QDBusVariant(QStringLiteral("Ravel tab process")) });
    QDBusMessage msg = QDBusMessage::createMethodCall(QString::fromLatin1(kSystemdService), QString::fromLatin1(kSystemdPath),
        QString::fromLatin1(kSystemdManagerIface), QStringLiteral("StartTransientUnit"));
    msg << expectedScopeName(m_shellPid, ready.id) << QStringLiteral("fail")
        << QVariant::fromValue(props) << QVariant::fromValue(QList<SystemdAuxUnit> {});
    int const id = ready.id;
    auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(msg, 2000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, id, watcher]() {
        watcher->deleteLater();
        if (watcher->isError()) {
            disableDirectPlacement(QStringLiteral("StartTransientUnit: ") + watcher->error().message());
            return;
        }
        pollReadyScope(id, 0);
    });
#else
    disableDirectPlacement(QStringLiteral("built without Qt6::DBus"));
#endif
}

void CgroupFreezer::pollReadyScope(int scopeId, int retries)
{
    for (auto& r : m_readyScopes) {
        if (r.id != scopeId)
            continue;
        ScopeRecord probe;
        probe.id = scopeId;
        probe.name = expectedScopeName(m_shellPid, scopeId);
        probe.attachInFlight.insert(r.placeholder);
        if (resolveScopeDir(probe)) {
            r.dir = probe.dir;
            return;
        }
        if (retries >= kMaxScopePollRetries) {
            disableDirectPlacement(QStringLiteral("a ready scope never appeared"));
            return;
        }
        QTimer::singleShot(kScopePollIntervalMs, this, [this, scopeId, retries]() { pollReadyScope(scopeId, retries + 1); });
        return;
    }
}

int CgroupFreezer::takeReadyScope()
{
    if (!directPlacementActive())
        return -1;
    for (qsizetype i = 0; i < m_readyScopes.size(); ++i) {
        if (m_readyScopes[i].dir.isEmpty())
            continue;
        ReadyScope const r = m_readyScopes.takeAt(i);
        ScopeRecord& rec = ensureScopeRecord(r.id);
        rec.created = true;
        rec.dir = r.dir;
        rec.placeholder = r.placeholder;
        rec.placeholderStack = r.placeholderStack;
        // Top the pool up once this placement is done.
        QTimer::singleShot(0, this, [this]() {
            while (directPlacementActive() && m_readyScopes.size() < kReadyScopes)
                startReadyScope();
        });
        return r.id;
    }
    return -1;
}

bool CgroupFreezer::placeDirectly(ScopeRecord const& rec, pid_t pid)
{
    if (!directPlacementActive())
        return false;
    QString const procs = scopeFilePath(rec, QStringLiteral("cgroup.procs"));
    if (procs.isEmpty())
        return false;
    if (writeBytesSysfs(procs, QByteArray::number(static_cast<qint64>(pid))))
        return true;
    int const err = errno;
    if (err == EACCES || err == EPERM || err == EOPNOTSUPP || err == EINVAL)
        disableDirectPlacement(QStringLiteral("writing cgroup.procs: ") + QString::fromLocal8Bit(::strerror(err)));
    return false;
}

}
