#include "automation/AuthReadService.h"

#include "automation/AuthReadPolicy.h"
#include "automation/NetworkRequestDecision.h"
#include "config/RavelConfig.h"
#include "engine/PrivateSessionOwner.h"
#include "engine/AgentSessionGate.h"
#include "engine/ContentBlockerBridge.h"
#include "engine/EmbeddedMetadata.h"
#include "engine/PageExtractScripts.h"
#include "engine/RavelWebApplication.h"
#include "engine/StringUtils.h"
#include "model/TabManager.h"

#include <AK/OwnPtr.h>
#include <LibHTTP/Header.h>
#include <LibURL/URL.h>
#include <LibWebView/Application.h>
#include <LibWebView/HeadlessWebView.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace Ravel {

namespace {

constexpr int kCaptionFetchTimeoutMs = 2000;
constexpr int kCaptionPollIntervalMs = 40;
constexpr int kMaxCaptionBytes = 128 * 1024;
constexpr int kMaxExtractedTextChars = 512 * 1024;

// Bounded SPA DOM-readiness & hydration settle timings (RAV-37).
constexpr int kReadinessInitialDelayMs = 2500;
constexpr int kReadinessPollIntervalMs = 500;
constexpr int kHydrationPostGrowthSettleMs = 600;
constexpr int kHydrationMaxWaitMs = 2500;
constexpr int kGraceBeforeTimeoutMs = 1500;
// RAV-291: how long a page with little text may keep a spinner on show before it is read as it is.
constexpr int kSpinnerMaxWaitMs = 6000;
constexpr int kSpinnerPageMaxChars = 1500;
constexpr int kSubstantialTextChars = 80;
constexpr int kNearEmptyShellChars = 40;
constexpr int kMaxInitialRedirectResets = 3;

bool is_download_response_headers(Vector<HTTP::Header> const& headers)
{
    for (HTTP::Header const& h : headers) {
        QString const name = QString::fromUtf8(h.name.characters(), static_cast<qsizetype>(h.name.length())).trimmed().toLower();
        QString const val = QString::fromUtf8(h.value.characters(), static_cast<qsizetype>(h.value.length())).trimmed().toLower();
        if (name == QStringLiteral("content-disposition")) {
            QString const disp = val.section(QLatin1Char(';'), 0, 0).trimmed();
            if (disp == QStringLiteral("attachment"))
                return true;
        } else if (name == QStringLiteral("content-type")) {
            QString const mime = val.section(QLatin1Char(';'), 0, 0).trimmed();
            if (mime.isEmpty())
                continue;
            bool const readableMime = mime.startsWith(QStringLiteral("text/"))
                || mime == QStringLiteral("application/xhtml+xml")
                || mime == QStringLiteral("application/xml")
                || mime == QStringLiteral("application/json")
                || mime.endsWith(QStringLiteral("+xml"))
                || mime.endsWith(QStringLiteral("+json"));
            if (!readableMime)
                return true;
        }
    }
    return false;
}

}

struct AuthReadService::ActiveJob {
    QString spaceId;
    QString spaceName;
    QString loginsMode { QStringLiteral("shared") };
    QString requestedUrl;
    QString finalUrl;
    QStringList allowedDomains;
    bool startedHttps { false };
    bool includeEmbedded { false };
    bool indexed { false };
    QJsonObject indexData;
    bool surfaceOnAuth { false };
    bool attentionRequested { false };
    int maxChars { 0 };
    int httpStatusCode { 0 };
    bool hasTopLevelRequestId { false };
    u64 topLevelRequestId { 0 };
    bool loadRequested { false };
    bool loadFinished { false };
    bool extractRequested { false };
    bool waitingCaptionFetch { false };
    bool finished { false };
    bool readinessPollingStarted { false };
    bool probeInFlight { false };
    bool hydrationWaited { false };
    qint64 firstExtractMs { -1 };
    bool isFinalExtract { false };
    bool sawHydrationGrowth { false };
    int initialUrlRedirectResets { 0 };
    int readinessInitialDelayMs { kReadinessInitialDelayMs };
    int readinessIntervalMs { kReadinessPollIntervalMs };
    int lastProbeTextLen { -1 };
    int stableTicks { 0 };
    qint64 hydrationDeadlineMs { -1 };
    QString captionToken;
    int captionTrackIndex { -1 };
    QString extractedTitle;
    QString extractedMarkdown;
    QString extractedText;
    QJsonObject extractedEmbedded;
    bool extractedTruncated { false };
    int extractedHiddenFiltered { 0 };
    bool extractedVisibleCaptcha { false };

    QElapsedTimer elapsedTimer;
    OwnPtr<WebView::HeadlessWebView> view;
    // Gets the value of each script run with runScript(), while the job lasts.
    std::shared_ptr<QObject> networkLifetime = std::make_shared<QObject>();
    std::shared_ptr<std::function<void(Optional<AK::String>)>> onScriptResult;
    QTimer* timeoutTimer { nullptr };
    QTimer* graceTimer { nullptr };
    QTimer* readinessPollTimer { nullptr };
    QTimer* captionPollTimer { nullptr };
    QTimer* captionTimeoutTimer { nullptr };
    CompletionCallback callback;

    void runScript(AK::String const& script)
    {
        view->run_javascript_isolated(script, "ravel-agent-internal"sv,
            [weak = std::weak_ptr(onScriptResult)](Optional<AK::String> result) {
                if (auto handler = weak.lock())
                    (*handler)(std::move(result));
            });
    }
};

AuthReadService::AuthReadService(QObject* parent)
    : QObject(parent)
{
    QPointer<AuthReadService> safeThis(this);
    m_startupPolicyListenerId = ContentBlockerBridge::addStartupPolicyReadyListener([safeThis]() {
        if (safeThis)
            safeThis->flushPendingStartupReads();
    });
}

AuthReadService::~AuthReadService()
{
    ContentBlockerBridge::removeStartupPolicyReadyListener(m_startupPolicyListenerId);
    m_startupPolicyListenerId = 0;
    if (m_downloadGuardInstalled && WebView::Application::is_initialized()) {
        RavelWebApplication::the().set_auth_read_download_guard({});
        m_downloadGuardInstalled = false;
    }
    cancelAll();
}

void AuthReadService::flushPendingStartupReads()
{
    if (ContentBlockerBridge::isStartupPolicyPending() || m_pendingStartupReads.empty())
        return;
    auto pending = std::exchange(m_pendingStartupReads, {});
    for (auto& req : pending)
        startAuthRead(req.params, std::move(req.callback));
}

void AuthReadService::ensureDownloadGuardInstalled()
{
    if (m_downloadGuardInstalled || !WebView::Application::is_initialized())
        return;
    QPointer<AuthReadService> safeThis(this);
    RavelWebApplication::the().set_auth_read_download_guard([safeThis](ByteString const&) -> bool {
        if (!safeThis)
            return false;
        bool hasLoadingJob = false;
        for (auto const& job : safeThis->m_jobs) {
            if (job && !job->finished && job->loadRequested && !job->extractRequested) {
                hasLoadingJob = true;
                break;
            }
        }
        if (!hasLoadingJob)
            return false;
        QTimer::singleShot(0, safeThis, [safeThis]() {
            if (safeThis)
                safeThis->handleBlockedDownloadAttempt();
        });
        return true;
    });
    m_downloadGuardInstalled = true;
}

void AuthReadService::handleBlockedDownloadAttempt()
{
    std::vector<JobPtr> toAbort;
    for (auto const& job : m_jobs) {
        if (job && !job->finished && job->loadRequested && !job->extractRequested)
            toAbort.push_back(job);
    }
    for (auto const& jobPtr : toAbort) {
        finishJob(
            jobPtr,
            AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("download_blocked"),
                QStringLiteral("Background reads cannot initiate file downloads."),
                jobPtr->spaceName,
                jobPtr->requestedUrl,
                jobPtr->finalUrl));
    }
}

bool AuthReadService::evaluateNavigationTarget(JobPtr job, QString const& targetUrl)
{
    if (!job || job->finished)
        return false;

    QString normNext;
    QString nextHost;
    if (!AuthReadPolicy::validateAuthHttpUrl(targetUrl, normNext, nextHost)) {
        finishJob(
            job,
            AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("domain_not_allowed"),
                QStringLiteral("Redirect target URL is not an allowed https:// (or loopback) URL."),
                job->spaceName,
                job->requestedUrl,
                targetUrl));
        return false;
    }

    // S1: Block HTTPS -> HTTP protocol downgrades on redirects.
    if (job->startedHttps && !normNext.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
        finishJob(
            job,
            AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("domain_not_allowed"),
                QStringLiteral("HTTPS-to-HTTP redirect downgrade is blocked for signed-in reads."),
                job->spaceName,
                job->requestedUrl,
                normNext));
        return false;
    }

    job->finalUrl = normNext;

    // M1: ALWAYS check Space allowed_domains FIRST before login/SSO classification!
    if (!AuthReadPolicy::hostMatchesAllowlist(nextHost, job->allowedDomains)
        || !m_config || !AuthReadPolicy::hostMatchesAllowlist(nextHost, m_config->spaceAutomationAllowedDomains(job->spaceId))) {
        if (AuthReadPolicy::isTrustedFederatedSsoUrl(normNext)) {
            bool surfaced = false;
            // NEVER surface an unallowlisted final_url; only ever surface the original allowlisted requestedUrl.
            if (job->surfaceOnAuth)
                surfaced = surfaceUrlInSpace(job->spaceId, job->requestedUrl, nullptr, &job->attentionRequested);
            finishJob(
                job,
                AuthReadPolicy::buildNeedsAttentionJson(
                    QStringLiteral("login_required"),
                    job->spaceName,
                    job->requestedUrl,
                    normNext,
                    surfaced));
            return false;
        }
        finishJob(
            job,
            AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("domain_not_allowed"),
                QStringLiteral("Redirect target host '%1' is outside this Space's allowed_domains.").arg(nextHost),
                job->spaceName,
                job->requestedUrl,
                normNext));
        return false;
    }

    // Host IS within this Space's allowed_domains; check for same-allowlist login/SSO walls.
    if (AuthReadPolicy::isLoginOrSsoUrl(normNext)) {
        bool surfaced = false;
        if (job->surfaceOnAuth)
            surfaced = surfaceUrlInSpace(job->spaceId, normNext, nullptr, &job->attentionRequested);
        finishJob(
            job,
            AuthReadPolicy::buildNeedsAttentionJson(
                QStringLiteral("login_required"),
                job->spaceName,
                job->requestedUrl,
                normNext,
                surfaced));
        return false;
    }

    return true;
}

