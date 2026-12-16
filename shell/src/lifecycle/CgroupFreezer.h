#pragma once

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QThreadPool>

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <sys/types.h>

namespace Ravel {

// Linux cgroup v2 whole-tab freezer using unprivileged delegated systemd user scopes
// (org.freedesktop.systemd1.Manager.StartTransientUnit / AttachProcessesToUnit over session D-Bus).
//
// RAV-48 step 1: a tab is a SET of processes, not one PID. Its main renderer, the renderers of its
// cross-site iframes, and (later) helpers all go into one scope per tab:
//     ravel-tab-<shellPid>-<tabId>.scope
// so the whole tab freezes, thaws, and (step 2) gets memory.reclaim / cpu.weight as one unit.
//
// Safety invariants:
// 1. Zero root required; zero subprocesses (pure Qt D-Bus async calls + cgroupfs file writes).
// 2. PID ownership validated (pid > 1, pid != shellPid, shellPid in process ancestry), and every
//    tracked PID is held open as a pidfd so a recycled PID number is never moved or frozen.
// 3. Strict cgroup v2 path containment: ONLY writes files inside <root>/.../ravel-tab-<shellPid>-<tabId>.scope.
// 4. Process sharing: a process may host pages of several tabs (same-site tabs, or one site's
//    cross-site frames in several tabs). A scope is frozen ONLY when every process in it hosts
//    nothing but freeze-eligible, hidden tabs. A process that hosts part of a visible tab is never
//    frozen ("visible guard"). When a scope member starts hosting an awake tab, the scope thaws
//    synchronously and the member is moved to that tab's own (unfrozen) scope, so the rest of the
//    hidden tab can freeze again.
// 5. Thaw is synchronous (<1 ms sysfs write) and happens before a tab is shown.
// 6. Graceful fallback on non-systemd / container environments (backend() == "unavailable").
// 7. (RAV-48 review) A process is placed in its tab's scope as soon as its PID is known, even while
//    the tab is awake: cgroup v2 never moves memory charges with a process, so only memory a
//    process allocates *inside* the tab's scope can later be reclaimed through that scope.
// 8. memory.reclaim (zram compression, can take hundreds of ms) never runs on the calling (GUI)
//    thread: one worker thread does one write at a time and reports back on this object's thread.
class CgroupFreezer : public QObject {
    Q_OBJECT

public:
    // What a tab wants from its scope.
    //   None   — awake. Its processes still live in its scope (placed early, see 7), thawed, at
    //            the default CPU weight.
    //   Scoped — processes in the tab's own scope, running (Doze, step 2).
    //   Frozen — processes in the tab's own scope, frozen.
    enum class ScopeMode : int {
        None = 0,
        Scoped = 1,
        Frozen = 2,
    };

    // Pure in-memory backend (no files, no D-Bus): placement is immediate and freeze/thaw of a scope
    // calls freezePid/thawPid once per member process.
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

    // ---- Tab <-> process set ----
    // Replaces the tab's process set. mainPid (the process hosting the top-level document) decides
    // whether the tab counts as frozen; 0 = use every process.
    void setTabPids(int tabId, QSet<pid_t> const& pids, pid_t mainPid = 0);
    // Compatibility helper: the tab's process set becomes exactly { pid }.
    void associateTabWithPid(int tabId, pid_t pid);
    void dissociateTab(int tabId);
    QSet<pid_t> pidsForTab(int tabId) const { return m_tabPids.value(tabId); }
    // Every tab's and non-tab view's process set (RAV-48 step 4: the memory meter's fair split).
    QHash<int, QSet<pid_t>> allViewPids() const { return m_tabPids; }
    pid_t pidForTab(int tabId) const;
    QSet<int> tabsForPid(pid_t pid) const;

    // ---- Desired state ----
    void placeInScope(int tabId, QSet<pid_t> const& pids, ScopeMode mode, pid_t mainPid = 0);
    void setTabScopeMode(int tabId, ScopeMode mode);
    ScopeMode tabScopeMode(int tabId) const { return m_tabModes.value(tabId, ScopeMode::None); }
    void setTabFreezeEligible(int tabId, bool eligible);
    void clearAllFreezeEligibility();
    bool isTabFreezeEligible(int tabId) const { return tabScopeMode(tabId) == ScopeMode::Frozen; }

