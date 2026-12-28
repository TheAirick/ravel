#pragma once

#include "lifecycle/CgroupFreezer.h"
#include "lifecycle/DiscardBlockers.h"
#include "lifecycle/DiscardSnapshot.h"
#include "lifecycle/PsiMemoryMonitor.h"
#include "lifecycle/SleepPolicy.h"

#include <QHash>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <functional>
#include <optional>

Q_MOC_INCLUDE("config/RavelConfig.h")
Q_MOC_INCLUDE("media/MediaController.h")
Q_MOC_INCLUDE("model/TabManager.h")

namespace Ravel {

class MediaController;
class RavelConfig;
class RavelWebViewItem;
class TabManager;
struct TabEntry;

// Orchestrates Ravel's Linux-native tab lifecycle engine (RAV-7, RAV-48 sleep levels).
// Every hidden tab follows its sleep level (SleepPolicy):
// - Always awake: nothing.
// - Doze: own cgroup scope, cpu.weight 25, periodic memory.reclaim with refault back-off.
// - Freeze: whole-tab cgroup v2 freeze (0% CPU, <5 ms wake), compressed 60 s later.
// - Unload after X: freezes, then 0-RAM discard after X hidden (upstream blockers respected).
// Memory pressure (PSI) unloads only idle "Unload after" tabs, calmly; Freeze tabs only as a last
// resort when memory is critically low (Erik's Q1 answer).
class TabLifecycleManager : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(int frozenTabCount READ frozenTabCount NOTIFY statsChanged)
    Q_PROPERTY(int dozingTabCount READ dozingTabCount NOTIFY statsChanged)
    Q_PROPERTY(int discardedTabCount READ discardedTabCount NOTIFY statsChanged)
    Q_PROPERTY(QString freezeBackend READ freezeBackend NOTIFY backendChanged)
    Q_PROPERTY(bool freezeAvailable READ freezeAvailable NOTIFY backendChanged)
    Q_PROPERTY(QString freezeNote READ freezeNote NOTIFY backendChanged)
    Q_PROPERTY(bool psiAvailable READ psiAvailable NOTIFY psiAvailableChanged)
    Q_PROPERTY(qint64 lastPsiDiscardMs READ lastPsiDiscardMs NOTIFY statsChanged)

public:
    static constexpr int kSweepIntervalMs = 15000;
    // RAV-70: memory budget, swap guard, and PSI thresholds.
    // Hidden floor for budget/swap/PSI unloads: 2m 30s (after the default 2m freeze grace period).
    static constexpr qint64 kMinPressureHiddenMs = 150LL * 1000LL;
    static constexpr qint64 kMinPsiHiddenMs = kMinPressureHiddenMs;
    // Keep the Loading exemption below 10 minutes so background loads aren't killed prematurely;
    // after 10 minutes still loading counts as stuck and may be stopped and unloaded.
    static constexpr qint64 kStuckLoadingPressureMinHiddenMs = 10LL * 60LL * 1000LL;
    // Burst cooldown while over budget, swap tight, or under real memory pressure (2.5 s).
    static constexpr qint64 kPressureDiscardCooldownMs = 2500LL;
    static constexpr qint64 kPsiDiscardCooldownMs = kPressureDiscardCooldownMs;
    static constexpr double kPsiFullAvg10Threshold = 5.0;
    static constexpr double kPsiLowAvailableFraction = 0.10;
    static constexpr double kPsiCriticalAvailableFraction = 0.05;
    // Swap guard: trigger when SwapFree < 20% of SwapTotal while Ravel holds > 1 GiB in swap.
    static constexpr double kSwapLowFreeFraction = 0.20;
    static constexpr quint64 kSwapTriggerMinRavelBytes = 1ULL * 1024ULL * 1024ULL * 1024ULL;
    // Budget no-progress guard (RAV-70 review): if budget-only unloads stop lowering the footprint
    // by at least 16 MiB twice in a row (with no new loaded tabs), pause budget-only unloads for 5 min.
    static constexpr quint64 kMinBudgetProgressBytes = 16ULL * 1024ULL * 1024ULL;
    static constexpr int kMaxBudgetNoProgressUnloads = 2;
    static constexpr qint64 kBudgetNoProgressBackoffMs = 5LL * 60LL * 1000LL;
    // Fast squeeze queue (RAV-70): compress 20 s after freezing (was 60 s), unless woken in the last 5 min.
    static constexpr qint64 kCompressDelayMs = 20LL * 1000LL;
    static constexpr qint64 kCompressSkipIfWokenWithinMs = 5LL * 60LL * 1000LL;
    // Soak bug 6: memory drifts back into a long-frozen tab's scope (pages swapped back in are
    // charged there). While it stays frozen, compress again every 10 min, if at least 4 MB is
    // charged to its scopes again.
    static constexpr qint64 kRecompressIntervalMs = 10LL * 60LL * 1000LL;
    static constexpr quint64 kMinRecompressBytes = 4ULL * 1024ULL * 1024ULL;
    // Counted from what reclaim can reach (anon + file in memory.stat), not memory.current, which
    // also holds kernel memory reclaim never frees. A re-compress that finds the same amount as the
    // last one (within 1 MB: nothing came back and the last one freed nothing) is futile; after
    // kMaxFutileRecompress of those in a row the tab isn't compressed again until it is woken.
    static constexpr quint64 kFutileRecompressSlackBytes = 1024ULL * 1024ULL;
    static constexpr int kMaxFutileRecompress = 3;
    // Doze squeeze: 2 min after dozing starts, then every 10 min; the interval doubles (up to
    // 40 min) and the amount halves when more than 25% of what was pushed out came straight back.
    static constexpr qint64 kDozeFirstSqueezeMs = 2LL * 60LL * 1000LL;
    static constexpr qint64 kDozeSqueezeIntervalMs = 10LL * 60LL * 1000LL;
    static constexpr qint64 kDozeMaxSqueezeIntervalMs = 40LL * 60LL * 1000LL;
    static constexpr double kDozeInitialFraction = 0.5;
    static constexpr double kDozeMinFraction = 1.0 / 32.0;
    static constexpr double kDozeBackOffRefaultRatio = 0.25;
    // While anything is frozen, the process sets of what the user sees are re-collected this often:
    // upstream reports no event when a visible page gains a frame (or a Peek page is put) in a
    // process a frozen tab also uses.
    static constexpr int kVisibleGuardPollMs = 1000;
    // Smart resume (step 3): an automatic unload that was declined (upstream kept nothing, files
    // were waiting to be uploaded, a blocker appeared) isn't tried again for this long, so a
    // frozen tab isn't thawed every sweep only to be refrozen.
    static constexpr qint64 kDiscardDeclinedRetryMs = 5LL * 60LL * 1000LL;
    // A tab due to unload whose load was stopped but which still says it is loading (the stop has to
    // reach the renderer, or the page keeps loading): frozen again and tried after this. A tab whose
    // load was already stopped, still hidden and still only "loading", then unloads anyway.
    static constexpr qint64 kStuckLoadingRetryMs = 60LL * 1000LL;
    // An unload request that never finished (its view went away) is forgotten after this long.
    static constexpr qint64 kDiscardInFlightStaleMs = 15LL * 1000LL;

