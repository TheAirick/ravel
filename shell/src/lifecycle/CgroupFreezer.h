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

class QFileSystemWatcher;

namespace Ravel {

// Linux cgroup v2 whole-tab freezer using unprivileged delegated systemd user scopes
// (org.freedesktop.systemd1.Manager.StartTransientUnit / AttachProcessesToUnit over session D-Bus).
//
// RAV-48 step 1: a tab is a SET of processes, not one PID: its main renderer, the renderers of its
// cross-site iframes, and (later) helpers. RAV-48 soak fix: each of those processes has a scope of
// its own, for its whole life:
//     ravel-tab-process-<shellPid>-<n>.scope
// A process is put there once, as soon as the shell knows it (at spawn, for every renderer, see
// adoptProcess), and never moved again. cgroup v2 charges a page to the cgroup of the process that
// first touched it and never moves that charge, so a renderer that moved between tabs' scopes (one
// renderer serves every same-site tab) left its memory charged where it had been, out of reach of
// freezing and memory.reclaim (the cloud soak's Wikipedia and GitHub tabs kept 130-260 MB frozen).
// With one scope per process, everything a renderer allocates is charged to the scope that is
// frozen, reclaimed and weighted along with it. A tab's scopes are the scopes of its processes.
//
// Safety invariants:
// 1. Zero root required; zero subprocesses (pure Qt D-Bus async calls + cgroupfs file writes).
// 2. PID ownership validated (pid > 1, pid != shellPid, shellPid in process ancestry), and every
//    tracked PID is held open as a pidfd so a recycled PID number is never moved or frozen.
// 3. Strict cgroup v2 path containment: ONLY writes files inside
//    <root>/.../ravel-tab-process-<shellPid>-<n>.scope.
// 4. Process sharing: a process may host pages of several tabs (same-site tabs, or one site's
//    cross-site frames in several tabs). Its scope is frozen ONLY when every tab it hosts is hidden
//    and freeze-eligible; a process that hosts part of a visible tab is never frozen ("visible
//    guard"). The other processes of a hidden tab freeze on their own.
// 5. Thaw is synchronous (<1 ms sysfs write) and happens before a tab is shown.
// 6. Graceful fallback on non-systemd / container environments (backend() == "unavailable").
// 7. A process is placed in its scope as soon as its PID is known, even while every tab it hosts is
//    awake: only memory a process allocates inside its scope can later be reclaimed through it.
// 8. memory.reclaim (zram compression, can take hundreds of ms) never runs on the calling (GUI)
//    thread: one worker thread does one write at a time and reports back on this object's thread.
class CgroupFreezer : public QObject {
    Q_OBJECT

public:
    // What a tab wants from its scope.
    //   None   — awake. Its processes still live in their scopes (placed early, see 7), thawed,
    //            at the default CPU weight.
    //   Scoped — running at a low CPU weight, memory squeezed now and then (Doze, step 2).
    //   Frozen — frozen.
    enum class ScopeMode : int {
        None = 0,
        Scoped = 1,
        Frozen = 2,
    };

    // Pure in-memory backend (no files, no D-Bus): placement is immediate and freeze/thaw of a scope
    // calls freezePid/thawPid for its process.
    struct TestBackendHooks {
        std::function<bool(pid_t pid)> freezePid;
        std::function<bool(pid_t pid)> thawPid;
        std::function<bool(pid_t pid)> isPidFrozen;
    };

    explicit CgroupFreezer(QObject* parent = nullptr);
    ~CgroupFreezer() override;

    QString backend() const { return m_backend; }
    // False with the fake tree and in-memory test backends (their PIDs are made up).
    bool usesRealProcesses() const { return m_backendKind == Backend::Systemd; }
    bool isAvailable() const { return m_available; }
    // Why tabs can't be frozen now (RAV-75).
    enum class Support {
        Working,
        // The user's service manager isn't on the session bus (yet): Ravel started right after the
        // computer did, or the service was restarted. Freezing turns on by itself once it is.
        WaitingForSession,
        CantWork, // on this computer
        Stopped, // it worked, and only a new Ravel can bring it back
    };
    Support support() const { return m_available ? Support::Working : m_support; }
    pid_t shellPid() const { return m_shellPid; }
    double lastThawLatencyMs() const { return m_lastThawLatencyMs; }

