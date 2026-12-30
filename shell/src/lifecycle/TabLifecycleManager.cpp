#include "model/DownloadGuard.h"
#include "lifecycle/TabLifecycleManager.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "lifecycle/DiscardBridge.h"
#include "media/MediaController.h"
#include "model/TabManager.h"

#include <QDateTime>
#include <QFile>
#include <QRegularExpression>
#include <QUrl>

#include <unistd.h>
#include <QJSEngine>

#include <algorithm>
#include <iostream>
#include <limits>

namespace Ravel {

TabLifecycleManager::TabLifecycleManager(bool standaloneForTesting, QObject* parent)
    : QObject(parent)
    , m_freezer(this)
    , m_psiMonitor(this)
{
    Q_UNUSED(standaloneForTesting);
    m_sweepTimer.setInterval(kSweepIntervalMs);
    m_sweepTimer.setSingleShot(false);
    connect(&m_sweepTimer, &QTimer::timeout, this, [this]() {
        runLifecycleSweepNow(-1);
    });

    m_pressureBurstTimer.setTimerType(Qt::PreciseTimer);
    m_pressureBurstTimer.setInterval(static_cast<int>(kPressureDiscardCooldownMs));
    m_pressureBurstTimer.setSingleShot(true);
    connect(&m_pressureBurstTimer, &QTimer::timeout, this, [this]() {
        runMemoryPressureCheckNow(-1);
    });

    connect(&m_freezer, &CgroupFreezer::backendChanged, this, &TabLifecycleManager::backendChanged);
    connect(&m_freezer, &CgroupFreezer::tabFrozenChanged, this, &TabLifecycleManager::handleTabFrozenChanged);
    connect(&m_psiMonitor, &PsiMemoryMonitor::psiAvailableChanged, this, &TabLifecycleManager::psiAvailableChanged);
    connect(&m_psiMonitor, &PsiMemoryMonitor::memoryPressureTriggered, this, &TabLifecycleManager::handleMemoryPressure);

    // Visible guard inputs (RAV-48 review): never freeze, and never stay frozen, on a stale
    // picture of which processes the user's visible pages use.
    m_visibleGuardTimer.setInterval(kVisibleGuardPollMs);
    m_visibleGuardTimer.setSingleShot(false);
    connect(&m_visibleGuardTimer, &QTimer::timeout, this, [this]() {
        runVisibleGuardPollNow();
    });
    connect(&m_freezer, &CgroupFreezer::pidFrozenChanged, this, [this]() {
        updateVisibleGuardTimer();
    });
    m_freezer.setBeforeFreezeHook([this]() {
        refreshVisibleProcessSets();
    });
}

TabLifecycleManager::~TabLifecycleManager()
{
    m_freezer.setBeforeFreezeHook({});
    thawAllAndShutdown();
}

QString TabLifecycleManager::freezeNote() const
{
    switch (m_freezer.support()) {
    case CgroupFreezer::Support::Working:
        return {};
    case CgroupFreezer::Support::WaitingForSession:
        return QStringLiteral("Hidden tabs can't doze or freeze yet, because a part of Linux that Ravel needs for it "
                              "hasn't started. This turns on by itself once it has. Until then hidden tabs keep "
                              "running, and tabs set to Unload are still unloaded.");
    case CgroupFreezer::Support::Stopped:
        return QStringLiteral("Hidden tabs can't doze or freeze any more, because a part of Linux that Ravel needs for "
                              "it stopped. Restart Ravel to try again. Until then hidden tabs keep running, and tabs "
                              "set to Unload are still unloaded.");
    case CgroupFreezer::Support::CantWork:
        break;
    }
    return QStringLiteral("Hidden tabs can't doze or freeze on this computer, because a part of Linux that Ravel needs "
                          "for it isn't here. Hidden tabs keep running, and tabs set to Unload are still unloaded.");
}

TabLifecycleManager* TabLifecycleManager::instance()
{
    static TabLifecycleManager* s_instance = new TabLifecycleManager(false);
    return s_instance;
}

TabLifecycleManager* TabLifecycleManager::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

RavelConfig* TabLifecycleManager::effectiveConfig() const
{
    return m_configOverride ? m_configOverride.data() : RavelConfig::instance();
}

qint64 TabLifecycleManager::currentTimeMs() const
{
    if (m_clockForTesting)
        return m_clockForTesting();
    return QDateTime::currentMSecsSinceEpoch();
}

void TabLifecycleManager::setClockForTesting(std::function<qint64()> clockMs)
{
    m_clockForTesting = std::move(clockMs);
    m_psiMonitor.setClockForTesting(m_clockForTesting);
}

qint64 TabLifecycleManager::freezeThresholdMs(QString const& setting)
{
    if (setting == QStringLiteral("30s"))
        return 30LL * 1000LL;
    if (setting == QStringLiteral("1m"))
        return 60LL * 1000LL;
    if (setting == QStringLiteral("2m"))
        return 2LL * 60LL * 1000LL;
    if (setting == QStringLiteral("5m"))
        return 5LL * 60LL * 1000LL;
    if (setting == QStringLiteral("10m"))
        return 10LL * 60LL * 1000LL;
    if (setting == QStringLiteral("30m"))
        return 30LL * 60LL * 1000LL;
    return -1;
}

qint64 TabLifecycleManager::discardThresholdMs(QString const& setting)
{
    if (setting == QStringLiteral("5m"))
        return 5LL * 60LL * 1000LL;
    if (setting == QStringLiteral("15m"))
        return 15LL * 60LL * 1000LL;
    if (setting == QStringLiteral("30m"))
        return 30LL * 60LL * 1000LL;
    if (setting == QStringLiteral("1h"))
        return 60LL * 60LL * 1000LL;
    if (setting == QStringLiteral("2h"))
        return 2LL * 60LL * 60LL * 1000LL;
    return -1;
}

void TabLifecycleManager::disconnectAllBindings()
{
    for (auto const& conn : m_managerConns)
        QObject::disconnect(conn);
    m_managerConns.clear();

    for (auto it = m_webViewPidConns.constBegin(); it != m_webViewPidConns.constEnd(); ++it) {
        for (auto const& conn : it.value())
            QObject::disconnect(conn);
    }
    m_webViewPidConns.clear();

    QObject::disconnect(m_registryConn);
    for (auto const& nt : std::as_const(m_nonTabViews)) {
        for (auto const& conn : nt.conns)
            QObject::disconnect(conn);
    }
    m_nonTabViews.clear();
    for (int id : std::as_const(m_nonTabViewIdsInFreezer))
        m_freezer.dissociateTab(id);
    m_nonTabViewIdsInFreezer.clear();

    if (m_tabManager)
        m_tabManager->setBeforeTabWakeCallback(nullptr);
}

void TabLifecycleManager::bind(TabManager* tabManager, MediaController* mediaController, RavelConfig* config)
{
    disconnectAllBindings();
    m_freezer.thawAll();
    m_discardInFlightTabs.clear();
    m_discardInFlightSinceMs.clear();
    m_sleepRuntime.clear();
    m_pressureBurstTimer.stop();
    m_reclaimPumpPending = false;
    m_shuttingDown = false;
    resetBudgetProgressState();

    m_tabManager = tabManager;
    m_mediaController = mediaController;
    m_configOverride = config;

    if (m_tabManager) {
        m_tabManager->setBeforeTabWakeCallback([this](int tabId) {
            thawTabSync(tabId);
        });

        m_managerConns.append(connect(m_tabManager, &TabManager::tabWebViewAttached, this,
            [this](int tabId, RavelWebViewItem* view) {
                connectTabWebView(tabId, view);
            }));

        auto cleanupDetachedOrClosedTab = [this](int tabId) {
            if (auto it = m_webViewPidConns.find(tabId); it != m_webViewPidConns.end()) {
                for (auto const& conn : it.value())
                    QObject::disconnect(conn);
                m_webViewPidConns.erase(it);
            }
            m_freezer.dissociateTab(tabId);
            m_discardInFlightTabs.remove(tabId);
            m_discardInFlightSinceMs.remove(tabId);
            m_discardRetryAfterMs.remove(tabId);
            m_loadStoppedAtMs.remove(tabId);
            m_unloadedReason.remove(tabId);
            m_lastDiscardBlockers.remove(tabId);
            m_lastDiscardPreparation.remove(tabId);
            m_sleepRuntime.remove(tabId);
            recomputeStats();
        };

        m_managerConns.append(connect(m_tabManager, &TabManager::tabWebViewDetaching, this, cleanupDetachedOrClosedTab));

        m_managerConns.append(connect(m_tabManager, &TabManager::tabClosed, this, cleanupDetachedOrClosedTab));

        m_managerConns.append(connect(m_tabManager, &TabManager::tabUnloaded, this,
            [this](int tabId) {
                m_freezer.dissociateTab(tabId);
                m_discardInFlightTabs.remove(tabId);
                m_discardInFlightSinceMs.remove(tabId);
                m_discardRetryAfterMs.remove(tabId);
                m_loadStoppedAtMs.remove(tabId);
                m_unloadedReason.remove(tabId); // an unload other than finishDiscard's (which sets it after)
                m_sleepRuntime.remove(tabId);
                recomputeStats();
            }));

        m_managerConns.append(connect(m_tabManager, &TabManager::tabAgentActiveChanged, this,
            [this](int tabId, bool active) {
                if (active)
                    thawTabSync(tabId);
            }));

        m_managerConns.append(connect(m_tabManager, &TabManager::activeTabChanged, this,
            [this]() {
                enforceExemptionsNow();
                recomputeStats();
            }));

        m_managerConns.append(connect(m_tabManager, &TabManager::activeSplitPaneIdsChanged, this,
            [this]() {
                enforceExemptionsNow();
                recomputeStats();
            }));

        m_managerConns.append(connect(m_tabManager, &TabManager::miniRavelSightChanged, this,
            [this]() {
                enforceExemptionsNow();
                recomputeStats();
            }));

        m_managerConns.append(connect(m_tabManager, &TabManager::structureChanged, this,
            [this]() {
                if (m_tabManager && m_tabManager->isStructureChangeActiveTabOnly())
                    return;
                enforceExemptionsNow();
                recomputeStats();
            }));

        // RAV-48: a looser level applies at once (a frozen tab set to Always awake wakes now);
        // a stricter one follows the normal timers.
        m_managerConns.append(connect(m_tabManager, &TabManager::sleepLevelsChanged, this,
            [this]() {
                enforceLevelsNow();
                recomputeStats();
            }));

        for (auto const& tab : m_tabManager->tabs()) {
            if (tab.webView)
                connectTabWebView(tab.id, tab.webView);
        }

        // Web views that aren't tabs (Peek, ...): always "visible" to the freezer.
        m_registryConn = connect(RavelWebViewRegistry::instance(), &RavelWebViewRegistry::viewAdded, this,
            [this](RavelWebViewItem* view) {
                trackNonTabView(view);
            });
        for (RavelWebViewItem* view : RavelWebViewRegistry::instance()->views())
            trackNonTabView(view);
    }

    if (m_mediaController) {
        m_managerConns.append(connect(m_mediaController, &MediaController::pipStateChanged, this,
            [this]() {
                if (m_mediaController && m_mediaController->pipActive() && m_mediaController->pipTabId() >= 0)
                    thawTabSync(m_mediaController->pipTabId());
            }));
        m_managerConns.append(connect(m_mediaController, &MediaController::playbackStateChanged, this,
            [this]() {
                enforceExemptionsNow();
            }));
        // RAV-62: any item's play state, not only the sidebar's front card.
        m_managerConns.append(connect(m_mediaController, &MediaController::playingTabsChanged, this,
            [this]() {
                enforceExemptionsNow();
            }));
        m_managerConns.append(connect(m_mediaController, &MediaController::keepAwakeChanged, this,
            [this]() {
                enforceExemptionsNow();
            }));
    }

    if (auto* cfg = effectiveConfig()) {
        m_managerConns.append(connect(cfg, &RavelConfig::configChanged, this,
            [this]() {
                syncConfigToMonitors();
                enforceExemptionsNow();
                enforceLevelsNow();
                recomputeStats();
            }));
    }

    syncConfigToMonitors();
    recomputeStats();
    if (m_tabManager && !m_sweepTimer.isActive())
        m_sweepTimer.start();
}

void TabLifecycleManager::connectTabWebView(int tabId, RavelWebViewItem* view)
{
    if (auto it = m_webViewPidConns.find(tabId); it != m_webViewPidConns.end()) {
        for (auto const& conn : it.value())
            QObject::disconnect(conn);
        m_webViewPidConns.erase(it);
    }
    if (!view)
        return;

    QPointer<RavelWebViewItem> safeView(view);
    auto resync = [this, tabId, safeView]() {
        if (safeView)
            syncTabProcesses(tabId, safeView.data());
    };
    QVector<QMetaObject::Connection> conns;
    conns.append(connect(view, &RavelWebViewItem::webContentPidChanged, this, resync));
    // RAV-48: re-collect the whole process set on every process swap or new iframe process.
    conns.append(connect(view, &RavelWebViewItem::processSetChanged, this, resync));
    // A reload or navigation asked of a sleeping (background) tab wakes it first, so the request
    // doesn't sit queued in a frozen renderer.
    conns.append(connect(view, &RavelWebViewItem::aboutToNavigate, this, [this, tabId]() {
        wakeBeforeNavigation(tabId);
    }));
    m_webViewPidConns.insert(tabId, conns);
    syncTabProcesses(tabId, view);
}

bool TabLifecycleManager::freshProcessSet(int tabId, RavelWebViewItem* view, QSet<pid_t>& pids, pid_t& mainPid) const
{
    pids.clear();
    mainPid = 0;
    if (m_processSetProviderForTesting && m_processSetProviderForTesting(tabId, pids, mainPid))
        return true;
    if (!view)
        return false;
    // Collected from upstream now, never the cached set (see RavelWebViewItem::collectHostingPids).
    for (qint64 pid : view->collectHostingPids()) {
        if (pid > 1)
            pids.insert(static_cast<pid_t>(pid));
    }
    if (view->webContentPid() > 1) {
        mainPid = static_cast<pid_t>(view->webContentPid());
        pids.insert(mainPid);
    }
    return true;
}

void TabLifecycleManager::syncTabProcesses(int tabId, RavelWebViewItem* view)
{
    if (m_syncingTabs.contains(tabId))
        return;
    QSet<pid_t> pids;
    pid_t mainPid = 0;
    if (!freshProcessSet(tabId, view, pids, mainPid))
        return;
    m_syncingTabs.insert(tabId);

    if (pids.isEmpty()) {
        m_freezer.dissociateTab(tabId);
    } else {
        m_freezer.setTabPids(tabId, pids, mainPid);
        if (m_tabManager) {
            if (auto const* tab = m_tabManager->tabById(tabId); tab && tab->lifecycleState == LifecycleState::Frozen) {
                // If the process set changed (cross-site navigation or crash restart) and the tab's
                // main process isn't frozen any more, mark the tab awake again.
                if (!m_freezer.isTabFrozen(tabId))
                    m_tabManager->setTabLifecycleState(tabId, tab->isActive ? LifecycleState::Active : LifecycleState::Awake);
            }
        }
    }
    m_syncingTabs.remove(tabId);
    recomputeStats();
}

void TabLifecycleManager::syncTabProcessesIfViewed(int tabId)
{
    if (!m_tabManager)
        return;
    auto const* tab = m_tabManager->tabById(tabId);
    if (tab && (tab->webView || m_processSetProviderForTesting))
        syncTabProcesses(tabId, tab->webView);
}

void TabLifecycleManager::setProcessSetProviderForTesting(ProcessSetProvider provider)
{
    m_processSetProviderForTesting = std::move(provider);
}

void TabLifecycleManager::setNonTabViewsForTesting(std::function<QHash<int, QSet<pid_t>>()> views)
{
    m_nonTabViewsForTesting = std::move(views);
    refreshNonTabViews();
}

void TabLifecycleManager::trackNonTabView(RavelWebViewItem* view)
{
    if (!view || view->tabId() >= 0)
        return;
    for (auto const& nt : std::as_const(m_nonTabViews)) {
        if (nt.view == view)
            return;
    }
    int const id = m_nextNonTabViewId++;
    NonTabView nt;
    nt.view = view;
    auto refresh = [this]() {
        refreshNonTabViews();
    };
    nt.conns.append(connect(view, &RavelWebViewItem::webContentPidChanged, this, refresh));
    nt.conns.append(connect(view, &RavelWebViewItem::processSetChanged, this, refresh));
    nt.conns.append(connect(view, &RavelWebViewItem::tabIdChanged, this, refresh));
    nt.conns.append(connect(view, &QObject::destroyed, this, [this]() {
        // The view is half destroyed here: look again once it is gone.
        QTimer::singleShot(0, this, [this]() {
            refreshNonTabViews();
        });
    }));
    m_nonTabViews.insert(id, nt);
    refreshNonTabViews();
}

void TabLifecycleManager::refreshNonTabViews()
{
    struct ViewPids {
        QSet<pid_t> pids;
        pid_t mainPid { 0 };
    };
    QHash<int, ViewPids> current;
    if (m_nonTabViewsForTesting) {
        auto const views = m_nonTabViewsForTesting();
        for (auto it = views.constBegin(); it != views.constEnd(); ++it) {
            if (it.key() >= CgroupFreezer::kFirstNonTabViewId && !it.value().isEmpty())
                current.insert(it.key(), ViewPids { it.value(), 0 });
        }
    }
    for (auto it = m_nonTabViews.begin(); it != m_nonTabViews.end();) {
        RavelWebViewItem* view = it->view.data();
        if (!view) {
            for (auto const& conn : it->conns)
                QObject::disconnect(conn);
            it = m_nonTabViews.erase(it);
            continue;
        }
        if (view->tabId() < 0 && view->hasLivePageView()) {
            ViewPids vp;
            if (freshProcessSet(it.key(), view, vp.pids, vp.mainPid) && !vp.pids.isEmpty())
                current.insert(it.key(), vp);
        }
        ++it;
    }

    QSet<int> ids;
    for (auto it = current.constBegin(); it != current.constEnd(); ++it)
        ids.insert(it.key());
    QSet<int> const gone = m_nonTabViewIdsInFreezer - ids;
    bool const changed = ids != m_nonTabViewIdsInFreezer;
    m_nonTabViewIdsInFreezer = ids;
    // Visible first (thaws synchronously what they newly use), then their process sets.
    if (changed)
        m_freezer.setVisibleTabs(visibleTabIds());
    for (auto it = current.constBegin(); it != current.constEnd(); ++it)
        m_freezer.setTabPids(it.key(), it->pids, it->mainPid);
    for (int id : gone)
        m_freezer.dissociateTab(id);
}

void TabLifecycleManager::refreshVisibleProcessSets()
{
    if (m_refreshingVisible)
        return;
    m_refreshingVisible = true;
    if (m_tabManager) {
        for (int tabId : visibleTabIds()) {
            if (tabId >= CgroupFreezer::kFirstNonTabViewId)
                continue;
            auto const* tab = m_tabManager->tabById(tabId);
            QSet<pid_t> pids;
            pid_t mainPid = 0;
            // Only the freezer's picture changes here (this runs inside the freezer's pre-freeze
            // hook); the tab's lifecycle state follows through the usual signals.
            if (tab && freshProcessSet(tabId, tab->webView, pids, mainPid) && !pids.isEmpty())
                m_freezer.setTabPids(tabId, pids, mainPid);
        }
    }
    refreshNonTabViews();
    m_refreshingVisible = false;
}

void TabLifecycleManager::resyncTabsHostedBy(pid_t renderer)
{
    if (!m_tabManager || renderer <= 1)
        return;
    for (int tabId : m_freezer.tabsForPid(renderer)) {
        if (tabId >= CgroupFreezer::kFirstNonTabViewId)
            continue;
        if (auto const* tab = m_tabManager->tabById(tabId); tab && tab->webView)
            syncTabProcesses(tabId, tab->webView);
    }
}

void TabLifecycleManager::runVisibleGuardPollNow()
{
    refreshVisibleProcessSets();
    updateVisibleGuardTimer();
}

void TabLifecycleManager::updateVisibleGuardTimer()
{
    bool const want = m_tabManager && m_freezer.hasFrozenScopes();
    if (want && !m_visibleGuardTimer.isActive())
        m_visibleGuardTimer.start();
    else if (!want && m_visibleGuardTimer.isActive())
        m_visibleGuardTimer.stop();
}

void TabLifecycleManager::wakeBeforeNavigation(int tabId)
{
    if (!m_tabManager)
        return;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab)
        return;
    bool const asleep = tab->lifecycleState == LifecycleState::Frozen || tab->lifecycleState == LifecycleState::Dozing
        || m_freezer.tabScopeMode(tabId) != CgroupFreezer::ScopeMode::None || m_freezer.isTabFrozen(tabId);
    if (!asleep)
        return;
    thawTabSync(tabId);
    recomputeStats();
}