    // Visible guard: tabs the user can see right now (active tab, visible Split View panes, PiP) and
    // every web view that isn't a tab (Peek, ...), registered under ids >= kFirstNonTabViewId.
    static constexpr int kFirstNonTabViewId = 1000000000;
    void setVisibleTabs(QSet<int> const& tabIds);
    void setTabVisible(int tabId, bool visible);
    bool isTabVisible(int tabId) const { return m_visibleTabs.contains(tabId); }
    bool hostsPartOfVisibleTab(pid_t pid) const;
    bool isPidFreezable(pid_t pid) const;

    // Synchronously thaws every process of the tab and drops it back to ScopeMode::None.
    bool thawTab(int tabId);
    // True when the tab's main process (or, without one, every process) is frozen.
    bool isTabFrozen(int tabId) const;
    bool isTabPidFrozen(int tabId) const { return isTabFrozen(tabId); }
    // True when the tab's own scope (where its memory is charged) is frozen.
    bool isTabScopeFrozen(int tabId) const;
    bool hasFrozenScopes() const;
    bool areAllTabsForPidEligible(pid_t pid) const { return isPidFreezable(pid); }

    // ---- Process / scope queries ----
    void thawAll();
    bool isPidFrozen(pid_t pid) const;
    // Synchronous in-memory freeze state (set when "1" is written to cgroup.freeze, cleared
    // immediately on thaw) — avoids racing Linux's asynchronous cgroup.events flip.
    bool isPidFreezeRequested(pid_t pid) const;
    // The tab whose scope a process was placed in (-1 = not placed).
    int scopeOwnerOfPid(pid_t pid) const { return std::max(-1, m_pidOwner.value(pid, -1)); }
    QSet<pid_t> scopeMembers(int tabId) const;
    QString scopeNameForTab(int tabId) const;
    QString cgroupDirForTab(int tabId) const;
    QString cgroupDirForPid(pid_t pid) const;

    // ---- RAV-48 step 2: memory squeeze and CPU priority ----
    static constexpr int kDefaultCpuWeight = 100;
    static constexpr int kDozeCpuWeight = 25; // Erik's Q6: a priority, not a cap
    // Asks the kernel to push `bytes` of the tab's scope out to zram/swap (memory.reclaim; frozen
    // tasks don't need to run for it). The write happens on a worker thread, one at a time; `done`
    // runs later on this object's thread (a partial reclaim, EAGAIN, still counts as done). Returns
    // false, without calling `done`, when the tab has no scope to reclaim from.
    using ReclaimDone = std::function<void(bool ok)>;
    bool startReclaim(int tabId, quint64 bytes, ReclaimDone done = {});
    int reclaimsInFlight() const { return m_reclaimsInFlight; }
    // Skips every reclaim still queued for the tab (it woke). Called by every wake path.
    void cancelQueuedReclaims(int tabId);
    // Test hooks: replace the file write (runs on the worker thread) and wait for queued writes.
    void setReclaimWriterForTesting(std::function<bool(QString const& path, QByteArray const& payload)> writer);
    bool waitForReclaimsForTesting(int timeoutMs = 5000);
    std::optional<quint64> readMemoryCurrent(int tabId) const;
    QHash<QString, quint64> readMemoryStat(int tabId) const;
    // The CPU weight a tab's scope has (100 unless the tab dozes).
    int appliedCpuWeight(int tabId) const;
    static QHash<QString, quint64> parseMemoryStat(QByteArray const& content);