    // ---- Tab <-> process set ----
    // Replaces the tab's process set. mainPid (the process hosting the top-level document) decides
    // whether the tab counts as frozen; 0 = use every process.
    void setTabPids(int tabId, QSet<pid_t> const& pids, pid_t mainPid = 0);
    // Compatibility helper: the tab's process set becomes exactly { pid }.
    void associateTabWithPid(int tabId, pid_t pid);
    void dissociateTab(int tabId);
    // A renderer the shell just started (LibWebView's ProcessManager::on_process_added): it gets its
    // scope now, before it hosts any page, so even its start-up memory is charged there. A spare
    // renderer that later hosts a tab's page is already in place. Untrusted PIDs are ignored.
    void adoptProcess(pid_t pid);
    // A helper the shell just started for one renderer only (a media decoding process: its
    // owner_child_id names that renderer). It joins the renderer's own scope, so it is frozen,
    // dozed and compressed exactly when the renderer is, and serves the renderer's tabs. In the
    // same cgroup it can never be frozen while its renderer runs (the shell asks it things
    // synchronously on the renderer's behalf). The helper is in those tabs' process sets
    // through RavelWebViewItem::collectHostingPids.
    void adoptHelperProcess(pid_t helper, pid_t ownerRenderer);
    pid_t helperOwner(pid_t helper) const { return m_helperOwner.value(helper, 0); }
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
    // True when the scope of the tab's main process (or, without one, of every process) is frozen:
    // its memory is charged there, so it can be compressed.
    bool isTabScopeFrozen(int tabId) const;
    bool hasFrozenScopes() const;
    bool areAllTabsForPidEligible(pid_t pid) const { return isPidFreezable(pid); }

    // ---- Process / scope queries ----
    void thawAll();
    bool isPidFrozen(pid_t pid) const;
    // Synchronous in-memory freeze state (set when "1" is written to cgroup.freeze, cleared
    // immediately on thaw) — avoids racing Linux's asynchronous cgroup.events flip.
    bool isPidFreezeRequested(pid_t pid) const;
    // The scope a process was placed in (-1 = not placed, or placement still in flight).
    int scopeIdOfPid(pid_t pid) const;
    bool isPidPlaced(pid_t pid) const { return scopeIdOfPid(pid) >= 0; }
    // RssAnon (KiB) of a process when its placement was confirmed, -1 when unknown. cgroup v2 leaves
    // what a process touched before it reached its scope charged where it was (the shell's cgroup):
    // this is that startup share; everything allocated later is charged to the scope.
    qint64 rssAnonAtPlacementKb(pid_t pid) const { return m_rssAnonAtPlacementKb.value(pid, -1); }
    // Direct placement (systemd backend): keeps kReadyScopes scopes ready, each held by a placeholder
    // process, and moves a new renderer into one by writing its pid to the scope's cgroup.procs
    // right in on_process_added, microseconds after the spawn instead of a D-Bus round trip later.
    // A shell outside the user manager's tree (a login session scope) first moves itself into
    // ravel-shell-<pid>.scope there, since the kernel only lets us move a process between cgroups
    // whose common parent we own. Falls back to placing through systemd when any of this is refused.
    void prepareDirectPlacement();
    // Told true when direct placement starts and false when it is given up (ravel-helper-launcher
    // waits for its scope only while it is on).
    void setDirectPlacementListener(std::function<void(bool)> listener) { m_directPlacementListener = std::move(listener); }
    bool directPlacementActive() const { return m_directPlacement && m_available && m_backendKind == Backend::Systemd; }
    bool placedDirectly(pid_t pid) const { return m_placedDirectly.contains(pid); }
    // Whether the process has been given a scope (placed, or its placement under way).
    bool placementRequested(pid_t pid) const { return m_pidOwner.value(pid, -1) >= 0; }
    // The placeholders alive now. They share the shell's memory (CLONE_VM), so /proc shows each with
    // the shell's whole private memory: anything that sums memory over the shell's descendants must
    // leave these out (TabMemorySampler, `ravel status`, the soak harness).
    QSet<pid_t> placeholderPids() const;
    // Their name in /proc/<pid>/comm (15 characters, the kernel's limit).
    static constexpr char kPlaceholderComm[] = "ravel-scopehold";
    // A placeholder: a CLONE_VM | CLONE_FILES child that blocks every signal, dies with the shell
    // and sleeps until killPlaceholder. Public for the tests.
    static pid_t spawnPlaceholder(void** stackOut);
    static void killPlaceholder(pid_t pid, void* stack);

