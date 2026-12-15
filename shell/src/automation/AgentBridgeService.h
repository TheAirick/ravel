#pragma once

#include "automation/AutomationServer.h"

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>
#include <vector>

class QTimer;

namespace Ravel {

class RavelConfig;
class RavelWebViewItem;
class TabLifecycleManager;
class TabManager;
struct TabEntry;

// Interactive live-shell Agent Bridge (RAV-11b).
// Enforces global `automation.enabled == true`, per-Space trust (`read-only` vs `full-control`),
// `allowed_domains` (HTTPS-only remote or loopback), per-tab user Pause / Take Over, CAPTCHA
// detection, sensitive input redaction, origin-isolated console logs, and TabLifecycleManager
// wake/sleep integration.
class AgentBridgeService final : public QObject, public AgentBridgeBackend {
    Q_OBJECT

public:
    static constexpr int kDefaultAgentIdleMs = 30000;
    static constexpr int kMaxWaitMs = 15000;
    static constexpr int kDefaultWaitMs = 5000;
    static constexpr int kMaxSnapshotElements = 500;
    static constexpr int kDefaultSnapshotElements = 200;
    static constexpr int kMaxScreenshotPngBytes = 2 * 1024 * 1024;
    static constexpr int kMaxAgentTabsPerSpace = 8;
    static constexpr int kMaxAgentTabsTotal = 12;
    static constexpr int kMaxAgentLiveViews = 4;
    static constexpr int kAutoWakeTimeoutMs = 10000;
    static constexpr int kHiddenScreenshotWaitMs = 1500;

    explicit AgentBridgeService(QObject* parent = nullptr);
    ~AgentBridgeService() override;

    void setConfig(RavelConfig* config);
    void setTabManager(TabManager* tabManager);
    void setLifecycleManager(TabLifecycleManager* lifecycleManager);
    void setAgentIdleTimeoutMsForTesting(int timeoutMs);

    void handleCommand(QString const& cmdType, QJsonObject const& cmdObj, CompletionCallback callback) override;
    void cancelAll() override;
    int pendingOpCount() const { return static_cast<int>(m_pendingOps.size()); }
    int busyTabCount() const { return static_cast<int>(m_busyTabs.size()); }

    static bool isSupportedCommand(QString const& cmdType);

    int hostLookupWaitCount() const { return static_cast<int>(m_hostLookupWaits.size()); }

private:
    struct PendingOp;

    // A command parked while the hosts it needs are resolved off the GUI thread.
    struct HostLookupWait {
        QString cmdType;
        QJsonObject cmdObj;
        CompletionCallback callback;
    };
    QStringList liveHostsToCheck(RavelConfig const* cfg, QJsonObject const& cmdObj) const;
    void dispatchCommand(QString const& cmdType, QJsonObject const& cmdObj, CompletionCallback callback);

    struct ResolvedTarget {
        bool ok { false };
        int tabId { -1 };
        QString spaceId;
        QString spaceName;
        QString tabUrl;
        QString expectedHost;
        bool userVisibleTab { false };
        QJsonObject errorJson;
    };

    RavelConfig* effectiveConfig() const;
    bool resolveSpace(QString const& spaceQuery, QString& outId, QString& outName) const;
    ResolvedTarget resolveTargetTab(QJsonObject const& cmdObj, bool requireFullControl, bool requireWebUrl) const;
    void ensureTabReadyForOp(
        ResolvedTarget const& target,
        CompletionCallback callback,
        std::function<void(RavelWebViewItem* view, CompletionCallback wrappedCallback)> onReady);
    void markTabAgentDriven(int tabId);
    void removeTabFromLiveOrder(int tabId);
    void clearTabAgentTimer(int tabId);
    void clearAllAgentTimers();
    void syncConsoleCaptureForTab(int tabId);
    void syncConsoleCaptureAllTabs();

    void registerPendingOp(std::unique_ptr<PendingOp> op);
    void syncTabBusyState(int tabId);
    PendingOp* findOpById(quint64 opId) const;
    void finishOpById(quint64 opId, QJsonObject const& result);
    void cancelOpsForTab(int tabId, QString const& reason, QString const& message, bool takenOver);

    void handleTabs(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleOpenTab(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleNavigate(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleCloseTab(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleRead(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleSnapshot(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleScreenshot(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleConsole(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleClick(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleFill(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleType(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleKey(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleWait(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleSplit(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleSwitchSpace(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleSleepTab(QJsonObject const& cmdObj, CompletionCallback callback);

    QPointer<RavelConfig> m_config;
    QPointer<TabManager> m_tabManager;
    QPointer<TabLifecycleManager> m_lifecycleManager;
    QHash<int, QTimer*> m_agentIdleTimers;
    QVector<int> m_agentLiveOrder;
    QSet<int> m_busyTabs;
    int m_agentIdleTimeoutMs { kDefaultAgentIdleMs };
    quint64 m_nextOpId { 1 };
    std::vector<std::unique_ptr<PendingOp>> m_pendingOps;
    QHash<quint64, HostLookupWait> m_hostLookupWaits;
    quint64 m_nextHostLookupWaitId { 0 };
};

}
