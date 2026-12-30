#pragma once

#include "credentials/CredentialMatcher.h"
#include "credentials/CredentialTypes.h"
#include "credentials/SecretServiceClient.h"

#include <QElapsedTimer>
#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

namespace Ravel {

// Pluggable native password & TOTP autofill manager (QML singleton).
//
// Security guarantees:
// - NEVER writes passwords, TOTP seeds, or tokens to disk.
// - In-memory origin index stores ONLY non-secret metadata (5-minute TTL).
// - Linux Secret Service indexing uses direct QtDBus metadata-only SearchItems +
//   Properties.GetAll and NEVER invokes GetSecret / GetSecrets during indexing.
// - Actual secrets are fetched strictly on demand off the GUI thread after explicit
//   user selection, verified against the cached entry's hosts and active tab origin
//   in C++, delivered directly to the C++ web view fill callback, and wiped
//   immediately from memory.
// - NEVER logs usernames, passwords, TOTP codes, or raw CLI secret stdout.
class CredentialManager : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QVariantList availableProviders READ availableProviders NOTIFY providersChanged)
    Q_PROPERTY(QString activeProviderId READ activeProviderId NOTIFY providersChanged)
    Q_PROPERTY(QString activeProviderName READ activeProviderName NOTIFY providersChanged)
    Q_PROPERTY(QString autoDetectedProviderName READ autoDetectedProviderName NOTIFY providersChanged)
    Q_PROPERTY(QString providerStatusText READ providerStatusText NOTIFY providersChanged)
    Q_PROPERTY(bool indexing READ indexing NOTIFY indexingChanged)
    Q_PROPERTY(int indexedCount READ indexedCount NOTIFY indexUpdated)
    Q_PROPERTY(bool hasIndex READ hasIndex NOTIFY indexUpdated)
    Q_PROPERTY(QString lastIndexError READ lastIndexError NOTIFY indexUpdated)

public:
    static constexpr qint64 kDefaultIndexTtlMs = 5 * 60 * 1000; // 5 minutes
    static constexpr qint64 kDefaultFailureBackoffMs = 5000; // 5-second backoff on consecutive index failures

    using FillOutcome = CredentialFillOutcome;
    using FillDone = CredentialFillDone;
    // `fieldToken` names the frame the login box is in (see RavelWebViewItem::probeAutofillField), empty for the
    // page itself. `secret` is only there during the call.
    using FillTabCallback = std::function<void(
        int tabId,
        QString const& expectedOrigin,
        std::shared_ptr<CredentialSecret> secret,
        bool totpOnly,
        QString const& fieldKind,
        QString const& fieldToken,
        FillDone done)>;

    explicit CredentialManager(bool autoRefreshProviders, QObject* parent = nullptr);
    ~CredentialManager() override;

    static CredentialManager* instance();
    static CredentialManager* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    QVariantList availableProviders() const;
    QString activeProviderId() const { return m_activeProviderId; }
    QString activeProviderName() const { return m_activeProviderName; }
    QString autoDetectedProviderName() const { return m_autoDetectedProviderName; }
    QString providerStatusText() const { return m_providerStatusText; }
    bool indexing() const { return m_indexing; }
    int indexedCount() const { return static_cast<int>(m_cachedEntries.size()); }
    bool hasIndex() const { return m_hasIndex; }
    QString lastIndexError() const { return m_lastIndexError; }

    Q_INVOKABLE void refreshProviders();
    Q_INVOKABLE void refreshIndex();
    Q_INVOKABLE void queryForOrigin(QString const& url, int tabId);
    // The person asked again: looks for the password manager and asks it anew, whatever failed before
    // (queryForOrigin repeats a fresh failure for a few seconds instead). Answers with originQueryReady.
    Q_INVOKABLE void retryForOrigin(QString const& url, int tabId);
    Q_INVOKABLE void fillCredential(
        int tabId,
        QString const& origin,
        QString const& providerId,
        QString const& itemId,
        bool totpOnly = false,
        QString const& fieldKind = QString(),
        QString const& fieldToken = QString());

    Q_INVOKABLE bool isTabEligibleForAutofill(int tabId, QString const& url) const;
    Q_INVOKABLE static bool isOriginEligible(QString const& url);
    Q_INVOKABLE static QString displayHostForUrl(QString const& url);
    Q_INVOKABLE static QString displayNameForProvider(QString const& providerId);

    // Wired by TabManager so secrets flow strictly in C++ and never enter QML.
    void setFillTabCallback(FillTabCallback callback);
    void setIsTabSandboxedCallback(std::function<bool(int tabId)> callback);

    // Test & --verify-autofill isolation hooks (never touch real vaults or keyrings).
    void setTestProviderForTesting(std::shared_ptr<CredentialBackendInterface> provider);
    void setSecretServiceClientForTesting(std::shared_ptr<SecretServiceClient> client);
    void setSearchPathsForTesting(QStringList const& pathDirs);
    void setSecretServiceAvailableForTesting(std::optional<bool> available);
    void setIndexTtlMsForTesting(qint64 ttlMs);
    void setFailureBackoffMsForTesting(qint64 backoffMs);
    void clearTestingOverrides();
    bool workersIdleForTesting()
    {
        std::lock_guard lock(m_workerMutex);
        return m_activeWorkers == 0;
    }
    int cachedEntryCountForTesting() const { return static_cast<int>(m_cachedEntries.size()); }