QSet<int> TabLifecycleManager::visibleTabIds() const
{
    QSet<int> out = m_nonTabViewIdsInFreezer;
    if (!m_tabManager)
        return out;
    if (m_tabManager->activeTabId() >= 0)
        out.insert(m_tabManager->activeTabId());
    for (auto const& tab : m_tabManager->tabs()) {
        if (tab.isActive || m_tabManager->isTabInActiveSplit(tab.id) || tab.isInPip || tab.miniRavelInSight)
            out.insert(tab.id);
    }
    if (m_mediaController && m_mediaController->pipActive() && m_mediaController->pipTabId() >= 0)
        out.insert(m_mediaController->pipTabId());
    return out;
}

void TabLifecycleManager::setDiscardSignalsForTesting(
    std::function<quint32(int, DiscardReason)> blockers,
    std::function<bool(int)> endsAProcess)
{
    m_discardBlockersForTesting = std::move(blockers);
    m_endsAProcessForTesting = std::move(endsAProcess);
}

quint32 TabLifecycleManager::discardBlockersForTab(int tabId, DiscardReason reason) const
{
    // MayShowNotifications is handled by the sleep level instead (such sites doze unless the
    // user, a rule or a folder says otherwise), so it never blocks an unload by itself.
    return DiscardBlocker::relevant(rawDiscardBlockers(tabId, reason)) & ~DiscardBlocker::MayShowNotifications;
}

quint32 TabLifecycleManager::automaticDiscardBlockers(int tabId, DiscardReason reason) const
{
    quint32 blockers = discardBlockersForTab(tabId, reason);
    // Erik's rule (Dec 16, RAV-70): tabs showing a form-submit result may unload for both
    // memory pressure and inactivity. They come back by plain address (GET, keepDiscardState
    // keeps no history for them), so the form is never sent again. Typed-but-unsent form text
    // (UserEdits) and chosen files (FileSelected) stay protected.
    if (reason == DiscardReason::MemoryPressure || reason == DiscardReason::Inactivity)
        blockers &= ~quint32(DiscardBlocker::PostResult);
    return blockers;
}

QString TabLifecycleManager::unloadedReason(int tabId) const
{
    auto const* tab = m_tabManager ? m_tabManager->tabById(tabId) : nullptr;
    if (!tab || tab->isLoaded)
        return {};
    return m_unloadedReason.value(tabId);
}

bool TabLifecycleManager::discardingEndsAProcessForTab(int tabId) const
{
    if (m_endsAProcessForTesting)
        return m_endsAProcessForTesting(tabId);
    if (!m_tabManager)
        return false;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->webView || !tab->webView->hasLivePageView())
        return true;
    return tab->webView->discardingEndsAProcess();
}

void TabLifecycleManager::syncConfigToMonitors()
{
    auto* cfg = effectiveConfig();
    if (!cfg)
        return;

    bool const enabled = cfg->lifecycleEnabled();
    // The kill switch means "leave my processes alone": with it off, renderers stay in the shell's
    // own cgroup (and under any limits set on it). Ones already placed stay put, thawed, at the
    // default CPU weight.
    m_freezer.setEarlyPlacementEnabled(enabled);
    if (!enabled) {
        m_freezer.clearAllFreezeEligibility();
        m_freezer.thawAll();
        if (m_tabManager) {
            for (auto const& tab : m_tabManager->tabs()) {
                if ((tab.lifecycleState == LifecycleState::Frozen || tab.lifecycleState == LifecycleState::Dozing) && tab.isLoaded) {
                    m_freezer.setTabScopeMode(tab.id, CgroupFreezer::ScopeMode::None);
                    m_tabManager->setTabLifecycleState(
                        tab.id,
                        tab.isActive ? LifecycleState::Active : LifecycleState::Awake);
                }
            }
        }
    }

    bool const wantPsi = enabled && cfg->lifecyclePsiDiscard();
    m_psiMonitor.configure(wantPsi, cfg->lifecyclePsiLevel(), cfg->lifecyclePsiStallMs());
}

void TabLifecycleManager::thawTabSync(int tabId)
{
    if (tabId < 0)
        return;
    // Asleep by the freezer's own record: on activation TabManager marks the tab Active before
    // this runs, so the lifecycle state alone would miss the wake.
    bool const wasAsleep = m_freezer.isTabFrozen(tabId)
        || m_freezer.tabScopeMode(tabId) != CgroupFreezer::ScopeMode::None;
    // Thaw every process the tab is known to host, then re-collect the set fresh from upstream (it
    // may have changed while frozen, without any event) and thaw again, so the first frame never
    // waits on a frozen iframe process.
    m_freezer.thawTab(tabId);
    syncTabProcessesIfViewed(tabId);
    m_freezer.thawTab(tabId);
    updateVisibleGuardTimer();
    if (m_tabManager) {
        auto const* tab = m_tabManager->tabById(tabId);
        bool const markedAsleep = tab && (tab->lifecycleState == LifecycleState::Frozen || tab->lifecycleState == LifecycleState::Dozing);
        if (wasAsleep || markedAsleep)
            m_sleepRuntime[tabId] = SleepRuntime { .lastWokeMs = currentTimeMs() };
        if (markedAsleep) {
            m_tabManager->setTabLifecycleState(
                tabId,
                tab->isActive ? LifecycleState::Active : LifecycleState::Awake);
        }
    }
}