void AuthReadService::setConfig(RavelConfig* config)
{
    if (m_configConn) {
        QObject::disconnect(m_configConn);
        m_configConn = {};
    }
    m_config = config;
    if (!m_config)
        return;
    m_configConn = QObject::connect(m_config, &RavelConfig::configChanged, this, [this]() {
        RavelConfig* cfg = m_config.data();
        if (!cfg || m_jobs.empty())
            return;
        std::vector<std::pair<JobPtr, PolicyDecision>> toAbort;
        for (auto const& job : m_jobs) {
            if (!job || job->finished)
                continue;
            PolicyDecision dec = AuthReadPolicy::evaluateSpaceReadPolicy(
                cfg, true, job->spaceId, job->spaceName, job->requestedUrl);
            if (!dec.allowed) {
                toAbort.emplace_back(job, dec);
                continue;
            }
            if (job->loginsMode != cfg->spaceEffectiveLoginsMode(job->spaceId)) {
                PolicyDecision changed;
                changed.status = QStringLiteral("denied");
                changed.reason = QStringLiteral("auth_not_allowed");
                changed.message = QStringLiteral("Logins setting changed for this Space.");
                toAbort.emplace_back(job, changed);
            }
        }
        for (auto const& [jobPtr, dec] : toAbort) {
            if (jobPtr->finished)
                continue;
            finishJob(
                jobPtr,
                AuthReadPolicy::buildDeniedOrErrorJson(
                    dec.status,
                    dec.reason,
                    dec.message,
                    jobPtr->spaceName,
                    jobPtr->requestedUrl,
                    jobPtr->finalUrl));
        }
    });
}

void AuthReadService::setTabManager(TabManager* tabManager)
{
    if (m_tabManagerConn) {
        QObject::disconnect(m_tabManagerConn);
        m_tabManagerConn = {};
    }
    m_tabManager = tabManager;
    if (!m_tabManager)
        return;
    m_tabManagerConn = QObject::connect(m_tabManager, &TabManager::privateSessionReset, this, [this]() {
        handlePrivateSessionReset();
    });
}

void AuthReadService::handlePrivateSessionReset()
{
    ++m_privateSessionGeneration;
    std::vector<JobPtr> toAbort;
    for (auto const& job : m_jobs) {
        if (job && !job->finished && job->loginsMode != QStringLiteral("shared"))
            toAbort.push_back(job);
    }
    for (auto const& jobPtr : toAbort) {
        if (jobPtr->finished)
            continue;
        finishJob(
            jobPtr,
            AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("session_unavailable"),
                QStringLiteral("The private session was reset before the read completed."),
                jobPtr->spaceName,
                jobPtr->requestedUrl,
                jobPtr->finalUrl));
    }

    if (!m_pendingStartupReads.empty()) {
        std::vector<PendingStartupRead> kept;
        std::vector<PendingStartupRead> dropped;
        for (auto& req : m_pendingStartupReads) {
            if (req.loginsMode != QStringLiteral("shared"))
                dropped.push_back(std::move(req));
            else
                kept.push_back(std::move(req));
        }
        m_pendingStartupReads = std::move(kept);
        for (auto& req : dropped) {
            if (req.callback) {
                req.callback(AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("session_unavailable"),
                    QStringLiteral("The private session was reset before the read started."),
                    req.spaceName,
                    req.normalizedUrl));
            }
        }
    }
}

std::function<bool()> AuthReadService::deliveryGuard(AuthReadRequestParams const& params, QJsonObject const& result) const
{
    if (!result.value(QStringLiteral("ok")).toBool())
        return {};
    RavelConfig* cfg = m_config ? m_config.data() : RavelConfig::instance();
    if (!cfg)
        return {};
    int const capturedRevision = cfg->automationRevision();
    QString capturedSpaceId;
    QString capturedSpaceName;
    bool const capturedFound = resolveSpace(params.space, capturedSpaceId, capturedSpaceName);
    bool const privateRead = !capturedFound
        || cfg->spaceEffectiveLoginsMode(capturedSpaceId) != QStringLiteral("shared");
    quint64 const capturedPrivateGen = m_privateSessionGeneration;
    QPointer<AuthReadService const> safeThis(this);
    QPointer<RavelConfig> cfgPtr(cfg);
    QString const spaceQuery = params.space;
    QString const reqUrl = params.url;
    QString const finalUrl = result.value(QStringLiteral("final_url")).toString();
    return [safeThis, cfgPtr, capturedRevision, privateRead, capturedPrivateGen, spaceQuery, reqUrl, finalUrl]() -> bool {
        if (!safeThis || !cfgPtr || !cfgPtr->automationEnabled() || cfgPtr->automationRevision() != capturedRevision)
            return false;
        if (privateRead && safeThis->m_privateSessionGeneration != capturedPrivateGen)
            return false;
        QString spaceId;
        QString spaceName;
        bool const found = safeThis->resolveSpace(spaceQuery, spaceId, spaceName);
        if (!found)
            return false;
        if (!cfgPtr->automationSpaceEnabled()
            && ((safeThis->m_tabManager && safeThis->m_tabManager->isAutomationWorkspace(spaceId))
                || RavelConfig::isAutomationSpaceKey(spaceId)))
            return false;
        if (!AuthReadPolicy::evaluateSpaceReadPolicy(cfgPtr, true, spaceId, spaceName, reqUrl).allowed)
            return false;
        if (!finalUrl.isEmpty() && finalUrl != reqUrl
            && !AuthReadPolicy::evaluateSpaceReadPolicy(cfgPtr, true, spaceId, spaceName, finalUrl).allowed)
            return false;
        return true;
    };
}

bool AuthReadService::resolveSpace(
    QString const& spaceQuery,
    QString& outId,
    QString& outName) const
{
    outId.clear();
    outName.clear();

    if (!m_tabManager)
        return false;

    QString const trimmed = spaceQuery.trimmed();
    if (trimmed.isEmpty())
        return false;

    auto const& spaces = m_tabManager->workspaces();
    for (WorkspaceEntry const& ws : spaces) {
        if (ws.id == trimmed) {
            outId = ws.id;
            outName = ws.name;
            return true;
        }
    }
    for (WorkspaceEntry const& ws : spaces) {
        if (ws.id.compare(trimmed, Qt::CaseInsensitive) == 0
            || ws.name.compare(trimmed, Qt::CaseInsensitive) == 0) {
            outId = ws.id;
            outName = ws.name;
            return true;
        }
    }
    QString const querySlug = RavelConfig::slugifySpaceName(trimmed);
    if (!querySlug.isEmpty()) {
        for (WorkspaceEntry const& ws : spaces) {
            if (RavelConfig::slugifySpaceName(ws.name) == querySlug
                || RavelConfig::slugifySpaceName(ws.id) == querySlug) {
                outId = ws.id;
                outName = ws.name;
                return true;
            }
        }
    }
    return false;
}

bool AuthReadService::surfaceUrlInSpace(
    QString const& spaceId,
    QString const& url,
    int* outTabId,
    bool* outAttentionRequested,
    bool activateInCurrentSpace)
{
    if (outTabId)
        *outTabId = -1;
    if (outAttentionRequested)
        *outAttentionRequested = false;
    if (!m_tabManager || spaceId.isEmpty() || url.isEmpty())
        return false;
    // RAV-42 §1.4 G3 & RAV-49: Never switch the user's active Space. Handed links
    // (`open_visible`) pass activateInCurrentSpace=false so they always open quietly
    // in the background even when targeting the Space the user is currently viewing.
    bool const isCurrentSpace = (m_tabManager->activeWorkspaceId() == spaceId);
    int const tabId = m_tabManager->createTabInWorkspace(spaceId, url, /*activate=*/activateInCurrentSpace && isCurrentSpace);
    if (outTabId)
        *outTabId = tabId;
    if (tabId >= 0 && !isCurrentSpace) {
        m_tabManager->setWorkspaceLastActiveTab(spaceId, tabId);
        m_tabManager->setSpaceAttention(spaceId, QStringLiteral("login"));
        if (outAttentionRequested)
            *outAttentionRequested = true;
    }
    return tabId >= 0;
}

void AuthReadService::setOpenVisibleClockForTesting(std::function<qint64()> clockMs)
{
    m_openVisibleClockForTesting = std::move(clockMs);
}

void AuthReadService::resetOpenVisibleRateLimitForTesting()
{
    m_openVisibleOpenedAtMs.clear();
}

qint64 AuthReadService::openVisibleNowMs() const
{
    if (m_openVisibleClockForTesting)
        return m_openVisibleClockForTesting();
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool AuthReadService::isOpenVisibleRateLimited()
{
    qint64 const now = openVisibleNowMs();
    m_openVisibleOpenedAtMs.erase(
        std::remove_if(m_openVisibleOpenedAtMs.begin(), m_openVisibleOpenedAtMs.end(), [now](qint64 ts) {
            return (now - ts) >= kOpenVisibleHourWindowMs;
        }),
        m_openVisibleOpenedAtMs.end());
    int inLastMinute = 0;
    for (qint64 ts : m_openVisibleOpenedAtMs) {
        if ((now - ts) < kOpenVisibleMinuteWindowMs)
            ++inLastMinute;
    }
    return inLastMinute >= kOpenVisibleLimitPerMinute
        || m_openVisibleOpenedAtMs.size() >= kOpenVisibleLimitPerHour;
}

void AuthReadService::recordOpenVisibleSuccess()
{
    qint64 const now = openVisibleNowMs();
    m_openVisibleOpenedAtMs.erase(
        std::remove_if(m_openVisibleOpenedAtMs.begin(), m_openVisibleOpenedAtMs.end(), [now](qint64 ts) {
            return (now - ts) >= kOpenVisibleHourWindowMs;
        }),
        m_openVisibleOpenedAtMs.end());
    m_openVisibleOpenedAtMs.append(now);
}

QJsonObject AuthReadService::buildOpenVisibleRateLimitedJson(QString const& space, QString const& url)
{
    return AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("denied"),
        QStringLiteral("rate_limited"),
        QStringLiteral("I have opened several tabs for you already. Wait a moment before I open more."),
        space,
        url);
}

bool AuthReadService::reserveVisualPick()
{
    if (isOpenVisibleRateLimited())
        return false;
    recordOpenVisibleSuccess();
    return true;
}

