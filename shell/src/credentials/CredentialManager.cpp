#ifdef RAVEL_HAS_QT_DBUS
#include <QDBusConnection>
#endif
#include "credentials/CredentialManager.h"

#include "config/RavelConfig.h"
#include "credentials/CredentialBackends.h"

#include <QFileInfo>
#include <QJSEngine>
#include <QMetaObject>
#include <QPointer>

#include <thread>

namespace Ravel {

namespace {

// Auto-detection priority: 1Password > Bitwarden > KeePassXC > Linux Secret Store > pass.
QStringList const& autoPriorityOrder()
{
    static QStringList const kOrder = {
        QStringLiteral("1password"),
        QStringLiteral("bitwarden"),
        QStringLiteral("keepassxc"),
        QStringLiteral("secret-service"),
        QStringLiteral("pass"),
    };
    return kOrder;
}

}

CredentialManager::CredentialManager(bool autoRefreshProviders, QObject* parent)
    : QObject(parent)
{
#ifdef RAVEL_HAS_QT_DBUS
    QDBusConnection::systemBus().connect("org.freedesktop.login1", "/org/freedesktop/login1",
        "org.freedesktop.login1.Manager", "PrepareForSleep", this, SLOT(onSessionLocked(bool)));
    QDBusConnection::sessionBus().connect({}, {}, "org.freedesktop.ScreenSaver",
        "ActiveChanged", this, SLOT(onSessionLocked(bool)));
#endif
    if (auto* cfg = RavelConfig::instance()) {
        connect(cfg, &RavelConfig::configChanged, this, [this]() {
            recomputeActiveProvider(/*forceEmit=*/false);
        });
    }

    if (autoRefreshProviders)
        refreshProviders();
    else
        recomputeActiveProvider(/*forceEmit=*/false);
}

CredentialManager::~CredentialManager()
{
    m_alive->store(false, std::memory_order_release);
    std::unique_lock<std::mutex> lock(m_workerMutex);
    m_workerCv.wait(lock, [this]() { return m_activeWorkers == 0; });
}

CredentialManager* CredentialManager::instance()
{
    static CredentialManager* s_instance = new CredentialManager(true, nullptr);
    return s_instance;
}

CredentialManager* CredentialManager::create(QQmlEngine* qmlEngine, QJSEngine* jsEngine)
{
    Q_UNUSED(qmlEngine);
    Q_UNUSED(jsEngine);
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

bool CredentialManager::isOriginEligible(QString const& url)
{
    return CredentialMatcher::isOriginEligible(url);
}

QString CredentialManager::displayHostForUrl(QString const& url)
{
    return CredentialMatcher::displayHostForUrl(url);
}

QString CredentialManager::displayNameForProvider(QString const& providerId)
{
    if (providerId == QStringLiteral("auto"))
        return QStringLiteral("Auto");
    if (providerId == QStringLiteral("1password"))
        return QStringLiteral("1Password");
    if (providerId == QStringLiteral("secret-service"))
        return QStringLiteral("Linux Secret Store");
    if (providerId == QStringLiteral("bitwarden"))
        return QStringLiteral("Bitwarden");
    if (providerId == QStringLiteral("keepassxc"))
        return QStringLiteral("KeePassXC");
    if (providerId == QStringLiteral("pass"))
        return QStringLiteral("pass");
    if (providerId == QStringLiteral("none"))
        return QStringLiteral("Off");
    return providerId;
}

QVariantList CredentialManager::availableProviders() const
{
    QVariantList out;
    out.reserve(m_providers.size());
    for (DetectedCredentialProvider const& p : m_providers)
        out.append(p.toVariantMap());
    return out;
}

void CredentialManager::setFillTabCallback(FillTabCallback callback)
{
    m_fillTabCallback = std::move(callback);
}

void CredentialManager::setIsTabSandboxedCallback(std::function<bool(int tabId)> callback)
{
    m_isTabSandboxedCallback = std::move(callback);
}

bool CredentialManager::isTabEligibleForAutofill(int tabId, QString const& url) const
{
    if (m_isTabSandboxedCallback && tabId >= 0 && m_isTabSandboxedCallback(tabId))
        return false;
    return isOriginEligible(url);
}

void CredentialManager::invalidateIndex(bool cancelPending)
{
    ++m_indexGen;
    ++m_providerEpoch;
    bool const wasIndexing = m_indexing;
    m_indexing = false;
    m_hasIndex = false;
    m_lastIndexFailed = false;
    m_lastIndexFailureTimer.invalidate();
    m_indexedProviderId.clear();
    m_cachedEntries.clear();
    m_lastIndexError.clear();
    if (cancelPending) {
        m_pendingRefreshIndex = false;
        flushPendingOriginQueries(QStringLiteral("Password manager changed. Try again."));
    }
    if (wasIndexing)
        emit indexingChanged();
    emit indexUpdated();
}

void CredentialManager::setTestProviderForTesting(std::shared_ptr<CredentialBackendInterface> provider)
{
    m_testProvider = std::move(provider);
    ++m_providerGen;
    m_providersRefreshing = false;
    invalidateIndex(/*cancelPending=*/true);

    if (m_testProvider) {
        DetectedCredentialProvider p;
        p.id = m_testProvider->providerId();
        p.name = m_testProvider->providerName();
        p.program = QStringLiteral("test-provider");
        p.available = true;
        p.statusText = QStringLiteral("%1 ready").arg(p.name);
        m_providers = { p };
    } else {
        m_providers.clear();
    }
    recomputeActiveProvider(/*forceEmit=*/true);
}

void CredentialManager::setSecretServiceClientForTesting(std::shared_ptr<SecretServiceClient> client)
{
    m_secretServiceClientOverride = std::move(client);
    invalidateIndex(/*cancelPending=*/true);
    refreshProviders();
}

void CredentialManager::setSearchPathsForTesting(QStringList const& pathDirs)
{
    m_searchPathsOverride = pathDirs;
    refreshProviders();
}

void CredentialManager::setSecretServiceAvailableForTesting(std::optional<bool> available)
{
    m_secretServiceAvailableOverride = available;
    refreshProviders();
}

void CredentialManager::setIndexTtlMsForTesting(qint64 ttlMs)
{
    m_indexTtlMs = ttlMs > 0 ? ttlMs : kDefaultIndexTtlMs;
}

void CredentialManager::setFailureBackoffMsForTesting(qint64 backoffMs)
{
    m_failureBackoffMs = backoffMs >= 0 ? backoffMs : kDefaultFailureBackoffMs;
}

void CredentialManager::clearTestingOverrides()
{
    m_testProvider.reset();
    m_secretServiceClientOverride.reset();
    m_searchPathsOverride.reset();
    m_secretServiceAvailableOverride.reset();
    m_indexTtlMs = kDefaultIndexTtlMs;
    m_failureBackoffMs = kDefaultFailureBackoffMs;
    ++m_providerGen;
    m_providersRefreshing = false;
    invalidateIndex(/*cancelPending=*/true);
    recomputeActiveProvider(/*forceEmit=*/true);
}

void CredentialManager::spawnBackgroundWorker(std::function<void()> task, std::function<void()> onFailure)
{
    {
        std::lock_guard<std::mutex> lock(m_workerMutex);
        ++m_activeWorkers;
    }
    std::thread([this, fn = std::move(task), onFailure = std::move(onFailure)]() mutable {
        try {
            fn();
        } catch (...) {
            // Exception text can contain secrets. Recover only the operation
            // that failed, on the manager's thread, while it still exists.
            if (m_alive->load(std::memory_order_acquire))
                QMetaObject::invokeMethod(this, std::move(onFailure), Qt::QueuedConnection);
        }
        std::lock_guard<std::mutex> lock(m_workerMutex);
        --m_activeWorkers;
        m_workerCv.notify_all();
    }).detach();
}

QVector<DetectedCredentialProvider> CredentialManager::detectProvidersSnapshot(
    QStringList const& pathDirs,
    bool secretServiceBusRegistered,
    QString const& keepassxcDbPath)
{
    QVector<DetectedCredentialProvider> out;
    out.reserve(5);

    // 1. 1Password (op CLI + Desktop App integration)
    {
        QString const opPath = CredentialBackends::findOnePasswordTool(pathDirs);
        DetectedCredentialProvider p;
        p.id = QStringLiteral("1password");
        p.name = QStringLiteral("1Password");
        p.program = opPath;
        p.available = !opPath.isEmpty();
        p.statusText = p.available
            ? QStringLiteral("1Password ready")
            : CredentialBackends::messageForProblem(p.id, CredentialBackends::ToolProblem::NotInstalled);
        out.append(std::move(p));
    }

    // 2. Linux Secret Store (direct org.freedesktop.secrets — GNOME Keyring & KWallet)
    {
        DetectedCredentialProvider p;
        p.id = QStringLiteral("secret-service");
        p.name = QStringLiteral("Linux Secret Store");
        p.program = secretServiceBusRegistered ? QStringLiteral("org.freedesktop.secrets") : QString();
        p.available = secretServiceBusRegistered;
        p.statusText = p.available
            ? QStringLiteral("Linux Secret Store ready")
            : QStringLiteral("Linux Secret Store unavailable \u2014 start GNOME Keyring or KWallet");
        out.append(std::move(p));
    }

    // 3. Bitwarden (rbw)
    {
        QString const rbwPath = CredentialBackends::findExecutableInPathDirs(QStringLiteral("rbw"), pathDirs);
        DetectedCredentialProvider p;
        p.id = QStringLiteral("bitwarden");
        p.name = QStringLiteral("Bitwarden");
        p.program = rbwPath;
        p.available = !rbwPath.isEmpty();
        p.statusText = p.available
            ? QStringLiteral("Bitwarden ready")
            : CredentialBackends::messageForProblem(p.id, CredentialBackends::ToolProblem::NotInstalled);
        out.append(std::move(p));
    }

    // 4. KeePassXC (keepassxc-cli)
    {
        QString const kpPath = CredentialBackends::findExecutableInPathDirs(QStringLiteral("keepassxc-cli"), pathDirs);
        bool const hasDb = !keepassxcDbPath.isEmpty() && QFileInfo::exists(keepassxcDbPath);
        DetectedCredentialProvider p;
        p.id = QStringLiteral("keepassxc");
        p.name = QStringLiteral("KeePassXC");
        p.program = kpPath;
        p.available = !kpPath.isEmpty();
        if (!p.available)
            p.statusText = CredentialBackends::messageForProblem(p.id, CredentialBackends::ToolProblem::NotInstalled);
        else if (hasDb)
            p.statusText = QStringLiteral("KeePassXC ready");
        else
            p.statusText = QStringLiteral("KeePassXC CLI found \u2014 set KEEPASSXC_DB to your database path");
        out.append(std::move(p));
    }

    // 5. pass (Unix password store)
    {
        QString const passPath = CredentialBackends::findExecutableInPathDirs(QStringLiteral("pass"), pathDirs);
        DetectedCredentialProvider p;
        p.id = QStringLiteral("pass");
        p.name = QStringLiteral("pass");
        p.program = passPath;
        p.available = !passPath.isEmpty();
        p.statusText = p.available
            ? QStringLiteral("pass ready")
            : CredentialBackends::messageForProblem(p.id, CredentialBackends::ToolProblem::NotInstalled);
        out.append(std::move(p));
    }

    return out;
}

void CredentialManager::refreshProviders()
{
    if (m_testProvider) {
        m_providersRefreshing = false;
        recomputeActiveProvider(/*forceEmit=*/false);
        return;
    }

    m_providersRefreshing = true;
    quint64 const gen = ++m_providerGen;
    QStringList const pathDirs = m_searchPathsOverride.has_value()
        ? *m_searchPathsOverride
        : CredentialBackends::systemPathDirs();
    std::optional<bool> const ssOverride = m_secretServiceAvailableOverride;
    auto ssClient = m_secretServiceClientOverride;
    QString const keepassDb = CredentialBackends::keepassxcDatabasePath();
    auto alive = m_alive;
    QPointer<CredentialManager> self(this);

    spawnBackgroundWorker([alive, self, gen, pathDirs, ssOverride, ssClient, keepassDb]() {
        bool secretServiceReady = false;
        if (ssOverride.has_value()) {
            secretServiceReady = *ssOverride;
        } else {
            auto client = ssClient ? ssClient : SecretServiceClient::createDefault();
            secretServiceReady = client->isServiceRegistered();
        }
        QVector<DetectedCredentialProvider> detected = detectProvidersSnapshot(pathDirs, secretServiceReady, keepassDb);
        if (!alive->load(std::memory_order_acquire))
            return;
        QMetaObject::invokeMethod(
            self,
            [alive, self, gen, detected = std::move(detected)]() mutable {
                if (!alive->load(std::memory_order_acquire) || !self || gen != self->m_providerGen)
                    return;
                self->m_providersRefreshing = false;
                self->applyDetectedProviders(std::move(detected));
            },
            Qt::QueuedConnection);
    }, [this, gen] {
        if (gen != m_providerGen)
            return;
        m_providersRefreshing = false;
        m_pendingRefreshIndex = false;
        if (!m_indexing)
            finishIndex(++m_indexGen, false, {}, QStringLiteral("Couldn't check for password managers. Try again."));
    });
}

void CredentialManager::applyDetectedProviders(QVector<DetectedCredentialProvider> providers)
{
    m_providers = std::move(providers);
    bool const requestedRefresh = m_pendingRefreshIndex;
    recomputeActiveProvider(/*forceEmit=*/true);
    bool const shouldRefresh = requestedRefresh || !m_pendingQueries.isEmpty();
    m_pendingRefreshIndex = false;
    if (shouldRefresh && !m_indexing)
        refreshIndex();
}

void CredentialManager::recomputeActiveProvider(bool forceEmit)
{
    QString const prevId = m_activeProviderId;
    QString const prevName = m_activeProviderName;
    QString const prevAuto = m_autoDetectedProviderName;
    QString const prevStatus = m_providerStatusText;

    m_autoDetectedProviderId.clear();
    m_autoDetectedProviderName.clear();
    if (m_testProvider) {
        m_autoDetectedProviderId = m_testProvider->providerId();
        m_autoDetectedProviderName = m_testProvider->providerName();
    } else {
        for (QString const& candidateId : autoPriorityOrder()) {
            for (DetectedCredentialProvider const& p : m_providers) {
                if (p.id == candidateId && p.available) {
                    m_autoDetectedProviderId = p.id;
                    m_autoDetectedProviderName = p.name;
                    break;
                }
            }
            if (!m_autoDetectedProviderId.isEmpty())
                break;
        }
    }

    auto* cfg = RavelConfig::instance();
    bool const enabled = cfg ? cfg->credentialsEnabled() : true;
    QString const configured = cfg ? cfg->credentialsProvider() : QStringLiteral("auto");

    if (!enabled || configured == QStringLiteral("none")) {
        m_activeProviderId = QStringLiteral("none");
        m_activeProviderName = QStringLiteral("Off");
        m_providerStatusText = enabled
            ? QStringLiteral("Password manager is turned off")
            : QStringLiteral("Password autofill is turned off");
    } else if (m_testProvider && (configured == QStringLiteral("auto") || configured == m_testProvider->providerId())) {
        m_activeProviderId = m_testProvider->providerId();
        m_activeProviderName = m_testProvider->providerName();
        m_providerStatusText = QStringLiteral("%1 ready").arg(m_activeProviderName);
    } else if (configured == QStringLiteral("auto")) {
        if (!m_autoDetectedProviderId.isEmpty()) {
            m_activeProviderId = m_autoDetectedProviderId;
            m_activeProviderName = m_autoDetectedProviderName;
            for (DetectedCredentialProvider const& p : m_providers) {
                if (p.id == m_activeProviderId) {
                    m_providerStatusText = p.statusText;
                    break;
                }
            }
        } else {
            m_activeProviderId = QStringLiteral("none");
            m_activeProviderName = QStringLiteral("None detected");
            m_providerStatusText = QStringLiteral(
                "Ravel can't find a password manager. Install 1Password CLI, rbw (for Bitwarden), KeePassXC, pass or GNOME Keyring, then try again.");
        }
    } else {
        m_activeProviderId = configured;
        m_activeProviderName = displayNameForProvider(configured);
        bool found = false;
        for (DetectedCredentialProvider const& p : m_providers) {
            if (p.id == configured) {
                m_providerStatusText = p.statusText;
                found = true;
                break;
            }
        }
        if (!found)
            m_providerStatusText = QStringLiteral("%1 not detected on this system").arg(m_activeProviderName);
    }

    // Invalidate before notifying observers, including when automatic
    // detection changes the selected provider. Queries waiting for the
    // first detection have no old provider and can use the new one.
    bool const off = !enabled || configured == QStringLiteral("none");
    if (prevId != m_activeProviderId || (off && !m_pendingQueries.isEmpty()))
        invalidateIndex(/*cancelPending=*/off || prevId != QStringLiteral("none"));

    if (forceEmit
        || prevId != m_activeProviderId
        || prevName != m_activeProviderName
        || prevAuto != m_autoDetectedProviderName
        || prevStatus != m_providerStatusText) {
        emit providersChanged();
    }
}

QString CredentialManager::programPathForProvider(QString const& providerId) const
{
    for (DetectedCredentialProvider const& p : m_providers) {
        if (p.id == providerId)
            return p.program;
    }
    return {};
}

std::optional<CredentialEntry> CredentialManager::findVerifiedCachedEntry(
    QString const& providerId,
    QString const& itemId,
    ParsedAutofillOrigin const& origin) const
{
    if (!m_hasIndex || providerId != m_activeProviderId || m_indexedProviderId != providerId
        || !origin.eligible || !CredentialMatcher::isValidItemId(itemId))
        return std::nullopt;
    for (CredentialEntry const& entry : m_cachedEntries) {
        if (entry.itemId == itemId && entry.providerId == providerId) {
            if (CredentialMatcher::entryMatchesOrigin(entry, origin))
                return entry;
            return std::nullopt;
        }
    }
    return std::nullopt;
}

bool CredentialManager::isCacheFreshForActiveProvider() const
{
    if (m_indexing || !m_hasIndex || m_lastIndexFailed || !m_lastIndexError.isEmpty() || m_indexedProviderId != m_activeProviderId)
        return false;
    if (!m_indexAgeTimer.isValid())
        return false;
    return m_indexAgeTimer.elapsed() < m_indexTtlMs;
}

void CredentialManager::refreshIndex()
{
    if (m_providersRefreshing && !m_testProvider) {
        m_pendingRefreshIndex = true;
        return;
    }
    m_pendingRefreshIndex = false;

    auto* cfg = RavelConfig::instance();
    if ((cfg && !cfg->credentialsEnabled()) || m_activeProviderId.isEmpty() || m_activeProviderId == QStringLiteral("none")) {
        invalidateIndex(/*cancelPending=*/false);
        flushPendingOriginQueries(m_providerStatusText);
        return;
    }

    QString const targetProviderId = m_activeProviderId;
    QString const programPath = programPathForProvider(targetProviderId);
    auto testBackend = m_testProvider;
    auto ssClient = m_secretServiceClientOverride;

    quint64 const gen = ++m_indexGen;
    if ((!testBackend && programPath.isEmpty()) || (testBackend && testBackend->providerId() != targetProviderId)) {
        finishIndex(gen, false, {}, m_providerStatusText);
        return;
    }

    m_lastIndexFailed = false;
    m_lastIndexFailureTimer.invalidate();
    if (!m_indexing) {
        m_indexing = true;
        emit indexingChanged();
        if (gen != m_indexGen)
            return;
    }

    auto alive = m_alive;
    QPointer<CredentialManager> self(this);

    spawnBackgroundWorker([alive, self, gen, targetProviderId, programPath, testBackend, ssClient]() {
        QVector<CredentialEntry> entries;
        QString err;
        bool ok = false;
        if (testBackend)
            ok = testBackend->listEntries(entries, err);
        else
            ok = CredentialBackends::listEntriesForBackend(targetProviderId, programPath, entries, err, ssClient);

        if (!alive->load(std::memory_order_acquire))
            return;
        QMetaObject::invokeMethod(
            self,
            [alive, self, gen, ok, entries = std::move(entries), err]() mutable {
                if (alive->load(std::memory_order_acquire) && self)
                    self->finishIndex(gen, ok, std::move(entries), std::move(err));
            },
            Qt::QueuedConnection);
    }, [this, gen] {
        finishIndex(gen, false, {}, {});
    });
}

void CredentialManager::finishIndex(quint64 gen, bool ok, QVector<CredentialEntry> entries, QString error)
{
    if (gen != m_indexGen)
        return;
    bool const wasIndexing = m_indexing;
    m_indexing = false;
    m_hasIndex = ok && !(entries.isEmpty() && !error.isEmpty());
    m_lastIndexFailed = !m_hasIndex;
    if (m_hasIndex) {
        m_cachedEntries = std::move(entries);
        m_indexedProviderId = m_activeProviderId;
        m_lastIndexError.clear();
        m_lastIndexFailureTimer.invalidate();
        m_indexAgeTimer.restart();
    } else {
        m_cachedEntries.clear();
        m_indexedProviderId.clear();
        m_lastIndexError = error.isEmpty()
            ? QStringLiteral("Couldn't load your logins from %1. Try again.").arg(displayNameForProvider(m_activeProviderId))
            : std::move(error);
        m_lastIndexFailureTimer.restart();
    }
    if (wasIndexing)
        emit indexingChanged();
    emit indexUpdated();
    // A signal handler can switch providers or start another refresh.
    if (gen == m_indexGen)
        flushPendingOriginQueries(m_lastIndexError);
}

void CredentialManager::answerOriginQueryFromCache(PendingOriginQuery const& query)
{
    QVector<CredentialEntry> const matched = CredentialMatcher::filterEntriesForOrigin(m_cachedEntries, query.origin);
    QVariantList out;
    out.reserve(matched.size());
    for (CredentialEntry const& entry : matched)
        out.append(entry.toVariantMap());
    QString status;
    if (out.isEmpty()) {
        status = QStringLiteral("No saved logins for %1").arg(query.origin.host);
        // RAV-316: a bank's home page asks for the login that is saved for its sign-in page. Say so, and no
        // more: strangers can have a host of their own on the same site (company names under okta.com), so advice to
        // save the login for this host too would help a fake page.
        for (CredentialEntry const& entry : m_cachedEntries) {
            QString const sibling = CredentialMatcher::siblingHostOfEntry(entry, query.origin);
            if (sibling.isEmpty())
                continue;
            status = QStringLiteral("Your saved login is for %1. This page is %2, so Ravel doesn't fill it here.")
                         .arg(sibling, query.origin.host);
            break;
        }
    }
    emit originQueryReady(query.tabId, query.origin.origin, out, status);
}

void CredentialManager::flushPendingOriginQueries(QString const& errorStatus)
{
    quint64 const epoch = m_providerEpoch;
    QVector<PendingOriginQuery> queued = std::move(m_pendingQueries);
    m_pendingQueries.clear();
    for (PendingOriginQuery const& q : queued) {
        if (epoch != m_providerEpoch)
            emit originQueryReady(q.tabId, q.origin.origin, {}, QStringLiteral("Password manager changed. Try again."));
        else if (!errorStatus.isEmpty())
            emit originQueryReady(q.tabId, q.origin.origin, {}, errorStatus);
        else
            answerOriginQueryFromCache(q);
    }
}

void CredentialManager::queryForOrigin(QString const& url, int tabId)
{
    auto* cfg = RavelConfig::instance();
    if (cfg && !cfg->credentialsEnabled()) {
        emit originQueryReady(tabId, QString(), {}, QStringLiteral("Password autofill is turned off."));
        return;
    }

    if (m_isTabSandboxedCallback && tabId >= 0 && m_isTabSandboxedCallback(tabId)) {
        emit originQueryReady(tabId, QString(), {}, QStringLiteral("Your saved logins are off in this Space."));
        return;
    }

    ParsedAutofillOrigin const parsed = CredentialMatcher::parseEligibleOrigin(url);
    if (!parsed.eligible) {
        emit originQueryReady(tabId, QString(), {}, QStringLiteral("Autofill is only available on HTTPS pages."));
        return;
    }

    if (m_providersRefreshing && !m_testProvider && m_providers.isEmpty()) {
        m_pendingQueries.append(PendingOriginQuery { tabId, parsed });
        return;
    }

    if (m_activeProviderId.isEmpty() || m_activeProviderId == QStringLiteral("none")) {
        emit originQueryReady(tabId, parsed.origin, {}, m_providerStatusText);
        return;
    }

    if (isCacheFreshForActiveProvider()) {
        answerOriginQueryFromCache(PendingOriginQuery { tabId, parsed });
        return;
    }

    if (!m_indexing
        && m_lastIndexFailed
        && m_lastIndexFailureTimer.isValid()
        && m_lastIndexFailureTimer.elapsed() < m_failureBackoffMs) {
        emit originQueryReady(tabId, parsed.origin, {}, m_lastIndexError);
        return;
    }

    m_pendingQueries.append(PendingOriginQuery { tabId, parsed });
    if (!m_indexing)
        refreshIndex();
}

void CredentialManager::retryForOrigin(QString const& url, int tabId)
{
    auto* cfg = RavelConfig::instance();
    ParsedAutofillOrigin const parsed = CredentialMatcher::parseEligibleOrigin(url);
    if ((cfg && !cfg->credentialsEnabled())
        || (m_isTabSandboxedCallback && tabId >= 0 && m_isTabSandboxedCallback(tabId))
        || !parsed.eligible) {
        queryForOrigin(url, tabId); // says why not
        return;
    }
    m_pendingQueries.append(PendingOriginQuery { tabId, parsed });
    if (m_indexing) // already asking: that answer is this one's too
        return;
    refreshProviders(); // it may have been installed or started since
    refreshIndex();
}

void CredentialManager::fillCredential(
    int tabId,
    QString const& origin,
    QString const& providerId,
    QString const& itemId,
    bool totpOnly,
    QString const& fieldKind,
    QString const& fieldToken)
{
    auto* cfg = RavelConfig::instance();
    if (cfg && !cfg->credentialsEnabled()) {
        emit autofillFailed(tabId, QStringLiteral("Password autofill is turned off."));
        return;
    }

    if (m_isTabSandboxedCallback && tabId >= 0 && m_isTabSandboxedCallback(tabId)) {
        emit autofillAborted(tabId, QStringLiteral("Your saved logins are off in this Space."));
        return;
    }

    // SECURITY (M3): Strictly enforce credentials.fill_totp gating before any backend call.
    if (totpOnly && cfg && !cfg->credentialsFillTotp()) {
        emit autofillFailed(tabId, QStringLiteral("One-time code autofill is turned off in Settings."));
        return;
    }

    ParsedAutofillOrigin const parsedOrigin = CredentialMatcher::parseEligibleOrigin(origin);
    if (!parsedOrigin.eligible) {
        emit autofillAborted(tabId, QStringLiteral("Refused autofill on non-HTTPS page."));
        return;
    }

    if (!CredentialMatcher::isValidItemId(itemId)) {
        emit autofillFailed(tabId, QStringLiteral("Invalid credential identifier."));
        return;
    }

    QString const effectiveProviderId = providerId.isEmpty() ? m_activeProviderId : providerId;

    // SECURITY (S1): Never trust QML blindly — verify itemId exists in the cached index
    // for effectiveProviderId AND matches parsedOrigin under fail-closed host rules.
    auto const verifiedEntry = findVerifiedCachedEntry(effectiveProviderId, itemId, parsedOrigin);
    if (!verifiedEntry.has_value()) {
        emit autofillAborted(tabId, QStringLiteral("Selected login does not match this site."));
        return;
    }

    QString const programPath = programPathForProvider(effectiveProviderId);
    auto testBackend = m_testProvider;
    auto ssClient = m_secretServiceClientOverride;

    if (!testBackend && programPath.isEmpty()) {
        emit autofillFailed(tabId, QStringLiteral("Selected password manager is not available."));
        return;
    }

    QString const expectedOrigin = parsedOrigin.origin;
    QString const displayHost = parsedOrigin.host;
    QString const cachedUsername = verifiedEntry->username;
    QString const explicitFieldKind = fieldKind.trimmed().toLower();
    auto alive = m_alive;
    QPointer<CredentialManager> self(this);

    quint64 const epoch = m_providerEpoch;
    spawnBackgroundWorker([alive, self, epoch, tabId, expectedOrigin, displayHost, effectiveProviderId, programPath, itemId, totpOnly, cachedUsername, explicitFieldKind, fieldToken, testBackend, ssClient]() {
        auto secret = std::make_shared<CredentialSecret>();
        QString err;
        bool ok = false;
        if (testBackend)
            ok = testBackend->fetchSecret(itemId, totpOnly, *secret, err);
        else
            ok = CredentialBackends::fetchSecretForBackend(effectiveProviderId, programPath, itemId, totpOnly, cachedUsername, *secret, err, ssClient);

        if (!alive->load(std::memory_order_acquire)) {
            secret->wipe();
            return;
        }

        // SECURITY (M3): Enforce strict TOTP sanitization & isolation before crossing thread boundary.
        if (totpOnly) {
            secret->username.wipe();
            secret->password.wipe();
            QString cleanTotp = CredentialBackends::extractCleanTotpDigits(secret->totp.view().toString());
            secret->totp.wipe();
            secret->totp = cleanTotp;
            secureWipeQString(cleanTotp);
        } else {
            secret->totp.wipe();
        }

        QMetaObject::invokeMethod(
            self,
            [alive, self, epoch, tabId, expectedOrigin, displayHost, totpOnly, explicitFieldKind, fieldToken, ok, secret, err]() {
                if (!alive->load(std::memory_order_acquire) || !self)
                    return;

                if (epoch != self->m_providerEpoch) {
                    emit self->autofillAborted(tabId, QStringLiteral("Password manager changed. Try again."));
                    return;
                }
                auto* currentCfg = RavelConfig::instance();
                if (totpOnly && currentCfg && !currentCfg->credentialsFillTotp()) {
                    emit self->autofillFailed(tabId, QStringLiteral("One-time code autofill is turned off in Settings."));
                    return;
                }

                if (!ok) {
                    self->invalidateIndex(true);
                    emit self->autofillFailed(
                        tabId,
                        err.isEmpty() ? QStringLiteral("Could not retrieve login from password manager.") : err);
                    return;
                }

                if (totpOnly && !secret->hasTotpSecret()) {
                    emit self->autofillFailed(tabId, QStringLiteral("No one-time code available for this login."));
                    return;
                }
                if (!totpOnly && !secret->hasLoginSecret()) {
                    emit self->autofillFailed(tabId, QStringLiteral("No login details found for this item."));
                    return;
                }

                if (!self->m_fillTabCallback) {
                    emit self->autofillFailed(tabId, QStringLiteral("No active browser tab available for autofill."));
                    return;
                }

                // The page answers later; `answered` keeps it to one answer.
                auto answered = std::make_shared<bool>(false);
                self->m_fillTabCallback(
                    tabId,
                    expectedOrigin,
                    secret,
                    totpOnly,
                    explicitFieldKind,
                    fieldToken,
                    [alive, self, answered, tabId, displayHost, totpOnly](FillOutcome outcome, QString const& detail) {
                        if (*answered || !alive->load(std::memory_order_acquire) || !self)
                            return;
                        *answered = true;
                        if (outcome == FillOutcome::Succeeded) {
                            emit self->autofillSucceeded(tabId, displayHost, totpOnly);
                        } else if (outcome == FillOutcome::AbortedOriginMismatch) {
                            emit self->autofillAborted(
                                tabId,
                                detail.isEmpty() ? QStringLiteral("Page changed before autofill completed.") : detail);
                        } else {
                            emit self->autofillFailed(
                                tabId,
                                detail.isEmpty() ? QStringLiteral("Could not fill login on this page.") : detail);
                        }
                    });
            },
            Qt::QueuedConnection);
    }, [this, tabId] {
        emit autofillFailed(tabId, QStringLiteral("Could not retrieve login from password manager."));
    });
}

}
