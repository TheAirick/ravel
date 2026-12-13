#include "automation/AuthReadService.h"

#include "automation/AuthReadPolicy.h"
#include "config/RavelConfig.h"
#include "engine/PageExtractScripts.h"
#include "engine/RavelWebApplication.h"
#include "engine/StringUtils.h"
#include "model/TabManager.h"

#include <AK/OwnPtr.h>
#include <LibHTTP/Header.h>
#include <LibURL/URL.h>
#include <LibWebView/HeadlessWebView.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QTimer>
#include <QUrl>

#include <algorithm>

namespace Ravel {

namespace {

constexpr int kCaptionFetchTimeoutMs = 2000;
constexpr int kCaptionPollIntervalMs = 40;
constexpr int kMaxCaptionBytes = 128 * 1024;
constexpr int kMaxExtractedTextChars = 512 * 1024;

QString qstring_from_utf8_view(AK::StringView sv)
{
    return QString::fromUtf8(sv.characters_without_null_termination(), static_cast<qsizetype>(sv.length()));
}

}

struct AuthReadService::ActiveJob {
    QString spaceId;
    QString spaceName;
    QString profileKey;
    QString requestedUrl;
    QString finalUrl;
    QStringList allowedDomains;
    bool includeEmbedded { false };
    bool surfaceOnAuth { false };
    int maxChars { 0 };
    int httpStatusCode { 0 };
    bool hasTopLevelRequestId { false };
    u64 topLevelRequestId { 0 };
    bool loadRequested { false };
    bool extractRequested { false };
    bool waitingCaptionFetch { false };
    bool finished { false };
    QString captionToken;
    int captionTrackIndex { -1 };
    QString extractedTitle;
    QString extractedMarkdown;
    QString extractedText;
    QJsonObject extractedEmbedded;
    bool extractedTruncated { false };

    OwnPtr<WebView::HeadlessWebView> view;
    QTimer* timeoutTimer { nullptr };
    QTimer* captionPollTimer { nullptr };
    QTimer* captionTimeoutTimer { nullptr };
    CompletionCallback callback;
};

AuthReadService::AuthReadService(QObject* parent)
    : QObject(parent)
{
}

AuthReadService::~AuthReadService()
{
    cancelAll();
}

void AuthReadService::setConfig(RavelConfig* config)
{
    m_config = config;
}

void AuthReadService::setTabManager(TabManager* tabManager)
{
    m_tabManager = tabManager;
}

bool AuthReadService::resolveSpace(
    QString const& spaceQuery,
    QString& outId,
    QString& outName,
    QString& outProfileKey) const
{
    outId.clear();
    outName.clear();
    outProfileKey.clear();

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
            outProfileKey = ws.profileKey;
            return true;
        }
    }
    for (WorkspaceEntry const& ws : spaces) {
        if (ws.id.compare(trimmed, Qt::CaseInsensitive) == 0
            || ws.name.compare(trimmed, Qt::CaseInsensitive) == 0) {
            outId = ws.id;
            outName = ws.name;
            outProfileKey = ws.profileKey;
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
                outProfileKey = ws.profileKey;
                return true;
            }
        }
    }
    return false;
}

bool AuthReadService::surfaceUrlInSpace(QString const& spaceId, QString const& url, int* outTabId)
{
    if (outTabId)
        *outTabId = -1;
    if (!m_tabManager || spaceId.isEmpty() || url.isEmpty())
        return false;
    m_tabManager->switchWorkspace(spaceId);
    int const tabId = m_tabManager->createTabInWorkspace(spaceId, url, /*activate=*/true);
    if (outTabId)
        *outTabId = tabId;
    return tabId >= 0;
}