QString AuthReadService::buildAuthReadExtractScript(bool includeEmbedded, bool indexed)
{
    QString const mdScript = qstring_from_ak_string(kMarkdownExtractScript);
    QString const visHelper = AuthReadPolicy::sharedTextVisibilityJs();
    QString const capHelper = AuthReadPolicy::sharedCaptchaDetectJs() + AuthReadPolicy::sharedSignInDetectJs();
    QString const embeddedExpr = includeEmbedded
        ? EmbeddedMetadata::buildExtractExpression(/*includeCaptionTracks=*/true)
        : QStringLiteral("{}");
    QString script = QStringLiteral(R"RAVEL_JS(
(() => {
    const INCLUDE_EMBEDDED = %1;
    const INDEXED = %6;
    %4
    %5
    return ravelWithCaptchaContext((R, captcha) => {
    const curHref = R.str(location.href);
    if (captcha.state === 'interstitial') {
        return R.jsonStringify({
            _kind: 'extract',
            href: curHref,
            captcha_state: 'interstitial',
            has_password_wall: false,
            embedded: {},
        });
    }

    let mdTitle = '';
    let markdown = '';
    let plainText = '';
    let hiddenFiltered = 0;
    try {
        const mdJson = %2;
        const parsed = JSON.parse(mdJson);
        mdTitle = R.str(parsed.title);
        markdown = R.str(parsed.markdown);
        plainText = R.str(parsed.text);
        hiddenFiltered = Number(parsed.hidden_text_filtered || 0) || 0;
    } catch (_) {}

    plainText = ravelStripInvisible(plainText, true)
        .replace(/\r\n/g, '\n')
        .replace(/\n{3,}/g, '\n\n')
        .trim();

    let navStatus = 0;
    try {
        if (typeof performance !== 'undefined' && performance.getEntriesByType) {
            const navs = performance.getEntriesByType('navigation');
            if (navs && navs.length > 0 && typeof navs[0].responseStatus === 'number')
                navStatus = navs[0].responseStatus;
        }
    } catch (_) {}

    const captchaState = captcha.state;

    const signInState = ravelSignInState(R, plainText);

    // A spinner with no known end: the page is still fetching what it is for.
    let spinner = false;
    try {
        const spinners = R.apply(R.docQsa, document, ['[role="progressbar"]:not([aria-valuenow]),[aria-busy="true"]']);
        for (let i = 0; i < R.min(R.listLength(spinners), 10) && !spinner; ++i)
            spinner = ravelCaptchaElVisible(R, R.listAt(spinners, i), 8);
    } catch (_) {}

    let embedded = {};
    if (INCLUDE_EMBEDDED) {
        try {
            const res = %3;
            if (res && typeof res === 'object' && !Array.isArray(res))
                embedded = res;
        } catch (_) {}
    }

    // Only the trusted broker receives destinations. Never click an
    // element or use page-supplied reference numbers.
    const anchors = [];
    let omitted = false;
    if (INDEXED) {
        const list = R.apply(R.docQsa, document, ['a[href]']);
        let bytes = 0;
        for (let i = 0; i < R.listLength(list); ++i) {
            if (anchors.length >= 256 || i >= 4096 || bytes > 512 * 1024) { omitted = true; break; }
            const a = R.listAt(list, i);
            if (!ravelCaptchaElVisible(R, a, 1) || a.closest('[hidden],[inert],[aria-hidden="true"],[contenteditable],form')
                || a.hasAttribute('download') || a.hasAttribute('onclick') || !a.getAttribute('href').trim()) continue;
            const label = ravelStripInvisible(a.innerText || '', false).replace(/\s+/g,' ').trim().slice(0,160);
            const href = a.href;
            if (!label || typeof href !== 'string' || href.length > 8192) continue;
            bytes += href.length + label.length;
            anchors.push({label,href});
        }
    }
    return R.jsonStringify({
        _kind: 'extract',
        href: curHref,
        anchors, omitted,
        title: mdTitle || ravelStripInvisible(R.apply(R.docTitle, document, []), false).slice(0, 300),
        markdown,
        text: plainText,
        hidden_text_filtered: hiddenFiltered,
        http_status: navStatus,
        captcha_state: captchaState,
        has_password_wall: signInState !== 'none', // or a page that asks for a one-time code
        sign_in_state: signInState,
        spinner,
        embedded,
    });
    }, '{"_kind":"extract","captcha_state":"interstitial","failed_closed":true}');
})()
)RAVEL_JS")
                         .arg(includeEmbedded ? QStringLiteral("true") : QStringLiteral("false"), mdScript, embeddedExpr, visHelper, capHelper, indexed ? QStringLiteral("true") : QStringLiteral("false"));
    return script;
}

QString AuthReadService::buildReadinessProbeScript()
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    %1
    return ravelWithCaptchaContext((R, captcha) => {
    const href = R.str(location.href);
    const readyState = R.str(__S.get(document, 'readyState'));
    const title = R.trim(R.replace(R.apply(R.docTitle, document, []), R.re.wsRe, ' ')).replace(/[\u0000-\u001F\u007F-\u009F]/g, '').trim();
    const root = R.apply(R.docBody, document, []) || R.apply(R.docEl, document, []);
    const rawText = root ? ravelExtractVisibleText(root, 8192) : '';
    const trimmed = R.trim(R.replace(rawText, R.re.wsRe, ' '));

    const captchaState = captcha.state;
    const hasCaptcha = (captchaState === 'interstitial');

    let hasPasswordWall = false;
    try {
        const pwdInputs = Array.from(R.apply(R.docQsa, document, ['input[type="password"]'])).filter(el => {
            if (!el || R.nodeTypeOf(el) !== 1 || R.isHiddenProp(el)) return false;
            if (R.test(R.re.trueAttrRe, R.attr(el, 'aria-hidden'))) return false;
            try {
                const st = R.apply(R.getStyle, window, [el]);
                if (st && (R.test(R.re.noneRe, R.css(st, 'display')) || R.test(R.re.hiddenVisRe, R.css(st, 'visibility')))) return false;
            } catch (_) {}
            return true;
        });
        if (pwdInputs.length > 0) {
            const titleLower = R.lower(title);
            const headingText = Array.from(R.apply(R.docQsa, document, ['h1, h2, button, input[type="submit"]']))
                .slice(0, 12)
                .map(el => R.lower(__S.get(el, 'textContent') || R.attr(el, 'value')))
                .join(' ');
            const looksLikeLogin = /(sign\s*in|log\s*in|authenticate|enter\s+your\s+password|member\s+login)/.test(titleLower + ' ' + headingText);
            if (looksLikeLogin || trimmed.length < 600) {
                hasPasswordWall = true;
            }
        }
    } catch (_) {}

    return R.jsonStringify({
        _kind: 'probe',
        readyState,
        textLen: trimmed.length,
        textSample: trimmed.slice(0, 160),
        title,
        href,
        captchaState,
        hasCaptcha,
        hasPasswordWall,
    });
    }, '{"_kind":"probe","captchaState":"interstitial","hasCaptcha":true,"failed_closed":true}');
})()
)RAVEL_JS").arg(AuthReadPolicy::sharedTextVisibilityJs() + AuthReadPolicy::sharedCaptchaDetectJs());
}

bool AuthReadService::looksLikeLoadingShell(QString const& text)
{
    QString const collapsed = text.simplified().toLower();
    if (collapsed.isEmpty())
        return true;
    if (collapsed.size() >= kSubstantialTextChars)
        return false;
    static QRegularExpression const kLoadingRe(
        QStringLiteral(R"(^(?:loading|please\s+wait|one\s+moment|just\s+a\s+sec|fetching|initializing|spinner)(?:[\s.\x{2026}a-z0-9-]{0,40})?$)"),
        QRegularExpression::CaseInsensitiveOption);
    return kLoadingRe.match(collapsed).hasMatch();
}