signals:
    void providersChanged();
    void indexingChanged();
    void indexUpdated();
    void originQueryReady(int tabId, QString const& origin, QVariantList entries, QString const& statusMessage);
    void autofillSucceeded(int tabId, QString const& displayHost, bool totpOnly);
    void autofillFailed(int tabId, QString const& errorMessage);
    void autofillAborted(int tabId, QString const& reason);

private slots:
    void onSessionLocked(bool locked)
    {
        if (locked)
            invalidateIndex(true);
    }

private:
    struct PendingOriginQuery {
        int tabId { -1 };
        ParsedAutofillOrigin origin;
    };

    static QVector<DetectedCredentialProvider> detectProvidersSnapshot(
        QStringList const& pathDirs,
        bool secretServiceBusRegistered,
        QString const& keepassxcDbPath);

    void applyDetectedProviders(QVector<DetectedCredentialProvider> providers);
    void recomputeActiveProvider(bool forceEmit = false);
    bool isCacheFreshForActiveProvider() const;
    void answerOriginQueryFromCache(PendingOriginQuery const& query);
    void flushPendingOriginQueries(QString const& errorStatus);
    QString programPathForProvider(QString const& providerId) const;
    std::optional<CredentialEntry> findVerifiedCachedEntry(
        QString const& providerId,
        QString const& itemId,
        ParsedAutofillOrigin const& origin) const;
    void invalidateIndex(bool cancelPending);
    void finishIndex(quint64 gen, bool ok, QVector<CredentialEntry> entries, QString error);
    void spawnBackgroundWorker(std::function<void()> task, std::function<void()> onFailure);

    QVector<DetectedCredentialProvider> m_providers;
    QString m_activeProviderId { QStringLiteral("none") };
    QString m_activeProviderName { QStringLiteral("Off") };
    QString m_autoDetectedProviderId;
    QString m_autoDetectedProviderName;
    QString m_providerStatusText { QStringLiteral("Checking installed password managers...") };

    bool m_providersRefreshing { false };
    bool m_pendingRefreshIndex { false };
    bool m_indexing { false };
    bool m_hasIndex { false };
    bool m_lastIndexFailed { false };
    QString m_indexedProviderId;
    QVector<CredentialEntry> m_cachedEntries;
    QString m_lastIndexError;
    QElapsedTimer m_indexAgeTimer;
    QElapsedTimer m_lastIndexFailureTimer;
    qint64 m_indexTtlMs { kDefaultIndexTtlMs };
    qint64 m_failureBackoffMs { kDefaultFailureBackoffMs };
    QVector<PendingOriginQuery> m_pendingQueries;

    quint64 m_providerGen { 0 };
    quint64 m_indexGen { 0 };
    quint64 m_providerEpoch { 0 }; // Changes on provider replacement, not a routine index refresh.

    FillTabCallback m_fillTabCallback;
    std::function<bool(int tabId)> m_isTabSandboxedCallback;
    std::shared_ptr<CredentialBackendInterface> m_testProvider;
    std::shared_ptr<SecretServiceClient> m_secretServiceClientOverride;
    std::optional<QStringList> m_searchPathsOverride;
    std::optional<bool> m_secretServiceAvailableOverride;

    std::shared_ptr<std::atomic<bool>> m_alive { std::make_shared<std::atomic<bool>>(true) };
    std::mutex m_workerMutex;
    std::condition_variable m_workerCv;
    int m_activeWorkers { 0 };
};

}
