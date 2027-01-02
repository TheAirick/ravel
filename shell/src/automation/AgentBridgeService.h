#pragma once

#include "automation/AuthReadPolicy.h"
#include "automation/AutomationServer.h"
#include "automation/ResearchStore.h"
#include "model/AgentMode.h"

#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QTimer;

namespace Ravel {

class ResearchCall;
class AuthReadService;
class RavelConfig;
class RavelWebViewItem;
struct CrashLogEntry;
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
    static constexpr int kDefaultUploadArmTimeoutMs = 1000;
    static constexpr int kMaxWaitMs = 15000;
    static constexpr int kDefaultWaitMs = 5000;
    static constexpr int kMaxSnapshotElements = 500;
    static constexpr int kDefaultSnapshotElements = 200;
    static constexpr int kMaxScreenshotPngBytes = 2 * 1024 * 1024;
    static constexpr int kMaxAgentTabsPerSpace = 8;
    static constexpr int kMaxAgentTabsHardPerSpace = 40;
    static constexpr int kMaxAgentTabsTotal = 12;
    static constexpr int kMaxAgentTabsHardTotal = 60;
    static constexpr int kMaxAgentLiveViews = 4;
    static constexpr int kMaxLeftForUserTabs = 20;
    // How Frozen tabs are counted (RAV-146):
    // - Awake caps (8 per Space, 12 total) count TabManager::isTabAwake(id) (Active/Awake/Dozing
    //   loaded agent tabs, including any left-for-you tab temporarily woken for a read). Frozen
    //   and Discarded tabs are asleep and do not count toward the awake caps because frozen pages
    //   use 0% CPU and discard under normal lifecycle rules.
    // - Hard ceilings (40 per Space, 60 total) count every non-left agent-opened tab regardless
    //   of sleep state (Awake, Dozing, Frozen, Discarded), bounding resident frozen tabs per Space
    //   and globally. Left-for-you tabs stay outside the 40/60 ceilings under kMaxLeftForUserTabs.
    static constexpr int kAutoWakeTimeoutMs = 15000;
    static constexpr int kMinAutoWakeTimeoutMs = 2000;
    static constexpr int kMaxAutoWakeTimeoutMs = 30000;
    static constexpr int kHiddenScreenshotWaitMs = 1500;
    // RAV-49 live-tab DNS: a command waiting on a lookup answers this long before the client
    // gives up, and a command parked before it acted starts no later than kParkMarginMs before
    // that (and never more than kMaxParkMs after it arrived).
    static constexpr int kRespondMarginMs = 1000;
    static constexpr int kParkMarginMs = 3000;
    static constexpr int kMaxParkMs = 8000;
    static constexpr int kFallbackCommandBudgetMs = 15000;
    static constexpr int kMaxLookupRounds = 20;

    explicit AgentBridgeService(QObject* parent = nullptr);
    ~AgentBridgeService() override;

    void setConfig(RavelConfig* config);
    void setAuthReads(AuthReadService* service);
    void handleResearch(QJsonObject const&, CompletionCallback);
    // RAV-581: a sleeping tab whose address can be read signed out, without
    // waking it. Never true for a Private or Sandboxed Space's own tabs.
    bool canReadSignedOut(TabEntry const& tab) const;
    bool isSignedOutAddress(TabEntry const& tab, QString const& url) const;
    // What a read of this tab would use now.
    AgentMode currentAgentMode(TabEntry const& tab) const;
    bool canStartAsleep(QString const& spaceId, QString const& groupId, QString const& url) const;
    void insertAgentMode(QJsonObject& reply, int tabId) const;
    void setTabManager(TabManager* tabManager);
    void setLifecycleManager(TabLifecycleManager* lifecycleManager);
    void setAgentIdleTimeoutMsForTesting(int timeoutMs);

    void handleCommand(QString const& cmdType, QJsonObject const& cmdObj, CompletionCallback callback) override;
    std::function<bool()> deliveryGuard(QJsonObject const&) const override;
    void cancelAll() override;
    int pendingOpCount() const { return static_cast<int>(m_pendingOps.size()); }
    int busyTabCount() const { return static_cast<int>(m_busyTabs.size()); }

