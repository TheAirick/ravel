#include "lifecycle/TabLifecycleManager.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "media/MediaController.h"
#include "model/TabManager.h"

#include <QDateTime>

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

        m_managerConns.append(connect(m_tabManager, &TabManager::tabWebViewDetaching, this,
            [this](int tabId) {
                if (auto it = m_webViewPidConns.find(tabId); it != m_webViewPidConns.end()) {
                    for (auto const& conn : it.value())
                        QObject::disconnect(conn);
                    m_webViewPidConns.erase(it);
                }
                m_freezer.dissociateTab(tabId);
                m_discardInFlightTabs.remove(tabId);
                m_discardInFlightSinceMs.remove(tabId);
                m_discardRetryAfterMs.remove(tabId);
                m_lastDiscardBlockers.remove(tabId);
                m_lastDiscardPreparation.remove(tabId);
                m_sleepRuntime.remove(tabId);
                recomputeStats();
            }));

        m_managerConns.append(connect(m_tabManager, &TabManager::tabClosed, this,
            [this](int tabId) {
                if (auto it = m_webViewPidConns.find(tabId); it != m_webViewPidConns.end()) {
                    for (auto const& conn : it.value())
                        QObject::disconnect(conn);
                    m_webViewPidConns.erase(it);
                }
                m_freezer.dissociateTab(tabId);
                m_discardInFlightTabs.remove(tabId);
                m_discardInFlightSinceMs.remove(tabId);
                m_discardRetryAfterMs.remove(tabId);
                m_lastDiscardBlockers.remove(tabId);
                m_lastDiscardPreparation.remove(tabId);
                m_sleepRuntime.remove(tabId);
                recomputeStats();
            }));

        m_managerConns.append(connect(m_tabManager, &TabManager::tabUnloaded, this,
            [this](int tabId) {
                m_freezer.dissociateTab(tabId);
                m_discardInFlightTabs.remove(tabId);
                m_discardInFlightSinceMs.remove(tabId);
                m_discardRetryAfterMs.remove(tabId);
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

        m_managerConns.append(connect(m_tabManager, &TabManager::activeSplitPanesChanged, this,
            [this]() {
                enforceExemptionsNow();
                recomputeStats();
            }));

        m_managerConns.append(connect(m_tabManager, &TabManager::structureChanged, this,
            [this]() {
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
        if (tab.isActive || m_tabManager->isTabInActiveSplit(tab.id) || tab.isInPip)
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

bool TabLifecycleManager::isTabExemptEntry(TabEntry const& tab, bool forFreeze) const
{
    if (!m_tabManager)
        return true;

    if (!tab.isLoaded)
        return true;
    if (tab.isActive || m_tabManager->activeTabId() == tab.id)
        return true;
    if (m_tabManager->isTabInActiveSplit(tab.id))
        return true;
    if (m_mediaController && m_mediaController->pipActive() && m_mediaController->pipTabId() == tab.id)
        return true;
    if (!tab.internalPage.isEmpty())
        return true;
    if (tab.agentActive || tab.agentBusy)
        return true;

    auto* cfg = effectiveConfig();
    bool const exemptAudio = cfg ? cfg->lifecycleExemptAudio() : true;

    // RAV-48: pinned, Essentials and folder tabs are no longer exempt; they follow their sleep
    // level (Essentials freeze, pinned/folder tabs unload after 2 h by default).

    if (exemptAudio) {
        if (tab.isAudible)
            return true;
        if (m_mediaController && m_mediaController->isPlaying() && m_mediaController->mediaTabId() == tab.id)
            return true;
    }

    // "Kept awake" reasons upstream knows about: camera, microphone, location, a
    // Picture-in-Picture window it owns, and (with exempt_audio) sound playing right now.
    if (keptAwakeBlockers(tab) != DiscardBlocker::None)
        return true;

    Q_UNUSED(forFreeze);
    return false;
}

bool TabLifecycleManager::isTabExempt(int tabId, bool forFreeze) const
{
    if (!m_tabManager)
        return true;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab)
        return true;
    return isTabExemptEntry(*tab, forFreeze);
}

void TabLifecycleManager::enforceExemptionsNow()
{
    if (!m_tabManager)
        return;

    // Visible guard first: a process hosting part of a visible tab is never left frozen.
    m_freezer.setVisibleTabs(visibleTabIds());

    QVector<int> toThaw;
    for (auto const& tab : m_tabManager->tabs()) {
        if (!isTabExemptEntry(tab, /*forFreeze=*/true))
            continue;
        if (m_freezer.isTabFreezeEligible(tab.id))
            m_freezer.setTabFreezeEligible(tab.id, false);
        if (tab.lifecycleState == LifecycleState::Frozen
            || tab.lifecycleState == LifecycleState::Dozing
            || m_freezer.tabScopeMode(tab.id) != CgroupFreezer::ScopeMode::None
            || m_freezer.isPidFreezeRequested(m_freezer.pidForTab(tab.id))
            || m_freezer.isTabPidFrozen(tab.id))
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
        if (tab->lifecycleState != LifecycleState::Frozen && !isTabExemptEntry(*tab, /*forFreeze=*/true)) {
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

bool TabLifecycleManager::canFreezeTab(int tabId) const
{
    if (!m_tabManager || !m_freezer.isAvailable() || tabId < 0)
        return false;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->isLoaded || !tab->internalPage.isEmpty())
        return false;
    if (tab->lifecycleState == LifecycleState::Frozen)
        return false;
    return !isTabExemptEntry(*tab, /*forFreeze=*/true);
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
    QVector<int> dozingTabs;
    QVector<int> frozenTabs;

    for (auto const& tab : m_tabManager->tabs()) {
        if (!tab.isLoaded || !tab.internalPage.isEmpty())
            continue;
        // Kept-awake reasons (visible, PiP, sound, camera, assistant, ...) never sleep;
        // enforceExemptionsNow() wakes such tabs as soon as the reason starts.
        if (isTabExemptEntry(tab, /*forFreeze=*/true))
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
            if (tab.lifecycleState == LifecycleState::Dozing)
                dozingTabs.append(tab.id);
            else if (graceOver && m_freezer.isAvailable()
                && (tab.lifecycleState == LifecycleState::Awake || tab.lifecycleState == LifecycleState::Frozen))
                tabsToDoze.append(tab.id);
            break;

        case SleepLevel::Unload:
            // Measured from when the tab was hidden, not from when it froze. Upstream blockers
            // (typed text, a permission prompt, sound in the last minute, ...) keep it loaded and
            // frozen; the next sweep asks again.
            // A declined unload (smart resume couldn't keep the tab's state) waits out its
            // back-off frozen, instead of being thawed and asked again every sweep.
            if (hiddenMs >= sleep.unloadAfterMs && now >= m_discardRetryAfterMs.value(tab.id, 0)
                && !isTabExemptEntry(tab, /*forFreeze=*/false)) {
                quint32 const blockers = discardBlockersForTab(tab.id, DiscardReason::Inactivity);
                if (blockers == DiscardBlocker::None) {
                    m_lastDiscardBlockers.remove(tab.id);
                    tabsToDiscard.append(tab.id);
                    break;
                }
                m_lastDiscardBlockers.insert(tab.id, blockers);
            }
            [[fallthrough]];
        case SleepLevel::Freeze:
            if (tab.lifecycleState == LifecycleState::Frozen)
                frozenTabs.append(tab.id);
            else if (graceOver && m_freezer.isAvailable()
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

    // At most one memory.reclaim per sweep, and none while one is still running: each one can
    // take a while (zram compression), and many tabs often fall asleep in the same sweep.
    if (m_freezer.reclaimsInFlight() == 0) {
        bool started = false;
        for (int tid : frozenTabs) {
            if ((started = compressFrozen(tid, now)))
                break;
        }
        for (int tid : dozingTabs) {
            if (started)
                break;
            started = runDozeSqueeze(tid, now);
        }
    }

    for (int tid : tabsToDiscard)
        discardTabAsync(tid, DiscardReason::Inactivity);

    updateVisibleGuardTimer();
    recomputeStats();
}

int TabLifecycleManager::selectPsiDiscardCandidate(bool allowFreezeLastResort) const
{
    if (!m_tabManager)
        return -1;

    qint64 const now = currentTimeMs();
    // Oldest-hidden first, but (like upstream's TabDiscarder) a tab whose discard lets a process
    // exit goes before one whose processes all host other tabs too, which would free nothing.
    struct Best {
        int id { -1 };
        qint64 stamp { std::numeric_limits<qint64>::max() };
        void offer(int tabId, qint64 anchor)
        {
            if (anchor < stamp) {
                stamp = anchor;
                id = tabId;
            }
        }
    };
    Best unloadFrozenEnding;
    Best unloadFrozenAny;
    Best unloadAwakeEnding;
    Best unloadAwakeAny;
    Best freezeEnding;
    Best freezeAny;

    for (auto const& tab : m_tabManager->tabs()) {
        if (!tab.isLoaded || m_discardInFlightTabs.contains(tab.id) || now < m_discardRetryAfterMs.value(tab.id, 0))
            continue;
        if (isTabExemptEntry(tab, /*forFreeze=*/false))
            continue;
        qint64 const idleAnchor = tab.lastIdleSinceMs > 0 ? tab.lastIdleSinceMs : tab.lastActivatedMs;
        // Never a tab the user saw in the last 10 minutes (upstream uses the same 10 minutes).
        if ((now - idleAnchor) < kMinPsiHiddenMs)
            continue;
        if (tab.lifecycleState != LifecycleState::Frozen && tab.lifecycleState != LifecycleState::Awake)
            continue; // Dozing tabs are never unloaded for pressure
        ResolvedSleep const sleep = resolvedSleepForTab(tab.id);
        bool const isUnload = sleep.level == SleepLevel::Unload;
        bool const isFreeze = sleep.level == SleepLevel::Freeze;
        if (!isUnload && !(isFreeze && allowFreezeLastResort))
            continue; // Always awake and Doze: never
        if (discardBlockersForTab(tab.id, DiscardReason::MemoryPressure) != DiscardBlocker::None)
            continue;
        bool const endsAProcess = discardingEndsAProcessForTab(tab.id);
        if (isUnload) {
            if (tab.lifecycleState == LifecycleState::Frozen) {
                unloadFrozenAny.offer(tab.id, idleAnchor);
                if (endsAProcess)
                    unloadFrozenEnding.offer(tab.id, idleAnchor);
            } else {
                unloadAwakeAny.offer(tab.id, idleAnchor);
                if (endsAProcess)
                    unloadAwakeEnding.offer(tab.id, idleAnchor);
            }
        } else {
            freezeAny.offer(tab.id, idleAnchor);
            if (endsAProcess)
                freezeEnding.offer(tab.id, idleAnchor);
        }
    }

    // Freeze tabs come only after every "Unload after" tab is gone (Erik's Q1 answer).
    for (Best const* best : { &unloadFrozenEnding, &unloadFrozenAny, &unloadAwakeEnding, &unloadAwakeAny, &freezeEnding, &freezeAny }) {
        if (best->id >= 0)
            return best->id;
    }
    return -1;
}

void TabLifecycleManager::handleMemoryPressure(QString const& level, double avg10)
{
    auto* cfg = effectiveConfig();
    if (!m_tabManager || !cfg || !cfg->lifecycleEnabled() || !cfg->lifecyclePsiDiscard())
        return;

    qint64 const now = currentTimeMs();
    if (m_lastPsiAttemptMs > 0 && (now - m_lastPsiAttemptMs) < kPsiDiscardCooldownMs)
        return;

    // A trigger only says some task stalled on memory (often another program's build). Unload
    // only when the whole system is really short of memory.
    PressureSample const sample = m_psiMonitor.sample();
    double const available = sample.availableFraction();
    bool const short_ = sample.fullAvg10 > kPsiFullAvg10Threshold || available < kPsiLowAvailableFraction;
    if (!short_)
        return;
    bool const critical = sample.fullAvg10 > kPsiFullAvg10Threshold && available < kPsiCriticalAvailableFraction;

    int const candidateId = selectPsiDiscardCandidate(/*allowFreezeLastResort=*/critical);
    if (candidateId < 0)
        return;

    m_lastPsiAttemptMs = now;
    std::cerr << "ravel-shell: memory pressure (" << level.toStdString()
              << " avg10=" << avg10 << " full avg10=" << sample.fullAvg10
              << " available=" << static_cast<int>(available * 100.0) << "%"
              << (critical ? ", critical" : "") << ") unloading idle tab " << candidateId << "\n";
    discardTabAsync(candidateId, DiscardReason::MemoryPressure);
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
    return tab->webView->discardBlockers(reason);
}

quint32 TabLifecycleManager::keptAwakeBlockers(TabEntry const& tab) const
{
    if (!tab.isLoaded)
        return DiscardBlocker::None;
    quint32 mask = DiscardBlocker::CapturingAudio | DiscardBlocker::CapturingVideo
        | DiscardBlocker::UsingLocation | DiscardBlocker::OwnsAView;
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
        if (!ok || cur == m_sleepRuntime.end() || cur->dozeSinceMs != dozeSince)
            return;
        cur->lastSqueezeBytes = bytes;
        cur->refaultAtSqueeze = refault;
        ++cur->squeezeCount;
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
    if (rt.compressed || !m_freezer.isTabScopeFrozen(tabId))
        return false;
    if (!force) {
        if (rt.frozenSinceMs <= 0 || now - rt.frozenSinceMs < kCompressDelayMs)
            return false;
        // A tab woken in the last 5 minutes is likely to be woken again: don't make it page in.
        if (rt.lastWokeMs > 0 && now - rt.lastWokeMs < kCompressSkipIfWokenWithinMs)
            return false;
    }
    rt.compressed = true; // one attempt per freeze
    std::optional<quint64> const current = m_freezer.readMemoryCurrent(tabId);
    if (!current || *current == 0)
        return false;
    return m_freezer.startReclaim(tabId, *current);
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
    if (!m_tabManager)
        return false;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->isLoaded || !tab->internalPage.isEmpty() || isTabExemptEntry(*tab, /*forFreeze=*/true))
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
    if (!tab || isTabExemptEntry(*tab, /*forFreeze=*/false))
        return;
    if (reason != DiscardReason::UserRequest) {
        quint32 const blockers = discardBlockersForTab(tabId, reason);
        if (blockers != DiscardBlocker::None) {
            m_lastDiscardBlockers.insert(tabId, blockers);
            return;
        }
    } else {
        // The user asked: whatever kept automatic unloads back no longer applies.
        m_discardRetryAfterMs.remove(tabId);
    }

    // Pages must run to save where the user was: thaw before anything else.
    thawTabSync(tabId);

    if (!tab->webView || !tab->webView->hasLivePageView()) {
        finishDiscard(tabId, reason, DiscardPreparation::NothingToSave, DiscardSnapshot {});
        return;
    }

    // Smart resume (design §5.1): upstream's pages save their history state, Ravel captures media,
    // scroll and form fields, then finishDiscard() decides on a later event-loop turn.
    m_discardInFlightTabs.insert(tabId);
    m_discardInFlightSinceMs.insert(tabId, currentTimeMs());
    QPointer<RavelWebViewItem> view = tab->webView;
    view->beginDiscard(reason, [this, tabId, reason, view](DiscardPreparation preparation, DiscardSnapshot snap) {
        if (!m_discardInFlightTabs.contains(tabId)) {
            // Cancelled meanwhile (the tab was closed, woken or unloaded another way).
            if (view && (preparation == DiscardPreparation::Ready || preparation == DiscardPreparation::CaptureTimedOut))
                view->declineDiscard();
            return;
        }
        finishDiscard(tabId, reason, preparation, std::move(snap));
    });
}

void TabLifecycleManager::finishDiscard(int tabId, DiscardReason reason, DiscardPreparation preparation, DiscardSnapshot snapshot)
{
    m_discardInFlightTabs.remove(tabId);
    m_discardInFlightSinceMs.remove(tabId);
    m_lastDiscardPreparation.insert(tabId, static_cast<int>(preparation));
    if (!m_tabManager)
        return;
    auto const* cur = m_tabManager->tabById(tabId);
    RavelWebViewItem* view = cur ? cur->webView.data() : nullptr;
    bool const automatic = reason != DiscardReason::UserRequest;
    bool const upstreamReady = preparation == DiscardPreparation::Ready || preparation == DiscardPreparation::CaptureTimedOut;

    // Re-check full exemptions right before teardown: a tab that started playing audio, became
    // visible, entered PiP or became agent-active while its state was saved is spared (and not
    // refrozen: it has a reason to be awake).
    if (!cur || !cur->isLoaded || isTabExemptEntry(*cur, /*forFreeze=*/false)) {
        if (view)
            view->declineDiscard();
        return;
    }

    if (automatic) {
        // Upstream never said go (the tab was shown meanwhile, or its pages took too long), or the
        // page didn't answer Ravel's capture, so typed text and files waiting to upload are
        // unknown: keep it. A tab with nothing to save (no page, the start page) just unloads.
        if (preparation == DiscardPreparation::NotReady || preparation == DiscardPreparation::CaptureTimedOut) {
            declineDiscard(tabId, reason, DiscardBlocker::StateNotKept);
            return;
        }
        // A blocker that appeared meanwhile (typed text, a permission prompt), or files waiting to
        // be uploaded (chosen in a picker or dropped onto the page), keeps the tab loaded.
        quint32 const blockers = discardBlockersForTab(tabId, reason)
            | (snapshot.filesPending ? quint32(DiscardBlocker::FileSelected) : quint32(DiscardBlocker::None));
        if (blockers != DiscardBlocker::None) {
            declineDiscard(tabId, reason, blockers);
            return;
        }
    }

    // Upstream keeps the tab's sessionStorage, mute state and back/forward history. If it keeps
    // nothing, an automatic unload doesn't happen: the tab stays loaded and frozen. The user's own
    // "Unload tab" still works, with Ravel's snapshot only.
    if (view && upstreamReady && !view->keepDiscardState(snapshot)) {
        if (automatic) {
            declineDiscard(tabId, reason, DiscardBlocker::StateNotKept);
            return;
        }
        snapshot.kept.reset();
    } else if (view && !upstreamReady) {
        view->declineDiscard();
    }

    if (m_tabManager->discardTabWithSnapshot(tabId, std::move(snapshot))) {
        m_freezer.dissociateTab(tabId);
        m_lastDiscardBlockers.remove(tabId);
        m_discardRetryAfterMs.remove(tabId);
        if (reason == DiscardReason::MemoryPressure)
            m_lastPsiDiscardMs = currentTimeMs();
        recomputeStats();
        emit tabDiscardCompleted(tabId);
    }
}

void TabLifecycleManager::declineDiscard(int tabId, DiscardReason reason, quint32 why)
{
    Q_UNUSED(reason);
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
    bool refrozen = false;
    if (tab->isLoaded && !isTabExemptEntry(*tab, /*forFreeze=*/true) && m_freezer.isAvailable()) {
        SleepLevel const level = resolvedSleepForTab(tabId).level;
        if (level == SleepLevel::Freeze || level == SleepLevel::Unload) {
            refrozen = freezeTabNow(tabId);
            updateVisibleGuardTimer();
            recomputeStats();
        }
    }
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
    m_sweepTimer.stop();
    m_visibleGuardTimer.stop();
    m_psiMonitor.disarm();
    m_freezer.thawAll();
    // RAV-48: hand every tab scope back to systemd so none is left behind as an empty unit.
    m_freezer.releaseAllScopes();
    m_discardInFlightTabs.clear();
    m_discardInFlightSinceMs.clear();
}

}
