#pragma once

#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <vector>

namespace Ravel {

class RavelConfig;
class TabManager;

struct AuthReadRequestParams {
    QString space;
    QString url;
    bool includeEmbedded { false };
    bool surfaceOnAuth { false };
    int maxChars { 0 };       // 0 = unbounded (up to response cap)
    int timeoutMs { 15000 };  // clamped to 2000..30000
};

// Live-shell offscreen signed-in read engine (RAV-37).
// Creates short-lived offscreen HeadlessWebView instances bound to the live
// RavelWebApplication BrowsingSession (sharing real Space cookies/storage, never
// mapping any window, never stealing focus), enforces redirect & allowlist rules
// BEFORE body extraction, and destroys each view immediately after reading.
class AuthReadService final : public QObject {
    Q_OBJECT

public:
    static constexpr int kDefaultTimeoutMs = 15000;
    static constexpr int kMinTimeoutMs = 2000;
    static constexpr int kMaxTimeoutMs = 30000;
    static constexpr int kMaxConcurrentJobs = 4;

    using CompletionCallback = std::function<void(QJsonObject const& result)>;

    explicit AuthReadService(QObject* parent = nullptr);
    ~AuthReadService() override;

    void setConfig(RavelConfig* config);
    void setTabManager(TabManager* tabManager);

    void startAuthRead(AuthReadRequestParams const& params, CompletionCallback callback);
    QJsonObject handleOpenVisible(QString const& spaceQuery, QString const& rawUrl);
    QJsonObject handleSpaceAction(QString const& spaceQuery, QString const& action);

    void cancelAll();
    int activeJobCount() const { return static_cast<int>(m_jobs.size()); }

    static QString buildAuthReadExtractScript(bool includeEmbedded);

private:
    struct ActiveJob;

    bool resolveSpace(QString const& spaceQuery, QString& outId, QString& outName, QString& outProfileKey) const;
    bool surfaceUrlInSpace(QString const& spaceId, QString const& url, int* outTabId = nullptr);
    void handleInitialExtractionResult(ActiveJob* job, QString const& jsonPayload);
    void startCaptionTranscriptFetch(ActiveJob* job, QString const& trackUrl, int trackIndex);
    void pollCaptionTranscriptFetch(ActiveJob* job);
    void finishJob(ActiveJob* job, QJsonObject const& result);

    QPointer<RavelConfig> m_config;
    QPointer<TabManager> m_tabManager;
    std::vector<std::unique_ptr<ActiveJob>> m_jobs;
    quint64 m_nextTokenId { 1 };
};

}