    int readyScopeCount() const;
    // The tab's processes that sit in their scopes now.
    QSet<pid_t> placedPidsForTab(int tabId) const;
    // The scope of the tab's main process (its top-level document), "" when it has none (yet).
    QString scopeNameForTab(int tabId) const;
    QString cgroupDirForTab(int tabId) const;
    QString cgroupDirForPid(pid_t pid) const;
    // Every scope a process of the tab sits in.
    QStringList cgroupDirsForTab(int tabId) const;

    // ---- RAV-48 step 2: memory squeeze and CPU priority ----
    static constexpr int kDefaultCpuWeight = 100;
    static constexpr int kDozeCpuWeight = 25; // Erik's Q6: a priority, not a cap
    // A tab's sleeping scopes: the scopes of its processes that no awake or visible tab uses (every
    // tab they host is hidden and dozing or frozen). Memory is read from, and reclaimed in, those.
    QList<int> sleepingScopeIdsForTab(int tabId) const;
    // Asks the kernel to push `bytes` of the tab's sleeping scopes out to zram/swap
    // (memory.reclaim; frozen tasks don't need to run for it), split between them by their
    // memory.current. The writes happen on a worker thread, one at a time; `done` runs once on this
    // object's thread when all are done (a partial reclaim, EAGAIN, still counts as done). Returns
    // false, without calling `done`, when the tab has no sleeping scope to reclaim from.
    using ReclaimDone = std::function<void(bool ok)>;
    bool startReclaim(int tabId, quint64 bytes, ReclaimDone done = {});
    int reclaimsInFlight() const { return m_reclaimsInFlight; }
    // Skips every reclaim still queued for the tab (it woke). Called by every wake path.
    void cancelQueuedReclaims(int tabId);
    // Test hooks: replace the file write (runs on the worker thread) and wait for queued writes.
    void setReclaimWriterForTesting(std::function<bool(QString const& path, QByteArray const& payload)> writer);
    bool waitForReclaimsForTesting(int timeoutMs = 5000);
    // Summed over the tab's sleeping scopes (nullopt / empty when it has none).
    std::optional<quint64> readMemoryCurrent(int tabId) const;
    QHash<QString, quint64> readMemoryStat(int tabId) const;
    // RAV-70: Ravel's own memory footprint measured from its cgroups (shell cgroup + all tab
    // scopes, including swap, excluding reclaimable disk page cache). Never polls smaps_rollup.
    struct CgroupMemoryFootprint {
        quint64 residentBytes { 0 }; // shell + tab scopes (memory.current - active_file - inactive_file)
        quint64 swapBytes { 0 }; // shell + tab scopes (memory.swap.current)
        quint64 shellResidentBytes { 0 };
        quint64 shellSwapBytes { 0 };
        bool valid { false };

        quint64 totalBytes() const { return residentBytes + swapBytes; }
        quint64 shellTotalBytes() const { return shellResidentBytes + shellSwapBytes; }
        quint64 tabTotalBytes() const { return totalBytes() > shellTotalBytes() ? totalBytes() - shellTotalBytes() : 0; }
    };
    CgroupMemoryFootprint readBrowserMemoryFootprint() const;
    // Resident (minus disk page cache) + swap bytes from every cgroup scope hosting `tabId` (nullopt when no scope exists).
    std::optional<quint64> readTabMemoryBytes(int tabId) const;
    // The CPU weight of the tab's main process's scope (100 unless the tab dozes).
    int appliedCpuWeight(int tabId) const;
    static QHash<QString, quint64> parseMemoryStat(QByteArray const& content);

    // ---- RAV-48: scope unit hygiene ----
    // A scope whose process exited is handed back at once. At shutdown every scope this shell made
    // is handed back: empty ones are stopped (nothing in them to kill), the rest abandoned.
    void releaseAllScopes();
    // Tab scopes left by Ravel shells that are no longer running (a crash, a kill): ravel-tab-*
    // directories (this shell's ravel-tab-process-<shell>-<n>, or an older shell's
    // ravel-tab-<shell>-<tab>) right inside appSliceDir, owned by `uid`, whose shell is neither this one nor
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
    // Both ravel-tab-process-<shell>-<n>.scope and the older ravel-tab-<shell>-<tab>.scope; `id`
    // is n or the tab id.
    static bool parseScopeUnitName(QString const& name, pid_t& shellPid, int& id);
    static bool parseCgroupEventsPopulated(QByteArray const& eventsContent);