    struct SleepRuntime {
        qint64 frozenSinceMs { 0 };
        qint64 lastWokeMs { 0 };
        bool compressed { false };
        qint64 lastCompressMs { 0 };
        int compressCount { 0 };
        quint64 lastRecompressBytes { 0 }; // reclaimable bytes at the last re-compress
        int futileRecompress { 0 };
        qint64 dozeSinceMs { 0 };
        qint64 nextSqueezeMs { 0 };
        qint64 squeezeIntervalMs { kDozeSqueezeIntervalMs };
        double squeezeFraction { kDozeInitialFraction };
        quint64 lastSqueezeBytes { 0 };
        quint64 refaultAtSqueeze { 0 };
        int squeezeCount { 0 };
    };

    // Non-default constructor signature ensures Qt6 QML_SINGLETON always routes through create() -> instance().
    explicit TabLifecycleManager(bool standaloneForTesting, QObject* parent = nullptr);
    ~TabLifecycleManager() override;

    static TabLifecycleManager* instance();
    static TabLifecycleManager* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    Q_INVOKABLE void bind(
        Ravel::TabManager* tabManager,
        Ravel::MediaController* mediaController = nullptr,
        Ravel::RavelConfig* config = nullptr);

    int frozenTabCount() const { return m_frozenTabCount; }
    int dozingTabCount() const { return m_dozingTabCount; }
    int discardedTabCount() const { return m_discardedTabCount; }
    QString freezeBackend() const { return m_freezer.backend(); }
    bool freezeAvailable() const { return m_freezer.isAvailable(); }
    // For Settings > Performance: why hidden tabs can't doze or freeze now, "" when they can (RAV-75).
    QString freezeNote() const;
    bool psiAvailable() const { return m_psiMonitor.psiAvailable(); }
    qint64 lastPsiDiscardMs() const { return m_lastPsiDiscardMs; }
    double lastThawLatencyMs() const { return m_freezer.lastThawLatencyMs(); }

