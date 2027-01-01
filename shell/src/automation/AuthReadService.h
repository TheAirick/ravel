#pragma once

#include "automation/AutomationServer.h"

#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <memory>
#include <vector>

namespace Ravel {

class RavelConfig;
class TabManager;

// Live-shell offscreen signed-in read engine (RAV-37).
// Creates short-lived offscreen HeadlessWebView instances bound to the live
// RavelWebApplication BrowsingSession (sharing real Space cookies/storage, never
// mapping any window, never stealing focus), enforces redirect & allowlist rules
// BEFORE body extraction, and destroys each view immediately after reading.
class AuthReadService final : public QObject, public AuthReadBackend {
    Q_OBJECT

public:
    static constexpr int kDefaultTimeoutMs = 15000;
    static constexpr int kMinTimeoutMs = 2000;
    static constexpr int kMaxTimeoutMs = 30000;
    static constexpr int kMaxConcurrentJobs = 4;
    static constexpr int kOpenVisibleLimitPerMinute = 3;
    static constexpr int kOpenVisibleLimitPerHour = 20;
    static constexpr qint64 kOpenVisibleMinuteWindowMs = 60 * 1000;
    static constexpr qint64 kOpenVisibleHourWindowMs = 60 * 60 * 1000;

    explicit AuthReadService(QObject* parent = nullptr);
    ~AuthReadService() override;

    void setConfig(RavelConfig* config);
    void setTabManager(TabManager* tabManager);

    void startAuthRead(AuthReadRequestParams const& params, CompletionCallback callback) override;
    std::function<bool()> deliveryGuard(AuthReadRequestParams const& params, QJsonObject const& result) const override;
    void handleOpenVisibleAsync(QString const& spaceQuery, QString const& rawUrl, CompletionCallback callback) override;
    QJsonObject handleSpaceAction(QString const& spaceQuery, QString const& action) override;

    void cancelAll() override;
    void flushPendingStartupReads();
    int activeJobCount() const { return static_cast<int>(m_jobs.size() + m_pendingStartupReads.size()); }
    void setOpenVisibleClockForTesting(std::function<qint64()> clockMs);
    void resetOpenVisibleRateLimitForTesting();

    bool reserveVisualPick();
    static QString buildAuthReadExtractScript(bool includeEmbedded, bool indexed = false);
    static QString buildReadinessProbeScript();
    static bool looksLikeLoadingShell(QString const& text);

private:
    struct ActiveJob;
    using JobPtr = std::shared_ptr<ActiveJob>;
    struct PendingStartupRead {
        AuthReadRequestParams params;
        CompletionCallback callback;
        QString spaceName;
        QString normalizedUrl;
        QString loginsMode;
    };

    bool resolveSpace(QString const& spaceQuery, QString& outId, QString& outName) const;
    bool surfaceUrlInSpace(
        QString const& spaceId,
        QString const& url,
        int* outTabId = nullptr,
        bool* outAttentionRequested = nullptr,
        bool activateInCurrentSpace = true);
    qint64 openVisibleNowMs() const;
    bool isOpenVisibleRateLimited();
    void recordOpenVisibleSuccess();
    static QJsonObject buildOpenVisibleRateLimitedJson(QString const& space, QString const& url);
    bool evaluateNavigationTarget(JobPtr job, QString const& targetUrl);
    void ensureDownloadGuardInstalled();
    void handleBlockedDownloadAttempt();
    void handlePrivateSessionReset();
    void startReadinessPolling(JobPtr job, int initialDelayMs, int intervalMs);
    void sendReadinessProbe(JobPtr job);
    void handleReadinessProbeResult(JobPtr job, QJsonObject const& probeObj);
    void triggerFullExtraction(JobPtr job, bool isFinalExtract);
    void handleInitialExtractionResult(JobPtr job, QString const& jsonPayload);
    void startCaptionTranscriptFetch(JobPtr job, QString const& trackUrl, int trackIndex, bool isSameOrigin);
    void pollCaptionTranscriptFetch(JobPtr job);
    bool surfaceSafeJobUrl(JobPtr job);
    void finishJobWithSuccess(JobPtr job);
    static void stopJob(JobPtr job, bool deferDeletion);
    void finishJob(JobPtr job, QJsonObject const& result);

    QPointer<RavelConfig> m_config;
    QPointer<TabManager> m_tabManager;
    QMetaObject::Connection m_configConn;
    QMetaObject::Connection m_tabManagerConn;
    std::vector<JobPtr> m_jobs;
    std::vector<PendingStartupRead> m_pendingStartupReads;
    uint64_t m_startupPolicyListenerId { 0 };
    quint64 m_nextTokenId { 1 };
    quint64 m_openVisibleGeneration { 0 };
    quint64 m_privateSessionGeneration { 0 };
    QVector<qint64> m_openVisibleOpenedAtMs;
    std::function<qint64()> m_openVisibleClockForTesting;
    bool m_downloadGuardInstalled { false };
};

}