bool TabLifecycleManager::isTabExemptEntry(TabEntry const& tab) const
{
    if (!m_tabManager)
        return true;

    if (!tab.isLoaded)
        return true;
    if (tab.isActive || m_tabManager->activeTabId() == tab.id)
        return true;
    if (m_tabManager->isTabInActiveSplit(tab.id) || tab.miniRavelInSight)
        return true;
    if (m_mediaController && m_mediaController->pipActive() && m_mediaController->pipTabId() == tab.id)
        return true;
    if (!tab.internalPage.isEmpty())
        return true;
    if (tab.agentActive || tab.agentBusy)
        return true;
    // RAV-30: Play or PiP (mini player, PiP window, MPRIS, media keys) woke this tab to play: it
    // stays awake while it wakes and plays. Once paused again, normal rules apply.
    if (m_mediaController && m_mediaController->keepsTabAwake(tab.id))
        return true;

    auto* cfg = effectiveConfig();
    bool const exemptAudio = cfg ? cfg->lifecycleExemptAudio() : true;

    // RAV-48: pinned, Essentials and folder tabs are no longer exempt; they follow their sleep
    // level (Essentials freeze, pinned/folder tabs unload after 2 h by default).

    if (exemptAudio) {
        if (tab.isAudible)
            return true;
        if (m_mediaController && m_mediaController->isTabPlaying(tab.id))
            return true;
    }

    // "Kept awake" reasons upstream knows about: camera, microphone, location, a
    // Picture-in-Picture window it owns, and (with exempt_audio) sound playing right now.
    if (keptAwakeBlockers(tab) != DiscardBlocker::None)
        return true;

    return false;
}

bool TabLifecycleManager::isTabExempt(int tabId, bool forFreeze) const
{
    Q_UNUSED(forFreeze);
    if (!m_tabManager)
        return true;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab)
        return true;
    return isTabExemptEntry(*tab);
}

void TabLifecycleManager::enforceExemptionsNow()
{
    if (!m_tabManager)
        return;

    // Visible guard first: a process hosting part of a visible tab is never left frozen.
    m_freezer.setVisibleTabs(visibleTabIds());

    QVector<int> toThaw;
    for (auto const& tab : m_tabManager->tabs()) {
        if (!isTabExemptEntry(tab))
            continue;
        if (m_freezer.isTabFreezeEligible(tab.id))
            m_freezer.setTabFreezeEligible(tab.id, false);
        if (tab.lifecycleState == LifecycleState::Frozen
            || tab.lifecycleState == LifecycleState::Dozing
            || m_freezer.tabScopeMode(tab.id) != CgroupFreezer::ScopeMode::None
            || m_freezer.isPidFreezeRequested(m_freezer.pidForTab(tab.id))
            || m_freezer.isTabFrozen(tab.id))
            toThaw.append(tab.id);
    }
    for (int tid : toThaw)
        thawTabSync(tid);
}

void TabLifecycleManager::handleTabFrozenChanged(int tabId, bool frozen)
{
    if (!m_tabManager || tabId < 0)
        return;
    Q_UNUSED(frozen);

    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->isLoaded)
        return;
    // Re-check the synchronous in-memory freeze state (NOT the signal argument, and NOT
    // cgroup.events, which flips asynchronously for multi-threaded WebContent) so a nested thaw
    // triggered by signals on a shared process never leaves a sibling marked Frozen.
    if (m_freezer.isTabFrozen(tabId)) {
        if (tab->lifecycleState != LifecycleState::Frozen && !isTabExemptEntry(*tab)) {
            markFrozen(tabId);
            m_tabManager->setTabLifecycleState(tabId, LifecycleState::Frozen);
            if (!m_freezer.isTabFrozen(tabId)) {
                auto const* refreshed = m_tabManager->tabById(tabId);
                if (refreshed && refreshed->isLoaded && refreshed->lifecycleState == LifecycleState::Frozen)
                    m_tabManager->setTabLifecycleState(tabId, refreshed->isActive ? LifecycleState::Active : LifecycleState::Awake);
            }
        }
    } else if (tab->lifecycleState == LifecycleState::Frozen) {
        m_tabManager->setTabLifecycleState(tabId, tab->isActive ? LifecycleState::Active : LifecycleState::Awake);
    }
    updateVisibleGuardTimer();
    recomputeStats();
}

bool TabLifecycleManager::tabShowsFormResult(int tabId) const
{
    if (!m_tabManager)
        return false;
    auto* view = m_tabManager->webViewForTab(tabId);
    return view && view->showsPostResult();
}

bool TabLifecycleManager::canFreezeTab(int tabId) const
{
    if (!m_tabManager || !m_freezer.isAvailable() || tabId < 0)
        return false;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->isLoaded || !tab->internalPage.isEmpty())
        return false;
    if (tab->lifecycleState == LifecycleState::Frozen)
        return false;
    return !isTabExemptEntry(*tab);
}

bool TabLifecycleManager::freezeTabNow(int tabId)
{
    if (!canFreezeTab(tabId))
        return false;

    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab)
        return false;

    // Re-collect the whole process set right before freezing.
    syncTabProcessesIfViewed(tabId);

    if (m_freezer.pidsForTab(tabId).isEmpty())
        return false;

    m_freezer.setVisibleTabs(visibleTabIds());
    m_freezer.setTabFreezeEligible(tabId, true);
    return true;
}

bool TabLifecycleManager::thawTabNow(int tabId)
{
    if (!m_tabManager || tabId < 0)
        return false;
    thawTabSync(tabId);
    recomputeStats();
    return true;
}

void TabLifecycleManager::discardTabNow(int tabId)
{
    // A user's own "Unload tab" always works: upstream blockers are not consulted.
    discardTabAsync(tabId, DiscardReason::UserRequest);
}

void TabLifecycleManager::runLifecycleSweepNow(qint64 nowMs)
{
    if (!m_tabManager)
        return;
    auto* cfg = effectiveConfig();
    if (!cfg || !cfg->lifecycleEnabled())
        return;

    qint64 const now = (nowMs >= 0) ? nowMs : currentTimeMs();
    qint64 const freezeMs = freezeThresholdMs(cfg->lifecycleFreezeAfter());

    QVector<int> tabsToFreeze;
    QVector<int> tabsToDoze;
    QVector<int> tabsToWake;
    QVector<int> tabsToDiscard;

    for (auto const& tab : m_tabManager->tabs()) {
        if (!tab.isLoaded || !tab.internalPage.isEmpty())
            continue;
        // Kept-awake reasons (visible, PiP, sound, camera, assistant, ...) never sleep;
        // enforceExemptionsNow() wakes such tabs as soon as the reason starts.
        if (isTabExemptEntry(tab))
            continue;
        qint64 const idleAnchor = tab.lastIdleSinceMs > 0 ? tab.lastIdleSinceMs : tab.lastActivatedMs;
        qint64 const hiddenMs = std::max<qint64>(0, now - idleAnchor);
        ResolvedSleep const sleep = resolvedSleepForTab(tab.id);
        bool const graceOver = freezeMs > 0 && hiddenMs >= freezeMs;

        switch (sleep.level) {
        case SleepLevel::AlwaysAwake:
            if (tab.lifecycleState == LifecycleState::Frozen || tab.lifecycleState == LifecycleState::Dozing)
                tabsToWake.append(tab.id);
            break;

        case SleepLevel::Doze:
            if (tab.lifecycleState != LifecycleState::Dozing && graceOver && m_freezer.isAvailable()
                && (tab.lifecycleState == LifecycleState::Awake || tab.lifecycleState == LifecycleState::Frozen))
                tabsToDoze.append(tab.id);
            break;

        case SleepLevel::Unload:
            // Measured from when the tab was hidden, not from when it froze. Upstream blockers
            // (typed text, a permission prompt, sound in the last minute, ...) keep it loaded and
            // frozen; the next sweep asks again.
            // A declined unload (smart resume couldn't keep the tab's state) waits out its
            // back-off frozen, instead of being thawed and asked again every sweep.
            // "Loading" alone doesn't keep it: a page still loading after its whole Unload-after
            // time hidden is stuck (a frozen one can never finish), so discardTabAsync stops the
            // load and unloads it (the cloud soak's 1.9 GB Stack Overflow tab stayed frozen for
            // the whole hour, frozen half-loaded).
            if (hiddenMs >= sleep.unloadAfterMs && now >= m_discardRetryAfterMs.value(tab.id, 0)) {
                quint32 const blockers = automaticDiscardBlockers(tab.id, DiscardReason::Inactivity);
                if ((blockers & ~quint32(DiscardBlocker::Loading)) == DiscardBlocker::None) {
                    m_lastDiscardBlockers.remove(tab.id);
                    tabsToDiscard.append(tab.id);
                    break;
                }
                noteKeptLoaded(tab.id, blockers);
            }
            [[fallthrough]];
        case SleepLevel::Freeze:
            if (tab.lifecycleState != LifecycleState::Frozen && graceOver && m_freezer.isAvailable()
                && (tab.lifecycleState == LifecycleState::Awake || tab.lifecycleState == LifecycleState::Dozing))
                tabsToFreeze.append(tab.id);
            break;
        }
    }

    for (int tid : tabsToWake)
        thawTabSync(tid);

    if (!tabsToFreeze.isEmpty() || !tabsToDoze.isEmpty())
        m_freezer.setVisibleTabs(visibleTabIds());
    for (int tid : tabsToFreeze) {
        syncTabProcessesIfViewed(tid);
        m_freezer.setTabFreezeEligible(tid, true);
    }
    for (int tid : tabsToDoze)
        startDozing(tid, now);

    for (int tid : tabsToDiscard)
        discardTabAsync(tid, DiscardReason::Inactivity);

    // Fast squeeze queue (RAV-70): still at most one memory.reclaim in flight at a time, but as
    // soon as a reclaim completes, scheduleNextReclaim() chains the next eligible frozen or dozing tab
    // immediately instead of waiting for the next 15 s sweep.
    pumpNextReclaim(now);

    // Memory budget & swap guard check: when Ravel grows over its soft budget or swap gets tight,
    // unload the largest eligible frozen tab early and arm the burst timer while still over.
    if (tabsToDiscard.isEmpty() && m_discardInFlightTabs.isEmpty())
        runMemoryPressureCheckNow(now);
    else if (!m_pressureBurstTimer.isActive())
        armPressureBurstTimer();

    updateVisibleGuardTimer();
    recomputeStats();
}

void TabLifecycleManager::scheduleNextReclaim()
{
    if (m_reclaimPumpPending || m_shuttingDown || !m_tabManager)
        return;
    m_reclaimPumpPending = true;
    QTimer::singleShot(0, this, [this]() {
        m_reclaimPumpPending = false;
        pumpNextReclaim(-1);
    });
}

bool TabLifecycleManager::pumpNextReclaim(qint64 nowMs)
{
    if (m_shuttingDown || !m_tabManager)
        return false;
    auto* cfg = effectiveConfig();
    if (!cfg || !cfg->lifecycleEnabled())
        return false;
    if (m_freezer.reclaimsInFlight() > 0)
        return false;

    qint64 const now = (nowMs >= 0) ? nowMs : currentTimeMs();
    QVector<int> freshFrozenTabs;
    QVector<int> recompressFrozenTabs;
    QVector<int> dozingTabs;
    for (auto const& tab : m_tabManager->tabs()) {
        if (!tab.isLoaded || !tab.internalPage.isEmpty() || isTabExemptEntry(tab))
            continue;
        if (tab.lifecycleState == LifecycleState::Frozen) {
            if (m_sleepRuntime.value(tab.id).compressed)
                recompressFrozenTabs.append(tab.id);
            else
                freshFrozenTabs.append(tab.id);
        } else if (tab.lifecycleState == LifecycleState::Dozing) {
            dozingTabs.append(tab.id);
        }
    }

    for (int tid : freshFrozenTabs) {
        if (compressFrozen(tid, now))
            return true;
    }
    for (int tid : recompressFrozenTabs) {
        if (compressFrozen(tid, now))
            return true;
    }
    for (int tid : dozingTabs) {
        if (runDozeSqueeze(tid, now))
            return true;
    }
    return false;
}

quint64 TabLifecycleManager::effectiveMemoryBudgetBytes(quint64 memTotalBytes) const
{
    auto* cfg = effectiveConfig();
    QString const setting = cfg ? cfg->lifecycleMemoryBudget() : QStringLiteral("auto");
    if (setting == QStringLiteral("off"))
        return 0;
    if (auto const explicitMib = RavelConfig::parseMemoryBudgetMib(setting))
        return (*explicitMib) * 1024ULL * 1024ULL;
    quint64 const total = memTotalBytes > 0 ? memTotalBytes : RavelConfig::readSystemMemTotalBytes();
    return RavelConfig::autoMemoryBudgetBytes(total);
}

CgroupFreezer::CgroupMemoryFootprint TabLifecycleManager::readBrowserMemoryFootprint() const
{
    if (m_browserFootprintForTesting)
        return m_browserFootprintForTesting();
    return m_freezer.readBrowserMemoryFootprint();
}

int TabLifecycleManager::selectPsiDiscardCandidate(bool allowFreezeLastResort) const
{
    DiscardCandidateOptions opts;
    opts.allowFreezeLastResort = allowFreezeLastResort;
    opts.frozenOnly = false;
    opts.minHiddenMs = kMinPressureHiddenMs;
    return selectPressureDiscardCandidate(opts);
}