void AuthReadService::startAuthRead(AuthReadRequestParams const& params, CompletionCallback callback)
{
    RavelConfig* cfg = m_config ? m_config.data() : RavelConfig::instance();

    if (!cfg || !cfg->automationEnabled()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_disabled"),
            QStringLiteral("Local automation is disabled (automation.enabled = false)."),
            params.space,
            params.url));
        return;
    }

    QString spaceId;
    QString spaceName;
    bool const found = resolveSpace(params.space, spaceId, spaceName);

    if (!cfg->automationSpaceEnabled()
        && ((found && m_tabManager && m_tabManager->isAutomationWorkspace(spaceId))
            || (!found && RavelConfig::isAutomationSpaceKey(params.space)))) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_space_disabled"),
            QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
            found ? spaceName : params.space,
            params.url));
        return;
    }

    PolicyDecision const decision = AuthReadPolicy::evaluateSpaceReadPolicy(
        cfg, found, spaceId, spaceName, params.url);
    if (!decision.allowed) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            decision.status,
            decision.reason,
            decision.message,
            found ? spaceName : params.space,
            params.url));
        return;
    }

    if (static_cast<int>(m_jobs.size() + m_pendingStartupReads.size()) >= kMaxConcurrentJobs) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("load_failed"),
            QStringLiteral("Too many concurrent offscreen background reads."),
            spaceName,
            decision.normalizedUrl));
        return;
    }

    auto parsedUrl = parse_user_url(decision.normalizedUrl);
    if (!parsedUrl.has_value()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("domain_not_allowed"),
            QStringLiteral("Invalid target URL."),
            spaceName,
            decision.normalizedUrl));
        return;
    }

    // Only "shared" may ever use the person's logins; every other mode reads in the private session.
    QString const loginsMode = cfg->spaceEffectiveLoginsMode(spaceId);
    bool const separateLogins = loginsMode != QStringLiteral("shared");
    if (ContentBlockerBridge::isStartupPolicyPending() || (separateLogins && AgentSessionGate::isPending())) {
        // RAV-103: wait until the deferred start-up content-blocker policy has been installed
        // so early automation reads never load pages with blocking still disabled. RAV-130: and
        // until the agents' saved logins are back, so the read isn't signed out.
        m_pendingStartupReads.push_back(PendingStartupRead {
            .params = params,
            .callback = std::move(callback),
            .spaceName = spaceName,
            .normalizedUrl = decision.normalizedUrl,
            .loginsMode = loginsMode,
        });
        return;
    }

    auto themeOrError = RavelWebApplication::load_default_system_theme();
    if (themeOrError.is_error()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("load_failed"),
            QStringLiteral("Failed to load browser theme for offscreen read."),
            spaceName,
            decision.normalizedUrl));
        return;
    }

    // The store's reservation can lag behind a Space change. A refused read
    // must never claim an as-yet unowned private session for Automation.
    bool const conflict = separateLogins && m_tabManager && m_tabManager->isAutomationWorkspace(spaceId)
        && m_tabManager->hasSandboxedSpaceBesidesAutomation();
    auto const owner = separateLogins && !conflict ? PrivateSessionOwner::claim(spaceId) : nullptr;
    if (separateLogins && !owner) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson("denied", "session_unavailable",
            tr("Another Space is using private logins."), spaceName, decision.normalizedUrl));
        return;
    }

    // Create a short-lived offscreen HeadlessWebView bound to the live RavelWebApplication
    // BrowsingSession (IsPrivate::No for shared Spaces, IsPrivate::Yes for sandboxed Spaces).
    // Note: pinned Ladybird exposes two sessions at a time (shared default jar + one temporary
    // private jar shared by all Sandboxed Spaces; PrivateSessionKeeper (RAV-54) keeps it alive while a
    // Sandboxed Space can use it, so a read after every Sandboxed tab was unloaded is still signed in).
    // Ravel strictly enforces per-Space trust, logins, allow_agent_auth, and allowed_domains policies.
    ensureDownloadGuardInstalled();
    auto viewOrError = WebView::HeadlessWebView::try_create(
        themeOrError.release_value(),
        { 1280, 720 },
        separateLogins ? WebView::IsPrivate::Yes : WebView::IsPrivate::No);
    if (viewOrError.is_error()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("load_failed"),
            QStringLiteral("Failed to create offscreen WebView."),
            spaceName,
            decision.normalizedUrl));
        return;
    }

    auto job = std::make_shared<ActiveJob>();
    job->spaceId = spaceId;
    job->spaceName = spaceName;
    job->loginsMode = loginsMode;
    job->requestedUrl = decision.normalizedUrl;
    job->finalUrl = decision.normalizedUrl;
    job->allowedDomains = decision.allowedDomains;
    job->startedHttps = decision.normalizedUrl.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive);
    job->includeEmbedded = params.includeEmbedded;
    job->indexed = params.indexed;
    job->surfaceOnAuth = params.surfaceOnAuth;
    job->maxChars = params.maxChars > 0 ? params.maxChars : 0;
    job->callback = std::move(callback);
    job->view = viewOrError.release_value();

    auto const jobPtr = job;
    m_jobs.push_back(job);

    if (automationClient) {
        connect(automationClient.data(), &QObject::destroyed, this, [this, weakJob = std::weak_ptr(jobPtr)] {
            if (auto pending = weakJob.lock(); pending && !pending->finished)
                finishJob(pending, {});
        });
    }
    // RequestServer waits for this decision before consulting the cookie jar.
    jobPtr->view->on_allow_network_request = [this, jobPtr, guard = std::weak_ptr(jobPtr->networkLifetime)](URL::URL const& url, ByteString const& type, Function<void(bool)> decide) {
        if (guard.expired() || jobPtr->finished || !m_config || !m_config->automationEnabled())
            return decide(false);
        QString target = qstring_from_ak_string(url.serialize());
        if (type == "main_frame"sv && !evaluateNavigationTarget(jobPtr, target))
            return decide(false);
        if (target.startsWith(QStringLiteral("wss://")))
            target.replace(0, 3, QStringLiteral("https"));
        else if (target.startsWith(QStringLiteral("ws://")))
            target.replace(0, 2, QStringLiteral("http"));
        QString normalized;
        QString host;
        if (!AuthReadPolicy::validateAuthHttpUrl(target, normalized, host)
            || (jobPtr->startedHttps && !normalized.startsWith(QStringLiteral("https://")))
            || !AuthReadPolicy::hostMatchesAllowlist(host, jobPtr->allowedDomains))
            return decide(false);

        decideNetworkRequest(jobPtr->networkLifetime.get(), [this, guard, jobPtr, host](QString& pendingHost, bool) {
            if (guard.expired() || jobPtr->finished || !m_config || !m_config->automationEnabled()
                || !AuthReadPolicy::hostMatchesAllowlist(host, m_config->spaceAutomationAllowedDomains(jobPtr->spaceId)))
                return false;
            bool pending = false;
            bool const allowed = AuthReadPolicy::spaceAllowsLiveHost(m_config, jobPtr->spaceId, jobPtr->spaceName,
                host, AuthReadPolicy::LiveHostCheck::Resolve, &pending);
            if (pending)
                pendingHost = host;
            return allowed;
        }, std::move(decide));
    };

    // S3: Auto-dismiss JS modal dialogs and refuse external prompts immediately so offscreen reads never hang.
    jobPtr->view->on_request_alert = [jobPtr](URL::Origin const&, AK::Utf16String const&) {
        if (!jobPtr->finished && jobPtr->view)
            jobPtr->view->alert_closed();
    };
    jobPtr->view->on_request_confirm = [jobPtr](URL::Origin const&, AK::Utf16String const&) {
        if (!jobPtr->finished && jobPtr->view)
            jobPtr->view->confirm_closed(false);
    };
    jobPtr->view->on_request_prompt = [jobPtr](URL::Origin const&, AK::Utf16String const&, AK::Utf16String const&) {
        if (!jobPtr->finished && jobPtr->view)
            jobPtr->view->prompt_closed({});
    };
    jobPtr->view->on_request_before_unload = [](AK::String const&, AK::Function<void(bool)> on_complete) {
        if (on_complete)
            on_complete(true);
    };
    jobPtr->view->on_request_external_url_confirmation = [](URL::URL const&, URL::Origin const&, WebView::ExternalURLHandler const&, AK::Function<void(bool)> on_complete) {
        if (on_complete)
            on_complete(false);
    };
    jobPtr->view->on_request_paste_confirmation = [](AK::Function<void(bool)> on_complete) {
        if (on_complete)
            on_complete(false);
    };

    int const clampedTimeout = std::clamp(
        params.timeoutMs > 0 ? params.timeoutMs : kDefaultTimeoutMs,
        kMinTimeoutMs,
        kMaxTimeoutMs);

    jobPtr->elapsedTimer.start();
    jobPtr->timeoutTimer = new QTimer(this);
    jobPtr->timeoutTimer->setSingleShot(true);
    jobPtr->timeoutTimer->setInterval(clampedTimeout);
    connect(jobPtr->timeoutTimer, &QTimer::timeout, this, [this, jobPtr]() {
        finishJob(
            jobPtr,
            AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("timeout"),
                QStringLiteral("Timed out waiting for signed-in background read."),
                jobPtr->spaceName,
                jobPtr->requestedUrl,
                jobPtr->finalUrl));
    });

    // Final grace attempt ~1.5 s before hard timeout so a loaded, allowlisted SPA
    // with continuously mutating DOM or hanging subresources is extracted instead of discarded.
    int const graceDelay = std::clamp(
        clampedTimeout - kGraceBeforeTimeoutMs,
        500,
        std::max(500, clampedTimeout - 300));
    jobPtr->graceTimer = new QTimer(this);
    jobPtr->graceTimer->setSingleShot(true);
    jobPtr->graceTimer->setInterval(graceDelay);
    connect(jobPtr->graceTimer, &QTimer::timeout, this, [this, jobPtr]() {
        if (jobPtr->finished || jobPtr->extractRequested || jobPtr->waitingCaptionFetch)
            return;
        // Skip grace extraction if no top-level response has arrived yet so timeoutTimer reports timeout cleanly.
        if (jobPtr->httpStatusCode == 0 && !jobPtr->loadFinished)
            return;
        if (!evaluateNavigationTarget(jobPtr, jobPtr->finalUrl))
            return;
        if (jobPtr->httpStatusCode == 401 || jobPtr->httpStatusCode == 403) {
            bool surfaced = false;
            if (jobPtr->surfaceOnAuth)
                surfaced = surfaceUrlInSpace(jobPtr->spaceId, jobPtr->finalUrl, nullptr, &jobPtr->attentionRequested);
            finishJob(
                jobPtr,
                AuthReadPolicy::buildNeedsAttentionJson(
                    QStringLiteral("login_required"),
                    jobPtr->spaceName,
                    jobPtr->requestedUrl,
                    jobPtr->finalUrl,
                    surfaced));
            return;
        }
        triggerFullExtraction(jobPtr, /*isFinalExtract=*/true);
    });

    // Enable network header observation on this short-lived view to inspect HTTP 401/403
    // and 3xx redirect Location headers before body extraction.
    jobPtr->view->did_connect_devtools_client();

    jobPtr->view->on_network_request_started = [jobPtr](
                                                   u64 requestId,
                                                   URL::URL const&,
                                                   ByteString const&,
                                                   Vector<HTTP::Header> const&,
                                                   ByteBuffer,
                                                   Optional<String>,
                                                   String,
                                                   bool isNavigation,
                                                   Web::Fetch::Infrastructure::RequestPriority) {
        if (jobPtr->finished || jobPtr->extractRequested)
            return;
        if (isNavigation) {
            jobPtr->hasTopLevelRequestId = true;
            jobPtr->topLevelRequestId = requestId;
        }
    };

    jobPtr->view->on_network_response_headers_received = [this, jobPtr](
                                                             u64 requestId,
                                                             u32 statusCode,
                                                             Optional<String> const&,
                                                             Vector<HTTP::Header> const& headers,
                                                             Requests::CacheState) {
        if (jobPtr->finished || jobPtr->extractRequested)
            return;
        if (!jobPtr->hasTopLevelRequestId || requestId != jobPtr->topLevelRequestId)
            return;

        jobPtr->httpStatusCode = static_cast<int>(statusCode);

        // M3: Abort immediately if the response attempts to trigger a file download
        // (Content-Disposition: attachment or non-HTML/non-text binary Content-Type).
        if (statusCode >= 200 && statusCode < 300 && is_download_response_headers(headers)) {
            finishJob(
                jobPtr,
                AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("download_blocked"),
                    QStringLiteral("Background reads cannot initiate file downloads."),
                    jobPtr->spaceName,
                    jobPtr->requestedUrl,
                    jobPtr->finalUrl));
            return;
        }

        // Inspect 3xx redirect Location headers immediately so cross-domain redirects
        // and HTTPS downgrades are aborted before fetching foreign content (M1, S1).
        if (statusCode >= 300 && statusCode < 400) {
            for (HTTP::Header const& h : headers) {
                QString const name = QString::fromUtf8(h.name.characters(), static_cast<qsizetype>(h.name.length())).trimmed().toLower();
                if (name != QStringLiteral("location"))
                    continue;
                QString const rawLoc = QString::fromUtf8(h.value.characters(), static_cast<qsizetype>(h.value.length())).trimmed();
                if (rawLoc.isEmpty())
                    break;

                QUrl const base(jobPtr->finalUrl);
                QUrl const resolved = base.resolved(QUrl(rawLoc));
                QString const resolvedStr = resolved.toString(QUrl::FullyEncoded);
                if (resolvedStr.isEmpty())
                    break;

                (void)evaluateNavigationTarget(jobPtr, resolvedStr);
                break;
            }
        }
    };

    jobPtr->view->on_url_change = [this, jobPtr](URL::URL const& nextUrl) {
        if (jobPtr->finished || !jobPtr->loadRequested)
            return;
        if (nextUrl.equals(URL::about_blank(), URL::ExcludeFragment::Yes))
            return;

        QString const urlStr = qstring_from_ak_string(nextUrl.serialize());
        if (!evaluateNavigationTarget(jobPtr, urlStr))
            return;

        // Navigation settled on a new allowlisted URL: reset DOM stability tracking so we
        // do not treat pre-redirect text as settled, without extending the hard timeout.
        jobPtr->loadFinished = false;
        jobPtr->lastProbeTextLen = -1;
        jobPtr->stableTicks = 0;
        jobPtr->sawHydrationGrowth = false;
        if (!jobPtr->extractRequested
            && !jobPtr->readinessPollingStarted
            && jobPtr->initialUrlRedirectResets < kMaxInitialRedirectResets
            && jobPtr->readinessPollTimer) {
            ++jobPtr->initialUrlRedirectResets;
            jobPtr->readinessPollTimer->setSingleShot(true);
            jobPtr->readinessPollTimer->start(jobPtr->readinessInitialDelayMs);
        }
    };

    jobPtr->view->on_web_content_crashed = [this, jobPtr](auto) {
        finishJob(
            jobPtr,
            AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("load_failed"),
                QStringLiteral("Page renderer exited unexpectedly during background read."),
                jobPtr->spaceName,
                jobPtr->requestedUrl,
                jobPtr->finalUrl));
    };

    jobPtr->onScriptResult = std::make_shared<std::function<void(Optional<AK::String>)>>([this, jobPtr](Optional<AK::String> value) {
        if (jobPtr->finished)
            return;
        if (!value.has_value()) {
            if (jobPtr->waitingCaptionFetch) {
                finishJobWithSuccess(jobPtr);
                return;
            }
            if (!jobPtr->extractRequested) {
                jobPtr->probeInFlight = false;
                return;
            }
            finishJob(
                jobPtr,
                AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    QStringLiteral("load_failed"),
                    QStringLiteral("Background page extraction returned non-string result."),
                    jobPtr->spaceName,
                    jobPtr->requestedUrl,
                    jobPtr->finalUrl));
            return;
        }

        QString const payload = qstring_from_ak_string(*value);
        QJsonParseError kindErr {};
        QJsonDocument const kindDoc = QJsonDocument::fromJson(payload.toUtf8(), &kindErr);
        QString const kind = (kindErr.error == QJsonParseError::NoError && kindDoc.isObject())
            ? kindDoc.object().value(QStringLiteral("_kind")).toString()
            : QString();

        if (kind == QStringLiteral("probe")) {
            handleReadinessProbeResult(jobPtr, kindDoc.object());
            return;
        }

        if (!jobPtr->extractRequested)
            return;

        if (!jobPtr->waitingCaptionFetch) {
            if (kind == QStringLiteral("caption"))
                return;
            handleInitialExtractionResult(jobPtr, payload);
            return;
        }

        // Handle caption transcript poll response.
        if (kindErr.error != QJsonParseError::NoError || !kindDoc.isObject())
            return;
        QJsonObject const statusObj = kindDoc.object();
        if (!statusObj.value(QStringLiteral("done")).toBool())
            return;

        QString const transcriptText = AuthReadPolicy::stripControlChars(
            statusObj.value(QStringLiteral("text")).toString(),
            true);
        if (!transcriptText.isEmpty() && jobPtr->captionTrackIndex >= 0) {
            QJsonArray tracks = jobPtr->extractedEmbedded.value(QStringLiteral("caption_tracks")).toArray();
            if (jobPtr->captionTrackIndex < tracks.size() && tracks.at(jobPtr->captionTrackIndex).isObject()) {
                QJsonObject trackObj = tracks.at(jobPtr->captionTrackIndex).toObject();
                trackObj.insert(QStringLiteral("transcript"), transcriptText.left(kMaxCaptionBytes));
                tracks[jobPtr->captionTrackIndex] = trackObj;
                jobPtr->extractedEmbedded.insert(QStringLiteral("caption_tracks"), tracks);
            }
        }

        finishJobWithSuccess(jobPtr);
    });

    jobPtr->view->on_load_finish = [this, jobPtr](URL::URL const& loadedUrl) {
        if (jobPtr->finished || !jobPtr->loadRequested)
            return;
        if (loadedUrl.equals(URL::about_blank(), URL::ExcludeFragment::Yes))
            return;

        QString const urlStr = qstring_from_ak_string(loadedUrl.serialize());
        if (!evaluateNavigationTarget(jobPtr, urlStr))
            return;

        if (jobPtr->httpStatusCode == 401 || jobPtr->httpStatusCode == 403) {
            bool surfaced = false;
            if (jobPtr->surfaceOnAuth)
                surfaced = surfaceUrlInSpace(jobPtr->spaceId, jobPtr->finalUrl, nullptr, &jobPtr->attentionRequested);
            finishJob(
                jobPtr,
                AuthReadPolicy::buildNeedsAttentionJson(
                    QStringLiteral("login_required"),
                    jobPtr->spaceName,
                    jobPtr->requestedUrl,
                    jobPtr->finalUrl,
                    surfaced));
            return;
        }

        jobPtr->loadFinished = true;
        if (jobPtr->extractRequested || jobPtr->waitingCaptionFetch)
            return;
        triggerFullExtraction(jobPtr, /*isFinalExtract=*/jobPtr->hydrationWaited);
    };

    // Start bounded DOM-readiness polling so heavy React SPAs with hanging subresources
    // (analytics/beacons/images preventing window.onload) still extract cleanly once settled.
    int const initialReadinessDelay = std::min(
        kReadinessInitialDelayMs,
        std::max(500, clampedTimeout / 3));
    startReadinessPolling(jobPtr, initialReadinessDelay, kReadinessPollIntervalMs);

    jobPtr->timeoutTimer->start();
    jobPtr->graceTimer->start();
    auto load = [this, guard = std::weak_ptr(jobPtr->networkLifetime), jobPtr, url = *parsedUrl, host = decision.host] {
        if (guard.expired() || jobPtr->finished)
            return;
        if (!AuthReadPolicy::spaceAllowsLiveHost(m_config, jobPtr->spaceId, jobPtr->spaceName, host)) {
            finishJob(jobPtr, AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("denied"),
                QStringLiteral("domain_not_allowed"), QStringLiteral("This website did not resolve to a public address.")));
            return;
        }
        jobPtr->loadRequested = true;
        jobPtr->view->load_from_browser_ui(url);
    };
    if (decision.host == QStringLiteral("localhost") || decision.host == QStringLiteral("127.0.0.1"))
        load();
    else
        AuthReadPolicy::resolvePublicWebHostsInBackground({ decision.host }, this, std::move(load));
}