    Q_INVOKABLE bool canFreezeTab(int tabId) const;
    // The tab shows the result of a form POST: a manual unload asks first (design §5.2).
    Q_INVOKABLE bool tabShowsFormResult(int tabId) const;
    Q_INVOKABLE bool freezeTabNow(int tabId);
    Q_INVOKABLE bool thawTabNow(int tabId);
    Q_INVOKABLE void discardTabNow(int tabId);
    // "Sleep now": the level's deepest state at once (Doze → doze + one squeeze; Freeze → freeze +
    // compress; Unload → unload). "Wake now": thaw in the background without switching to the tab.
    Q_INVOKABLE bool sleepTabNow(int tabId);
    Q_INVOKABLE bool wakeTabNow(int tabId);
    // The tab's effective level ("always-awake" | "doze" | "freeze" | "unload"), where it comes
    // from ("tab" | "rule" | "folder" | "notifications" | "essentials" | "pinned" | "today" |
    // "default") and its Unload-after time in ms (0 unless "unload").
    Q_INVOKABLE QString tabSleepLevel(int tabId) const;
    Q_INVOKABLE QString tabSleepSource(int tabId) const;
    Q_INVOKABLE qint64 tabUnloadAfterMs(int tabId) const;
    Q_INVOKABLE void runLifecycleSweepNow(qint64 nowMs = -1);

    // ---- RAV-48 step 4: what the Sleep menus, the hover meter and Settings → Performance show ----
    // One tab: {level, unloadAfter, short, source, sourceLabel, overrideLevel, overrideUnloadAfter,
    // defaultLevel, defaultUnloadAfter, defaultShort, defaultSourceLabel, state, stateWord, glyph,
    // visible, keptAwake, canSleepNow, sleepNowHint, canWake, nextStep, kind, unloaded}.
    Q_INVOKABLE QVariantMap tabSleepInfo(int tabId) const;
    // A folder: {level, unloadAfter, short, overrideLevel, overrideUnloadAfter, defaultLevel,
    // defaultUnloadAfter, defaultShort, defaultSourceLabel, hiddenCount, ownLevelCount, name}.
    Q_INVOKABLE QVariantMap groupSleepInfo(QString const& groupId) const;
    // A tab kind ("essentials" | "pinned" | "today"): the same shape, plus `notificationsCaption`
    // ("Gmail and Discord doze for notifications").
    Q_INVOKABLE QVariantMap kindSleepInfo(QString const& kind) const;
    // Writes [lifecycle.<kind>] (level "" = remove the table's keys, back to Ravel's default).
    Q_INVOKABLE bool setKindSleepLevel(QString const& kind, QString const& level, QString const& unloadAfter = QString());
    // "Sleep N tabs now": each hidden tab by its own level. Return how many were put to sleep.
    Q_INVOKABLE int sleepGroupNow(QString const& groupId);
    Q_INVOKABLE int sleepKindNow(QString const& kind);
    Q_INVOKABLE int sleepHiddenTabsNow();
    // Settings → Performance: one entry per tab, Spaces in order ({tabId, title, url, favicon,
    // workspaceId, workspaceName, workspaceColor, essential, level, short, sourceLabel, state,
    // stateWord, glyph, canSleepNow, canWake, sleepNowHint, loaded}).
    Q_INVOKABLE QVariantList performanceRows() const;
    // How many tabs are dozing, frozen or unloaded, of how many.
    Q_INVOKABLE QVariantMap sleepingSummary() const;
    // A "kept awake" reason in plain words ("playing sound", "camera", ...), or "".
    QString keptAwakeReason(int tabId) const;
    Q_INVOKABLE void thawAllAndShutdown();