QString AuthReadService::buildAuthReadExtractScript(bool includeEmbedded)
{
    QString const mdScript = qstring_from_utf8_view(kMarkdownExtractScript);
    QString script = QStringLiteral(R"RAVEL_JS(
(() => {
    const INCLUDE_EMBEDDED = %1;
    function stripCtrl(str, keepNl) {
        const s = String(str || '');
        if (keepNl) return s.replace(/[\u0000-\u0008\u000B\u000C\u000E-\u001F\u007F-\u009F]/g, '');
        return s.replace(/[\r\n\t]+/g, ' ').replace(/[\u0000-\u001F\u007F-\u009F]/g, '').trim();
    }
    function isVisibleEl(el) {
        if (!el || el.nodeType !== 1 || el.hidden) return false;
        if (el.getAttribute && el.getAttribute('aria-hidden') === 'true') return false;
        if (typeof getComputedStyle === 'function') {
            try {
                const st = getComputedStyle(el);
                if (st && (st.display === 'none' || st.visibility === 'hidden')) return false;
            } catch (_) {}
        }
        return true;
    }

    let mdTitle = '';
    let markdown = '';
    try {
        const mdJson = %2;
        const parsed = JSON.parse(mdJson);
        mdTitle = String(parsed.title || '');
        markdown = String(parsed.markdown || '');
    } catch (_) {}

    const root = document.body || document.documentElement;
    let plainText = root ? stripCtrl(String(root.innerText || root.textContent || ''), true) : '';
    plainText = plainText.replace(/\r\n/g, '\n').replace(/\n{3,}/g, '\n\n').trim();

    let navStatus = 0;
    try {
        if (typeof performance !== 'undefined' && performance.getEntriesByType) {
            const navs = performance.getEntriesByType('navigation');
            if (navs && navs.length > 0 && typeof navs[0].responseStatus === 'number')
                navStatus = navs[0].responseStatus;
        }
    } catch (_) {}

    let hasCaptchaMarkers = false;
    try {
        const captchaSelectors = [
            '.cf-turnstile',
            '#cf-challenge-running',
            '#challenge-running',
            '#challenge-form',
            '.g-recaptcha',
            '.h-captcha',
            'iframe[src*="challenges.cloudflare.com"]',
            'iframe[src*="recaptcha"]',
            'iframe[src*="hcaptcha"]',
            '[data-sitekey]'
        ];
        for (const sel of captchaSelectors) {
            if (document.querySelector(sel)) {
                hasCaptchaMarkers = true;
                break;
            }
        }
    } catch (_) {}

    let hasPasswordWall = false;
    try {
        const pwdInputs = Array.from(document.querySelectorAll('input[type="password"]')).filter(isVisibleEl);
        if (pwdInputs.length > 0) {
            const titleLower = (document.title || '').toLowerCase();
            const headingText = Array.from(document.querySelectorAll('h1, h2, button, input[type="submit"]'))
                .slice(0, 12)
                .map(el => (el.textContent || el.getAttribute('value') || '').toLowerCase())
                .join(' ');
            const looksLikeLogin = /(sign\s*in|log\s*in|authenticate|enter\s+your\s+password|member\s+login)/.test(titleLower + ' ' + headingText);
            if (looksLikeLogin || plainText.length < 600) {
                hasPasswordWall = true;
            }
        }
    } catch (_) {}

    const embedded = {};
    if (INCLUDE_EMBEDDED) {
        try {
            const tracks = window.ytInitialPlayerResponse
                && window.ytInitialPlayerResponse.captions
                && window.ytInitialPlayerResponse.captions.playerCaptionsTracklistRenderer
                && window.ytInitialPlayerResponse.captions.playerCaptionsTracklistRenderer.captionTracks;
            if (Array.isArray(tracks) && tracks.length > 0) {
                const outTracks = [];
                for (const t of tracks.slice(0, 24)) {
                    if (!t || typeof t !== 'object') continue;
                    let name = '';
                    if (t.name) {
                        if (typeof t.name.simpleText === 'string') name = t.name.simpleText;
                        else if (Array.isArray(t.name.runs)) name = t.name.runs.map(r => r && r.text ? r.text : '').join('');
                        else if (typeof t.name === 'string') name = t.name;
                    }
                    outTracks.push({
                        language_code: stripCtrl(t.languageCode || '', false),
                        name: stripCtrl(name, false),
                        base_url: stripCtrl(t.baseUrl || '', false),
                        kind: stripCtrl(t.kind || '', false),
                        is_translatable: Boolean(t.isTranslatable),
                    });
                }
                if (outTracks.length > 0) embedded.caption_tracks = outTracks;
            }
        } catch (_) {}

        try {
            const ldNodes = Array.from(document.querySelectorAll('script[type="application/ld+json"]')).slice(0, 8);
            const ldItems = [];
            let ldBudget = 65536;
            for (const node of ldNodes) {
                const raw = (node.textContent || '').trim();
                if (!raw || raw.length > ldBudget) continue;
                try {
                    ldItems.push(JSON.parse(raw));
                    ldBudget -= raw.length;
                } catch (_) {}
            }
            if (ldItems.length > 0) embedded.json_ld = ldItems;
        } catch (_) {}

        try {
            const og = {};
            let ogCount = 0;
            for (const m of Array.from(document.querySelectorAll('meta[property^="og:"]'))) {
                if (ogCount >= 32) break;
                const prop = stripCtrl(m.getAttribute('property') || '', false);
                const content = stripCtrl(m.getAttribute('content') || '', false);
                if (prop && content) {
                    og[prop] = content.slice(0, 1024);
                    ogCount++;
                }
            }
            if (ogCount > 0) embedded.open_graph = og;
        } catch (_) {}

        try {
            const meta = {};
            const keepMeta = new Set(['description', 'author', 'keywords', 'twitter:title', 'twitter:description']);
            for (const m of Array.from(document.querySelectorAll('meta[name]'))) {
                const name = stripCtrl(m.getAttribute('name') || '', false).toLowerCase();
                if (!keepMeta.has(name)) continue;
                const content = stripCtrl(m.getAttribute('content') || '', false);
                if (content) meta[name] = content.slice(0, 1024);
            }
            if (Object.keys(meta).length > 0) embedded.meta = meta;
        } catch (_) {}
    }

    return JSON.stringify({
        title: mdTitle || stripCtrl(document.title || '', false),
        markdown,
        text: plainText,
        http_status: navStatus,
        has_captcha_markers: hasCaptchaMarkers,
        has_password_wall: hasPasswordWall,
        embedded,
    });
})()
)RAVEL_JS")
                         .arg(includeEmbedded ? QStringLiteral("true") : QStringLiteral("false"), mdScript);
    return script;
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
    QString profileKey;
    bool const found = resolveSpace(params.space, spaceId, spaceName, profileKey);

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

    if (static_cast<int>(m_jobs.size()) >= kMaxConcurrentJobs) {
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

    // Create a short-lived offscreen HeadlessWebView bound to the live RavelWebApplication
    // BrowsingSession (IsPrivate::No) so it shares real Space cookies and storage without
    // spawning a temporary profile, mapping any window, or stealing focus.
    auto viewOrError = WebView::HeadlessWebView::try_create(
        themeOrError.release_value(),
        { 1280, 720 },
        WebView::IsPrivate::No);
    if (viewOrError.is_error()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("load_failed"),
            QStringLiteral("Failed to create offscreen WebView."),
            spaceName,
            decision.normalizedUrl));
        return;
    }

    auto job = std::make_unique<ActiveJob>();
    job->spaceId = spaceId;
    job->spaceName = spaceName;
    job->profileKey = profileKey;
    job->requestedUrl = decision.normalizedUrl;
    job->finalUrl = decision.normalizedUrl;
    job->allowedDomains = decision.allowedDomains;
    job->includeEmbedded = params.includeEmbedded;
    job->surfaceOnAuth = params.surfaceOnAuth;
    job->maxChars = params.maxChars > 0 ? params.maxChars : 0;
    job->callback = std::move(callback);
    job->view = viewOrError.release_value();

    ActiveJob* jobPtr = job.get();
    m_jobs.push_back(std::move(job));

    int const clampedTimeout = std::clamp(
        params.timeoutMs > 0 ? params.timeoutMs : kDefaultTimeoutMs,
        kMinTimeoutMs,
        kMaxTimeoutMs);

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

    // Enable network header observation on this short-lived view to inspect HTTP 401/403
    // and 3xx redirect Location headers before body extraction.
    jobPtr->view->did_connect_devtools_client();

    jobPtr->view->on_network_request_started = [jobPtr](
                                                   u64 requestId,
                                                   URL::URL const& url,
                                                   ByteString const&,
                                                   Vector<HTTP::Header> const&,
                                                   ByteBuffer,
                                                   Optional<String>,
                                                   String,
                                                   bool,
                                                   Web::Fetch::Infrastructure::RequestPriority) {
        if (jobPtr->finished || jobPtr->extractRequested)
            return;
        QString const reqUrl = qstring_from_ak_string(url.serialize());
        if (!jobPtr->hasTopLevelRequestId || reqUrl == jobPtr->finalUrl || reqUrl == jobPtr->requestedUrl) {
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

        // Inspect 3xx redirect Location headers immediately so cross-domain redirects
        // are aborted before even fetching foreign content.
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

                jobPtr->finalUrl = resolvedStr;

                if (AuthReadPolicy::isLoginOrSsoUrl(resolvedStr)) {
                    bool surfaced = false;
                    if (jobPtr->surfaceOnAuth)
                        surfaced = surfaceUrlInSpace(jobPtr->spaceId, resolvedStr);
                    finishJob(
                        jobPtr,
                        AuthReadPolicy::buildNeedsAttentionJson(
                            QStringLiteral("login_required"),
                            jobPtr->spaceName,
                            jobPtr->requestedUrl,
                            resolvedStr,
                            surfaced));
                    return;
                }

                QString normNext;
                QString nextHost;
                if (!AuthReadPolicy::validateAuthHttpUrl(resolvedStr, normNext, nextHost)
                    || !AuthReadPolicy::hostMatchesAllowlist(nextHost, jobPtr->allowedDomains)) {
                    finishJob(
                        jobPtr,
                        AuthReadPolicy::buildDeniedOrErrorJson(
                            QStringLiteral("denied"),
                            QStringLiteral("domain_not_allowed"),
                            QStringLiteral("Redirect target host '%1' is outside this Space's allowed_domains.").arg(nextHost),
                            jobPtr->spaceName,
                            jobPtr->requestedUrl,
                            resolvedStr));
                    return;
                }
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
        jobPtr->finalUrl = urlStr;

        if (AuthReadPolicy::isLoginOrSsoUrl(urlStr)) {
            bool surfaced = false;
            if (jobPtr->surfaceOnAuth)
                surfaced = surfaceUrlInSpace(jobPtr->spaceId, urlStr);
            finishJob(
                jobPtr,
                AuthReadPolicy::buildNeedsAttentionJson(
                    QStringLiteral("login_required"),
                    jobPtr->spaceName,
                    jobPtr->requestedUrl,
                    urlStr,
                    surfaced));
            return;
        }

        QString normUrl;
        QString nextHost;
        if (!AuthReadPolicy::validateAuthHttpUrl(urlStr, normUrl, nextHost)
            || !AuthReadPolicy::hostMatchesAllowlist(nextHost, jobPtr->allowedDomains)) {
            finishJob(
                jobPtr,
                AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("domain_not_allowed"),
                    QStringLiteral("Redirected host '%1' is outside this Space's allowed_domains.").arg(nextHost),
                    jobPtr->spaceName,
                    jobPtr->requestedUrl,
                    urlStr));
            return;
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

    jobPtr->view->on_received_js_console_result = [this, jobPtr](WebView::DebuggerValue value) {
        if (jobPtr->finished || !jobPtr->extractRequested)
            return;
        if (value.type != WebView::DebuggerValueType::String) {
            if (jobPtr->waitingCaptionFetch) {
                finishJob(
                    jobPtr,
                    AuthReadPolicy::buildSuccessJson(
                        jobPtr->spaceName,
                        jobPtr->requestedUrl,
                        jobPtr->finalUrl,
                        jobPtr->extractedTitle,
                        jobPtr->extractedMarkdown,
                        jobPtr->extractedText,
                        jobPtr->extractedEmbedded,
                        jobPtr->includeEmbedded,
                        jobPtr->extractedTruncated));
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

        QString const payload = qstring_from_ak_string(value.text.to_utf8());
        if (!jobPtr->waitingCaptionFetch) {
            handleInitialExtractionResult(jobPtr, payload);
            return;
        }

        // Handle caption transcript poll response.
        QJsonParseError parseErr {};
        QJsonDocument const doc = QJsonDocument::fromJson(payload.toUtf8(), &parseErr);
        if (parseErr.error != QJsonParseError::NoError || !doc.isObject())
            return;
        QJsonObject const statusObj = doc.object();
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

        finishJob(
            jobPtr,
            AuthReadPolicy::buildSuccessJson(
                jobPtr->spaceName,
                jobPtr->requestedUrl,
                jobPtr->finalUrl,
                jobPtr->extractedTitle,
                jobPtr->extractedMarkdown,
                jobPtr->extractedText,
                jobPtr->extractedEmbedded,
                jobPtr->includeEmbedded,
                jobPtr->extractedTruncated));
    };

    jobPtr->view->on_load_finish = [this, jobPtr](URL::URL const& loadedUrl) {
        if (jobPtr->finished || !jobPtr->loadRequested)
            return;
        if (loadedUrl.equals(URL::about_blank(), URL::ExcludeFragment::Yes))
            return;

        QString const urlStr = qstring_from_ak_string(loadedUrl.serialize());
        jobPtr->finalUrl = urlStr;

        if (AuthReadPolicy::isLoginOrSsoUrl(urlStr)) {
            bool surfaced = false;
            if (jobPtr->surfaceOnAuth)
                surfaced = surfaceUrlInSpace(jobPtr->spaceId, urlStr);
            finishJob(
                jobPtr,
                AuthReadPolicy::buildNeedsAttentionJson(
                    QStringLiteral("login_required"),
                    jobPtr->spaceName,
                    jobPtr->requestedUrl,
                    urlStr,
                    surfaced));
            return;
        }

        QString normUrl;
        QString finalHost;
        if (!AuthReadPolicy::validateAuthHttpUrl(urlStr, normUrl, finalHost)
            || !AuthReadPolicy::hostMatchesAllowlist(finalHost, jobPtr->allowedDomains)) {
            finishJob(
                jobPtr,
                AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("domain_not_allowed"),
                    QStringLiteral("Final host '%1' is outside this Space's allowed_domains.").arg(finalHost),
                    jobPtr->spaceName,
                    jobPtr->requestedUrl,
                    urlStr));
            return;
        }

        if (jobPtr->httpStatusCode == 401 || jobPtr->httpStatusCode == 403) {
            bool surfaced = false;
            if (jobPtr->surfaceOnAuth)
                surfaced = surfaceUrlInSpace(jobPtr->spaceId, urlStr);
            finishJob(
                jobPtr,
                AuthReadPolicy::buildNeedsAttentionJson(
                    QStringLiteral("login_required"),
                    jobPtr->spaceName,
                    jobPtr->requestedUrl,
                    urlStr,
                    surfaced));
            return;
        }

        if (jobPtr->extractRequested)
            return;
        jobPtr->extractRequested = true;

        QString const script = buildAuthReadExtractScript(jobPtr->includeEmbedded);
        QByteArray const utf8 = script.toUtf8();
        auto akScript = AK::String::from_utf8(AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())));
        if (akScript.is_error()) {
            finishJob(
                jobPtr,
                AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    QStringLiteral("load_failed"),
                    QStringLiteral("Failed to prepare read-only extraction script."),
                    jobPtr->spaceName,
                    jobPtr->requestedUrl,
                    jobPtr->finalUrl));
            return;
        }
        jobPtr->view->js_console_input(akScript.release_value());
    };

    jobPtr->timeoutTimer->start();
    jobPtr->loadRequested = true;
    jobPtr->view->load_from_browser_ui(*parsedUrl);
}