    // ---- RAV-48: scope unit hygiene ----
    // systemd can miss that a scope went empty when its processes were moved out (not exited),
    // leaving an empty "running" unit behind. At shutdown every scope this shell made is handed
    // back: empty ones are stopped (nothing in them to kill), the rest abandoned.
    void releaseAllScopes();
    // Tab scopes left by Ravel shells that are no longer running (a crash, a kill): ravel-tab-*
    // directories right inside appSliceDir, owned by `uid`, whose shell is neither this one nor
    // any running process. The PID in a unit name only means something in the PID namespace that
    // made the scope, so it is never enough on its own. A populated scope is listed only when its
    // cgroup.procs is readable, names no process outside our namespace (a 0 entry), and every
    // process in it is a Ladybird helper with no running Ravel shell anywhere up its real parent
    // chain (read from `procRoot`, normally /proc). Scopes of a running shell (e.g. the browser the
    // user has open) are never listed.
    struct CrashedScope {
        QString name;
        QString dir;
        bool populated { true };
        bool frozen { false };
    };
    static QList<CrashedScope> crashedShellScopes(QString const& appSliceDir, pid_t selfShellPid, uid_t uid,
        std::function<bool(pid_t)> const& isProcessAlive, QString const& procRoot = QStringLiteral("/proc"));
    // True when /proc/self/status says this process is in a nested PID namespace (NSpid has more
    // than one field), or doesn't say (unknown counts as nested). PIDs we see there are not the
    // PIDs systemd and the cgroup tree use, so neither the clean-up nor the systemd backend run.
    static bool isNestedPidNamespace(QByteArray const& procSelfStatus);
    static bool looksLikeRavelShellComm(QByteArray const& comm);
    static bool crashedScopeProcessesAreOrphans(QList<QByteArray> const& procs, pid_t selfShellPid,
        std::function<bool(pid_t)> const& isProcessAlive, QString const& procRoot);
    static bool looksLikeLadybirdHelperComm(QByteArray const& comm);
    // Thaws each such scope, then stops its unit, so the crashed shell's renderers and helpers
    // exit: a dead shell can never wake them again. Returns the unit names stopped. Does nothing in
    // a nested PID namespace. Runs once at start-up (cleanUpCrashedShellScopesOnce); the self-test
    // calls it directly.
    QStringList cleanUpCrashedShellScopes();
    void cleanUpCrashedShellScopesOnce();
    // Test hooks: who counts as running, a stand-in for systemd's StopUnit, and a fake /proc.
    void setCrashedScopeHooksForTesting(std::function<bool(pid_t)> isProcessAlive,
        std::function<void(QString const&)> stopUnit, QString const& procRoot = QString());
    // Self-test only: a transient scope with exactly that ravel-tab-* name holding `pid`.
    bool startScopeForTesting(QString const& unitName, pid_t pid);
    // This user's app.slice directory (where tab scopes live).
    QString appSliceDir() const;
    static bool parseScopeUnitName(QString const& name, pid_t& shellPid, int& tabId);
    static bool parseCgroupEventsPopulated(QByteArray const& eventsContent);

    // ---- Pure testable helpers ----
    static QString expectedScopeName(pid_t shellPid, int tabId);
    static QString parseCgroupV2RelativePath(QByteArray const& procCgroupContent);
    static bool validateScopeCgroupPath(QString const& relativePath, pid_t shellPid, int tabId);
    static bool parseCgroupEventsFrozen(QByteArray const& eventsContent);
    static pid_t parsePpidFromProcStat(QByteArray const& procStatContent);
    static bool isProcessOwnedByShell(pid_t targetPid, pid_t shellPid);
    static bool readProcCpuTicks(pid_t targetPid, quint64& outTicks);

    // Called right before any scope may freeze, so the caller can re-collect the process sets of
    // what the user sees (setTabPids from inside it is fine).
    void setBeforeFreezeHook(std::function<void()> hook) { m_beforeFreezeHook = std::move(hook); }
    // Early placement (invariant 7) is on by default; the self-test turns it off for one tab to
    // measure the old behaviour.
    void setEarlyPlacementEnabled(bool enabled);
    bool earlyPlacementEnabled() const { return m_earlyPlacement; }

    // ---- Testing backends ----
    void setTestBackendHooks(TestBackendHooks hooks);
    void clearTestBackendHooks();
    // File-backed fake cgroup tree rooted at `root` (a temp dir). Scopes are directories created
    // synchronously under <root>/app.slice/, placement writes PIDs into their cgroup.procs, and every
    // control file write goes through the same containment-checked code as the real backend.
    void setFakeCgroupRootForTesting(QString const& root);
    QString cgroupRoot() const { return m_cgroupRoot; }

signals:
    void backendChanged();
    void pidFrozenChanged(qint64 pid, bool frozen);
    void tabFrozenChanged(int tabId, bool frozen);

private:
    enum class Backend {
        Systemd,
        Hooks,
        FakeTree,
    };

