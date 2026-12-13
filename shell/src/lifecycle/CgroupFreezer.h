#pragma once

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>

#include <functional>
#include <sys/types.h>

namespace Ravel {

// Linux cgroup v2 tab process freezer using unprivileged delegated systemd user scopes
// (org.freedesktop.systemd1.Manager.StartTransientUnit over session D-Bus).
//
// Safety invariants:
// 1. Zero root required; zero subprocesses (pure Qt D-Bus async calls).
// 2. PID ownership validated (pid > 1, pid != shellPid, shellPid in process ancestry).
// 3. Strict cgroup v2 path containment: ONLY writes cgroup.freeze inside
//    /sys/fs/cgroup/.../ravel-tab-<shellPid>-<pid>.scope.
// 4. PID refcounting: when multiple tabs share one WebContent PID (e.g. window.open),
//    the PID is frozen ONLY when ALL associated tabs are freeze-eligible, and thawed
//    immediately (synchronously, <1 ms) when ANY tab wakes up.
// 5. Graceful fallback on non-systemd / container environments (backend() == "unavailable").
class CgroupFreezer : public QObject {
    Q_OBJECT

public:
    struct TestBackendHooks {
        std::function<bool(pid_t pid)> freezePid;
        std::function<bool(pid_t pid)> thawPid;
        std::function<bool(pid_t pid)> isPidFrozen;
    };

    explicit CgroupFreezer(QObject* parent = nullptr);
    ~CgroupFreezer() override;

    QString backend() const { return m_backend; }
    bool isAvailable() const { return m_available; }
    pid_t shellPid() const { return m_shellPid; }
    double lastThawLatencyMs() const { return m_lastThawLatencyMs; }

    // Tab <-> WebContent PID refcounting API
    void associateTabWithPid(int tabId, pid_t pid);
    void dissociateTab(int tabId);
    void setTabFreezeEligible(int tabId, bool eligible);
    void clearAllFreezeEligibility();
    bool isTabFreezeEligible(int tabId) const { return m_freezeEligibleTabs.contains(tabId); }
    bool thawTab(int tabId);
    bool isTabPidFrozen(int tabId) const;
    pid_t pidForTab(int tabId) const;
    QSet<int> tabsForPid(pid_t pid) const;
    bool areAllTabsForPidEligible(pid_t pid) const;

    // Low-level PID freeze/thaw operations (never freeze untrusted PIDs)
    bool freezePid(pid_t pid);
    bool thawPid(pid_t pid);
    void thawAll();
    bool isPidFrozen(pid_t pid) const;
    // Synchronous in-memory freeze state (set when "1" is written to cgroup.freeze, cleared
    // immediately on thawPid) — avoids racing Linux's asynchronous cgroup.events flip.
    bool isPidFreezeRequested(pid_t pid) const;
    QString scopeNameForPid(pid_t pid) const;
    QString cgroupDirForPid(pid_t pid) const;

    // Pure testable helpers
    static QString expectedScopeName(pid_t shellPid, pid_t targetPid);
    static QString parseCgroupV2RelativePath(QByteArray const& procCgroupContent);
    static bool validateScopeCgroupPath(QString const& relativePath, pid_t shellPid, pid_t targetPid);
    static bool parseCgroupEventsFrozen(QByteArray const& eventsContent);
    static pid_t parsePpidFromProcStat(QByteArray const& procStatContent);
    static bool isProcessOwnedByShell(pid_t targetPid, pid_t shellPid);
    static bool readProcCpuTicks(pid_t targetPid, quint64& outTicks);

    // Testing hooks (deterministic refcounting & backend simulation without touching real PIDs)
    void setTestBackendHooks(TestBackendHooks hooks);
    void clearTestBackendHooks();

signals:
    void backendChanged();
    void pidFrozenChanged(qint64 pid, bool frozen);

private:
    struct PidRecord {
        pid_t pid { 0 };
        QString scopeName;
        QString cgroupDir;
        QString freezeFilePath;
        QString eventsFilePath;
        bool wantFrozen { false };
        bool scopeCreationInFlight { false };
        bool frozen { false };
        int scopePollRetries { 0 };
    };

    void probeBackend();
    void markBackendUnavailableOnce(QString const& reason);
    bool tryResolveValidatedScopeOnDisk(PidRecord& rec) const;
    bool writeFreezeStateSync(PidRecord& rec, bool freeze);
    void startTransientScopeAsync(pid_t pid);
    void pollScopeReadyAndApplyFreeze(pid_t pid);
    bool isPidTrusted(pid_t pid) const;

    pid_t m_shellPid { 0 };
    bool m_available { false };
    bool m_loggedUnavailable { false };
    QString m_backend { QStringLiteral("unavailable") };
    double m_lastThawLatencyMs { 0.0 };

    QHash<int, pid_t> m_tabToPid;
    QHash<pid_t, QSet<int>> m_pidToTabs;
    QSet<int> m_freezeEligibleTabs;
    QHash<pid_t, PidRecord> m_pidRecords;

    bool m_usingTestHooks { false };
    TestBackendHooks m_testHooks;
};

}