void AuthReadService::handleInitialExtractionResult(ActiveJob* job, QString const& jsonPayload)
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
    QString title = AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("title")).toString(), false);
    if (title.isEmpty() && job->view)
        title = AuthReadPolicy::stripControlChars(qstring_from_ak_string(job->view->title().to_utf8()), false);

    QString markdown = AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("markdown")).toString(), true);
    QString text = AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("text")).toString(), true);
    int const jsHttpStatus = obj.value(QStringLiteral("http_status")).toInt(0);
    int const effectiveStatus = job->httpStatusCode > 0 ? job->httpStatusCode : jsHttpStatus;
    bool const hasCaptcha = obj.value(QStringLiteral("has_captcha_markers")).toBool(false);
    bool const hasPasswordWall = obj.value(QStringLiteral("has_password_wall")).toBool(false);

    PageAttentionKind const attention = AuthReadPolicy::classifyPageAttention(
        job->finalUrl,
        effectiveStatus,
        title,
        text,
        hasPasswordWall,
        hasCaptcha);
    if (attention != PageAttentionKind::None) {
        QString const reason = (attention == PageAttentionKind::Captcha)
            ? QStringLiteral("captcha")
            : QStringLiteral("login_required");
        bool surfaced = false;
        if (job->surfaceOnAuth)
            surfaced = surfaceUrlInSpace(job->spaceId, job->finalUrl);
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
    job->extractedMarkdown = markdown;
    job->extractedText = text;
    job->extractedEmbedded = obj.value(QStringLiteral("embedded")).toObject();
    job->extractedTruncated = truncated;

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
            bool const sameOrigin = (resolvedTrack.scheme() == pageOrigin.scheme()
                && resolvedTrack.host().compare(pageOrigin.host(), Qt::CaseInsensitive) == 0
                && resolvedTrack.port(-1) == pageOrigin.port(-1));
            if (sameOrigin || AuthReadPolicy::hostMatchesAllowlist(trackHost, job->allowedDomains)) {
                startCaptionTranscriptFetch(job, normTrack, i);
                return;
            }
        }
    }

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
            job->extractedTruncated));
}

