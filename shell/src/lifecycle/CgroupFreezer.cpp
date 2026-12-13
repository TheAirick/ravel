#include "lifecycle/CgroupFreezer.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTimer>

#if defined(RAVEL_HAS_QT_DBUS)
#    include <QDBusArgument>
#    include <QDBusConnection>
#    include <QDBusConnectionInterface>
#    include <QDBusMessage>
#    include <QDBusMetaType>
#    include <QDBusPendingCall>
#    include <QDBusPendingCallWatcher>
#    include <QDBusVariant>
#endif

#include <cerrno>
#include <fcntl.h>
#include <iostream>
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

}

CgroupFreezer::CgroupFreezer(QObject* parent)
    : QObject(parent)
    , m_shellPid(::getpid())
{
    probeBackend();
}

CgroupFreezer::~CgroupFreezer()
{
    thawAll();
}

QString CgroupFreezer::expectedScopeName(pid_t shellPid, pid_t targetPid)
{
    if (shellPid <= 1 || targetPid <= 1 || targetPid == shellPid)
        return {};
    return QStringLiteral("ravel-tab-%1-%2.scope")
        .arg(static_cast<qint64>(shellPid))
        .arg(static_cast<qint64>(targetPid));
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

bool CgroupFreezer::validateScopeCgroupPath(QString const& relativePath, pid_t shellPid, pid_t targetPid)
{
    QString const expectedScope = expectedScopeName(shellPid, targetPid);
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

void CgroupFreezer::probeBackend()
{
    bool nextAvailable = false;
    QString nextBackend = QStringLiteral("unavailable");

#if defined(RAVEL_HAS_QT_DBUS)
    bool const hasCgroupV2 = QFileInfo::exists(QStringLiteral("/sys/fs/cgroup/cgroup.controllers"));
    if (hasCgroupV2) {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (bus.isConnected() && bus.interface() && bus.interface()->isServiceRegistered(QString::fromLatin1(kSystemdService))) {
            registerSystemdDbusTypesOnce();
            nextAvailable = true;
            nextBackend = QStringLiteral("systemd-cgroup-v2");
        }
    }
#endif

    if (m_available != nextAvailable || m_backend != nextBackend) {
        m_available = nextAvailable;
        m_backend = nextBackend;
        emit backendChanged();
    }
}

void CgroupFreezer::markBackendUnavailableOnce(QString const& reason)
{
    if (!m_loggedUnavailable) {
        m_loggedUnavailable = true;
        std::cerr << "ravel-shell: kernel cgroup v2 tab freezing unavailable ("
                  << reason.toStdString()
                  << "); falling back to discard-only lifecycle\n";
    }
    if (m_available || m_backend != QStringLiteral("unavailable")) {
        m_available = false;
        m_backend = QStringLiteral("unavailable");
        emit backendChanged();
    }
}

void CgroupFreezer::setTestBackendHooks(TestBackendHooks hooks)
{
    m_testHooks = std::move(hooks);
    m_usingTestHooks = true;
    m_available = true;
    m_backend = QStringLiteral("systemd-cgroup-v2");
    emit backendChanged();
}

void CgroupFreezer::clearTestBackendHooks()
{
    m_testHooks = {};
    m_usingTestHooks = false;
    probeBackend();
}

bool CgroupFreezer::isPidTrusted(pid_t pid) const
{
    if (pid <= 1 || pid == m_shellPid)
        return false;
    if (m_usingTestHooks)
        return true;
    return isProcessOwnedByShell(pid, m_shellPid);
}

void CgroupFreezer::associateTabWithPid(int tabId, pid_t pid)
{
    if (tabId < 0)
        return;

    pid_t const prevPid = m_tabToPid.value(tabId, 0);
    if (prevPid == pid && pid > 1) {
        // Ensure eligibility invariant still holds if tab is awake.
        if (!m_freezeEligibleTabs.contains(tabId) && isPidFrozen(pid))
            thawPid(pid);
        return;
    }

    if (prevPid > 1) {
        auto it = m_pidToTabs.find(prevPid);
        if (it != m_pidToTabs.end()) {
            it->remove(tabId);
            if (it->isEmpty()) {
                m_pidToTabs.erase(it);
                thawPid(prevPid);
                m_pidRecords.remove(prevPid);
            }
        }
        m_tabToPid.remove(tabId);
    }

    if (pid <= 1 || pid == m_shellPid)
        return;

    m_tabToPid.insert(tabId, pid);
    m_pidToTabs[pid].insert(tabId);

    // If a non-eligible tab joins a currently frozen PID, thaw immediately!
    if (!m_freezeEligibleTabs.contains(tabId)) {
        auto recIt = m_pidRecords.find(pid);
        if (recIt != m_pidRecords.end() && (recIt->frozen || recIt->wantFrozen))
            thawPid(pid);
    }
}

void CgroupFreezer::dissociateTab(int tabId)
{
    m_freezeEligibleTabs.remove(tabId);
    pid_t const pid = m_tabToPid.take(tabId);
    if (pid <= 1)
        return;

    auto it = m_pidToTabs.find(pid);
    if (it != m_pidToTabs.end()) {
        it->remove(tabId);
        if (it->isEmpty()) {
            m_pidToTabs.erase(it);
            thawPid(pid);
            m_pidRecords.remove(pid);
        } else {
            // A tab closed/detached on a shared PID: thaw defensively so close/teardown IPC never stalls.
            thawPid(pid);
        }
    }
}

void CgroupFreezer::setTabFreezeEligible(int tabId, bool eligible)
{
    if (tabId < 0)
        return;

    if (eligible)
        m_freezeEligibleTabs.insert(tabId);
    else
        m_freezeEligibleTabs.remove(tabId);

    pid_t const pid = m_tabToPid.value(tabId, 0);
    if (pid <= 1)
        return;

    if (!eligible) {
        thawPid(pid);
        return;
    }

    if (areAllTabsForPidEligible(pid))
        freezePid(pid);
}

void CgroupFreezer::clearAllFreezeEligibility()
{
    m_freezeEligibleTabs.clear();
}

bool CgroupFreezer::thawTab(int tabId)
{
    m_freezeEligibleTabs.remove(tabId);
    pid_t const pid = m_tabToPid.value(tabId, 0);
    if (pid <= 1)
        return true;
    return thawPid(pid);
}

bool CgroupFreezer::isTabPidFrozen(int tabId) const
{
    pid_t const pid = m_tabToPid.value(tabId, 0);
    return pid > 1 && isPidFrozen(pid);
}

pid_t CgroupFreezer::pidForTab(int tabId) const
{
    return m_tabToPid.value(tabId, 0);
}

QSet<int> CgroupFreezer::tabsForPid(pid_t pid) const
{
    return m_pidToTabs.value(pid);
}

bool CgroupFreezer::areAllTabsForPidEligible(pid_t pid) const
{
    auto const it = m_pidToTabs.constFind(pid);
    if (it == m_pidToTabs.constEnd() || it->isEmpty())
        return false;
    for (int tid : *it) {
        if (!m_freezeEligibleTabs.contains(tid))
            return false;
    }
    return true;
}

QString CgroupFreezer::scopeNameForPid(pid_t pid) const
{
    return expectedScopeName(m_shellPid, pid);
}

QString CgroupFreezer::cgroupDirForPid(pid_t pid) const
{
    auto const it = m_pidRecords.constFind(pid);
    return (it != m_pidRecords.constEnd()) ? it->cgroupDir : QString();
}

bool CgroupFreezer::tryResolveValidatedScopeOnDisk(PidRecord& rec) const
{
    QByteArray const cgroupRaw = readSmallProcOrSysFile(
        QStringLiteral("/proc/%1/cgroup").arg(static_cast<qint64>(rec.pid)));
    QString const relPath = parseCgroupV2RelativePath(cgroupRaw);
    if (!validateScopeCgroupPath(relPath, m_shellPid, rec.pid))
        return false;

    QString const fullDir = QString::fromLatin1(kCgroupRoot) + relPath;
    QFileInfo const dirInfo(fullDir);
    if (!dirInfo.exists() || !dirInfo.isDir())
        return false;

    QString const canonical = dirInfo.canonicalFilePath();
    QString const expectedLeaf = QStringLiteral("/") + expectedScopeName(m_shellPid, rec.pid);
    if (!canonical.startsWith(QStringLiteral("/sys/fs/cgroup/")) || !canonical.endsWith(expectedLeaf))
        return false;

    QString const freezeFile = canonical + QStringLiteral("/cgroup.freeze");
    QString const eventsFile = canonical + QStringLiteral("/cgroup.events");
    if (::access(QFile::encodeName(freezeFile).constData(), W_OK) != 0)
        return false;

    rec.scopeName = expectedScopeName(m_shellPid, rec.pid);
    rec.cgroupDir = canonical;
    rec.freezeFilePath = freezeFile;
    rec.eventsFilePath = eventsFile;
    return true;
}

bool CgroupFreezer::writeFreezeStateSync(PidRecord& rec, bool freeze)
{
    if (rec.freezeFilePath.isEmpty()) {
        if (!tryResolveValidatedScopeOnDisk(rec))
            return false;
    }

    // Re-validate containment before every sysfs write.
    QString const expectedLeaf = QStringLiteral("/") + expectedScopeName(m_shellPid, rec.pid) + QStringLiteral("/cgroup.freeze");
    if (!rec.freezeFilePath.startsWith(QStringLiteral("/sys/fs/cgroup/")) || !rec.freezeFilePath.endsWith(expectedLeaf))
        return false;

    QElapsedTimer timer;
    if (!freeze)
        timer.start();

    bool const ok = writeSingleCharSysfs(rec.freezeFilePath, freeze ? '1' : '0');
    if (!ok)
        return false;

    if (!freeze)
        m_lastThawLatencyMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;

    bool const changed = (rec.frozen != freeze);
    rec.frozen = freeze;
    if (changed)
        emit pidFrozenChanged(static_cast<qint64>(rec.pid), freeze);
    return true;
}

bool CgroupFreezer::freezePid(pid_t pid)
{
    if (!m_available || !isPidTrusted(pid))
        return false;

    PidRecord& rec = m_pidRecords[pid];
    rec.pid = pid;
    rec.scopeName = expectedScopeName(m_shellPid, pid);
    rec.wantFrozen = true;

    if (m_usingTestHooks) {
        if (rec.frozen)
            return true;
        bool const ok = m_testHooks.freezePid ? m_testHooks.freezePid(pid) : true;
        if (ok) {
            rec.frozen = true;
            emit pidFrozenChanged(static_cast<qint64>(pid), true);
        }
        return ok;
    }

    // Fast path: PID is already inside its validated delegated scope.
    if (tryResolveValidatedScopeOnDisk(rec))
        return writeFreezeStateSync(rec, true);

    if (rec.scopeCreationInFlight)
        return true;

    startTransientScopeAsync(pid);
    return true;
}

bool CgroupFreezer::thawPid(pid_t pid)
{
    if (pid <= 1)
        return true;

    auto it = m_pidRecords.find(pid);
    if (it == m_pidRecords.end())
        return true;

    PidRecord& rec = it.value();
    rec.wantFrozen = false;

    if (m_usingTestHooks) {
        if (!rec.frozen)
            return true;
        QElapsedTimer timer;
        timer.start();
        bool const ok = m_testHooks.thawPid ? m_testHooks.thawPid(pid) : true;
        m_lastThawLatencyMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;
        if (ok) {
            rec.frozen = false;
            emit pidFrozenChanged(static_cast<qint64>(pid), false);
        }
        return ok;
    }

    if (!rec.frozen && rec.freezeFilePath.isEmpty())
        return true;

    if (!rec.freezeFilePath.isEmpty() || tryResolveValidatedScopeOnDisk(rec))
        return writeFreezeStateSync(rec, false);

    if (rec.frozen) {
        rec.frozen = false;
        emit pidFrozenChanged(static_cast<qint64>(pid), false);
    }
    return true;
}

void CgroupFreezer::thawAll()
{
    m_freezeEligibleTabs.clear();
    QList<pid_t> const pids = m_pidRecords.keys();
    for (pid_t pid : pids)
        thawPid(pid);
}

bool CgroupFreezer::isPidFrozen(pid_t pid) const
{
    if (pid <= 1)
        return false;
    if (m_usingTestHooks) {
        if (m_testHooks.isPidFrozen)
            return m_testHooks.isPidFrozen(pid);
        auto const it = m_pidRecords.constFind(pid);
        return it != m_pidRecords.constEnd() && it->frozen;
    }

    auto const it = m_pidRecords.constFind(pid);
    if (it == m_pidRecords.constEnd())
        return false;

    if (!it->eventsFilePath.isEmpty()) {
        QByteArray const events = readSmallProcOrSysFile(it->eventsFilePath);
        if (!events.isEmpty())
            return parseCgroupEventsFrozen(events);
    }
    if (!it->freezeFilePath.isEmpty()) {
        QByteArray const val = readSmallProcOrSysFile(it->freezeFilePath).trimmed();
        if (!val.isEmpty())
            return val == "1";
    }
    return it->frozen;
}

bool CgroupFreezer::isPidFreezeRequested(pid_t pid) const
{
    if (pid <= 1)
        return false;
    auto const it = m_pidRecords.constFind(pid);
    return it != m_pidRecords.constEnd() && it->frozen && it->wantFrozen;
}

void CgroupFreezer::startTransientScopeAsync(pid_t pid)
{
#if defined(RAVEL_HAS_QT_DBUS)
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        markBackendUnavailableOnce(QStringLiteral("session D-Bus disconnected"));
        return;
    }

    auto it = m_pidRecords.find(pid);
    if (it == m_pidRecords.end())
        return;

    registerSystemdDbusTypesOnce();

    PidRecord& rec = it.value();
    rec.scopeCreationInFlight = true;
    rec.scopePollRetries = 0;

    QString const unitName = expectedScopeName(m_shellPid, pid);
    QList<quint32> pids { static_cast<quint32>(pid) };
    QList<SystemdUnitProperty> props;
    props.append(SystemdUnitProperty { QStringLiteral("PIDs"), QDBusVariant(QVariant::fromValue(pids)) });
    props.append(SystemdUnitProperty { QStringLiteral("Delegate"), QDBusVariant(true) });
    props.append(SystemdUnitProperty { QStringLiteral("CollectMode"), QDBusVariant(QStringLiteral("inactive-or-failed")) });
    props.append(SystemdUnitProperty { QStringLiteral("Description"), QDBusVariant(QStringLiteral("Ravel Tab WebContent")) });

    QList<SystemdAuxUnit> aux;

    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromLatin1(kSystemdService),
        QString::fromLatin1(kSystemdPath),
        QString::fromLatin1(kSystemdManagerIface),
        QStringLiteral("StartTransientUnit"));
    msg << unitName
        << QStringLiteral("fail")
        << QVariant::fromValue(props)
        << QVariant::fromValue(aux);

    QDBusPendingCall pending = bus.asyncCall(msg, 2000);
    auto* watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, pid, watcher]() {
        watcher->deleteLater();
        auto recIt = m_pidRecords.find(pid);
        if (recIt == m_pidRecords.end())
            return;

        if (watcher->isError()) {
            QString const errName = watcher->error().name();
            QString const errMsg = watcher->error().message();
            std::cerr << "ravel-shell: StartTransientUnit(" << recIt->scopeName.toStdString()
                      << ") failed: " << errName.toStdString() << ": " << errMsg.toStdString() << "\n";
            // UnitExists can happen if the scope already exists; check disk before failing.
            if (errName != QStringLiteral("org.freedesktop.systemd1.UnitExists")
                && !tryResolveValidatedScopeOnDisk(recIt.value())) {
                recIt->scopeCreationInFlight = false;
                // Transient process exit ("NoSuchProcess" / ESRCH) shouldn't disable the backend globally.
                if (errName == QStringLiteral("org.freedesktop.DBus.Error.AccessDenied")
                    || errName == QStringLiteral("org.freedesktop.DBus.Error.ServiceUnknown")
                    || errName == QStringLiteral("org.freedesktop.DBus.Error.NoReply")) {
                    markBackendUnavailableOnce(errName + QStringLiteral(": ") + errMsg);
                }
                return;
            }
        }

        pollScopeReadyAndApplyFreeze(pid);
    });
#else
    Q_UNUSED(pid);
    markBackendUnavailableOnce(QStringLiteral("built without Qt6::DBus"));
#endif
}

void CgroupFreezer::pollScopeReadyAndApplyFreeze(pid_t pid)
{
    auto recIt = m_pidRecords.find(pid);
    if (recIt == m_pidRecords.end())
        return;

    PidRecord& rec = recIt.value();
    if (!rec.wantFrozen) {
        rec.scopeCreationInFlight = false;
        // Resolve path if ready so future freeze/thaw is instant, but stay thawed.
        tryResolveValidatedScopeOnDisk(rec);
        return;
    }

    if (!isPidTrusted(pid)) {
        rec.scopeCreationInFlight = false;
        return;
    }

    if (tryResolveValidatedScopeOnDisk(rec)) {
        rec.scopeCreationInFlight = false;
        if (rec.wantFrozen)
            writeFreezeStateSync(rec, true);
        return;
    }

    if (rec.scopePollRetries >= kMaxScopePollRetries) {
        rec.scopeCreationInFlight = false;
        return;
    }

    ++rec.scopePollRetries;
    QTimer::singleShot(kScopePollIntervalMs, this, [this, pid]() {
        pollScopeReadyAndApplyFreeze(pid);
    });
}

}