    // ---- Pure testable helpers ----
    static QString expectedScopeName(pid_t shellPid, int scopeId);
    static QString parseCgroupV2RelativePath(QByteArray const& procCgroupContent);
    static bool validateScopeCgroupPath(QString const& relativePath, pid_t shellPid, int scopeId);
    // What the scope directory's user.ravel.tabs extended attribute says: the tabs its process
    // hosts, "3,7" (for tools such as the cloud soak; best effort).
    static QByteArray tabsLabel(QSet<int> const& tabs);
    static bool parseCgroupEventsFrozen(QByteArray const& eventsContent);
    static pid_t parsePpidFromProcStat(QByteArray const& procStatContent);
    static bool isProcessOwnedByShell(pid_t targetPid, pid_t shellPid);
    static bool readProcCpuTicks(pid_t targetPid, quint64& outTicks);

    // Called right before any scope may freeze, so the caller can re-collect the process sets of
    // what the user sees (setTabPids from inside it is fine).
    void setBeforeFreezeHook(std::function<void()> hook) { m_beforeFreezeHook = std::move(hook); }
    // Early placement (invariant 7) is on by default; tests turn it off to measure the old
    // behaviour (a process placed only once a tab it hosts sleeps).
    void setEarlyPlacementEnabled(bool enabled);
    bool earlyPlacementEnabled() const { return m_earlyPlacement; }

    // ---- Testing backends ----
    void setTestBackendHooks(TestBackendHooks hooks);
    void clearTestBackendHooks();
    // What Settings says about freezing, without a real service manager. clearTestBackendHooks() ends it.
    void setSupportForTesting(Support support);
    // File-backed fake cgroup tree rooted at `root` (a temp dir). Scopes are directories created
    // synchronously under <root>/app.slice/, placement writes PIDs into their cgroup.procs, and every
    // control file write goes through the same containment-checked code as the real backend.
    // Placing a PID in the fake tree moves it out of any other scope there, like the kernel.
    void setFakeCgroupRootForTesting(QString const& root);
    // Fake and in-memory backends: which processes count as running (all, by default). A process
    // that stops counting is forgotten and its scope handed back, as when a real one exits.
    void setPidAliveForTesting(std::function<bool(pid_t)> alive) { m_pidAliveForTesting = std::move(alive); }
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
        int id { -1 }; // n in ravel-tab-process-<shellPid>-<n>.scope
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
        QByteArray tabsLabel; // last user.ravel.tabs written
        pid_t placeholder { 0 }; // keeps a ready scope alive until its renderer is inside
        void* placeholderStack { nullptr };
    };
    // Enough for a page that starts many cross-site iframe renderers at once (RAV-70); refilled in parallel.
    static constexpr int kReadyScopes = 16;
    struct ReadyScope {
        int id { -1 };
        QString dir; // set once ready
        pid_t placeholder { 0 };
        void* placeholderStack { nullptr };
    };
    void startReadyScope();
    void pollReadyScope(int scopeId, int retries);
    int takeReadyScope(); // -1 when none is ready; else its id, now in m_scopes
    void dropReadyScope(int scopeId);
    bool placeDirectly(ScopeRecord const& rec, pid_t pid);
    void disableDirectPlacement(QString const& reason);
    bool moveShellUnderUserManager();

    void releaseScopeUnit(ScopeRecord& rec, bool blocking);

    void probeBackend();
    void markBackendUnavailableOnce(QString const& reason, Support support);
    // RAV-75: event-driven, no polling. Listens for the service manager on the session bus, or for
    // the bus itself when its socket isn't there yet.
    void waitForSession(QString const& reason);
    void watchForServiceManager();
    void watchForBusSocket();
    void tryLateBus(int attempt);
    void waitForServiceManagerReply();
    void turnOn();
    bool isPidAlive(pid_t pid) const;
    bool trackPidIfTrusted(pid_t pid);
    void trackPid(pid_t pid);
    void untrackPid(pid_t pid);
    void prunePidIfUnused(pid_t pid);
    void pruneDeadPids();