void AuthReadService::startCaptionTranscriptFetch(ActiveJob* job, QString const& trackUrl, int trackIndex)
{
    if (!job || job->finished || !job->view)
        return;

    job->waitingCaptionFetch = true;
    job->captionTrackIndex = trackIndex;
    job->captionToken = QStringLiteral("__ravelCap_%1").arg(m_nextTokenId++);

    QString const urlJson = QString::fromUtf8(QJsonDocument(QJsonArray { trackUrl }).toJson(QJsonDocument::Compact));
    QString const kickScript = QStringLiteral(R"RAVEL_JS(
(() => {
    const key = %1;
    const url = (%2)[0];
    const state = { done: false, text: '' };
    Object.defineProperty(window, key, { value: state, configurable: true, enumerable: false, writable: true });
    try {
        const ctrl = typeof AbortController !== 'undefined' ? new AbortController() : null;
        const timer = ctrl ? setTimeout(() => { try { ctrl.abort(); } catch (_) {} }, %3) : null;
        fetch(url, { method: 'GET', credentials: 'same-origin', signal: ctrl ? ctrl.signal : undefined })
            .then(r => (r && r.ok ? r.text() : ''))
            .then(txt => {
                if (timer) clearTimeout(timer);
                state.text = String(txt || '').slice(0, %4);
                state.done = true;
            })
            .catch(() => {
                if (timer) clearTimeout(timer);
                state.done = true;
            });
    } catch (_) {
        state.done = true;
    }
    return JSON.stringify({ done: state.done, text: state.text });
})()
)RAVEL_JS")
                                   .arg(
                                       QString::fromUtf8(QJsonDocument(QJsonArray { job->captionToken }).toJson(QJsonDocument::Compact)).mid(1).chopped(1),
                                       urlJson,
                                       QString::number(kCaptionFetchTimeoutMs),
                                       QString::number(kMaxCaptionBytes));

    QByteArray const utf8 = kickScript.toUtf8();
    auto akScript = AK::String::from_utf8(AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())));
    if (akScript.is_error()) {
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
                job->extractedTruncated));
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
                job->extractedTruncated));
    });
    job->captionTimeoutTimer->start();

    job->view->js_console_input(akScript.release_value());
}