    bool isTabExempt(int tabId, bool forFreeze) const;
    // RAV-70: candidate selection for memory budget, swap guard, and PSI memory pressure.
    struct DiscardCandidateOptions {
        bool allowFreezeLastResort { false };
        bool frozenOnly { false };
        // Under soft budget/swap-only pressure, unload ordinary Today/Global tabs before
        // Pinned, Folder, Rule, or per-tab Unload-level tabs (RAV-70 review).
        bool preferTodayFirst { false };
        qint64 minHiddenMs { kMinPressureHiddenMs };
    };
    int selectPressureDiscardCandidate(DiscardCandidateOptions const& opts) const;
    // Memory pressure: which tab to unload next. Tabs whose unload ends a process first, then the
    // biggest (resident plus swapped memory of its processes), then the longest hidden.
    int selectPsiDiscardCandidate(bool allowFreezeLastResort = false) const;
    // Check memory budget, swap guard, and system memory pressure now; unloads at most one tab
    // (respecting the burst cooldown) and arms the burst timer if pressure persists.
    Q_INVOKABLE bool runMemoryPressureCheckNow(qint64 nowMs = -1);
    quint64 effectiveMemoryBudgetBytes(quint64 memTotalBytes = 0) const;
    CgroupFreezer::CgroupMemoryFootprint readBrowserMemoryFootprint() const;
    void setBrowserFootprintProviderForTesting(std::function<CgroupFreezer::CgroupMemoryFootprint()> provider)
    {
        m_browserFootprintForTesting = std::move(provider);
    }
    // Resident plus swapped memory of the tab's processes, in bytes (0 when unknown).
    quint64 tabMemoryBytes(int tabId) const;
    void setTabMemoryProviderForTesting(std::function<quint64(int tabId)> provider) { m_tabMemoryForTesting = std::move(provider); }

    ResolvedSleep resolvedSleepForTab(int tabId) const;
    // RAV-48 step 5: the rules file's sleep level for a tab (position 2 in the order). main.cpp
    // wires RulesManager here; tests pass a lambda.
    using SleepRuleProvider = std::function<SleepSetting(int tabId)>;
    void setSleepRuleProvider(SleepRuleProvider provider);
    // Names the rule that decides a tab's level, for menus, the hover meter and Settings →
    // Performance: rule "Chat apps" (rules.toml:12). "" when no rule decides.
    using SleepRuleLabelProvider = std::function<QString(int tabId)>;
    void setSleepRuleLabelProvider(SleepRuleLabelProvider provider);
    // The rules changed: a looser level applies at once (a frozen tab whose rule now says Always
    // awake wakes); a stricter one waits for the normal timers, so a save never unloads tabs.
    void rulesChanged();
    SleepDefaults sleepDefaults() const;
    void setSleepDefaultsForTesting(std::optional<SleepDefaults> defaults);
    bool tabMayShowNotifications(int tabId) const;
    SleepRuntime sleepRuntime(int tabId) const { return m_sleepRuntime.value(tabId); }
    // Every process hosting the tab's pages (for the memory/CPU meter, step 4).
    QList<qint64> tabProcessIds(int tabId) const;
    // Re-collects the process sets of the tabs `renderer` hosts pages of (a helper of it started:
    // RAV-48 soak bug 3, the helper belongs to those tabs too).
    void resyncTabsHostedBy(pid_t renderer);