    // Placement
    ScopeRecord& ensureScopeRecord(int scopeId);
    void requestPlacement(int scopeId, QSet<pid_t> const& pids);
    void confirmPlacement(int scopeId, QSet<pid_t> const& pids);
    void placementFailed(int scopeId, QSet<pid_t> const& pids);
    bool resolveScopeDir(ScopeRecord& rec);
    void pollScopeReady(int scopeId);
    void startTransientScopeAsync(int scopeId, QSet<pid_t> const& pids);
    void attachProcessesAsync(int scopeId, QSet<pid_t> const& pids);
    bool fakePlace(ScopeRecord& rec, QSet<pid_t> const& pids);
    int scopeIdHolding(pid_t pid) const;
    void syncTabsLabel(ScopeRecord& rec);

    // State application
    void reconcile();
    void reconcileOnce();
    ScopeMode weakestModeForPid(pid_t pid, int* weakestTab = nullptr) const;
    bool isPidScopable(pid_t pid) const;
    bool writeScopeFreeze(ScopeRecord& rec, bool freeze);
    void applyCpuWeight(ScopeRecord& rec, int weight);
    void setCpuWeightViaSystemdAsync(int scopeId, int weight);
    bool syncThawScope(ScopeRecord& rec);
    QString scopeFilePath(ScopeRecord const& rec, QString const& fileName) const;
    void emitFrozenDiffs();
    bool aScopeMayFreezeSoon() const;

    // Whether a process the shell starts now should be remembered: it gets a scope now, or once
    // the service manager is there.
    bool mayPlaceProcesses() const { return m_available || m_support == Support::WaitingForSession; }

    pid_t m_shellPid { 0 };
    bool m_available { false };
    bool m_loggedUnavailable { false };
    Support m_support { Support::CantWork };
    QObject* m_serviceWatcher { nullptr };
    QFileSystemWatcher* m_busSocketWatcher { nullptr };
    bool m_tryingLateBus { false };
    int m_noReplyWaits { 0 };
    bool m_directPlacementWanted { false };
    QString m_backend { QStringLiteral("unavailable") };
    Backend m_backendKind { Backend::Systemd };
    QString m_cgroupRoot { QStringLiteral("/sys/fs/cgroup") };
    double m_lastThawLatencyMs { 0.0 };

    QHash<int, QSet<pid_t>> m_tabPids;
    QHash<int, pid_t> m_tabMainPid;
    QHash<pid_t, QSet<int>> m_pidTabs;
    QHash<int, ScopeMode> m_tabModes;
    QSet<int> m_visibleTabs;
    // pid -> scope that holds (or will hold) it; <= -2: -(failed placements + 1)
    QHash<pid_t, int> m_pidOwner;
    QHash<int, ScopeRecord> m_scopes; // by scope id
    int m_nextScopeId { 1 };
    // Helper process -> the renderer whose scope it shares (adoptHelperProcess).
    QHash<pid_t, pid_t> m_helperOwner;
    QHash<pid_t, qint64> m_rssAnonAtPlacementKb;
    QList<ReadyScope> m_readyScopes; // ready, or being created (dir empty)
    bool m_directPlacement { false };
    bool m_loggedDirectOff { false };
    std::function<void(bool)> m_directPlacementListener;
    QSet<pid_t> m_placedDirectly;
    QHash<pid_t, int> m_pidfds;

    QHash<int, bool> m_lastTabFrozen;
    QHash<pid_t, bool> m_lastPidFrozen;
    bool m_inReconcile { false };
    bool m_staleScopesSwept { false };
    std::function<bool(pid_t)> m_isProcessAliveForTesting;
    std::function<bool(pid_t)> m_pidAliveForTesting;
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

    // Cache for shell cgroup dedicated/shared detection (60 s TTL) to avoid walking /proc/<pid>/stat
    // for unrelated processes in a shared terminal/session scope on every 2.5 s pressure check.
    mutable QString m_cachedShellCgroupDir;
    mutable bool m_cachedShellCgroupDedicated { false };
    mutable QSet<pid_t> m_cachedForeignShellPids;
    mutable qint64 m_cachedShellCgroupAtMs { 0 };
};

}