void AuthReadService::pollCaptionTranscriptFetch(ActiveJob* job)
{
    if (!job || job->finished || !job->view || !job->waitingCaptionFetch)
        return;

    QString const keyLiteral = QString::fromUtf8(QJsonDocument(QJsonArray { job->captionToken }).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
    QString const pollScript = QStringLiteral(R"RAVEL_JS(
(() => {
    const key = %1;
    const st = window[key];
    if (!st) return JSON.stringify({ done: true, text: '' });
    if (st.done) {
        const res = { done: true, text: String(st.text || '') };
        try { delete window[key]; } catch (_) {}
        return JSON.stringify(res);
    }
    return JSON.stringify({ done: false, text: '' });
})()
)RAVEL_JS")
                                   .arg(keyLiteral);

    QByteArray const utf8 = pollScript.toUtf8();
    auto akScript = AK::String::from_utf8(AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())));
    if (!akScript.is_error())
        job->view->js_console_input(akScript.release_value());
}

void AuthReadService::finishJob(ActiveJob* job, QJsonObject const& result)
{
    if (!job || job->finished)
        return;
    job->finished = true;

    if (job->timeoutTimer) {
        job->timeoutTimer->stop();
        job->timeoutTimer->deleteLater();
        job->timeoutTimer = nullptr;
    }
    if (job->captionPollTimer) {
        job->captionPollTimer->stop();
        job->captionPollTimer->deleteLater();
        job->captionPollTimer = nullptr;
    }
    if (job->captionTimeoutTimer) {
        job->captionTimeoutTimer->stop();
        job->captionTimeoutTimer->deleteLater();
        job->captionTimeoutTimer = nullptr;
    }

    OwnPtr<WebView::HeadlessWebView> viewToDestroy;
    if (job->view) {
        job->view->on_url_change = nullptr;
        job->view->on_load_finish = nullptr;
        job->view->on_received_js_console_result = nullptr;
        job->view->on_web_content_crashed = nullptr;
        job->view->on_network_request_started = nullptr;
        job->view->on_network_response_headers_received = nullptr;
        job->view->on_network_request_finished = nullptr;
        job->view->did_disconnect_devtools_client();
        job->view->stop_loading();
        viewToDestroy = move(job->view);
    }

    CompletionCallback cb = std::move(job->callback);

    auto it = std::find_if(m_jobs.begin(), m_jobs.end(), [job](std::unique_ptr<ActiveJob> const& ptr) {
        return ptr.get() == job;
    });
    std::unique_ptr<ActiveJob> ownedJob;
    if (it != m_jobs.end()) {
        ownedJob = std::move(*it);
        m_jobs.erase(it);
    }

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

    if (cb)
        cb(result);
}

