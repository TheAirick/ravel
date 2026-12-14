#include "lifecycle/TabLifecycleManager.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "media/MediaController.h"
#include "model/TabManager.h"

#include <QDateTime>
#include <QJSEngine>

#include <algorithm>
#include <iostream>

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
    connect(&m_freezer, &CgroupFreezer::pidFrozenChanged, this, &TabLifecycleManager::handlePidFrozenChanged);
    connect(&m_psiMonitor, &PsiMemoryMonitor::psiAvailableChanged, this, &TabLifecycleManager::psiAvailableChanged);
    connect(&m_psiMonitor, &PsiMemoryMonitor::memoryPressureTriggered, this, &TabLifecycleManager::handleMemoryPressure);
}

TabLifecycleManager::~TabLifecycleManager()
{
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

    for (auto it = m_webViewPidConns.constBegin(); it != m_webViewPidConns.constEnd(); ++it)
        QObject::disconnect(it.value());
    m_webViewPidConns.clear();

    if (m_tabManager)
        m_tabManager->setBeforeTabWakeCallback(nullptr);
}

void TabLifecycleManager::bind(TabManager* tabManager, MediaController* mediaController, RavelConfig* config)
{
    disconnectAllBindings();
    m_freezer.thawAll();
    m_discardInFlightTabs.clear();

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
                    QObject::disconnect(it.value());
                    m_webViewPidConns.erase(it);
                }
                m_freezer.dissociateTab(tabId);
                m_discardInFlightTabs.remove(tabId);
                recomputeStats();
            }));

        m_managerConns.append(connect(m_tabManager, &TabManager::tabClosed, this,
            [this](int tabId) {
                if (auto it = m_webViewPidConns.find(tabId); it != m_webViewPidConns.end()) {
                    QObject::disconnect(it.value());
                    m_webViewPidConns.erase(it);
                }
                m_freezer.dissociateTab(tabId);
                m_discardInFlightTabs.remove(tabId);
                recomputeStats();
            }));

        m_managerConns.append(connect(m_tabManager, &TabManager::tabUnloaded, this,
            [this](int tabId) {
                m_freezer.dissociateTab(tabId);
                m_discardInFlightTabs.remove(tabId);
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

        for (auto const& tab : m_tabManager->tabs()) {
            if (tab.webView)
                connectTabWebView(tab.id, tab.webView);
        }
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
        QObject::disconnect(it.value());
        m_webViewPidConns.erase(it);
    }
    if (!view)
        return;

    QPointer<RavelWebViewItem> safeView(view);
    m_webViewPidConns.insert(tabId, connect(view, &RavelWebViewItem::webContentPidChanged, this, [this, tabId, safeView]() {
        if (safeView)
            syncTabWebContentPid(tabId, safeView.data());
    }));
    syncTabWebContentPid(tabId, view);
}

void TabLifecycleManager::syncTabWebContentPid(int tabId, RavelWebViewItem* view)
{
    if (!view)
        return;
    qint64 const pid = view->webContentPid();
    if (pid > 1) {
        m_freezer.associateTabWithPid(tabId, static_cast<pid_t>(pid));
        if (m_tabManager) {
            if (auto const* tab = m_tabManager->tabById(tabId); tab && tab->lifecycleState == LifecycleState::Frozen) {
                // If process swapped (cross-site navigation or crash restart), mark tab awake again.
                if (!m_freezer.isPidFrozen(static_cast<pid_t>(pid)))
                    m_tabManager->setTabLifecycleState(tabId, tab->isActive ? LifecycleState::Active : LifecycleState::Awake);
            }
        }
    } else {
        m_freezer.dissociateTab(tabId);
    }
    recomputeStats();
}

void TabLifecycleManager::syncConfigToMonitors()
{
    auto* cfg = effectiveConfig();
    if (!cfg)
        return;

    bool const enabled = cfg->lifecycleEnabled();
    if (!enabled) {
        m_freezer.clearAllFreezeEligibility();
        m_freezer.thawAll();
        if (m_tabManager) {
            for (auto const& tab : m_tabManager->tabs()) {
                if (tab.lifecycleState == LifecycleState::Frozen && tab.isLoaded) {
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
    m_freezer.thawTab(tabId);
    if (m_tabManager) {
        if (auto const* tab = m_tabManager->tabById(tabId); tab && tab->lifecycleState == LifecycleState::Frozen) {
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
    bool const exemptPinned = cfg ? cfg->lifecycleExemptPinned() : true;
    bool const exemptAudio = cfg ? cfg->lifecycleExemptAudio() : true;

    if (exemptPinned && (tab.isPinned || tab.isEssential || !tab.groupId.isEmpty()))
        return true;

    if (exemptAudio) {
        if (tab.isAudible)
            return true;
        if (m_mediaController && m_mediaController->isPlaying() && m_mediaController->mediaTabId() == tab.id)
            return true;
    }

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

    QVector<int> toThaw;
    for (auto const& tab : m_tabManager->tabs()) {
        if (!isTabExemptEntry(tab, /*forFreeze=*/true))
            continue;
        if (m_freezer.isTabFreezeEligible(tab.id))
            m_freezer.setTabFreezeEligible(tab.id, false);
        if (tab.lifecycleState == LifecycleState::Frozen
            || m_freezer.isPidFreezeRequested(m_freezer.pidForTab(tab.id))
            || m_freezer.isTabPidFrozen(tab.id))
            toThaw.append(tab.id);
    }
    for (int tid : toThaw)
        thawTabSync(tid);
}

void TabLifecycleManager::handlePidFrozenChanged(qint64 pid, bool frozen)
{
    if (!m_tabManager || pid <= 1)
        return;

    pid_t const targetPid = static_cast<pid_t>(pid);
    QSet<int> const tabIds = m_freezer.tabsForPid(targetPid);
    for (int tid : tabIds) {
        auto const* tab = m_tabManager->tabById(tid);
        if (!tab || !tab->isLoaded)
            continue;
        // Re-check synchronous in-memory freeze state (NOT cgroup.events, which flips
        // asynchronously for multi-threaded WebContent) so a nested thaw triggered by
        // signals on a shared PID never leaves a sibling marked Frozen.
        bool const currentlyFrozen = frozen && m_freezer.isPidFreezeRequested(targetPid);
        if (currentlyFrozen) {
            if (!isTabExemptEntry(*tab, /*forFreeze=*/true)) {
                m_tabManager->setTabLifecycleState(tid, LifecycleState::Frozen);
                if (!m_freezer.isPidFreezeRequested(targetPid)) {
                    auto const* refreshed = m_tabManager->tabById(tid);
                    if (refreshed && refreshed->isLoaded && refreshed->lifecycleState == LifecycleState::Frozen)
                        m_tabManager->setTabLifecycleState(tid, refreshed->isActive ? LifecycleState::Active : LifecycleState::Awake);
                }
            }
        } else if (tab->lifecycleState == LifecycleState::Frozen) {
            m_tabManager->setTabLifecycleState(tid, tab->isActive ? LifecycleState::Active : LifecycleState::Awake);
        }
    }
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

    if (tab->webView && m_freezer.pidForTab(tabId) <= 1)
        syncTabWebContentPid(tabId, tab->webView);

    pid_t const pid = m_freezer.pidForTab(tabId);
    if (pid <= 1)
        return false;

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
    discardTabAsync(tabId, /*isPsiDiscard=*/false);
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
    qint64 const discardMs = discardThresholdMs(cfg->lifecycleDiscardAfter());

    QVector<int> tabsToFreeze;
    QVector<int> tabsToDiscard;

    for (auto const& tab : m_tabManager->tabs()) {
        if (!tab.isLoaded || !tab.internalPage.isEmpty())
            continue;
        qint64 const idleAnchor = tab.lastIdleSinceMs > 0 ? tab.lastIdleSinceMs : tab.lastActivatedMs;
        qint64 const idleMs = std::max<qint64>(0, now - idleAnchor);

        // Stage 2 (long-idle discard) takes precedence once idle >= discard_after.
        if (discardMs > 0 && idleMs >= discardMs && !isTabExemptEntry(tab, /*forFreeze=*/false)) {
            tabsToDiscard.append(tab.id);
            continue;
        }

        // Stage 1 (kernel freeze) when idle >= freeze_after.
        if (freezeMs > 0 && m_freezer.isAvailable() && idleMs >= freezeMs
            && tab.lifecycleState == LifecycleState::Awake
            && !isTabExemptEntry(tab, /*forFreeze=*/true)) {
            tabsToFreeze.append(tab.id);
        }
    }

    for (int tid : tabsToFreeze) {
        if (auto const* tab = m_tabManager->tabById(tid); tab && tab->webView && m_freezer.pidForTab(tid) <= 1)
            syncTabWebContentPid(tid, tab->webView);
        m_freezer.setTabFreezeEligible(tid, true);
    }

    for (int tid : tabsToDiscard)
        discardTabAsync(tid, /*isPsiDiscard=*/false);

    recomputeStats();
}

int TabLifecycleManager::selectPsiDiscardCandidate() const
{
    if (!m_tabManager)
        return -1;

    qint64 const now = currentTimeMs();
    int bestFrozenId = -1;
    qint64 bestFrozenStamp = std::numeric_limits<qint64>::max();
    int bestAwakeId = -1;
    qint64 bestAwakeStamp = std::numeric_limits<qint64>::max();

    for (auto const& tab : m_tabManager->tabs()) {
        if (m_discardInFlightTabs.contains(tab.id))
            continue;
        if (isTabExemptEntry(tab, /*forFreeze=*/false))
            continue;
        qint64 const idleAnchor = tab.lastIdleSinceMs > 0 ? tab.lastIdleSinceMs : tab.lastActivatedMs;
        // Avoid discarding a tab the user just left moments ago unless it is already frozen.
        if (tab.lifecycleState != LifecycleState::Frozen && (now - idleAnchor) < kMinPsiDiscardIdleMs)
            continue;
        if (tab.lifecycleState == LifecycleState::Frozen) {
            if (idleAnchor < bestFrozenStamp) {
                bestFrozenStamp = idleAnchor;
                bestFrozenId = tab.id;
            }
        } else if (tab.lifecycleState == LifecycleState::Awake) {
            if (idleAnchor < bestAwakeStamp) {
                bestAwakeStamp = idleAnchor;
                bestAwakeId = tab.id;
            }
        }
    }

    return bestFrozenId >= 0 ? bestFrozenId : bestAwakeId;
}

void TabLifecycleManager::handleMemoryPressure(QString const& level, double avg10)
{
    auto* cfg = effectiveConfig();
    if (!m_tabManager || !cfg || !cfg->lifecycleEnabled() || !cfg->lifecyclePsiDiscard())
        return;

    int const candidateId = selectPsiDiscardCandidate();
    if (candidateId < 0)
        return;

    std::cerr << "ravel-shell: PSI memory pressure (" << level.toStdString()
              << " avg10=" << avg10 << ") discarding idle tab " << candidateId << "\n";
    discardTabAsync(candidateId, /*isPsiDiscard=*/true);
}

void TabLifecycleManager::discardTabAsync(int tabId, bool isPsiDiscard)
{
    if (!m_tabManager || tabId < 0 || m_discardInFlightTabs.contains(tabId))
        return;

    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || isTabExemptEntry(*tab, /*forFreeze=*/false))
        return;

    // Synchronously thaw BEFORE capturing Stage-2 snapshot or tearing down WebContent!
    thawTabSync(tabId);

    auto applyDiscard = [this, tabId, isPsiDiscard](DiscardSnapshot snap) {
        m_discardInFlightTabs.remove(tabId);
        if (!m_tabManager)
            return;
        auto const* cur = m_tabManager->tabById(tabId);
        // Re-check full exemptions right before teardown so a tab that started playing audio,
        // became pinned/essential/foldered, entered PiP, became agentActive, or became visible
        // during the <=250 ms snapshot window is spared.
        if (!cur || isTabExemptEntry(*cur, /*forFreeze=*/false))
            return;
        if (m_tabManager->discardTabWithSnapshot(tabId, std::move(snap))) {
            m_freezer.dissociateTab(tabId);
            if (isPsiDiscard)
                m_lastPsiDiscardMs = currentTimeMs();
            recomputeStats();
            emit tabDiscardCompleted(tabId);
        }
    };

    if (tab->webView && tab->webView->hasLivePageView()) {
        m_discardInFlightTabs.insert(tabId);
        tab->webView->captureDiscardSnapshot(
            [this, applyDiscard = std::move(applyDiscard)](DiscardSnapshot snap) mutable {
                // Defer teardown onto the next Qt event loop turn so we NEVER destroy LibWebView's
                // ViewImplementation synchronously from inside its own on_received_js_console_result AK::Function!
                QTimer::singleShot(0, this, [applyDiscard = std::move(applyDiscard), snap = std::move(snap)]() mutable {
                    applyDiscard(std::move(snap));
                });
            },
            /*timeoutMs=*/250);
    } else {
        applyDiscard(DiscardSnapshot {});
    }
}

void TabLifecycleManager::recomputeStats()
{
    int frozen = 0;
    int discarded = 0;
    if (m_tabManager) {
        for (auto const& tab : m_tabManager->tabs()) {
            if (!tab.internalPage.isEmpty())
                continue;
            if (tab.lifecycleState == LifecycleState::Frozen)
                ++frozen;
            else if (tab.lifecycleState == LifecycleState::Discarded || !tab.isLoaded)
                ++discarded;
        }
    }
    if (m_frozenTabCount != frozen || m_discardedTabCount != discarded) {
        m_frozenTabCount = frozen;
        m_discardedTabCount = discarded;
        emit statsChanged();
    }
}

void TabLifecycleManager::thawAllAndShutdown()
{
    m_sweepTimer.stop();
    m_psiMonitor.disarm();
    m_freezer.thawAll();
    m_discardInFlightTabs.clear();
}

}