int TabLifecycleManager::selectPressureDiscardCandidate(DiscardCandidateOptions const& opts) const
{
    if (!m_tabManager)
        return -1;

    qint64 const now = currentTimeMs();
    // Largest first (a 1.5 GB ad-heavy frozen tab frees more than ten small ones), preferring tabs
    // whose discard lets a process exit, then longest hidden.
    struct Best {
        int id { -1 };
        quint64 bytes { 0 };
        qint64 stamp { std::numeric_limits<qint64>::max() };
        void offer(int tabId, quint64 tabBytes, qint64 anchor)
        {
            if (id < 0 || tabBytes > bytes || (tabBytes == bytes && anchor < stamp)) {
                id = tabId;
                bytes = tabBytes;
                stamp = anchor;
            }
        }
    };
    Best unloadFrozenEnding;
    Best unloadFrozenAny;
    Best unloadAwakeEnding;
    Best unloadAwakeAny;
    Best unloadFormResult;
    // Tier 2 when preferTodayFirst is set: Pinned, Folder, Rule, or per-tab Unload-level tabs
    // go only after ordinary Today/Global tabs are gone (RAV-70 review).
    Best retainedFrozenEnding;
    Best retainedFrozenAny;
    Best retainedAwakeEnding;
    Best retainedAwakeAny;
    Best retainedFormResult;
    Best freezeEnding;
    Best freezeAny;
    Best freezeFormResult;

    bool const requireFrozen = opts.frozenOnly && m_freezer.isAvailable();

    for (auto const& tab : m_tabManager->tabs()) {
        if (!tab.isLoaded || m_discardInFlightTabs.contains(tab.id) || now < m_discardRetryAfterMs.value(tab.id, 0))
            continue;
        if (isTabExemptEntry(tab))
            continue;
        qint64 const idleAnchor = tab.lastIdleSinceMs > 0 ? tab.lastIdleSinceMs : tab.lastActivatedMs;
        qint64 const hiddenMs = std::max<qint64>(0, now - idleAnchor);
        if (hiddenMs < opts.minHiddenMs)
            continue;
        if (requireFrozen) {
            if (tab.lifecycleState != LifecycleState::Frozen)
                continue;
        } else if (tab.lifecycleState != LifecycleState::Frozen && tab.lifecycleState != LifecycleState::Awake) {
            continue; // Dozing tabs are never unloaded for pressure
        }
        ResolvedSleep const sleep = resolvedSleepForTab(tab.id);
        bool const isUnload = sleep.level == SleepLevel::Unload;
        bool const isFreeze = sleep.level == SleepLevel::Freeze;
        if (!isUnload && !(isFreeze && opts.allowFreezeLastResort))
            continue; // Always awake and Doze: never; Freeze: only when RAM is critically low (< 5%)

        quint32 blockers = discardBlockersForTab(tab.id, DiscardReason::MemoryPressure);
        // Keep the Loading exemption for awake tabs below 10 minutes so background loads aren't
        // killed prematurely. A tab that is already frozen cannot make progress loading, so under
        // budget/swap/memory pressure waive Loading for frozen tabs too (routed through stopLoading).
        if (hiddenMs >= kStuckLoadingPressureMinHiddenMs || tab.lifecycleState == LifecycleState::Frozen)
            blockers &= ~quint32(DiscardBlocker::Loading);
        bool const formResultOnly = blockers == DiscardBlocker::PostResult;
        if (blockers != DiscardBlocker::None && !formResultOnly)
            continue;
        bool const endsAProcess = discardingEndsAProcessForTab(tab.id);
        quint64 const bytes = tabMemoryBytes(tab.id);
        bool const retainedTier = opts.preferTodayFirst
            && isUnload
            && sleep.source != SleepSource::Today
            && sleep.source != SleepSource::Global;
        if (formResultOnly) {
            if (!isUnload)
                freezeFormResult.offer(tab.id, bytes, idleAnchor);
            else if (retainedTier)
                retainedFormResult.offer(tab.id, bytes, idleAnchor);
            else
                unloadFormResult.offer(tab.id, bytes, idleAnchor);
        } else if (isUnload) {
            if (tab.lifecycleState == LifecycleState::Frozen) {
                (retainedTier ? retainedFrozenAny : unloadFrozenAny).offer(tab.id, bytes, idleAnchor);
                if (endsAProcess)
                    (retainedTier ? retainedFrozenEnding : unloadFrozenEnding).offer(tab.id, bytes, idleAnchor);
            } else {
                (retainedTier ? retainedAwakeAny : unloadAwakeAny).offer(tab.id, bytes, idleAnchor);
                if (endsAProcess)
                    (retainedTier ? retainedAwakeEnding : unloadAwakeEnding).offer(tab.id, bytes, idleAnchor);
            }
        } else {
            freezeAny.offer(tab.id, bytes, idleAnchor);
            if (endsAProcess)
                freezeEnding.offer(tab.id, bytes, idleAnchor);
        }
    }

    // Freeze tabs come only after every "Unload after" tab is gone; in each tier, form results
    // come after ordinary tabs. When preferTodayFirst is set, Today/Global tabs go before
    // Pinned, Folder, Rule, and per-tab Unload-level tabs.
    for (Best const* best : {
             &unloadFrozenEnding, &unloadFrozenAny, &unloadAwakeEnding, &unloadAwakeAny, &unloadFormResult,
             &retainedFrozenEnding, &retainedFrozenAny, &retainedAwakeEnding, &retainedAwakeAny, &retainedFormResult,
             &freezeEnding, &freezeAny, &freezeFormResult }) {
        if (best->id >= 0)
            return best->id;
    }
    return -1;
}

void TabLifecycleManager::armPressureBurstTimer(int delayMs)
{
    if (m_shuttingDown || !m_tabManager)
        return;
    int const waitMs = delayMs > 0 ? delayMs : static_cast<int>(kPressureDiscardCooldownMs);
    m_pressureBurstTimer.start(waitMs);
}

void TabLifecycleManager::resetBudgetProgressState()
{
    m_budgetLastFootprintBytes = 0;
    m_budgetLastLoadedTabs = 0;
    m_budgetNoProgressCount = 0;
    m_budgetBackoffUntilMs = 0;
    m_budgetLoggedNoProgress = false;
    m_budgetLoggedShellOver = false;
}

bool TabLifecycleManager::runMemoryPressureCheckNow(qint64 nowMs)
{
    qint64 const now = (nowMs >= 0) ? nowMs : currentTimeMs();
    return evaluateAndUnloadUnderPressure(now);
}

bool TabLifecycleManager::evaluateAndUnloadUnderPressure(qint64 now, QString const& psiLevel, double psiAvg10)
{
    auto* cfg = effectiveConfig();
    if (m_shuttingDown || !m_tabManager || !cfg || !cfg->lifecycleEnabled())
        return false;

    bool const psiEnabled = cfg->lifecyclePsiDiscard();
    bool const budgetConfiguredOff = cfg->lifecycleMemoryBudget() == QStringLiteral("off");
    if (budgetConfiguredOff && !psiEnabled)
        return false;

    if (m_lastPsiAttemptMs > 0 && (now - m_lastPsiAttemptMs) < kPressureDiscardCooldownMs) {
        int const remainingMs = static_cast<int>(kPressureDiscardCooldownMs - (now - m_lastPsiAttemptMs)) + 1;
        if (!m_pressureBurstTimer.isActive() && !m_shuttingDown)
            armPressureBurstTimer(remainingMs);
        return false;
    }

    PressureSample const sample = m_psiMonitor.sample();
    CgroupFreezer::CgroupMemoryFootprint const footprint = readBrowserMemoryFootprint();
    quint64 const budgetBytes = effectiveMemoryBudgetBytes(sample.memTotalBytes);
    bool const overBudget = budgetBytes > 0 && footprint.valid && footprint.totalBytes() > budgetBytes;

    bool const swapTight = psiEnabled && sample.swapTotalBytes > 0
        && sample.swapFreeFraction() < kSwapLowFreeFraction
        && footprint.valid && footprint.swapBytes > kSwapTriggerMinRavelBytes;
    double const available = sample.availableFraction();
    bool const ramShort = psiEnabled
        && (sample.fullAvg10 > kPsiFullAvg10Threshold
            || (sample.memTotalBytes > 0 && available < kPsiLowAvailableFraction));
    bool const critical = psiEnabled && sample.memTotalBytes > 0 && available < kPsiCriticalAvailableFraction;

    if (!overBudget)
        resetBudgetProgressState();

    if (!overBudget && !swapTight && !ramShort && !critical)
        return false;

    // Avoid starting another budget/swap unload while one is still preparing (unless RAM is critical);
    // re-arm the burst timer so we re-check right after it finishes.
    if (!critical && !m_discardInFlightTabs.isEmpty()) {
        armPressureBurstTimer();
        return false;
    }

    bool const budgetOnly = overBudget && !swapTight && !ramShort && !critical;
    int loadedTabs = 0;
    int backgroundAwakeTabs = 0;
    if (budgetOnly) {
        int const activeId = m_tabManager->activeTabId();
        for (auto const& tab : m_tabManager->tabs()) {
            if (!tab.isLoaded || !tab.internalPage.isEmpty())
                continue;
            ++loadedTabs;
            if (tab.id != activeId && tab.lifecycleState == LifecycleState::Awake)
                ++backgroundAwakeTabs;
        }
        // If Ravel's shell and shared helpers alone exceed the budget while tabs hold little memory,
        // unloading sleeping tabs cannot get under the limit; don't unload everything.
        if (footprint.shellTotalBytes() >= budgetBytes && footprint.tabTotalBytes() < budgetBytes / 4) {
            if (!m_budgetLoggedShellOver) {
                m_budgetLoggedShellOver = true;
                std::cerr << "ravel-shell: Ravel's own memory is over the limit; sleeping tabs aren't the cause\n";
            }
            return false;
        }
        if (m_budgetBackoffUntilMs > 0) {
            if (now < m_budgetBackoffUntilMs)
                return false;
            m_budgetBackoffUntilMs = 0;
            m_budgetNoProgressCount = 0;
            m_budgetLastFootprintBytes = 0;
            m_budgetLoggedNoProgress = false;
        }
        if (m_budgetLastFootprintBytes > 0) {
            if (footprint.totalBytes() + kMinBudgetProgressBytes <= m_budgetLastFootprintBytes) {
                m_budgetNoProgressCount = 0;
                m_budgetLoggedNoProgress = false;
            } else if (backgroundAwakeTabs == 0 && loadedTabs <= m_budgetLastLoadedTabs) {
                if (++m_budgetNoProgressCount >= kMaxBudgetNoProgressUnloads) {
                    m_budgetBackoffUntilMs = now + kBudgetNoProgressBackoffMs;
                    m_budgetLastFootprintBytes = 0;
                    if (!m_budgetLoggedNoProgress) {
                        m_budgetLoggedNoProgress = true;
                        std::cerr << "ravel-shell: unloading sleeping tabs did not lower memory use; pausing memory limit checks for 5 minutes\n";
                    }
                    return false;
                }
            } else {
                // Recently opened or woken background tabs are still actively allocating; don't
                // mistake an active opening burst for unloading failing to free memory.
                m_budgetNoProgressCount = 0;
            }
        }
    }

    DiscardCandidateOptions opts;
    opts.allowFreezeLastResort = critical;
    // Soft budget and swap guard only unload frozen Unload-level tabs (unless RAM itself is short
    // or cgroup freezing isn't available), and prefer ordinary Today tabs before Pinned/Folder/Rule tabs.
    opts.frozenOnly = !ramShort && !critical;
    opts.preferTodayFirst = !ramShort && !critical;
    opts.minHiddenMs = kMinPressureHiddenMs;

    int const candidateId = selectPressureDiscardCandidate(opts);
    if (candidateId < 0)
        return false;

    m_lastPsiAttemptMs = now;
    if (budgetOnly) {
        m_budgetLastFootprintBytes = footprint.totalBytes();
        m_budgetLastLoadedTabs = std::max(0, loadedTabs - 1);
    }
    QStringList reasons;
    if (overBudget)
        reasons.append(QStringLiteral("over memory limit (%1 MB > %2 MB)")
                .arg(footprint.totalBytes() / (1024ULL * 1024ULL))
                .arg(budgetBytes / (1024ULL * 1024ULL)));
    if (swapTight)
        reasons.append(QStringLiteral("low swap (%1% free, Ravel holds %2 MB)")
                .arg(static_cast<int>(sample.swapFreeFraction() * 100.0))
                .arg(footprint.swapBytes / (1024ULL * 1024ULL)));
    if (ramShort || critical)
        reasons.append(QStringLiteral("low system memory (%1% free%2)")
                .arg(static_cast<int>(available * 100.0))
                .arg(critical ? QStringLiteral(", critical") : QString()));
    std::cerr << "ravel-shell: unloading sleeping tab " << candidateId << " ("
              << reasons.join(QStringLiteral("; ")).toStdString();
    if (!psiLevel.isEmpty() && psiAvg10 >= 0.0)
        std::cerr << "; memory stall " << psiAvg10 << "%";
    std::cerr << ")\n";

    discardTabAsync(candidateId, DiscardReason::MemoryPressure);
    armPressureBurstTimer();
    return true;
}

void TabLifecycleManager::handleMemoryPressure(QString const& level, double avg10)
{
    emit memoryPressureTriggered(level, avg10);
    auto* cfg = effectiveConfig();
    if (!m_tabManager || !cfg || !cfg->lifecycleEnabled() || !cfg->lifecyclePsiDiscard())
        return;
    evaluateAndUnloadUnderPressure(currentTimeMs(), level, avg10);
}

// ---------------------------------------------------------------------------------------------
// RAV-48 step 2: sleep levels
// ---------------------------------------------------------------------------------------------