QJsonObject AuthReadService::handleOpenVisible(QString const& spaceQuery, QString const& rawUrl)
{
    RavelConfig* cfg = m_config ? m_config.data() : RavelConfig::instance();
    if (!cfg || !cfg->automationEnabled()) {
        return AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_disabled"),
            QStringLiteral("Local automation is disabled (automation.enabled = false)."),
            spaceQuery,
            rawUrl);
    }

    QString normalizedUrl;
    QString host;
    if (!AuthReadPolicy::validateAuthHttpUrl(rawUrl, normalizedUrl, host)) {
        return AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("domain_not_allowed"),
            QStringLiteral("Only valid http:// and https:// URLs without userinfo can be opened."),
            spaceQuery,
            rawUrl);
    }

    QString spaceId;
    QString spaceName;
    QString profileKey;
    if (spaceQuery.trimmed().isEmpty()) {
        if (m_tabManager) {
            spaceId = m_tabManager->activeWorkspaceId();
            spaceName = m_tabManager->activeWorkspaceName();
            profileKey = m_tabManager->profileKeyForWorkspace(spaceId);
        }
    } else if (!resolveSpace(spaceQuery, spaceId, spaceName, profileKey)) {
        return AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("space_not_found"),
            QStringLiteral("The requested Space '%1' was not found.").arg(spaceQuery),
            spaceQuery,
            normalizedUrl);
    }

    int tabId = -1;
    if (!surfaceUrlInSpace(spaceId, normalizedUrl, &tabId)) {
        return AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("load_failed"),
            QStringLiteral("Unable to open visible tab in the requested Space."),
            spaceName,
            normalizedUrl);
    }

    QJsonObject obj;
    obj.insert(QStringLiteral("ok"), true);
    obj.insert(QStringLiteral("status"), QStringLiteral("ok"));
    obj.insert(QStringLiteral("space"), spaceName);
    obj.insert(QStringLiteral("space_id"), spaceId);
    obj.insert(QStringLiteral("tab_id"), tabId);
    obj.insert(QStringLiteral("url"), normalizedUrl);
    return obj;
}