    // RAV-48 step 1: upstream discard signals. Only the blockers that mean "the page would lose
    // something" count (DiscardBlocker::relevant); visibility/pinning are Ravel's own policy.
    quint32 discardBlockersForTab(int tabId, DiscardReason reason) const;
    bool discardingEndsAProcessForTab(int tabId) const;
    // Last relevant blockers that kept an automatic unload from happening (0 = none).
    quint32 lastDiscardBlockers(int tabId) const { return m_lastDiscardBlockers.value(tabId, 0); }
    // Why a tab that is due to unload stays loaded, in plain words ("still loading", "unsaved text",
    // "spot not saved"), or empty. For the hover meter, the palette socket and `ravel status`.
    QString keptLoadedReason(int tabId) const;
    // Why an unloaded tab was unloaded when it's worth saying (a form result unloaded for memory),
    // else empty. For the hover meter, the palette socket and `ravel status --verbose`.
    QString unloadedReason(int tabId) const;
    static constexpr char kFormResultUnloadedReason[] = "form result unloaded for memory; reopens by its address, the form isn't sent again";
    static constexpr char kFormResultInactivityUnloadedReason[] = "form result unloaded after inactivity; reopens by its address, the form isn't sent again";
    // The blockers an automatic unload for `reason` respects: discardBlockersForTab, except that
    // stale form results may unload (Erik's Dec 16 rule; they reopen by a plain GET without
    // re-sending the form). Typed-but-unsent form text (UserEdits) stays protected.
    quint32 automaticDiscardBlockers(int tabId, DiscardReason reason) const;
    // How the last unload request of a tab was prepared (DiscardPreparation), or -1.
    int lastDiscardPreparation(int tabId) const { return m_lastDiscardPreparation.value(tabId, -1); }
    // When the last declined automatic unload of a tab may be tried again (0 = no back-off).
    qint64 discardRetryAfterMs(int tabId) const { return m_discardRetryAfterMs.value(tabId, 0); }
    bool isDiscardInFlight(int tabId) const { return m_discardInFlightTabs.contains(tabId); }
    void setDiscardSignalsForTesting(
        std::function<quint32(int tabId, DiscardReason reason)> blockers,
        std::function<bool(int tabId)> endsAProcess);
    // Tests without RavelWebViewItems: every tab has a live page, and stopping its load calls this.
    void setStopLoadingForTesting(std::function<void(int tabId)> stop) { m_stopLoadingForTesting = std::move(stop); }
    void setCanStopLoadingForTesting(std::function<bool(int tabId, DiscardReason reason)> canStop)
    {
        m_canStopLoadingForTesting = std::move(canStop);
    }
    // Tabs the user can see right now (active tab, visible Split View panes, Picture-in-Picture),
    // plus every web view that isn't a tab (Peek, ...) under its id >= kFirstNonTabViewId.
    QSet<int> visibleTabIds() const;
    QSet<int> nonTabViewIds() const { return m_nonTabViewIdsInFreezer; }
    // One visible-guard poll now (the timer runs it every kVisibleGuardPollMs while anything is
    // frozen; also run right before any scope may freeze).
    void runVisibleGuardPollNow();
    bool visibleGuardPollActive() const { return m_visibleGuardTimer.isActive(); }