SleepDefaults TabLifecycleManager::sleepDefaults() const
{
    if (m_sleepDefaultsForTesting)
        return *m_sleepDefaultsForTesting;
    SleepDefaults defaults;
    auto* cfg = effectiveConfig();
    if (!cfg)
        return defaults;
    defaults.notificationsDoze = cfg->lifecycleNotificationsDoze();

    // Legacy keys (design §3.2), only when config.toml sets them itself: exempt_pinned = true
    // means "keep pinned tabs and Essentials loaded" (Freeze); discard_after is the Today tabs'
    // unload time, and "never" keeps them frozen.
    if (cfg->lifecycleExemptPinnedExplicit() && cfg->lifecycleExemptPinned()) {
        defaults.pinned = SleepSetting::of(SleepLevel::Freeze);
        defaults.essentials = SleepSetting::of(SleepLevel::Freeze);
    }
    if (cfg->lifecycleDiscardAfterExplicit()) {
        QString const legacyDiscard = cfg->lifecycleDiscardAfter();
        qint64 const legacyDiscardMs = discardThresholdMs(legacyDiscard);
        if (legacyDiscardMs > 0)
            defaults.today = SleepSetting::of(SleepLevel::Unload, legacyDiscardMs);
        else if (legacyDiscard == QStringLiteral("never"))
            defaults.today = SleepSetting::of(SleepLevel::Freeze);
    }

    // [lifecycle.essentials|pinned|today] win over the legacy keys. `unload_after` alone changes
    // only the time; with a level other than "unload" it is ignored.
    auto applyKind = [&](QString const& kind, SleepSetting& setting) {
        QString const level = cfg->lifecycleKindSleep(kind);
        QString const unloadAfter = cfg->lifecycleKindUnloadAfter(kind);
        if (auto const parsed = SleepPolicy::levelFromString(level))
            setting.level = *parsed;
        if (qint64 const ms = SleepPolicy::parseDuration(unloadAfter); ms > 0)
            setting.unloadAfterMs = ms;
        if (setting.level != SleepLevel::Unload)
            setting.unloadAfterMs = 0; // 0 with Unload = the kind's built-in time
    };
    applyKind(QStringLiteral("essentials"), defaults.essentials);
    applyKind(QStringLiteral("pinned"), defaults.pinned);
    applyKind(QStringLiteral("today"), defaults.today);
    return defaults;
}

void TabLifecycleManager::setSleepDefaultsForTesting(std::optional<SleepDefaults> defaults)
{
    m_sleepDefaultsForTesting = std::move(defaults);
}

quint32 TabLifecycleManager::rawDiscardBlockers(int tabId, DiscardReason reason) const
{
    if (m_discardBlockersForTesting)
        return m_discardBlockersForTesting(tabId, reason);
    if (!m_tabManager)
        return DiscardBlocker::None;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->webView || !tab->webView->hasLivePageView())
        return DiscardBlocker::None;
    quint32 blockers = tab->webView->discardBlockers(reason);
    if (tab->webView->beforeUnloadPending() || tab->webView->externalAppPromptPending()
        || DownloadGuard::instance()->promptPending(tab->webView))
        blockers |= DiscardBlocker::AwaitingPermissionPrompt;
    return blockers;
}

quint32 TabLifecycleManager::keptAwakeBlockers(TabEntry const& tab) const
{
    if (!tab.isLoaded)
        return DiscardBlocker::None;
    quint32 mask = DiscardBlocker::AwaitingPermissionPrompt | DiscardBlocker::CapturingAudio | DiscardBlocker::CapturingVideo
        | DiscardBlocker::SharingDisplay | DiscardBlocker::UsingLocation | DiscardBlocker::OwnsAView;
    auto* cfg = effectiveConfig();
    if (!cfg || cfg->lifecycleExemptAudio())
        mask |= DiscardBlocker::PlayingAudio;
    // These are only reported for automatic reasons, so ask as the idle sweep would.
    return rawDiscardBlockers(tab.id, DiscardReason::MemoryPressure) & mask;
}

bool TabLifecycleManager::tabMayShowNotifications(int tabId) const
{
    // Upstream reports MayShowNotifications (the site's notification permission is Granted) only
    // when asked about an inactivity discard.
    return (rawDiscardBlockers(tabId, DiscardReason::Inactivity) & DiscardBlocker::MayShowNotifications) != 0;
}

ResolvedSleep TabLifecycleManager::resolvedSleepForTab(int tabId) const
{
    if (!m_tabManager)
        return {};
    SleepFacts facts = m_tabManager->sleepFactsForTab(tabId);
    facts.mayShowNotifications = tabMayShowNotifications(tabId);
    if (m_sleepRuleProvider && !facts.tab.isSet())
        facts.rule = m_sleepRuleProvider(tabId);
    return SleepPolicy::resolve(facts, sleepDefaults());
}

void TabLifecycleManager::setSleepRuleProvider(SleepRuleProvider provider)
{
    m_sleepRuleProvider = std::move(provider);
}

void TabLifecycleManager::setSleepRuleLabelProvider(SleepRuleLabelProvider provider)
{
    m_sleepRuleLabelProvider = std::move(provider);
}

void TabLifecycleManager::rulesChanged()
{
    enforceLevelsNow();
    recomputeStats();
}

QString TabLifecycleManager::tabSleepLevel(int tabId) const
{
    return SleepPolicy::levelToString(resolvedSleepForTab(tabId).level);
}

QString TabLifecycleManager::tabSleepSource(int tabId) const
{
    return SleepPolicy::sourceToString(resolvedSleepForTab(tabId).source);
}

qint64 TabLifecycleManager::tabUnloadAfterMs(int tabId) const
{
    return resolvedSleepForTab(tabId).unloadAfterMs;
}

quint64 TabLifecycleManager::tabMemoryBytes(int tabId) const
{
    if (m_tabMemoryForTesting)
        return m_tabMemoryForTesting(tabId);
    if (auto const cgroupBytes = m_freezer.readTabMemoryBytes(tabId))
        return *cgroupBytes;
    if (!m_freezer.usesRealProcesses())
        return 0;
    quint64 total = 0;
    for (pid_t pid : m_freezer.pidsForTab(tabId)) {
        QFile f(QStringLiteral("/proc/%1/status").arg(static_cast<qint64>(pid)));
        if (!f.open(QIODevice::ReadOnly))
            continue;
        for (QByteArray const& line : f.read(8192).split('\n')) {
            if (line.startsWith("RssAnon:") || line.startsWith("VmSwap:"))
                total += line.mid(line.indexOf(':') + 1).trimmed().split(' ').value(0).toULongLong() * 1024ULL;
        }
    }
    return total;
}

QList<qint64> TabLifecycleManager::tabProcessIds(int tabId) const
{
    QList<qint64> out;
    for (pid_t pid : m_freezer.pidsForTab(tabId))
        out.append(static_cast<qint64>(pid));
    std::sort(out.begin(), out.end());
    return out;
}

void TabLifecycleManager::markFrozen(int tabId)
{
    SleepRuntime& rt = m_sleepRuntime[tabId];
    rt.frozenSinceMs = currentTimeMs();
    rt.compressed = false;
    rt.lastCompressMs = 0;
    rt.compressCount = 0;
    rt.dozeSinceMs = 0;
}

void TabLifecycleManager::startDozing(int tabId, qint64 now)
{
    if (!m_tabManager)
        return;
    syncTabProcessesIfViewed(tabId);
    if (m_freezer.pidsForTab(tabId).isEmpty())
        return;
    // Scoped mode: the tab's processes move into its own scope, keep running, and get
    // cpu.weight 25. Leaving Frozen thaws synchronously first.
    m_freezer.setTabScopeMode(tabId, CgroupFreezer::ScopeMode::Scoped);
    SleepRuntime& rt = m_sleepRuntime[tabId];
    qint64 const lastWoke = rt.lastWokeMs;
    rt = SleepRuntime {};
    rt.lastWokeMs = lastWoke;
    rt.dozeSinceMs = now;
    rt.nextSqueezeMs = now + kDozeFirstSqueezeMs;
    m_tabManager->setTabLifecycleState(tabId, LifecycleState::Dozing);
}

bool TabLifecycleManager::runDozeSqueeze(int tabId, qint64 now, bool force)
{
    auto it = m_sleepRuntime.find(tabId);
    if (it == m_sleepRuntime.end() || it->dozeSinceMs <= 0)
        return false;
    SleepRuntime& rt = it.value();
    if (!force && now < rt.nextSqueezeMs)
        return false;

    QHash<QString, quint64> const stat = m_freezer.readMemoryStat(tabId);
    if (stat.isEmpty()) {
        rt.nextSqueezeMs = now + rt.squeezeIntervalMs; // scope not ready; try again later
        return false;
    }
    quint64 const refault = stat.value(QStringLiteral("workingset_refault_anon"));
    quint64 const anon = stat.value(QStringLiteral("anon"));

    // Tune to the site's working set: if more than 25% of what the last squeeze pushed out came
    // straight back, squeeze half as much, half as often (up to every 40 min). Under 5%, or in
    // between, keep going as before.
    if (rt.lastSqueezeBytes > 0 && refault >= rt.refaultAtSqueeze) {
        static quint64 const pageSize = static_cast<quint64>(std::max<long>(4096, ::sysconf(_SC_PAGESIZE)));
        double const cameBack = static_cast<double>((refault - rt.refaultAtSqueeze) * pageSize);
        double const ratio = cameBack / static_cast<double>(rt.lastSqueezeBytes);
        if (ratio > kDozeBackOffRefaultRatio) {
            rt.squeezeIntervalMs = std::min(rt.squeezeIntervalMs * 2, kDozeMaxSqueezeIntervalMs);
            rt.squeezeFraction = std::max(rt.squeezeFraction / 2.0, kDozeMinFraction);
        }
    }

    rt.nextSqueezeMs = now + rt.squeezeIntervalMs;
    rt.lastSqueezeBytes = 0;
    quint64 const bytes = static_cast<quint64>(static_cast<double>(anon) * rt.squeezeFraction);
    static constexpr quint64 kMinSqueezeBytes = 1024ULL * 1024ULL;
    if (bytes < kMinSqueezeBytes)
        return false;
    qint64 const dozeSince = rt.dozeSinceMs;
    return m_freezer.startReclaim(tabId, bytes, [this, tabId, dozeSince, bytes, refault](bool ok) {
        auto cur = m_sleepRuntime.find(tabId);
        // Count it only for the same doze (the tab may have woken, or dozed again, meanwhile).
        if (ok && cur != m_sleepRuntime.end() && cur->dozeSinceMs == dozeSince) {
            cur->lastSqueezeBytes = bytes;
            cur->refaultAtSqueeze = refault;
            ++cur->squeezeCount;
        }
        scheduleNextReclaim();
    });
}

bool TabLifecycleManager::compressFrozen(int tabId, qint64 now, bool force)
{
    auto it = m_sleepRuntime.find(tabId);
    if (it == m_sleepRuntime.end())
        return false;
    SleepRuntime& rt = it.value();
    // The tab's own scope is where its memory is charged (its processes live there from the
    // start), so that scope must be the frozen one.
    if (!m_freezer.isTabScopeFrozen(tabId))
        return false;
    bool const again = rt.compressed;
    if (!force) {
        if (again) {
            // Already compressed in this freeze: again every 10 min while it stays frozen, as
            // memory charged to the scope creeps back (soak bug 6).
            if (rt.lastCompressMs > 0 && now - rt.lastCompressMs < kRecompressIntervalMs)
                return false;
        } else {
            if (rt.frozenSinceMs <= 0 || now - rt.frozenSinceMs < kCompressDelayMs)
                return false;
            // A tab woken in the last 5 minutes is likely to be woken again: don't make it page in.
            if (rt.lastWokeMs > 0 && now - rt.lastWokeMs < kCompressSkipIfWokenWithinMs)
                return false;
        }
    }
    if (!again) {
        rt.lastRecompressBytes = 0;
        rt.futileRecompress = 0;
    }
    rt.compressed = true;
    rt.lastCompressMs = now;
    std::optional<quint64> const current = m_freezer.readMemoryCurrent(tabId);
    if (!current || *current == 0)
        return false;
    if (again && !force) {
        if (rt.futileRecompress >= kMaxFutileRecompress)
            return false;
        QHash<QString, quint64> const stat = m_freezer.readMemoryStat(tabId);
        bool const haveStat = stat.contains(QStringLiteral("anon")) || stat.contains(QStringLiteral("file"));
        quint64 const reclaimable = haveStat ? stat.value(QStringLiteral("anon")) + stat.value(QStringLiteral("file")) : *current;
        if (reclaimable < kMinRecompressBytes)
            return false;
        bool const same = rt.lastRecompressBytes > 0
            && (reclaimable > rt.lastRecompressBytes ? reclaimable - rt.lastRecompressBytes : rt.lastRecompressBytes - reclaimable) <= kFutileRecompressSlackBytes;
        rt.futileRecompress = same ? rt.futileRecompress + 1 : 0;
        rt.lastRecompressBytes = reclaimable;
        if (rt.futileRecompress >= kMaxFutileRecompress)
            return false;
    }
    ++rt.compressCount;
    return m_freezer.startReclaim(tabId, *current, [this](bool) {
        scheduleNextReclaim();
    });
}