    struct ScopeRecord {
        int tabId { -1 };
        QString name;
        QString dir; // canonical, validated
        QSet<pid_t> members; // confirmed inside the scope
        QSet<pid_t> attachInFlight; // placement requested, not confirmed yet
        bool created { false };
        bool creationInFlight { false };
        bool wantFrozen { false };
        bool frozen { false };
        int resolveRetries { 0 };
        int cpuWeight { kDefaultCpuWeight }; // last weight applied
        bool cpuWeightViaSystemd { false }; // cpu.weight not writable: use SetUnitProperties
        int cpuWeightTarget { kDefaultCpuWeight }; // weight the systemd retries are for
        int cpuWeightFailures { 0 }; // SetUnitProperties failures for cpuWeightTarget
        bool released { false }; // handed back to systemd (stopped or abandoned)
    };

    void releaseScopeUnit(ScopeRecord& rec, bool blocking);

    void probeBackend();
    void markBackendUnavailableOnce(QString const& reason);
    bool isPidAlive(pid_t pid) const;
    bool trackPidIfTrusted(pid_t pid);
    void trackPid(pid_t pid);
    void untrackPid(pid_t pid);
    void prunePidIfUnused(pid_t pid);
    void pruneDeadPids();

    // Placement
    ScopeRecord& ensureScopeRecord(int tabId);
    void requestPlacement(int tabId, QSet<pid_t> const& pids);
    void confirmPlacement(int tabId, QSet<pid_t> const& pids);
    void placementFailed(int tabId, QSet<pid_t> const& pids);
    bool resolveScopeDir(ScopeRecord& rec);
    void pollScopeReady(int tabId);
    void startTransientScopeAsync(int tabId, QSet<pid_t> const& pids);
    void attachProcessesAsync(int tabId, QSet<pid_t> const& pids);
    bool fakePlace(ScopeRecord& rec, QSet<pid_t> const& pids);

    // State application
    void reconcile();
    void reconcileOnce();
    ScopeMode weakestModeForPid(pid_t pid, int* weakestTab = nullptr) const;
    bool isPidScopable(pid_t pid) const;
    bool writeScopeFreeze(ScopeRecord& rec, bool freeze);
    void applyCpuWeight(ScopeRecord& rec, int weight);
    void setCpuWeightViaSystemdAsync(int tabId, int weight);
    bool syncThawScope(ScopeRecord& rec);
    QString scopeFilePath(ScopeRecord const& rec, QString const& fileName) const;
    void emitFrozenDiffs();
    bool aScopeMayFreezeSoon() const;

    pid_t m_shellPid { 0 };
    bool m_available { false };
    bool m_loggedUnavailable { false };
    QString m_backend { QStringLiteral("unavailable") };
    Backend m_backendKind { Backend::Systemd };
    QString m_cgroupRoot { QStringLiteral("/sys/fs/cgroup") };
    double m_lastThawLatencyMs { 0.0 };

    QHash<int, QSet<pid_t>> m_tabPids;
    QHash<int, pid_t> m_tabMainPid;
    QHash<pid_t, QSet<int>> m_pidTabs;
    QHash<int, ScopeMode> m_tabModes;
    QSet<int> m_visibleTabs;
    QHash<pid_t, int> m_pidOwner; // pid -> tab whose scope holds (or will hold) it
    QHash<int, ScopeRecord> m_scopes;
    QHash<pid_t, int> m_pidfds;

    QHash<int, bool> m_lastTabFrozen;
    QHash<pid_t, bool> m_lastPidFrozen;
    bool m_inReconcile { false };
    bool m_staleScopesSwept { false };
    std::function<bool(pid_t)> m_isProcessAliveForTesting;
    std::function<void(QString const&)> m_stopUnitForTesting;
    QString m_procRootForTesting;
    QHash<int, QList<std::shared_ptr<std::atomic<bool>>>> m_reclaimCancels;
    bool m_reconcileAgain { false };

    TestBackendHooks m_testHooks;

    bool m_earlyPlacement { true };
    std::function<void()> m_beforeFreezeHook;
    bool m_inBeforeFreezeHook { false };

    QThreadPool m_reclaimPool;
    int m_reclaimsInFlight { 0 };
    std::function<bool(QString const&, QByteArray const&)> m_reclaimWriterForTesting;
};

}