void AuthReadService::startReadinessPolling(JobPtr job, int initialDelayMs, int intervalMs)
{
    if (!job || job->finished)
        return;

    job->readinessInitialDelayMs = std::max(100, initialDelayMs);
    job->readinessIntervalMs = std::max(100, intervalMs);
    job->readinessPollingStarted = false;
    job->probeInFlight = false;

    if (!job->readinessPollTimer) {
        job->readinessPollTimer = new QTimer(this);
        connect(job->readinessPollTimer, &QTimer::timeout, this, [this, job]() {
            if (job->finished || job->extractRequested || job->waitingCaptionFetch)
                return;
            if (!job->readinessPollingStarted) {
                job->readinessPollingStarted = true;
                job->readinessPollTimer->setSingleShot(false);
                job->readinessPollTimer->setInterval(job->readinessIntervalMs);
                job->readinessPollTimer->start();
            }
            sendReadinessProbe(job);
        });
    } else {
        job->readinessPollTimer->stop();
    }

    job->readinessPollTimer->setSingleShot(true);
    job->readinessPollTimer->start(job->readinessInitialDelayMs);
}

void AuthReadService::sendReadinessProbe(JobPtr job)
{
    if (!job || job->finished || !job->view || job->extractRequested || job->waitingCaptionFetch)
        return;
    if (job->hydrationDeadlineMs >= 0 && job->elapsedTimer.elapsed() >= job->hydrationDeadlineMs) {
        triggerFullExtraction(job, /*isFinalExtract=*/true);
        return;
    }
    if (job->probeInFlight)
        return;

    QString const probeScript = buildReadinessProbeScript();
    QByteArray const utf8 = probeScript.toUtf8();
    auto akScript = AK::String::from_utf8(AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())));
    if (akScript.is_error())
        return;
    job->probeInFlight = true;
    job->runScript(akScript.release_value());
}