void TabLifecycleManager::enforceLevelsNow()
{
    if (!m_tabManager)
        return;
    auto* cfg = effectiveConfig();
    if (!cfg || !cfg->lifecycleEnabled())
        return;
    QVector<int> toWake;
    QVector<int> toDoze;
    for (auto const& tab : m_tabManager->tabs()) {
        if (!tab.isLoaded)
            continue;
        if (tab.lifecycleState != LifecycleState::Frozen && tab.lifecycleState != LifecycleState::Dozing)
            continue;
        SleepLevel const level = resolvedSleepForTab(tab.id).level;
        if (level == SleepLevel::AlwaysAwake)
            toWake.append(tab.id);
        else if (level == SleepLevel::Doze && tab.lifecycleState == LifecycleState::Frozen)
            toDoze.append(tab.id);
        // Stricter levels wait for the normal timers: saving a level never unloads tabs at once.
    }
    for (int tid : toWake)
        thawTabSync(tid);
    qint64 const now = currentTimeMs();
    for (int tid : toDoze)
        startDozing(tid, now);
}

bool TabLifecycleManager::sleepTabNow(int tabId)
{
    return sleepTabNowInternal(tabId, /*promptIfDirty=*/true);
}

bool TabLifecycleManager::sleepTabNowInternal(int tabId, bool promptIfDirty)
{
    if (!m_tabManager)
        return false;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->isLoaded || !tab->internalPage.isEmpty() || isTabExemptEntry(*tab))
        return false;
    qint64 const now = currentTimeMs();
    switch (resolvedSleepForTab(tabId).level) {
    case SleepLevel::AlwaysAwake:
        return false;
    case SleepLevel::Doze:
        if (!m_freezer.isAvailable())
            return false;
        if (tab->lifecycleState != LifecycleState::Dozing)
            startDozing(tabId, now);
        runDozeSqueeze(tabId, now, /*force=*/true);
        recomputeStats();
        return true;
    case SleepLevel::Freeze:
        if (!freezeTabNow(tabId) && tab->lifecycleState != LifecycleState::Frozen)
            return false;
        compressFrozen(tabId, now, /*force=*/true);
        recomputeStats();
        return true;
    case SleepLevel::Unload:
        if (promptIfDirty) {
            QPointer<TabLifecycleManager> safeThis(this);
            return m_tabManager->requestSleepDiscardCheck(tabId, [safeThis, tabId]() {
                if (safeThis)
                    safeThis->discardTabAsync(tabId, DiscardReason::UserRequest);
            });
        }
        discardTabAsync(tabId, DiscardReason::UserRequest);
        return true;
    }
    return false;
}

bool TabLifecycleManager::wakeTabNow(int tabId)
{
    if (!m_tabManager || tabId < 0)
        return false;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->isLoaded)
        return false;
    thawTabSync(tabId);
    m_tabManager->restartTabIdleTimer(tabId, currentTimeMs());
    recomputeStats();
    return true;
}

void TabLifecycleManager::discardTabAsync(int tabId, DiscardReason reason)
{
    if (!m_tabManager || tabId < 0)
        return;
    if (m_discardInFlightTabs.contains(tabId)) {
        // A request whose view went away never calls back; don't let it block the tab forever.
        if (currentTimeMs() - m_discardInFlightSinceMs.value(tabId, 0) < kDiscardInFlightStaleMs)
            return;
        m_discardInFlightTabs.remove(tabId);
        m_discardInFlightSinceMs.remove(tabId);
    }

    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || isTabExemptEntry(*tab))
        return;
    bool stopIfStillLoading = false;
    if (reason != DiscardReason::UserRequest) {
        quint32 blockers = automaticDiscardBlockers(tabId, reason);
        bool const livePage = m_stopLoadingForTesting ? true : (tab->webView && tab->webView->hasLivePageView());
        // A stop from an earlier attempt counts only while the tab stayed hidden since.
        if (m_loadStoppedAtMs.contains(tabId) && tab->lastActivatedMs > m_loadStoppedAtMs.value(tabId))
            m_loadStoppedAtMs.remove(tabId);
        qint64 const idleAnchor = tab->lastIdleSinceMs > 0 ? tab->lastIdleSinceMs : tab->lastActivatedMs;
        qint64 const hiddenMs = std::max<qint64>(0, currentTimeMs() - idleAnchor);
        // Capture frozen state before thawTabSync: a frozen tab cannot finish loading, so under
        // budget/swap/memory pressure we route it through the stop-load path too (RAV-70 review).
        bool const wasFrozen = tab->lifecycleState == LifecycleState::Frozen;
        bool const allowStopStuckLoading = reason != DiscardReason::MemoryPressure
            || hiddenMs >= kStuckLoadingPressureMinHiddenMs
            || wasFrozen;
        if (blockers == DiscardBlocker::Loading && !livePage) {
            blockers = DiscardBlocker::None; // no page: nothing is loading
        } else if (blockers == DiscardBlocker::Loading && allowStopStuckLoading && m_loadStoppedAtMs.contains(tabId)) {
            // Its load was stopped a back-off ago and it still says "loading": stuck. Unload it.
            blockers = DiscardBlocker::None;
            std::cerr << "ravel-shell: tab " << tabId << " still loading after its load was stopped; unloading it\n";
        } else if (blockers == DiscardBlocker::Loading && allowStopStuckLoading) {
            // RAV-359: stopping a load is irreversible. A person may return while the page
            // saves its state, so wait until the final hidden-tab check before cancelling it.
            stopIfStillLoading = true;
            blockers = DiscardBlocker::None;
        }
        if (blockers != DiscardBlocker::None) {
            noteKeptLoaded(tabId, blockers);
            return;
        }
    } else {
        // The user asked: whatever kept automatic unloads back no longer applies.
        m_discardRetryAfterMs.remove(tabId);
    }

    // Pages must run to save where the user was: thaw before anything else.
    QString const startWorkspaceId = tab->workspaceId;
    bool const startPrivateSession = tab->webView && tab->webView->privateSession();
    thawTabSync(tabId);
    tab = m_tabManager ? m_tabManager->tabById(tabId) : nullptr;
    if (!tab || tab->workspaceId != startWorkspaceId || isTabExemptEntry(*tab)
        || (tab->webView && tab->webView->privateSession()) != startPrivateSession)
        return;

    if (!tab->webView || !tab->webView->hasLivePageView()) {
        finishDiscard(tabId, reason, DiscardPreparation::NothingToSave, DiscardSnapshot {}, stopIfStillLoading, startWorkspaceId, startPrivateSession);
        return;
    }

    // Smart resume (design §5.1): upstream's pages save their history state, Ravel captures media,
    // scroll and form fields, then finishDiscard() decides on a later event-loop turn.
    m_discardInFlightTabs.insert(tabId);
    m_discardInFlightSinceMs.insert(tabId, currentTimeMs());
    QPointer<RavelWebViewItem> view = tab->webView;
    qint64 const activation = tab->lastActivatedMs;
    quint64 const navigation = view->navigationGeneration();
    QPointer<TabLifecycleManager> safeThis(this);
    view->beginDiscard(reason, [safeThis, tabId, reason, view, stopIfStillLoading, activation, navigation,
                                  startWorkspaceId, startPrivateSession](DiscardPreparation preparation, DiscardSnapshot snap) {
        if (!safeThis || !safeThis->m_discardInFlightTabs.contains(tabId)) {
            if (view && (preparation == DiscardPreparation::Ready || preparation == DiscardPreparation::CaptureTimedOut))
                view->declineDiscard();
            return;
        }
        auto const* current = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(tabId) : nullptr;
        if (!current || !view || current->webView != view || view->navigationGeneration() != navigation
            || current->lastActivatedMs != activation) {
            safeThis->m_discardInFlightTabs.remove(tabId);
            safeThis->m_discardInFlightSinceMs.remove(tabId);
            if (view)
                view->declineDiscard();
            return;
        }
        safeThis->finishDiscard(tabId, reason, preparation, std::move(snap), stopIfStillLoading, startWorkspaceId, startPrivateSession);
    });
}

void TabLifecycleManager::finishDiscard(int tabId, DiscardReason reason, DiscardPreparation preparation, DiscardSnapshot snapshot, bool stopIfStillLoading,
    QString const& startWorkspaceId, bool startPrivateSession)
{
    m_discardInFlightTabs.remove(tabId);
    m_discardInFlightSinceMs.remove(tabId);
    m_lastDiscardPreparation.insert(tabId, static_cast<int>(preparation));
    if (!m_tabManager)
        return;
    auto const* cur = m_tabManager->tabById(tabId);
    QPointer<RavelWebViewItem> view = cur ? cur->webView.data() : nullptr;
    bool const automatic = reason != DiscardReason::UserRequest;
    bool const upstreamReady = preparation == DiscardPreparation::Ready || preparation == DiscardPreparation::CaptureTimedOut;

    // Re-check full exemptions right before teardown: a tab that started playing audio, became
    // visible, entered PiP or became agent-active while its state was saved is spared (and not
    // refrozen: it has a reason to be awake).
    auto sameSession = [&] {
        auto const* current = m_tabManager ? m_tabManager->tabById(tabId) : nullptr;
        return current && current->workspaceId == startWorkspaceId && current->webView == view
            && (view && view->privateSession()) == startPrivateSession;
    };
    if (!sameSession() || !cur->isLoaded || isTabExemptEntry(*cur)) {
        if (view)
            view->declineDiscard();
        return;
    }

    if (automatic) {
        // Upstream never said go (the tab was shown meanwhile, or its pages took too long), or the
        // page didn't answer Ravel's capture, so typed text and files waiting to upload are
        // unknown: keep it. A tab with nothing to save (no page, the start page) just unloads.
        if (preparation == DiscardPreparation::NotReady || preparation == DiscardPreparation::CaptureTimedOut) {
            declineDiscard(tabId, DiscardBlocker::StateNotKept);
            return;
        }
        // A blocker that appeared meanwhile (typed text, a permission prompt), or files waiting to
        // be uploaded (chosen in a picker or dropped onto the page), keeps the tab loaded.
        quint32 blockers = automaticDiscardBlockers(tabId, reason)
            | (snapshot.filesPending ? quint32(DiscardBlocker::FileSelected) : quint32(DiscardBlocker::None));
        if (stopIfStillLoading && blockers == DiscardBlocker::Loading && (m_stopLoadingForTesting || view)) {
            bool const canStop = m_canStopLoadingForTesting
                ? m_canStopLoadingForTesting(tabId, reason)
                : (m_stopLoadingForTesting
                    ? true
                    : (view && upstreamReady && DiscardBridge::canStopLoading(view->pageViewPtr(), reason)));
            if (!canStop) {
                // A stopped script cannot be resumed if the engine refuses the save; decline through
                // the full path so the thawed tab refreezes and enters retry back-off (RAV-464).
                declineDiscard(tabId, DiscardBlocker::StateNotKept);
                return;
            }
            if (m_stopLoadingForTesting)
                m_stopLoadingForTesting(tabId);
            else
                view->stopLoading();
            m_loadStoppedAtMs.insert(tabId, currentTimeMs());
            blockers = automaticDiscardBlockers(tabId, reason);
            if (blockers != DiscardBlocker::None) {
                if (view)
                    view->declineDiscard();
                noteKeptLoaded(tabId, blockers);
                m_discardRetryAfterMs.insert(tabId, currentTimeMs() + kStuckLoadingRetryMs);
                refreezeAfterDeclinedDiscard(tabId);
                return;
            }
        }
        if (!view || !view->hasLivePageView())
            blockers &= ~quint32(DiscardBlocker::Loading); // no page: nothing is loading
        // After the retry back-off for a previously stopped load (if the tab stayed
        // hidden since), don't bounce it back here on a lingering Loading flag.
        if (m_loadStoppedAtMs.contains(tabId)
            && cur->lastActivatedMs <= m_loadStoppedAtMs.value(tabId)
            && (currentTimeMs() - m_loadStoppedAtMs.value(tabId)) >= kStuckLoadingRetryMs) {
            blockers &= ~quint32(DiscardBlocker::Loading);
        }
        if (blockers != DiscardBlocker::None) {
            declineDiscard(tabId, blockers);
            return;
        }
    }

    // Upstream keeps the tab's sessionStorage, mute state and back/forward history. If it keeps
    // nothing, an automatic unload doesn't happen: the tab stays loaded and frozen. The user's own
    // "Unload tab" still works, with Ravel's snapshot only.
    if (view && upstreamReady && !view->keepDiscardState(snapshot)) {
        if (automatic) {
            declineDiscard(tabId, DiscardBlocker::StateNotKept);
            return;
        }
        snapshot.kept.reset();
    } else if (view && !upstreamReady) {
        view->declineDiscard();
    }

    // Asked before the page goes: a form result unloaded automatically says so.
    bool const formResult = automatic && (discardBlockersForTab(tabId, reason) & DiscardBlocker::PostResult);
    if (!sameSession()) {
        if (view)
            view->declineDiscard();
        return;
    }
    if (m_tabManager->discardTabWithSnapshot(tabId, std::move(snapshot))) {
        if (formResult) {
            bool const forMemory = reason == DiscardReason::MemoryPressure;
            m_unloadedReason.insert(tabId,
                QString::fromLatin1(forMemory ? kFormResultUnloadedReason : kFormResultInactivityUnloadedReason));
            std::cerr << "ravel-shell: unloaded form result tab " << tabId
                      << (forMemory ? " for memory" : " after inactivity")
                      << "; it reopens by its address, without sending the form again\n";
        } else {
            m_unloadedReason.remove(tabId);
        }
        m_freezer.dissociateTab(tabId);
        m_lastDiscardBlockers.remove(tabId);
        m_discardRetryAfterMs.remove(tabId);
        m_loadStoppedAtMs.remove(tabId);
        if (reason == DiscardReason::MemoryPressure)
            m_lastPsiDiscardMs = currentTimeMs();
        recomputeStats();
        emit tabDiscardCompleted(tabId);
    }
}