    // Tests without RavelWebViewItems: the current process set of a tab or a non-tab view (return
    // false when unknown), and the non-tab web views that exist (id -> processes).
    using ProcessSetProvider = std::function<bool(int viewId, QSet<pid_t>& pids, pid_t& mainPid)>;
    void setProcessSetProviderForTesting(ProcessSetProvider provider);
    void setNonTabViewsForTesting(std::function<QHash<int, QSet<pid_t>>()> views);

    CgroupFreezer& freezer() { return m_freezer; }
    CgroupFreezer const& freezer() const { return m_freezer; }
    PsiMemoryMonitor& psiMonitor() { return m_psiMonitor; }
    PsiMemoryMonitor const& psiMonitor() const { return m_psiMonitor; }

    static qint64 freezeThresholdMs(QString const& setting);
    static qint64 discardThresholdMs(QString const& setting);

    void setClockForTesting(std::function<qint64()> clockMs);
    // Verify gates: the next memory-pressure pulse may act at once (one unload per cooldown otherwise).
    void resetPsiCooldownForTesting()
    {
        m_lastPsiAttemptMs = 0;
        m_budgetLastFootprintBytes = 0;
        m_budgetLastLoadedTabs = 0;
        m_budgetNoProgressCount = 0;
        m_budgetBackoffUntilMs = 0;
        m_budgetLoggedNoProgress = false;
        m_budgetLoggedShellOver = false;
    }

signals:
    void statsChanged();
    void backendChanged();
    void psiAvailableChanged();
    void tabDiscardCompleted(int tabId);
    void memoryPressureTriggered(QString const& level, double avg10);

private:
    // A tab the bulk "Sleep … now" actions (folder, kind, every hidden tab) may put to sleep: loaded,
    // hidden, not already dozing or frozen, not Always awake, and, when its level unloads, nothing
    // an unload would lose (a form result, chosen files, a permission prompt, unsaved text). The
    // menus' counts use the same test, so "Sleep 2 tabs now" acts on those 2.
    bool isBulkSleepCandidate(TabEntry const& tab, QSet<int> const& visible) const;
    int sleepTabsInBulk(QVector<int> const& ids);
    bool sleepTabNowInternal(int tabId, bool promptIfDirty);
    RavelConfig* effectiveConfig() const;
    qint64 currentTimeMs() const;
    bool isTabExemptEntry(TabEntry const& tab, bool forFreeze) const;
    void connectTabWebView(int tabId, RavelWebViewItem* view);
    void syncTabProcesses(int tabId, RavelWebViewItem* view);
    void syncTabProcessesIfViewed(int tabId);
    bool freshProcessSet(int tabId, RavelWebViewItem* view, QSet<pid_t>& pids, pid_t& mainPid) const;
    void refreshVisibleProcessSets();
    void trackNonTabView(RavelWebViewItem* view);
    void refreshNonTabViews();
    void updateVisibleGuardTimer();
    void wakeBeforeNavigation(int tabId);
    void thawTabSync(int tabId);
    void enforceExemptionsNow();
    void syncConfigToMonitors();
    void handleTabFrozenChanged(int tabId, bool frozen);
    void handleMemoryPressure(QString const& level, double avg10);
    bool evaluateAndUnloadUnderPressure(qint64 now, QString const& psiLevel = {}, double psiAvg10 = -1.0);
    void armPressureBurstTimer(int delayMs = -1);
    void resetBudgetProgressState();
    void scheduleNextReclaim();
    bool pumpNextReclaim(qint64 nowMs = -1);
    quint32 rawDiscardBlockers(int tabId, DiscardReason reason) const;
    quint32 keptAwakeBlockers(TabEntry const& tab) const;
    void markFrozen(int tabId);
    void startDozing(int tabId, qint64 now);
    // Both start at most one memory.reclaim (off the GUI thread) and return whether they did.
    bool runDozeSqueeze(int tabId, qint64 now, bool force = false);
    bool compressFrozen(int tabId, qint64 now, bool force = false);
    void enforceLevelsNow();
    void discardTabAsync(int tabId, DiscardReason reason);
    void finishDiscard(int tabId, DiscardReason reason, DiscardPreparation preparation, DiscardSnapshot snapshot, bool stopIfStillLoading);
    // A declined automatic unload: the tab stays loaded, is frozen again if its level says so,
    // and isn't tried again for kDiscardDeclinedRetryMs.
    // Freezes a tab again after an unload thawed it and then didn't happen, if its level says so.
    bool refreezeAfterDeclinedDiscard(int tabId);
    void declineDiscard(int tabId, DiscardReason reason, quint32 why);
    // An unload that is due waits for these blockers (logged once per change).
    void noteKeptLoaded(int tabId, quint32 blockers);
    quint32 keptLoadedBlockers(int tabId, qint64 now) const;
    void recomputeStats();
    void disconnectAllBindings();