void AuthReadService::handleReadinessProbeResult(JobPtr job, QJsonObject const& probeObj)
{
    if (!job || job->finished)
        return;
    job->probeInFlight = false;
    if (job->extractRequested || job->waitingCaptionFetch)
        return;

    QString const probeCaptchaState = probeObj.value(QStringLiteral("captchaState")).toString();
    if (probeObj.value(QStringLiteral("failed_closed")).toBool(false)
        || probeCaptchaState == QStringLiteral("interstitial")) {
        bool const surfaced = surfaceSafeJobUrl(job);
        finishJob(
            job,
            AuthReadPolicy::buildNeedsAttentionJson(
                QStringLiteral("captcha"),
                job->spaceName,
                job->requestedUrl,
                job->finalUrl,
                surfaced,
                probeObj.value(QStringLiteral("failed_closed")).toBool(false) ? AuthReadPolicy::captchaCheckFailedMessage() : QString()));
        return;
    }

    QString const href = probeObj.value(QStringLiteral("href")).toString().trimmed();
    if (href.isEmpty() || href.startsWith(QStringLiteral("about:blank"), Qt::CaseInsensitive)) {
        if (job->hydrationDeadlineMs >= 0 && job->elapsedTimer.elapsed() >= job->hydrationDeadlineMs)
            triggerFullExtraction(job, /*isFinalExtract=*/true);
        return;
    }

    // M1/S1: Re-check allowed_domains and login/SSO rules on every probe!
    if (!evaluateNavigationTarget(job, href))
        return;

    if (job->httpStatusCode == 401 || job->httpStatusCode == 403) {
        bool surfaced = false;
        if (job->surfaceOnAuth)
            surfaced = surfaceUrlInSpace(job->spaceId, job->finalUrl, nullptr, &job->attentionRequested);
        finishJob(
            job,
            AuthReadPolicy::buildNeedsAttentionJson(
                QStringLiteral("login_required"),
                job->spaceName,
                job->requestedUrl,
                job->finalUrl,
                surfaced));
        return;
    }

    QString const textSample = AuthReadPolicy::stripControlChars(probeObj.value(QStringLiteral("textSample")).toString(), true);
    bool const hasPasswordWall = probeObj.value(QStringLiteral("hasPasswordWall")).toBool(false);

    PageAttentionKind attention = PageAttentionKind::None;
    if (probeCaptchaState != QStringLiteral("widget") && probeCaptchaState != QStringLiteral("none"))
        attention = PageAttentionKind::Captcha;
    else if (hasPasswordWall)
        attention = PageAttentionKind::LoginRequired;
    if (attention != PageAttentionKind::None) {
        QString const reason = (attention == PageAttentionKind::Captcha)
            ? QStringLiteral("captcha")
            : QStringLiteral("login_required");
        bool const surfaced = surfaceSafeJobUrl(job);
        finishJob(
            job,
            AuthReadPolicy::buildNeedsAttentionJson(
                reason,
                job->spaceName,
                job->requestedUrl,
                job->finalUrl,
                surfaced));
        return;
    }

    QString const readyState = probeObj.value(QStringLiteral("readyState")).toString().trimmed().toLower();
    bool const domReady = (readyState == QStringLiteral("interactive") || readyState == QStringLiteral("complete"));
    int const textLen = probeObj.value(QStringLiteral("textLen")).toInt(0);
    bool const loadingShell = (textLen <= 0) || (textLen < kSubstantialTextChars && looksLikeLoadingShell(textSample));

    if (job->hydrationDeadlineMs >= 0 && job->elapsedTimer.elapsed() >= job->hydrationDeadlineMs) {
        triggerFullExtraction(job, /*isFinalExtract=*/true);
        return;
    }

    if (domReady && textLen > 0 && !loadingShell) {
        // If on_load_finish already fired on a near-empty shell and React just populated DOM text,
        // wait one ~600 ms settle tick so trailing list items finish mounting, then extract.
        if (job->loadFinished && job->lastProbeTextLen >= 0 && textLen > job->lastProbeTextLen + 4) {
            job->sawHydrationGrowth = true;
            job->lastProbeTextLen = textLen;
            job->stableTicks = 1;
            if (job->readinessPollTimer) {
                job->readinessPollTimer->setInterval(kHydrationPostGrowthSettleMs);
                job->readinessPollTimer->start();
            }
            return;
        }

        if (job->lastProbeTextLen >= 0 && std::abs(textLen - job->lastProbeTextLen) <= 4) {
            ++job->stableTicks;
        } else {
            job->lastProbeTextLen = textLen;
            job->stableTicks = 1;
        }

        if (job->stableTicks >= 2 || (job->loadFinished && job->sawHydrationGrowth)) {
            triggerFullExtraction(job, /*isFinalExtract=*/true);
            return;
        }
    } else if (textLen >= 0 && job->lastProbeTextLen < 0) {
        job->lastProbeTextLen = textLen;
    }
}

void AuthReadService::triggerFullExtraction(JobPtr job, bool isFinalExtract)
{
    if (!job || job->finished || !job->view || job->extractRequested || job->waitingCaptionFetch)
        return;

    if (job->readinessPollTimer)
        job->readinessPollTimer->stop();
    job->probeInFlight = false;
    job->extractRequested = true;
    job->isFinalExtract = isFinalExtract;

    QString const script = buildAuthReadExtractScript(job->includeEmbedded, job->indexed);
    QByteArray const utf8 = script.toUtf8();
    auto akScript = AK::String::from_utf8(AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())));
    if (akScript.is_error()) {
        finishJob(
            job,
            AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("load_failed"),
                QStringLiteral("Failed to prepare read-only extraction script."),
                job->spaceName,
                job->requestedUrl,
                job->finalUrl));
        return;
    }
    job->runScript(akScript.release_value());
}

void AuthReadService::handleInitialExtractionResult(JobPtr job, QString const& jsonPayload)
{
    if (!job || job->finished)
        return;

    QJsonParseError parseErr {};
    QJsonDocument const doc = QJsonDocument::fromJson(jsonPayload.toUtf8(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        finishJob(
            job,
            AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("load_failed"),
                QStringLiteral("Malformed JSON from page extractor."),
                job->spaceName,
                job->requestedUrl,
                job->finalUrl));
        return;
    }

    QJsonObject const obj = doc.object();
    QString const captchaState = obj.value(QStringLiteral("captcha_state")).toString();
    if (obj.value(QStringLiteral("failed_closed")).toBool(false)
        || captchaState == QStringLiteral("interstitial")) {
        bool const surfaced = surfaceSafeJobUrl(job);
        finishJob(
            job,
            AuthReadPolicy::buildNeedsAttentionJson(
                QStringLiteral("captcha"),
                job->spaceName,
                job->requestedUrl,
                job->finalUrl,
                surfaced,
                obj.value(QStringLiteral("failed_closed")).toBool(false) ? AuthReadPolicy::captchaCheckFailedMessage() : QString()));
        return;
    }

    QString const extractedHref = obj.value(QStringLiteral("href")).toString().trimmed();
    bool const isUncommittedBlank = extractedHref.isEmpty()
        || extractedHref.startsWith(QStringLiteral("about:blank"), Qt::CaseInsensitive);
    if (isUncommittedBlank) {
        if (job->isFinalExtract) {
            finishJob(
                job,
                AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    QStringLiteral("timeout"),
                    QStringLiteral("Timed out waiting for signed-in background read."),
                    job->spaceName,
                    job->requestedUrl,
                    job->finalUrl));
            return;
        }
    } else if (!evaluateNavigationTarget(job, extractedHref)) {
        return;
    }

    QString title = AuthReadPolicy::truncateChars(
        AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("title")).toString(), false), 300);
    if (title.isEmpty() && job->view) {
        title = AuthReadPolicy::truncateChars(
            AuthReadPolicy::stripControlChars(qstring_from_ak_string(job->view->title().to_utf8()), false), 300);
    }

    QString markdown = AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("markdown")).toString(), true);
    QString text = AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("text")).toString(), true);
    int const hiddenFiltered = std::max(0, obj.value(QStringLiteral("hidden_text_filtered")).toInt(0));
    int const jsHttpStatus = obj.value(QStringLiteral("http_status")).toInt(0);
    int const effectiveStatus = job->httpStatusCode > 0 ? job->httpStatusCode : jsHttpStatus;
    bool const hasPasswordWall = obj.value(QStringLiteral("has_password_wall")).toBool(false);

    PageAttentionKind attention = PageAttentionKind::None;
    job->extractedVisibleCaptcha = false;
    if (captchaState == QStringLiteral("widget")) {
        if (effectiveStatus == 401 || effectiveStatus == 403
            || AuthReadPolicy::isLoginOrSsoUrl(job->finalUrl) || hasPasswordWall) {
            attention = PageAttentionKind::LoginRequired;
        } else {
            job->extractedVisibleCaptcha = true;
        }
    } else if (captchaState == QStringLiteral("none")) {
        if (effectiveStatus == 401 || effectiveStatus == 403
            || AuthReadPolicy::isLoginOrSsoUrl(job->finalUrl) || hasPasswordWall) {
            attention = PageAttentionKind::LoginRequired;
        }
    } else {
        attention = PageAttentionKind::Captcha;
    }
    if (attention != PageAttentionKind::None) {
        QString const reason = (attention == PageAttentionKind::Captcha)
            ? QStringLiteral("captcha")
            : QStringLiteral("login_required");
        bool const surfaced = surfaceSafeJobUrl(job);
        finishJob(
            job,
            AuthReadPolicy::buildNeedsAttentionJson(
                reason,
                job->spaceName,
                job->requestedUrl,
                job->finalUrl,
                surfaced));
        return;
    }

    // If on_load_finish fired early on a near-empty or loading SPA shell (e.g. React mounting
    // <div id="app"></div>), allow up to ~2.5 s of bounded hydration polling before extracting.
    qsizetype const visibleLen = text.trimmed().size();
    QJsonObject const sanitizedEmbedded = job->includeEmbedded
        ? EmbeddedMetadata::sanitize(
            obj.value(QStringLiteral("embedded")).toObject(),
            job->finalUrl,
            EmbeddedMetadata::kMaxEmbeddedBytes,
            /*allowCaptionTracks=*/true)
        : QJsonObject {};
    bool const hasEmbedded = job->includeEmbedded && !sanitizedEmbedded.isEmpty();
    bool const isEmptyOrLoadingShell = (visibleLen < kNearEmptyShellChars)
        || (visibleLen < kSubstantialTextChars && looksLikeLoadingShell(text));
    // RAV-291: sites like X draw everything by script, well after the load has finished. A page that
    // shows nothing (or only says it is loading, or shows a spinner) is waited for until the grace
    // attempt just before the time limit.
    qint64 const elapsedMs = job->elapsedTimer.elapsed();
    if (job->firstExtractMs < 0)
        job->firstExtractMs = elapsedMs;
    bool const stillFetching = looksLikeLoadingShell(text)
        || (obj.value(QStringLiteral("spinner")).toBool(false) && visibleLen < kSpinnerPageMaxChars
            && elapsedMs - job->firstExtractMs < kSpinnerMaxWaitMs);
    bool const mayWaitMore = stillFetching && job->graceTimer && job->graceTimer->isActive();
    if (!hasEmbedded && (mayWaitMore || (!job->isFinalExtract && !job->hydrationWaited && isEmptyOrLoadingShell))) {
        job->hydrationWaited = true;
        job->extractRequested = false;
        job->hydrationDeadlineMs = job->elapsedTimer.elapsed() + kHydrationMaxWaitMs;
        job->lastProbeTextLen = static_cast<int>(visibleLen);
        job->stableTicks = (visibleLen > 0 && !looksLikeLoadingShell(text)) ? 1 : 0;
        job->sawHydrationGrowth = false;
        startReadinessPolling(job, kReadinessPollIntervalMs, kReadinessPollIntervalMs);
        return;
    }

    // Apply bounded length caps & optional max_chars.
    bool truncated = false;
    int const effectiveLimit = (job->maxChars > 0)
        ? std::min(job->maxChars, kMaxExtractedTextChars)
        : kMaxExtractedTextChars;

    bool mdTrunc = false;
    bool txtTrunc = false;
    markdown = AuthReadPolicy::truncateChars(markdown, effectiveLimit, &mdTrunc);
    text = AuthReadPolicy::truncateChars(text, effectiveLimit, &txtTrunc);
    truncated = mdTrunc || txtTrunc;

    job->extractedTitle = title;
    if (job->indexed)
        job->indexData = { { "anchors", obj.value("anchors") }, { "omitted", obj.value("omitted") }, { "href", obj.value("href") } };
    job->extractedMarkdown = markdown;
    job->extractedText = text;
    job->extractedEmbedded = sanitizedEmbedded;
    job->extractedTruncated = truncated;
    job->extractedHiddenFiltered = hiddenFiltered;

    // RAV-291: nothing at all is never a successful read. With a CAPTCHA on it the page needs the person,
    // and finishJob() says so.
    if (!job->extractedVisibleCaptcha && !hasEmbedded && visibleLen == 0 && markdown.trimmed().isEmpty()) {
        finishJob(job, AuthReadPolicy::buildPageEmptyJson(job->spaceName, job->requestedUrl, job->finalUrl));
        return;
    }

    // Optional strictly read-only, zero-click GET fetch for an allowlisted/same-origin
    // YouTube caption track URL when include_embedded == true.
    if (job->includeEmbedded && job->extractedEmbedded.contains(QStringLiteral("caption_tracks"))) {
        QJsonArray const tracks = job->extractedEmbedded.value(QStringLiteral("caption_tracks")).toArray();
        QUrl const pageOrigin(job->finalUrl);
        for (int i = 0; i < tracks.size(); ++i) {
            QJsonObject const t = tracks.at(i).toObject();
            QString const rawTrackUrl = t.value(QStringLiteral("base_url")).toString().trimmed();
            if (rawTrackUrl.isEmpty())
                continue;
            QUrl const resolvedTrack = pageOrigin.resolved(QUrl(rawTrackUrl));
            QString const resolvedStr = resolvedTrack.toString(QUrl::FullyEncoded);
            QString normTrack;
            QString trackHost;
            if (!AuthReadPolicy::validateAuthHttpUrl(resolvedStr, normTrack, trackHost))
                continue;
            if (job->startedHttps && !normTrack.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive))
                continue;
            bool const sameOrigin = (resolvedTrack.scheme() == pageOrigin.scheme()
                && resolvedTrack.host().compare(pageOrigin.host(), Qt::CaseInsensitive) == 0
                && resolvedTrack.port(-1) == pageOrigin.port(-1));
            if (sameOrigin && AuthReadPolicy::hostMatchesAllowlist(trackHost, job->allowedDomains)
                && (trackHost == QStringLiteral("www.youtube.com") || trackHost == QStringLiteral("youtube.com")
#if RAVEL_BUILD_TESTS
                    || (trackHost == QStringLiteral("127.0.0.1")
                        && QCoreApplication::arguments().contains(QStringLiteral("--verify-auth-read")))
#endif
                    )
                && resolvedTrack.path() == QStringLiteral("/api/timedtext")) {
                startCaptionTranscriptFetch(job, normTrack, i, sameOrigin);
                return;
            }
        }
    }

    finishJobWithSuccess(job);
}