void TabLifecycleManager::noteKeptLoaded(int tabId, quint32 blockers)
{
    // Said once per change, so a tab that never unloads on schedule says why in the log.
    if (m_lastDiscardBlockers.value(tabId, 0) != blockers) {
        std::cerr << "ravel-shell: tab " << tabId << " is due to unload but stays loaded ("
                  << DiscardBlocker::names(blockers).join(QStringLiteral(", ")).toStdString() << ")\n";
    }
    m_lastDiscardBlockers.insert(tabId, blockers);
}

bool TabLifecycleManager::refreezeAfterDeclinedDiscard(int tabId)
{
    auto const* tab = m_tabManager ? m_tabManager->tabById(tabId) : nullptr;
    if (!tab || !tab->isLoaded || isTabExemptEntry(*tab) || !m_freezer.isAvailable())
        return false;
    SleepLevel const level = resolvedSleepForTab(tabId).level;
    if (level != SleepLevel::Freeze && level != SleepLevel::Unload)
        return false;
    bool const refrozen = freezeTabNow(tabId);
    updateVisibleGuardTimer();
    recomputeStats();
    return refrozen;
}

void TabLifecycleManager::declineDiscard(int tabId, quint32 why)
{
    if (!m_tabManager)
        return;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab)
        return;
    if (tab->webView)
        tab->webView->declineDiscard();
    m_lastDiscardBlockers.insert(tabId, why);
    m_discardRetryAfterMs.insert(tabId, currentTimeMs() + kDiscardDeclinedRetryMs);
    // It was thawed so its pages could save their state: freeze it again right away if its level
    // says so and nothing keeps it awake now.
    bool const refrozen = refreezeAfterDeclinedDiscard(tabId);
    std::cerr << "ravel-shell: kept tab " << tabId << (refrozen ? " loaded and frozen (" : " loaded (")
              << DiscardBlocker::names(why).join(QStringLiteral(", ")).toStdString() << ")\n";
}

void TabLifecycleManager::recomputeStats()
{
    int frozen = 0;
    int dozing = 0;
    int discarded = 0;
    if (m_tabManager) {
        for (auto const& tab : m_tabManager->tabs()) {
            if (!tab.internalPage.isEmpty())
                continue;
            if (tab.lifecycleState == LifecycleState::Frozen)
                ++frozen;
            else if (tab.lifecycleState == LifecycleState::Dozing)
                ++dozing;
            else if (tab.lifecycleState == LifecycleState::Discarded || !tab.isLoaded)
                ++discarded;
        }
    }
    if (m_frozenTabCount != frozen || m_dozingTabCount != dozing || m_discardedTabCount != discarded) {
        m_frozenTabCount = frozen;
        m_dozingTabCount = dozing;
        m_discardedTabCount = discarded;
        emit statsChanged();
    }
}

void TabLifecycleManager::thawAllAndShutdown()
{
    m_shuttingDown = true;
    m_reclaimPumpPending = false;
    m_sweepTimer.stop();
    m_pressureBurstTimer.stop();
    m_visibleGuardTimer.stop();
    m_psiMonitor.disarm();
    m_freezer.thawAll();
    // RAV-48: hand every tab scope back to systemd so none is left behind as an empty unit.
    m_freezer.releaseAllScopes();
    m_discardInFlightTabs.clear();
    m_discardInFlightSinceMs.clear();
}

// ---- RAV-48 step 4: menus, hover meter, Settings → Performance ----

namespace {

QString uiStateOf(TabEntry const& tab)
{
    if (!tab.isLoaded || tab.lifecycleState == LifecycleState::Discarded)
        return QStringLiteral("unloaded");
    if (tab.lifecycleState == LifecycleState::Frozen)
        return QStringLiteral("frozen");
    if (tab.lifecycleState == LifecycleState::Dozing)
        return QStringLiteral("dozing");
    return QStringLiteral("awake");
}

QString glyphForState(QString const& state)
{
    if (state == QLatin1String("dozing"))
        return QStringLiteral("asleep");
    if (state == QLatin1String("frozen"))
        return QStringLiteral("frozen");
    if (state == QLatin1String("unloaded"))
        return QStringLiteral("unload");
    return QStringLiteral("awake");
}

QString unloadAfterString(ResolvedSleep const& r)
{
    return r.level == SleepLevel::Unload ? SleepPolicy::formatDuration(r.unloadAfterMs) : QString();
}

void putResolved(QVariantMap& out, QString const& prefix, ResolvedSleep const& r)
{
    auto key = [&](char const* k) {
        QString const name = QString::fromLatin1(k);
        if (prefix.isEmpty())
            return name;
        return prefix + name.left(1).toUpper() + name.mid(1);
    };
    out.insert(key("level"), SleepPolicy::levelToString(r.level));
    out.insert(key("unloadAfter"), unloadAfterString(r));
    out.insert(key("short"), SleepPolicy::levelShort(r.level, r.unloadAfterMs));
    out.insert(key("long"), SleepPolicy::levelLong(r.level, r.unloadAfterMs));
    out.insert(key("source"), SleepPolicy::sourceToString(r.source));
    out.insert(key("sourceLabel"), SleepPolicy::sourceLabel(r.source, r.sourceDetail));
}

// "Inbox (3) - Gmail" → "Gmail"; "#ravel-dev | Discord" → "Discord"; else the host.
QString shortSiteName(TabEntry const& tab)
{
    static QRegularExpression const sep(QStringLiteral("\\s+[-|·—–]\\s+"));
    QStringList const parts = tab.title.split(sep, Qt::SkipEmptyParts);
    if (parts.size() >= 2 && parts.last().trimmed().size() <= 20)
        return parts.last().trimmed();
    QString host = QUrl(tab.url).host();
    if (host.startsWith(QStringLiteral("www.")))
        host = host.mid(4);
    return host.isEmpty() ? tab.title.left(20) : host;
}

QString joinNames(QStringList const& names)
{
    if (names.isEmpty())
        return {};
    if (names.size() == 1)
        return names.first();
    if (names.size() == 2)
        return QStringLiteral("%1 and %2").arg(names.at(0), names.at(1));
    return QStringLiteral("%1, %2 and %3 more").arg(names.at(0), names.at(1)).arg(names.size() - 2);
}

TabKind kindFromString(QString const& kind, bool* ok = nullptr)
{
    if (ok)
        *ok = true;
    if (kind == QLatin1String("essentials"))
        return TabKind::Essential;
    if (kind == QLatin1String("pinned"))
        return TabKind::Pinned;
    if (kind == QLatin1String("today"))
        return TabKind::Today;
    if (ok)
        *ok = false;
    return TabKind::Today;
}

TabKind kindOfTab(TabEntry const& tab)
{
    if (tab.isEssential)
        return TabKind::Essential;
    if (tab.isPinned || !tab.groupId.isEmpty())
        return TabKind::Pinned;
    return TabKind::Today;
}

}

QString TabLifecycleManager::keptAwakeReason(int tabId) const
{
    if (!m_tabManager)
        return {};
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->isLoaded)
        return {};
    if (!tab->internalPage.isEmpty())
        return QStringLiteral("Ravel page");
    if (tab->agentActive || tab->agentBusy)
        return QStringLiteral("assistant at work");
    if (tab->miniRavelInSight)
        return QStringLiteral("open in Mini Ravel");
    if (tab->isInPip || (m_mediaController && m_mediaController->pipActive() && m_mediaController->pipTabId() == tabId))
        return QStringLiteral("Picture-in-Picture");
    if (m_mediaController && m_mediaController->keepsTabAwake(tabId))
        return QStringLiteral("playing");
    auto* cfg = effectiveConfig();
    bool const exemptAudio = cfg ? cfg->lifecycleExemptAudio() : true;
    if (exemptAudio && (tab->isAudible || (m_mediaController && m_mediaController->isTabPlaying(tabId))))
        return QStringLiteral("playing sound");
    quint32 const kept = keptAwakeBlockers(*tab);
    if (kept & DiscardBlocker::CapturingVideo)
        return QStringLiteral("camera");
    if (kept & DiscardBlocker::CapturingAudio)
        return QStringLiteral("microphone");
    if (kept & DiscardBlocker::SharingDisplay)
        return QStringLiteral("sharing your screen");
    if (kept & DiscardBlocker::UsingLocation)
        return QStringLiteral("location");
    if (kept & DiscardBlocker::OwnsAView)
        return QStringLiteral("Picture-in-Picture");
    if (kept & DiscardBlocker::PlayingAudio)
        return QStringLiteral("playing sound");
    return {};
}

QVariantMap TabLifecycleManager::tabSleepInfo(int tabId) const
{
    QVariantMap out;
    if (!m_tabManager)
        return out;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab)
        return out;
    auto* cfg = effectiveConfig();
    SleepDefaults const defaults = sleepDefaults();
    SleepFacts facts = m_tabManager->sleepFactsForTab(tabId);
    facts.mayShowNotifications = tab->isLoaded && tabMayShowNotifications(tabId);
    // rules.toml, the same as the engine (resolvedSleepForTab). Asked even when the tab has its
    // own level: "Use default" shows what the rule would give.
    if (m_sleepRuleProvider)
        facts.rule = m_sleepRuleProvider(tabId);
    ResolvedSleep eff = SleepPolicy::resolve(facts, defaults);
    SleepFacts noOverride = facts;
    noOverride.tab = {};
    ResolvedSleep def = SleepPolicy::resolve(noOverride, defaults);
    if (m_sleepRuleLabelProvider && (eff.source == SleepSource::Rule || def.source == SleepSource::Rule)) {
        QString const rule = m_sleepRuleLabelProvider(tabId);
        if (eff.source == SleepSource::Rule)
            eff.sourceDetail = rule;
        if (def.source == SleepSource::Rule)
            def.sourceDetail = rule;
    }

    putResolved(out, QString(), eff);
    putResolved(out, QStringLiteral("default"), def);
    out.insert(QStringLiteral("tabId"), tabId);
    out.insert(QStringLiteral("overrideLevel"), tab->sleepLevel);
    out.insert(QStringLiteral("overrideUnloadAfter"), tab->sleepUnloadAfter);
    out.insert(QStringLiteral("hasOverride"), facts.tab.isSet());

    QString const state = uiStateOf(*tab);
    bool const visible = visibleTabIds().contains(tabId);
    QString const kept = visible ? QString() : keptAwakeReason(tabId);
    out.insert(QStringLiteral("state"), state);
    out.insert(QStringLiteral("stateWord"), SleepPolicy::stateWord(state));
    out.insert(QStringLiteral("glyph"), glyphForState(state));
    out.insert(QStringLiteral("visible"), visible);
    out.insert(QStringLiteral("keptAwake"), kept);
    out.insert(QStringLiteral("unloaded"), state == QLatin1String("unloaded"));
    out.insert(QStringLiteral("kind"), kindOfTab(*tab) == TabKind::Essential ? QStringLiteral("essentials")
            : (kindOfTab(*tab) == TabKind::Pinned ? QStringLiteral("pinned") : QStringLiteral("today")));

    bool const sleeping = state == QLatin1String("dozing") || state == QLatin1String("frozen");
    bool const lifecycleOn = cfg && cfg->lifecycleEnabled();
    QString hint;
    if (!lifecycleOn)
        hint = QStringLiteral("Sleeping is off");
    else if (state == QLatin1String("unloaded"))
        hint = QStringLiteral("Unloaded");
    else if (eff.level == SleepLevel::AlwaysAwake)
        hint = QStringLiteral("Always awake");
    else if (visible)
        hint = QStringLiteral("Visible");
    else if (!kept.isEmpty())
        hint = kept.left(1).toUpper() + kept.mid(1);
    else if (!tab->internalPage.isEmpty())
        hint = QStringLiteral("Ravel page");
    else if ((eff.level == SleepLevel::Doze || eff.level == SleepLevel::Freeze) && !m_freezer.isAvailable())
        hint = m_freezer.support() == CgroupFreezer::Support::WaitingForSession ? QStringLiteral("Not ready yet")
                                                                                : QStringLiteral("Not supported here");
    bool const canSleep = hint.isEmpty() && !sleeping;
    out.insert(QStringLiteral("canSleepNow"), canSleep || (sleeping && hint.isEmpty() && eff.level == SleepLevel::Unload));
    out.insert(QStringLiteral("sleepNowHint"), hint);
    out.insert(QStringLiteral("canWake"), sleeping);
    out.insert(QStringLiteral("sleeping"), sleeping);

    SleepMeterFacts mf;
    mf.state = state;
    mf.sleep = eff;
    mf.lifecycleEnabled = lifecycleOn;
    mf.visible = visible;
    mf.canFreeze = m_freezer.isAvailable();
    qint64 const now = currentTimeMs();
    qint64 const idleAnchor = tab->lastIdleSinceMs > 0 ? tab->lastIdleSinceMs : tab->lastActivatedMs;
    mf.hiddenMs = std::max<qint64>(0, now - idleAnchor);
    mf.freezeAfterMs = std::max<qint64>(0, cfg ? freezeThresholdMs(cfg->lifecycleFreezeAfter()) : 2LL * 60LL * 1000LL);
    mf.keptAwake = kept;
    mf.unloadBlockers = keptLoadedBlockers(tabId, now);
    out.insert(QStringLiteral("keptLoaded"), SleepPolicy::blockerReason(mf.unloadBlockers));
    out.insert(QStringLiteral("keptLoadedBlockers"), DiscardBlocker::names(mf.unloadBlockers));
    out.insert(QStringLiteral("unloadedReason"), unloadedReason(tabId));
    if (tab->discardSnapshot) {
        mf.resumeSeconds = tab->discardSnapshot->primaryMediaSeconds();
        mf.hasResumePoint = tab->discardSnapshot->hasResumePoint();
    }
    out.insert(QStringLiteral("nextStep"), SleepPolicy::meterNextStep(mf));
    return out;
}