    // Run before waking the tab, for both simulated and native keys.
    static std::optional<QJsonObject> keyRefusal(QString const& keyName, QString const& tabUrl,
        QString const& spaceName, std::function<bool()> const& requestAttention)
    {
        if (!AuthReadPolicy::isAllowedAutomationKey(keyName)) {
            return AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("invalid_key"),
                QStringLiteral("Key '%1' is not in the safe allow-list.").arg(keyName),
                spaceName);
        }
        if (AuthReadPolicy::isLoginOrSsoUrl(tabUrl))
            return buildSignInRequiredJson(spaceName, tabUrl, requestAttention());
        return std::nullopt;
    }

    // Work parked until a host's DNS answer arrives (commands and in-op re-checks).
    int hostWaitCount() const { return static_cast<int>(m_hostWaits.size()); }
    // Caps how long a command may stay parked on a lookup (tests use a short cap).
    void setMaxParkMsForTesting(int ms);
    void setUploadArmTimeoutMsForTesting(int ms) { m_uploadArmTimeoutMsForTesting = ms; }
    void resetFolderCapForTesting()
    {
        m_createdFolders.clear();
        m_folderTotal = 0;
        m_openTimes.clear();
    }
    void resetReadCapForTesting() { m_research.resetChargesForTesting(); }