void AuthReadService::startCaptionTranscriptFetch(JobPtr job, QString const& trackUrl, int trackIndex, bool isSameOrigin)
{
    if (!job || job->finished || !job->view)
        return;

    job->waitingCaptionFetch = true;
    job->captionTrackIndex = trackIndex;
    job->captionToken = QStringLiteral("ravel-caption-%1").arg(m_nextTokenId++);

    QString const urlJson = QString::fromUtf8(QJsonDocument(QJsonArray { trackUrl }).toJson(QJsonDocument::Compact));
    QString const kickScript = QStringLiteral(R"RAVEL_JS(
(() => {
    const key = Symbol.for(%1);
    const url = (%2)[0];
    const sameOrigin = %5;
    const maxBytes = %4;
    const state = { done: false, text: '' };
    Object.defineProperty(globalThis, key, { value: state, configurable: true, enumerable: false, writable: true });
    try {
        const ctrl = typeof AbortController !== 'undefined' ? new AbortController() : null;
        const timer = ctrl ? setTimeout(() => { try { ctrl.abort(); } catch (_) {} }, %3) : null;
        const opts = {
            method: 'GET',
            credentials: 'same-origin',
            redirect: 'error',
            mode: sameOrigin ? 'same-origin' : 'cors',
            signal: ctrl ? ctrl.signal : undefined
        };
        fetch(url, opts)
            .then(async r => {
                if (!r || !r.ok || r.redirected) return '';
                const finalParsed = new URL(r.url || url, location.href);
                if (sameOrigin) {
                    if (r.type !== 'basic' || finalParsed.origin !== location.origin) return '';
                } else {
                    const reqParsed = new URL(url, location.href);
                    if (finalParsed.origin !== reqParsed.origin) return '';
                }
                if (r.body && typeof r.body.getReader === 'function') {
                    const reader = r.body.getReader();
                    const dec = new TextDecoder('utf-8', { fatal: false });
                    let total = 0;
                    let out = '';
                    try {
                        while (true) {
                            const chunk = await reader.read();
                            if (!chunk || chunk.done) break;
                            const val = chunk.value;
                            if (val && val.byteLength) {
                                const remain = maxBytes - total;
                                if (val.byteLength >= remain) {
                                    out += dec.decode(val.subarray(0, remain), { stream: false });
                                    total = maxBytes;
                                    try { await reader.cancel(); } catch (_) {}
                                    return out;
                                }
                                out += dec.decode(val, { stream: true });
                                total += val.byteLength;
                            }
                        }
                        out += dec.decode();
                        return out;
                    } catch (_) {
                        try { await reader.cancel(); } catch (__) {}
                        return '';
                    }
                }
                const cl = Number(r.headers && r.headers.get ? r.headers.get('content-length') : 0);
                if (Number.isFinite(cl) && cl > maxBytes) return '';
                const txt = await r.text();
                return String(txt || '').slice(0, maxBytes);
            })
            .then(txt => {
                if (timer) clearTimeout(timer);
                state.text = String(txt || '').slice(0, maxBytes);
                state.done = true;
            })
            .catch(() => {
                if (timer) clearTimeout(timer);
                state.done = true;
            });
    } catch (_) {
        state.done = true;
    }
    return JSON.stringify({ _kind: 'caption', done: state.done, text: state.text });
})()
)RAVEL_JS")
                                   .arg(
                                       QString::fromUtf8(QJsonDocument(QJsonArray { job->captionToken }).toJson(QJsonDocument::Compact)).mid(1).chopped(1),
                                       urlJson,
                                       QString::number(kCaptionFetchTimeoutMs),
                                       QString::number(kMaxCaptionBytes),
                                       isSameOrigin ? QStringLiteral("true") : QStringLiteral("false"));

    QByteArray const utf8 = kickScript.toUtf8();
    auto akScript = AK::String::from_utf8(AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())));
    if (akScript.is_error()) {
        finishJobWithSuccess(job);
        return;
    }

    job->captionPollTimer = new QTimer(this);
    job->captionPollTimer->setInterval(kCaptionPollIntervalMs);
    connect(job->captionPollTimer, &QTimer::timeout, this, [this, job]() {
        pollCaptionTranscriptFetch(job);
    });
    job->captionPollTimer->start();

    job->captionTimeoutTimer = new QTimer(this);
    job->captionTimeoutTimer->setSingleShot(true);
    job->captionTimeoutTimer->setInterval(kCaptionFetchTimeoutMs + 250);
    connect(job->captionTimeoutTimer, &QTimer::timeout, this, [this, job]() {
        finishJobWithSuccess(job);
    });
    job->captionTimeoutTimer->start();

    job->runScript(akScript.release_value());
}

void AuthReadService::pollCaptionTranscriptFetch(JobPtr job)
{
    if (!job || job->finished || !job->view || !job->waitingCaptionFetch)
        return;

    QString const keyLiteral = QString::fromUtf8(QJsonDocument(QJsonArray { job->captionToken }).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
    QString const pollScript = QStringLiteral(R"RAVEL_JS(
(() => {
    const key = Symbol.for(%1);
    const st = globalThis[key];
    if (!st) return JSON.stringify({ _kind: 'caption', done: true, text: '' });
    if (st.done) {
        const res = { _kind: 'caption', done: true, text: String(st.text || '') };
        try { delete globalThis[key]; } catch (_) {}
        return JSON.stringify(res);
    }
    return JSON.stringify({ _kind: 'caption', done: false, text: '' });
})()
)RAVEL_JS")
                                   .arg(keyLiteral);

    QByteArray const utf8 = pollScript.toUtf8();
    auto akScript = AK::String::from_utf8(AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())));
    if (!akScript.is_error())
        job->runScript(akScript.release_value());
}

bool AuthReadService::surfaceSafeJobUrl(JobPtr job)
{
    if (!job->surfaceOnAuth)
        return false;
    QString normalized;
    QString host;
    bool const allowed = AuthReadPolicy::validateAuthHttpUrl(job->finalUrl, normalized, host)
        && AuthReadPolicy::hostMatchesAllowlist(host, job->allowedDomains);
    return surfaceUrlInSpace(job->spaceId, allowed ? normalized : job->requestedUrl, nullptr, &job->attentionRequested);
}

void AuthReadService::finishJobWithSuccess(JobPtr job)
{
    finishJob(
        job,
        AuthReadPolicy::buildSuccessJson(
            job->spaceName,
            job->requestedUrl,
            job->finalUrl,
            job->extractedTitle,
            job->extractedMarkdown,
            job->extractedText,
            job->extractedEmbedded,
            job->includeEmbedded,
            job->extractedTruncated,
            job->extractedHiddenFiltered));
}

void AuthReadService::stopJob(JobPtr job, bool deferDeletion)
{
    job->finished = true;
    auto stopTimer = [deferDeletion](QTimer*& timer) {
        if (!timer)
            return;
        timer->stop();
        if (deferDeletion)
            timer->deleteLater();
        else
            delete timer;
        timer = nullptr;
    };
    stopTimer(job->timeoutTimer);
    stopTimer(job->graceTimer);
    stopTimer(job->readinessPollTimer);
    stopTimer(job->captionPollTimer);
    stopTimer(job->captionTimeoutTimer);

    if (job->view) {
        job->networkLifetime.reset();
        job->view->on_allow_network_request = nullptr;
        job->view->on_url_change = nullptr;
        job->view->on_load_finish = nullptr;
        job->onScriptResult.reset();
        job->view->on_web_content_crashed = nullptr;
        job->view->on_network_request_started = nullptr;
        job->view->on_network_response_headers_received = nullptr;
        job->view->on_request_alert = nullptr;
        job->view->on_request_confirm = nullptr;
        job->view->on_request_prompt = nullptr;
        job->view->on_request_before_unload = nullptr;
        job->view->on_request_external_url_confirmation = nullptr;
        job->view->on_request_paste_confirmation = nullptr;
        job->view->did_disconnect_devtools_client();
        job->view->stop_loading();
    }
}