    QPointer<TabManager> m_tabManager;
    QPointer<MediaController> m_mediaController;
    QPointer<RavelConfig> m_configOverride;

    QVector<QMetaObject::Connection> m_managerConns;
    QHash<int, QVector<QMetaObject::Connection>> m_webViewPidConns;
    QHash<int, quint32> m_lastDiscardBlockers;
    QHash<int, int> m_lastDiscardPreparation;
    std::function<quint32(int, DiscardReason)> m_discardBlockersForTesting;
    std::function<bool(int)> m_endsAProcessForTesting;
    std::function<quint64(int)> m_tabMemoryForTesting;
    std::function<CgroupFreezer::CgroupMemoryFootprint()> m_browserFootprintForTesting;

    CgroupFreezer m_freezer;
    PsiMemoryMonitor m_psiMonitor;
    QTimer m_sweepTimer;
    QTimer m_pressureBurstTimer;
    bool m_reclaimPumpPending { false };
    bool m_shuttingDown { false };
    QSet<int> m_discardInFlightTabs;
    QHash<int, qint64> m_discardInFlightSinceMs;
    QHash<int, qint64> m_discardRetryAfterMs;
    QHash<int, QString> m_unloadedReason; // see unloadedReason()
    QHash<int, qint64> m_loadStoppedAtMs; // when an unload stopped a stuck tab's load (see kStuckLoadingRetryMs)
    std::function<void(int)> m_stopLoadingForTesting;
    std::function<bool(int, DiscardReason)> m_canStopLoadingForTesting;

    int m_frozenTabCount { 0 };
    int m_dozingTabCount { 0 };
    qint64 m_lastPsiAttemptMs { 0 };
    quint64 m_budgetLastFootprintBytes { 0 };
    int m_budgetLastLoadedTabs { 0 };
    int m_budgetNoProgressCount { 0 };
    qint64 m_budgetBackoffUntilMs { 0 };
    bool m_budgetLoggedNoProgress { false };
    bool m_budgetLoggedShellOver { false };
    QHash<int, SleepRuntime> m_sleepRuntime;
    std::optional<SleepDefaults> m_sleepDefaultsForTesting;
    SleepRuleProvider m_sleepRuleProvider;
    SleepRuleLabelProvider m_sleepRuleLabelProvider;
    int m_discardedTabCount { 0 };
    qint64 m_lastPsiDiscardMs { 0 };
    std::function<qint64()> m_clockForTesting;

    QTimer m_visibleGuardTimer;
    ProcessSetProvider m_processSetProviderForTesting;
    std::function<QHash<int, QSet<pid_t>>()> m_nonTabViewsForTesting;
    struct NonTabView {
        QPointer<RavelWebViewItem> view;
        QVector<QMetaObject::Connection> conns;
    };
    QHash<int, NonTabView> m_nonTabViews;
    QSet<int> m_nonTabViewIdsInFreezer;
    int m_nextNonTabViewId { CgroupFreezer::kFirstNonTabViewId };
    QMetaObject::Connection m_registryConn;
    QSet<int> m_syncingTabs;
    bool m_refreshingVisible { false };
};

}