private:
    friend class ResearchCall;
    ResearchStore m_research;
    QPointer<AuthReadService> m_authReads;
    QSet<QObject*> m_presenting;
    struct PendingOp;
    struct ResolvedTarget;

    // RAV-49: work parked until every host it needs has a DNS answer (looked up off the GUI
    // thread). Exactly one of the callbacks runs.
    struct HostWait {
        int tabId { -1 };
        std::function<void()> onReady;   // every host has an answer, before the deadline
        std::function<void()> onTimeout; // the deadline passed first
        std::function<void()> onCancel;  // cancelAll()
        QTimer* timer { nullptr };
    };
    struct CommandBudget {
        QPointer<QObject> client;
        QPointer<QObject> job;
        bool hasClient { false };
        QElapsedTimer started;
        QDeadlineTimer respondBy; // answer before the client gives up
        QDeadlineTimer parkUntil; // last moment a parked command may still start
        int parkRounds { 0 };
        int member { -1 };
        bool needsControl { false };
        quint64 generation { 0 };
        quint64 document { 0 };
        int policyRevision { 0 };
    };
    // A live-tab policy check that may have to wait for a DNS answer.
    struct LiveTabCheck {
        int tabId { -1 };
        quint64 admission { 0 };
        QString spaceId;
        QString spaceName;
        std::function<QString()> url; // read again after every wait
        bool requireFullControl { false };
        std::function<bool()> paused;
        quint64 opId { 0 };     // when set: dropped if the op finished; the op's deadline applies
        QDeadlineTimer deadline; // used when opId == 0
        int attempts { 0 };
    };

    void runCommand(QString const& cmdType, QJsonObject const& originalCmd, CompletionCallback callback, CommandBudget budget);
    void dispatchCommand(QString const& cmdType, QJsonObject const& cmdObj, CompletionCallback callback);
    void whenHostsChecked(QStringList const& hosts, QDeadlineTimer deadline, HostWait wait);
    // Runs the live-tab policy check; if the host still needs a DNS answer, waits for it off
    // the GUI thread (up to the deadline) and checks again. `then` never sees
    // address_check_pending: it gets the real decision, or a `timeout` error decision.
    void checkLiveTabPolicy(LiveTabCheck check, std::function<void(PolicyDecision const&)> then);
    LiveTabCheck liveTabCheckFor(ResolvedTarget const& target, QString const& url, bool requireFullControl, quint64 opId, bool checkPaused = true);
    void withCommandDeadline(QDeadlineTimer deadline, std::function<void()> const& body);
    void withWakeContext(bool woke, QDeadlineTimer deadline, std::function<void()> const& body);
    QDeadlineTimer currentCommandDeadline() const;
    bool currentOpWoke() const { return m_currentOpWoke; }
    int effectiveWakeTimeoutMs(QDeadlineTimer deadline) const;
    int effectiveJsEvalTimeoutMs(bool woke) const;
    int effectiveJsEvalTimeoutMs() const { return effectiveJsEvalTimeoutMs(m_currentOpWoke); }
    bool hasPendingWakeOpForTab(int tabId) const;

    struct ResolvedTarget {
        bool ok { false };
        int tabId { -1 };
        QString spaceId;
        QString spaceName;
        QString tabUrl;
        QString expectedHost;
        quint64 admission { 0 };
        bool needsControl { false };
        bool userVisibleTab { false };
        std::optional<AgentMode> wakeMode; // Checked against the ceiling before it is set.
        QJsonObject errorJson;
    };

    RavelConfig* effectiveConfig() const;
    bool isTabAuthAllowed(int tabId, QString const& spaceId) const;
    bool canOpenAgentTabInSpace(QString const& spaceId) const;
    QString effectiveTabLoginsMode(int tabId, QString const& spaceId) const;
    std::optional<QJsonObject> resolveCommandSpace(RavelConfig const& config, QString const& query,
        QString& id, QString& name, bool exactId = false, bool checkResolved = true) const;
    bool resolveSpace(QString const& spaceQuery, QString& outId, QString& outName) const;
    // `hostCheck` = Syntactic for commands that never load or read the page (sleep_tab).
    // `requireAuthAllowed` = true for every command that reads, inspects, or interacts with page content.
    // `allowLeftForUser` = true ONLY for read/snapshot/screenshot; acting verbs leave it false (RAV-146).
    ResolvedTarget resolveTargetTab(QJsonObject const& cmdObj, bool requireFullControl, bool requireWebUrl, bool syntacticHostCheck = false, bool requireAuthAllowed = true, bool allowLeftForUser = false) const;
    enum class WakeOutcome {
        None,      // Already awake and live; no wake performed.
        Thawed,    // Frozen or dozing tab thawed quietly via wakeTabNow.
        Reloaded,  // Discarded agent-owned tab reloaded quietly via wakeTabInBackground.
        Recreated, // Crashed agent-owned tab recreated quietly via plain GET.
    };

    // Single shared wake entry point for all agent wakes (RAV-146 + RAV-151).
    // Caller must run all Access, Essentials, paused/taken-over, and auth checks BEFORE calling.
    // Enforces awake caps (8 per Space, 12 total) by sleeping the agent's LRU idle awake tab first.
    bool wakeTabForAgentOp(ResolvedTarget const& target, WakeOutcome& outOutcome, QJsonObject& outErrorJson);
    bool enforceAwakeCapsBeforeWake(int wakingTabId, QString const& wakingSpaceId, QString const& wakingSpaceName, QJsonObject& outErrorJson);
    std::optional<QJsonObject> checkAgentOpenCaps(QString const& spaceId, QString const& spaceName) const;
    void touchAgentTabUsage(int tabId);
    bool hasPendingOpForTab(int tabId) const;
    void ensureTabReadyForOp(
        ResolvedTarget const& target,
        CompletionCallback callback,
        std::function<void(RavelWebViewItem* view, CompletionCallback wrappedCallback)> onReady,
        QString const& navigateTo = {},
        bool allowSettledLoading = false);
    QJsonObject finishTask(QJsonObject const& command);
    void markTabAgentDriven(int tabId);
    bool requestCaptchaAttentionForSpace(QString const& spaceId, int tabId);
    bool requestAttentionForSpace(QString const& spaceId, int tabId, QString const& reason);
    // RAV-130: a page in the Automation Space asks for a sign-in or a code. Only the person can do that.
    bool requestSignInAttention(ResolvedTarget const& target);
    static QJsonObject buildSignInRequiredJson(QString const& spaceName, QString const& url, bool requested)
    {
        QJsonObject res = AuthReadPolicy::buildNeedsAttentionJson(
            QStringLiteral("login_required"), spaceName, url, url, false);
        if (requested)
            res.insert(QStringLiteral("attention_requested"), true);
        return res;
    }
    QJsonObject buildSignInRequiredJson(ResolvedTarget const& target);
    void addSignInNotice(QJsonObject& res, ResolvedTarget const& target, QString const& url, QString const& signInState);
    void removeTabFromLiveOrder(int tabId);
    void clearTabAgentTimer(int tabId);
    void clearAllAgentTimers();
    void syncConsoleCaptureForTab(int tabId);
    void syncConsoleCaptureAllTabs();

    void stopPendingOp(PendingOp& op);
    std::unique_ptr<PendingOp> takePendingOp(quint64 opId);
    void registerPendingOp(std::unique_ptr<PendingOp> op);
    void syncTabBusyState(int tabId);
    PendingOp* findOpById(quint64 opId) const;
    void finishOpById(quint64 opId, QJsonObject const& result);
    void revalidatePendingOps();
    void cancelOpsForTab(int tabId, QString const& reason, QString const& message, bool takenOver);

    void handleFolders(QJsonObject const&, bool create, CompletionCallback);
    // Keep the session budget even after a job exits and leaves its Pinned folders behind.
    QHash<QString, int> m_createdFolders;
    int m_folderTotal { 0 };
    void handleTabs(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleOpenTab(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleNavigate(QJsonObject const& cmdObj, CompletionCallback callback);
    QString whereToOpenInstead(QString const& url) const;
    void endResearchTab(TabEntry const& tab, bool close, QJsonObject const& cmdObj, CompletionCallback callback);
    void handleCloseTab(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleRead(QJsonObject const& cmdObj, CompletionCallback callback);
    void readLiveTab(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleSnapshot(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleScreenshot(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleConsole(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleCrashes(QJsonObject const& cmdObj, CompletionCallback callback);
    bool isCrashVisibleToAgent(CrashLogEntry const& entry) const;

    enum class Action { Click, Fill, Type, Upload, Key, KeyProbe };
    std::optional<QJsonObject> validateActionReply(quint64 opId, ResolvedTarget const& target, Action action, QString const& rawJson);
    void finishClickOrAction(quint64 opId, ResolvedTarget const& target, QJsonObject const& result);
    void finishActionSuccess(quint64 opId, ResolvedTarget const& target, Action action, QJsonObject const& obj,
        QString const& href, QString const& title, QString const& keyName);
    void evaluateAction(RavelWebViewItem* view, QString const& script, quint64 opId, ResolvedTarget const& target,
        quint64 navGenBefore, Action action, QString const& keyName = QString(), int typedLength = -1);

    void handleClick(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleFill(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleUpload(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleType(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleScroll(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleKey(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleWait(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleSplit(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleSwitchSpace(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleSleepTab(QJsonObject const& cmdObj, CompletionCallback callback);
    void handleLeaveForUser(QJsonObject const& cmdObj, CompletionCallback callback);
    bool sleepTabNow(int tabId);

    QPointer<RavelConfig> m_config;
    QPointer<TabManager> m_tabManager;
    QPointer<TabLifecycleManager> m_lifecycleManager;
    QHash<int, QTimer*> m_agentIdleTimers;
    QHash<int, quint64> m_agentTabLastUseSeq;
    quint64 m_agentTabUseSeq { 0 };
    QVector<int> m_agentLiveOrder;
    QSet<int> m_busyTabs;
    QList<qint64> m_openTimes;
    int m_agentIdleTimeoutMs { kDefaultAgentIdleMs };
    quint64 m_nextOpId { 1 };
    std::vector<std::unique_ptr<PendingOp>> m_pendingOps;
    QHash<quint64, HostWait> m_hostWaits;
    quint64 m_nextHostWaitId { 0 };
    QDeadlineTimer m_commandDeadline;
    int m_commandWakeTimeoutMs { kAutoWakeTimeoutMs };
    bool m_inCommand { false };
    bool m_currentOpWoke { false };
    int m_maxParkMsForTesting { -1 };
    int m_uploadArmTimeoutMsForTesting { -1 };
};

}