void AuthReadService::finishJob(JobPtr job, QJsonObject const& result)
{
    if (!job || job->finished)
        return;
    stopJob(job, /*deferDeletion=*/true);
    OwnPtr<WebView::HeadlessWebView> viewToDestroy = move(job->view);

    QString const loginsMode = job->loginsMode;
    bool const attentionRequested = job->attentionRequested;
    bool const visibleCaptcha = job->extractedVisibleCaptcha;
    CompletionCallback cb = std::move(job->callback);

    std::erase(m_jobs, job);

    // Defer destroying the HeadlessWebView to the next tick so we never destroy it
    // while inside one of its own callbacks, while still guaranteeing immediate teardown.
    if (viewToDestroy) {
        auto holder = std::make_shared<OwnPtr<WebView::HeadlessWebView>>(move(viewToDestroy));
        QTimer::singleShot(0, this, [holder]() {
            if (!holder || !*holder)
                return;
            (*holder)->close_child_web_views();
            (*holder)->force_close();
            holder->clear();
        });
    }

    if (cb) {
        QJsonObject finalResult = result;
        if (job->indexed && result.value("ok").toBool())
            finalResult.insert("_index", job->indexData);
        if (finalResult.value(QStringLiteral("ok")).toBool(false) && !finalResult.contains(QStringLiteral("source")))
            finalResult.insert(QStringLiteral("source"), QStringLiteral("auth_read"));
        if (!loginsMode.isEmpty() && !finalResult.contains(QStringLiteral("logins")))
            finalResult.insert(QStringLiteral("logins"), loginsMode);
        if (attentionRequested && !finalResult.contains(QStringLiteral("attention_requested")))
            finalResult.insert(QStringLiteral("attention_requested"), true);
        if (visibleCaptcha && finalResult.value(QStringLiteral("ok")).toBool(false))
            AuthReadPolicy::attachVisibleCaptchaNotice(finalResult, attentionRequested);
        cb(finalResult);
    }
}

void AuthReadService::handleOpenVisibleAsync(QString const& spaceQuery, QString const& rawUrl, CompletionCallback callback)
{
    if (!callback)
        return;

    QPointer<AuthReadService> safeForFinish(this);
    auto finishWithDecision = [safeForFinish](bool found, QString const& spaceId, QString const& spaceName, QString const& query, QString const& url, PolicyDecision const& decision) -> QJsonObject {
        if (!decision.allowed) {
            return AuthReadPolicy::buildDeniedOrErrorJson(
                decision.status,
                decision.reason,
                decision.message,
                found ? spaceName : query,
                url);
        }
        if (!safeForFinish) {
            return AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("load_failed"),
                QStringLiteral("Unable to open visible tab in the requested Space."),
                spaceName,
                decision.normalizedUrl);
        }
        if (safeForFinish->isOpenVisibleRateLimited())
            return buildOpenVisibleRateLimitedJson(spaceName, decision.normalizedUrl);
        int tabId = -1;
        bool attentionRequested = false;
        if (!safeForFinish->surfaceUrlInSpace(spaceId, decision.normalizedUrl, &tabId, &attentionRequested, /*activateInCurrentSpace=*/false)) {
            return AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("load_failed"),
                QStringLiteral("Unable to open visible tab in the requested Space."),
                spaceName,
                decision.normalizedUrl);
        }
        safeForFinish->recordOpenVisibleSuccess();
        QJsonObject obj;
        obj.insert(QStringLiteral("ok"), true);
        obj.insert(QStringLiteral("status"), QStringLiteral("ok"));
        obj.insert(QStringLiteral("space"), spaceName);
        obj.insert(QStringLiteral("space_id"), spaceId);
        obj.insert(QStringLiteral("tab_id"), tabId);
        obj.insert(QStringLiteral("url"), decision.normalizedUrl);
        if (attentionRequested)
            obj.insert(QStringLiteral("attention_requested"), true);
        return obj;
    };

    // Look up both the active Space and its permissions again after DNS.
    auto checkSpace = [this, spaceQuery, rawUrl](bool& found, QString& spaceId, QString& spaceName) {
        RavelConfig* cfg = m_config ? m_config.data() : RavelConfig::instance();
        if (spaceQuery.trimmed().isEmpty()) {
            if (m_tabManager) {
                spaceId = m_tabManager->activeWorkspaceId();
                spaceName = m_tabManager->activeWorkspaceName();
                found = !spaceId.isEmpty();
            }
        } else {
            found = resolveSpace(spaceQuery, spaceId, spaceName);
        }

        if (cfg && cfg->automationEnabled() && !cfg->automationSpaceEnabled()
            && ((found && m_tabManager && m_tabManager->isAutomationWorkspace(spaceId))
                || (!found && RavelConfig::isAutomationSpaceKey(spaceQuery)))) {
            PolicyDecision denied;
            denied.status = QStringLiteral("denied");
            denied.reason = QStringLiteral("automation_space_disabled");
            denied.message = QStringLiteral("The dedicated Automation Space is turned off. Turn it on in Settings > Automation.");
            return denied;
        }
        return AuthReadPolicy::evaluateOpenVisiblePolicy(
            cfg, found, spaceId, spaceName, rawUrl, AuthReadPolicy::LiveHostCheck::Resolve);
    };

    QString spaceId;
    QString spaceName;
    bool found = false;
    AuthReadPolicy::takeHostsAwaitingLookup();
    PolicyDecision const decision = checkSpace(found, spaceId, spaceName);
    QStringList hosts = AuthReadPolicy::takeHostsAwaitingLookup();
    if (decision.reason != QStringLiteral("address_check_pending")) {
        callback(finishWithDecision(found, spaceId, spaceName, spaceQuery, rawUrl, decision));
        return;
    }

    if (isOpenVisibleRateLimited()) {
        callback(buildOpenVisibleRateLimitedJson(found ? spaceName : spaceQuery, rawUrl));
        return;
    }

    if (hosts.isEmpty() && !decision.host.isEmpty())
        hosts.append(decision.host);

    auto done = std::make_shared<bool>(false);
    quint64 const gen = m_openVisibleGeneration;
    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    QPointer<AuthReadService> safeThis(this);
    QPointer<QTimer> safeTimer(timer);

    connect(timer, &QTimer::timeout, this, [safeThis, safeTimer, done, gen, spaceQuery, rawUrl, callback]() {
        if (*done)
            return;
        *done = true;
        if (safeTimer)
            safeTimer->deleteLater();
        if (!safeThis || safeThis->m_openVisibleGeneration != gen)
            return;
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("timeout"),
            QStringLiteral("Ravel could not check where this website's address points in time (slow DNS). Nothing was opened."),
            spaceQuery,
            rawUrl));
    });
    timer->start(5000);

    AuthReadPolicy::resolvePublicWebHostsInBackground(hosts, this, [safeThis, safeTimer, done, gen, spaceQuery, rawUrl, callback, checkSpace, finishWithDecision]() {
        if (*done)
            return;
        *done = true;
        if (safeTimer) {
            safeTimer->stop();
            safeTimer->deleteLater();
        }
        if (!safeThis || safeThis->m_openVisibleGeneration != gen)
            return;

        QString sid;
        QString sname;
        bool fnd = false;
        PolicyDecision const recheck = checkSpace(fnd, sid, sname);
        callback(finishWithDecision(fnd, sid, sname, spaceQuery, rawUrl, recheck));
    });
}

QJsonObject AuthReadService::handleSpaceAction(QString const& spaceQuery, QString const& action)
{
    RavelConfig* cfg = m_config ? m_config.data() : RavelConfig::instance();
    QString spaceId;
    QString spaceName;
    bool const found = resolveSpace(spaceQuery, spaceId, spaceName);

    if (cfg && cfg->automationEnabled() && !cfg->automationSpaceEnabled()
        && ((found && m_tabManager && m_tabManager->isAutomationWorkspace(spaceId))
            || (!found && RavelConfig::isAutomationSpaceKey(spaceQuery)))) {
        return AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_space_disabled"),
            QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
            found ? spaceName : spaceQuery);
    }

    PolicyDecision const dec = AuthReadPolicy::evaluateSpaceMutationPolicy(
        cfg, found, spaceId, spaceName, action);
    if (!dec.allowed) {
        return AuthReadPolicy::buildDeniedOrErrorJson(
            dec.status,
            dec.reason,
            dec.message,
            found ? spaceName : spaceQuery);
    }

    // RAV-37 (RAV-11a) intentionally covers signed-in read-only background reads only;
    // mutating browser actions are reserved for future full-control phases.
    return AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("error"),
        QStringLiteral("unsupported_action"),
        QStringLiteral("Mutating action '%1' is not enabled in signed-in read-only mode.").arg(action),
        spaceName);
}

void AuthReadService::cancelAll()
{
    ++m_openVisibleGeneration;
    struct CancelledReply {
        CompletionCallback cb;
        QJsonObject payload;
    };
    std::vector<CancelledReply> replies;

    auto pendingStartup = std::exchange(m_pendingStartupReads, {});
    for (auto& pending : pendingStartup) {
        if (pending.callback) {
            replies.push_back(CancelledReply {
                std::move(pending.callback),
                AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    QStringLiteral("shell_not_running"),
                    QStringLiteral("Ravel automation server stopped before the background read completed."),
                    pending.spaceName,
                    pending.normalizedUrl,
                    pending.normalizedUrl),
            });
        }
    }

    while (!m_jobs.empty()) {
        auto job = std::move(m_jobs.back());
        m_jobs.pop_back();
        if (!job)
            continue;
        bool const wasFinished = job->finished;
        stopJob(job, /*deferDeletion=*/false);
        if (job->view) {
            job->view->close_child_web_views();
            job->view->force_close();
            job->view.clear();
        }
        if (!wasFinished && job->callback) {
            replies.push_back(CancelledReply {
                std::move(job->callback),
                AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    QStringLiteral("shell_not_running"),
                    QStringLiteral("Ravel automation server stopped before the background read completed."),
                    job->spaceName,
                    job->requestedUrl,
                    job->finalUrl),
            });
        }
    }

    // S5: Notify waiting callers with a clean structured shell_not_running JSON reply instead of silent EOF.
    for (auto& reply : replies) {
        if (reply.cb)
            reply.cb(reply.payload);
    }
}

}