quint32 TabLifecycleManager::keptLoadedBlockers(int tabId, qint64 now) const
{
    quint32 blockers = DiscardBlocker::relevant(m_lastDiscardBlockers.value(tabId, 0));
    if (m_discardRetryAfterMs.value(tabId, 0) > now && blockers == 0)
        blockers = DiscardBlocker::StateNotKept;
    return blockers;
}

QString TabLifecycleManager::keptLoadedReason(int tabId) const
{
    return SleepPolicy::blockerReason(keptLoadedBlockers(tabId, currentTimeMs()));
}

QVariantMap TabLifecycleManager::groupSleepInfo(QString const& groupId) const
{
    QVariantMap out;
    if (!m_tabManager)
        return out;
    auto const* grp = m_tabManager->groupById(groupId);
    if (!grp)
        return out;
    SleepDefaults const defaults = sleepDefaults();
    // The folder's default: its parent folders, then the Pinned kind (folder tabs count as pinned).
    SleepFacts parentFacts;
    parentFacts.kind = TabKind::Pinned;
    QString pid = grp->parentGroupId;
    QSet<QString> seen { groupId };
    while (!pid.isEmpty() && !seen.contains(pid) && seen.size() < 32) {
        seen.insert(pid);
        auto const* parent = m_tabManager->groupById(pid);
        if (!parent)
            break;
        parentFacts.folderChain.append(SleepPolicy::settingFromStrings(parent->sleepLevel, parent->sleepUnloadAfter));
        parentFacts.folderNames.append(parent->name);
        pid = parent->parentGroupId;
    }
    ResolvedSleep const def = SleepPolicy::resolve(parentFacts, defaults);
    SleepFacts ownFacts = parentFacts;
    ownFacts.folderChain.prepend(SleepPolicy::settingFromStrings(grp->sleepLevel, grp->sleepUnloadAfter));
    ownFacts.folderNames.prepend(grp->name);
    ResolvedSleep const eff = SleepPolicy::resolve(ownFacts, defaults);
    putResolved(out, QString(), eff);
    putResolved(out, QStringLiteral("default"), def);
    out.insert(QStringLiteral("overrideLevel"), grp->sleepLevel);
    out.insert(QStringLiteral("overrideUnloadAfter"), grp->sleepUnloadAfter);
    out.insert(QStringLiteral("hasOverride"), ownFacts.folderChain.first().isSet());
    out.insert(QStringLiteral("name"), grp->name);

    // Tabs in this folder and the folders inside it.
    QSet<QString> const inFolder = descendantGroupIds(groupId);
    int hidden = 0;
    int own = 0;
    QSet<int> const visible = visibleTabIds();
    for (auto const& tab : m_tabManager->tabs()) {
        if (!inFolder.contains(tab.groupId))
            continue;
        if (SleepPolicy::levelFromString(tab.sleepLevel))
            ++own;
        if (isBulkSleepCandidate(tab, visible))
            ++hidden;
    }
    out.insert(QStringLiteral("hiddenCount"), hidden);
    out.insert(QStringLiteral("ownLevelCount"), own);
    return out;
}

QVariantMap TabLifecycleManager::kindSleepInfo(QString const& kind) const
{
    QVariantMap out;
    bool ok = false;
    TabKind const k = kindFromString(kind, &ok);
    if (!ok)
        return out;
    auto* cfg = effectiveConfig();
    SleepDefaults const defaults = sleepDefaults();
    SleepFacts facts;
    facts.kind = k;
    ResolvedSleep const eff = SleepPolicy::resolve(facts, defaults);

    // "Use default": what applies without this kind's table (Ravel's built-in default, or what an
    // old exempt_pinned / discard_after key still means).
    SleepDefaults builtIn;
    bool legacy = false;
    if (cfg && cfg->lifecycleExemptPinnedExplicit() && cfg->lifecycleExemptPinned() && k != TabKind::Today) {
        legacy = true;
        (k == TabKind::Essential ? builtIn.essentials : builtIn.pinned) = SleepSetting::of(SleepLevel::Freeze);
    }
    if (cfg && cfg->lifecycleDiscardAfterExplicit() && k == TabKind::Today) {
        qint64 const ms = discardThresholdMs(cfg->lifecycleDiscardAfter());
        if (ms > 0) {
            legacy = true;
            builtIn.today = SleepSetting::of(SleepLevel::Unload, ms);
        } else if (cfg->lifecycleDiscardAfter() == QStringLiteral("never")) {
            legacy = true;
            builtIn.today = SleepSetting::of(SleepLevel::Freeze);
        }
    }
    // Keep the other kinds' unload times so the fallback chain matches.
    builtIn.notificationsDoze = defaults.notificationsDoze;
    ResolvedSleep def = SleepPolicy::resolve(facts, builtIn);
    putResolved(out, QString(), eff);
    putResolved(out, QStringLiteral("default"), def);
    out.insert(QStringLiteral("defaultSourceLabel"), legacy ? QStringLiteral("old setting") : QStringLiteral("Ravel default"));
    QString const configured = cfg ? cfg->lifecycleKindSleep(kind) : QString();
    out.insert(QStringLiteral("overrideLevel"), configured);
    out.insert(QStringLiteral("overrideUnloadAfter"), cfg ? cfg->lifecycleKindUnloadAfter(kind) : QString());
    out.insert(QStringLiteral("hasOverride"), SleepPolicy::levelFromString(configured).has_value());

    int hidden = 0;
    QStringList notifyNames;
    if (m_tabManager) {
        QSet<int> const visible = visibleTabIds();
        for (auto const& tab : m_tabManager->tabs()) {
            if (kindOfTab(tab) != k)
                continue;
            ResolvedSleep const r = resolvedSleepForTab(tab.id);
            if (r.source == SleepSource::Notifications) {
                QString const n = shortSiteName(tab);
                if (!n.isEmpty() && !notifyNames.contains(n))
                    notifyNames.append(n);
            }
            if (isBulkSleepCandidate(tab, visible))
                ++hidden;
        }
    }
    out.insert(QStringLiteral("hiddenCount"), hidden);
    out.insert(QStringLiteral("notificationsCaption"),
        notifyNames.isEmpty() ? QString()
                              : QStringLiteral("%1 %2 for notifications").arg(joinNames(notifyNames), notifyNames.size() == 1 ? QStringLiteral("dozes") : QStringLiteral("doze")));
    return out;
}

bool TabLifecycleManager::setKindSleepLevel(QString const& kind, QString const& level, QString const& unloadAfter)
{
    bool ok = false;
    kindFromString(kind, &ok);
    auto* cfg = effectiveConfig();
    if (!ok || !cfg)
        return false;
    bool const changed = cfg->setLifecycleKindSleep(kind, level, unloadAfter);
    if (changed)
        enforceLevelsNow();
    return changed;
}

QSet<QString> TabLifecycleManager::descendantGroupIds(QString const& groupId) const
{
    QSet<QString> inFolder { groupId };
    if (!m_tabManager)
        return inFolder;
    bool grew = true;
    while (grew) {
        grew = false;
        for (auto const& g : m_tabManager->groups()) {
            if (!inFolder.contains(g.id) && inFolder.contains(g.parentGroupId)) {
                inFolder.insert(g.id);
                grew = true;
            }
        }
    }
    return inFolder;
}

int TabLifecycleManager::sleepGroupNow(QString const& groupId)
{
    if (!m_tabManager || !m_tabManager->groupById(groupId))
        return 0;
    QSet<QString> const inFolder = descendantGroupIds(groupId);
    QVector<int> ids;
    for (auto const& tab : m_tabManager->tabs()) {
        if (inFolder.contains(tab.groupId))
            ids.append(tab.id);
    }
    return sleepTabsInBulk(ids);
}

int TabLifecycleManager::sleepKindNow(QString const& kind)
{
    bool ok = false;
    TabKind const k = kindFromString(kind, &ok);
    if (!ok || !m_tabManager)
        return 0;
    QVector<int> ids;
    for (auto const& tab : m_tabManager->tabs()) {
        if (kindOfTab(tab) == k)
            ids.append(tab.id);
    }
    return sleepTabsInBulk(ids);
}

int TabLifecycleManager::sleepHiddenTabsNow()
{
    if (!m_tabManager)
        return 0;
    // "Let hidden tabs sleep" off means off, for the palette command as for the Performance button.
    if (auto* cfg = effectiveConfig(); !cfg || !cfg->lifecycleEnabled())
        return 0;
    QVector<int> ids;
    for (auto const& tab : m_tabManager->tabs())
        ids.append(tab.id);
    return sleepTabsInBulk(ids);
}

bool TabLifecycleManager::isBulkSleepCandidate(TabEntry const& tab, QSet<int> const& visible) const
{
    if (!tab.isLoaded || visible.contains(tab.id) || !tab.internalPage.isEmpty() || isTabExemptEntry(tab))
        return false;
    if (tab.lifecycleState == LifecycleState::Frozen || tab.lifecycleState == LifecycleState::Dozing)
        return false;
    SleepLevel const level = resolvedSleepForTab(tab.id).level;
    if (level == SleepLevel::AlwaysAwake)
        return false;
    if (level == SleepLevel::Unload) {
        constexpr quint32 kWouldLose = DiscardBlocker::PostResult | DiscardBlocker::FileSelected
            | DiscardBlocker::AwaitingPermissionPrompt | DiscardBlocker::UserEdits;
        if (discardBlockersForTab(tab.id, DiscardReason::Inactivity) & kWouldLose)
            return false;
    }
    return true;
}

int TabLifecycleManager::sleepTabsInBulk(QVector<int> const& ids)
{
    int n = 0;
    QSet<int> const visible = visibleTabIds();
    for (int id : ids) {
        auto const* tab = m_tabManager ? m_tabManager->tabById(id) : nullptr;
        if (tab && isBulkSleepCandidate(*tab, visible) && sleepTabNowInternal(id, /*promptIfDirty=*/false))
            ++n;
    }
    return n;
}

QVariantList TabLifecycleManager::performanceRows() const
{
    QVariantList out;
    if (!m_tabManager)
        return out;
    QHash<QString, int> wsOrder;
    QHash<QString, WorkspaceEntry> wsById;
    int i = 0;
    for (auto const& ws : m_tabManager->workspaces()) {
        wsOrder.insert(ws.id, i++);
        wsById.insert(ws.id, ws);
    }
    struct Row {
        int order;
        int index;
        QVariantMap map;
    };
    QVector<Row> rows;
    int idx = 0;
    for (auto const& tab : m_tabManager->tabs()) {
        if (!tab.internalPage.isEmpty())
            continue;
        QVariantMap const info = tabSleepInfo(tab.id);
        QVariantMap m;
        m.insert(QStringLiteral("tabId"), tab.id);
        bool const isPrivate = m_tabManager->jarForTab(tab) != TabManager::SessionJar::Shared;
        bool const mask = isPrivate && tab.workspaceId != m_tabManager->activeWorkspaceId();
        m.insert(QStringLiteral("isPrivate"), isPrivate);
        m.insert(QStringLiteral("title"), mask ? tr("Private tab") : tab.title.isEmpty() ? tab.url : tab.title);
        m.insert(QStringLiteral("url"), mask ? QString() : tab.url);
        m.insert(QStringLiteral("favicon"), mask ? QString() : tab.faviconSource);
        m.insert(QStringLiteral("essential"), tab.isEssential);
        QString const wsId = tab.isEssential ? QStringLiteral("__essentials__") : tab.workspaceId;
        m.insert(QStringLiteral("workspaceId"), wsId);
        WorkspaceEntry const ws = wsById.value(tab.workspaceId);
        m.insert(QStringLiteral("workspaceName"), tab.isEssential ? QStringLiteral("Essentials") : (ws.name.isEmpty() ? tab.workspaceId : ws.name));
        m.insert(QStringLiteral("workspaceColor"), tab.isEssential ? QColor() : ws.accent);
        for (char const* key : { "level", "short", "sourceLabel", "state", "stateWord", "glyph", "canSleepNow", "canWake", "sleepNowHint", "visible", "keptAwake" })
            m.insert(QString::fromLatin1(key), info.value(QString::fromLatin1(key)));
        m.insert(QStringLiteral("loaded"), tab.isLoaded);
        rows.append({ tab.isEssential ? -1 : wsOrder.value(tab.workspaceId, 1000), idx++, m });
    }
    std::stable_sort(rows.begin(), rows.end(), [](Row const& a, Row const& b) { return a.order < b.order; });
    for (auto const& r : rows)
        out.append(r.map);
    return out;
}

QVariantMap TabLifecycleManager::sleepingSummary() const
{
    QVariantMap out;
    int total = 0;
    int sleeping = 0;
    if (m_tabManager) {
        for (auto const& tab : m_tabManager->tabs()) {
            if (!tab.internalPage.isEmpty())
                continue;
            ++total;
            QString const st = uiStateOf(tab);
            if (st != QLatin1String("awake"))
                ++sleeping;
        }
    }
    out.insert(QStringLiteral("total"), total);
    out.insert(QStringLiteral("sleeping"), sleeping);
    return out;
}

}