QJsonObject AuthReadService::handleSpaceAction(QString const& spaceQuery, QString const& action)
{
    RavelConfig* cfg = m_config ? m_config.data() : RavelConfig::instance();
    QString spaceId;
    QString spaceName;
    QString profileKey;
    bool const found = resolveSpace(spaceQuery, spaceId, spaceName, profileKey);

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
    while (!m_jobs.empty()) {
        auto job = std::move(m_jobs.back());
        m_jobs.pop_back();
        if (!job)
            continue;
        job->finished = true;
        if (job->timeoutTimer) {
            job->timeoutTimer->stop();
            delete job->timeoutTimer;
            job->timeoutTimer = nullptr;
        }
        if (job->captionPollTimer) {
            job->captionPollTimer->stop();
            delete job->captionPollTimer;
            job->captionPollTimer = nullptr;
        }
        if (job->captionTimeoutTimer) {
            job->captionTimeoutTimer->stop();
            delete job->captionTimeoutTimer;
            job->captionTimeoutTimer = nullptr;
        }
        if (job->view) {
            job->view->on_url_change = nullptr;
            job->view->on_load_finish = nullptr;
            job->view->on_received_js_console_result = nullptr;
            job->view->on_web_content_crashed = nullptr;
            job->view->on_network_request_started = nullptr;
            job->view->on_network_response_headers_received = nullptr;
            job->view->on_network_request_finished = nullptr;
            job->view->did_disconnect_devtools_client();
            job->view->stop_loading();
            job->view->close_child_web_views();
            job->view->force_close();
            job->view.clear();
        }
    }
}

}
