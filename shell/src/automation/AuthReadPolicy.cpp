#include "automation/AuthReadPolicy.h"

#include "config/RavelConfig.h"

#include <QDateTime>
#include <QSet>
#include <QUrl>

namespace Ravel {

namespace {

bool has_ascii_control_or_space(QString const& value)
{
    for (QChar const ch : value) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f || ch.isSpace())
            return true;
    }
    return false;
}

bool host_is_or_subdomain_of(QString const& host, QString const& suffix)
{
    return host == suffix || host.endsWith(QLatin1Char('.') + suffix);
}

bool path_matches_segment_prefix(QString const& lowerPath, QString const& prefix)
{
    if (!lowerPath.startsWith(prefix))
        return false;
    if (lowerPath.size() == prefix.size())
        return true;
    QChar const next = lowerPath.at(prefix.size());
    return next == QLatin1Char('/') || next == QLatin1Char('?') || next == QLatin1Char('#')
        || next == QLatin1Char('.');
}

}

bool AuthReadPolicy::validateAuthHttpUrl(QString const& rawUrl, QString& outNormalizedUrl, QString& outHost)
{
    outNormalizedUrl.clear();
    outHost.clear();

    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty() || has_ascii_control_or_space(trimmed))
        return false;

    QString const lower = trimmed.toLower();
    qsizetype schemeLen = 0;
    if (lower.startsWith(QStringLiteral("https://")))
        schemeLen = 8;
    else if (lower.startsWith(QStringLiteral("http://")))
        schemeLen = 7;
    else
        return false;

    QString const rest = trimmed.mid(schemeLen);
    qsizetype authEnd = rest.size();
    for (qsizetype i = 0; i < rest.size(); ++i) {
        QChar const ch = rest.at(i);
        if (ch == QLatin1Char('/') || ch == QLatin1Char('?') || ch == QLatin1Char('#')) {
            authEnd = i;
            break;
        }
    }
    QString const authority = rest.left(authEnd);
    if (authority.isEmpty() || authority.contains(QLatin1Char('@')) || authority.startsWith(QLatin1Char('[')))
        return false;

    QUrl const parsed(trimmed, QUrl::StrictMode);
    if (!parsed.isValid() || parsed.isRelative())
        return false;
    if (!parsed.userName().isEmpty() || !parsed.password().isEmpty())
        return false;

    QString const scheme = parsed.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return false;

    QString host = parsed.host().trimmed().toLower();
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    if (host.isEmpty() || host.startsWith(QLatin1Char('.')) || host.contains(QStringLiteral("..")))
        return false;

    for (QChar const ch : host) {
        ushort const u = ch.unicode();
        bool const valid = (u >= 'a' && u <= 'z')
            || (u >= '0' && u <= '9')
            || u == '-'
            || u == '.';
        if (!valid)
            return false;
    }

    // S1: Require HTTPS for all remote hosts; allow plain HTTP ONLY for loopback testing.
    if (scheme == QStringLiteral("http")
        && host != QStringLiteral("localhost")
        && host != QStringLiteral("127.0.0.1")) {
        return false;
    }

    outNormalizedUrl = trimmed;
    outHost = host;
    return true;
}

bool AuthReadPolicy::hostMatchesAllowlist(QString const& host, QStringList const& allowedDomains)
{
    if (allowedDomains.isEmpty())
        return false;

    QString cleanHost = host.trimmed().toLower();
    while (cleanHost.endsWith(QLatin1Char('.')))
        cleanHost.chop(1);
    if (cleanHost.isEmpty())
        return false;

    for (QString const& rawPattern : allowedDomains) {
        bool ok = false;
        QString const cleanPattern = RavelConfig::normalizeAutomationDomainPattern(rawPattern, &ok);
        if (!ok)
            continue;
        if (cleanPattern == QStringLiteral("localhost") || cleanPattern == QStringLiteral("127.0.0.1")) {
            if (cleanHost == cleanPattern)
                return true;
            continue;
        }
        if (host_is_or_subdomain_of(cleanHost, cleanPattern))
            return true;
    }
    return false;
}

bool AuthReadPolicy::isTrustedFederatedSsoUrl(QString const& rawUrl)
{
    QString normalized;
    QString host;
    if (!validateAuthHttpUrl(rawUrl, normalized, host))
        return false;
    if (!normalized.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive))
        return false;

    static const QStringList kTrustedSsoHosts = {
        QStringLiteral("accounts.google.com"),
        QStringLiteral("login.microsoftonline.com"),
        QStringLiteral("appleid.apple.com"),
        QStringLiteral("id.apple.com"),
        QStringLiteral("login.live.com"),
        QStringLiteral("signin.aws.amazon.com"),
    };
    if (kTrustedSsoHosts.contains(host))
        return true;

    if (host == QStringLiteral("www.amazon.com")) {
        QUrl const parsed(normalized, QUrl::StrictMode);
        QString const lowerPath = parsed.path().toLower();
        if (path_matches_segment_prefix(lowerPath, QStringLiteral("/ap/signin")))
            return true;
    }
    return false;
}

bool AuthReadPolicy::isLoginOrSsoUrl(QString const& rawUrl)
{
    QString normalized;
    QString host;
    if (!validateAuthHttpUrl(rawUrl, normalized, host))
        return false;

    if (isTrustedFederatedSsoUrl(normalized))
        return true;

    if (host_is_or_subdomain_of(host, QStringLiteral("auth0.com"))
        || host_is_or_subdomain_of(host, QStringLiteral("okta.com"))) {
        return true;
    }

    static const QStringList kLoginHostPrefixes = {
        QStringLiteral("auth."),
        QStringLiteral("login."),
        QStringLiteral("signin."),
        QStringLiteral("sso."),
        QStringLiteral("id."),
        QStringLiteral("accounts."),
    };
    for (QString const& prefix : kLoginHostPrefixes) {
        if (host.startsWith(prefix))
            return true;
    }

    QUrl const parsed(normalized, QUrl::StrictMode);
    QString const lowerPath = parsed.path().toLower();
    static const QStringList kLoginPathPrefixes = {
        QStringLiteral("/login"),
        QStringLiteral("/signin"),
        QStringLiteral("/sign-in"),
        QStringLiteral("/sign_in"),
        QStringLiteral("/log-in"),
        QStringLiteral("/log_in"),
        QStringLiteral("/ap/signin"),
        QStringLiteral("/servicelogin"),
        QStringLiteral("/oauth/authorize"),
        QStringLiteral("/oauth2/authorize"),
        QStringLiteral("/auth/login"),
        QStringLiteral("/account/login"),
        QStringLiteral("/users/sign_in"),
        QStringLiteral("/session/new"),
        QStringLiteral("/sessions/new"),
    };
    for (QString const& prefix : kLoginPathPrefixes) {
        if (path_matches_segment_prefix(lowerPath, prefix))
            return true;
    }

    return false;
}

bool AuthReadPolicy::isMutatingCommand(QString const& commandType)
{
    static const QSet<QString> kMutating = {
        QStringLiteral("click"),
        QStringLiteral("fill"),
        QStringLiteral("type"),
        QStringLiteral("key"),
        QStringLiteral("wait"),
        QStringLiteral("split"),
        QStringLiteral("switch_space"),
        QStringLiteral("sleep_tab"),
        QStringLiteral("eval"),
        QStringLiteral("submit"),
        QStringLiteral("press"),
        QStringLiteral("select"),
        QStringLiteral("check"),
        QStringLiteral("uncheck"),
        QStringLiteral("scroll"),
        QStringLiteral("navigate"),
        QStringLiteral("upload"),
        QStringLiteral("drag"),
        QStringLiteral("hover"),
        QStringLiteral("input"),
        QStringLiteral("focus"),
        QStringLiteral("clear"),
        QStringLiteral("keyboard"),
        QStringLiteral("mouse"),
    };
    return kMutating.contains(commandType.trimmed().toLower());
}

bool AuthReadPolicy::isAllowedAutomationKey(QString const& keyName)
{
    static const QSet<QString> kKeys = {
        QStringLiteral("Enter"),
        QStringLiteral("Tab"),
        QStringLiteral("Escape"),
        QStringLiteral("Backspace"),
        QStringLiteral("ArrowUp"),
        QStringLiteral("ArrowDown"),
        QStringLiteral("ArrowLeft"),
        QStringLiteral("ArrowRight"),
        QStringLiteral("Space"),
    };
    return kKeys.contains(keyName);
}

PolicyDecision AuthReadPolicy::evaluateLiveTabPolicy(
    RavelConfig const* config,
    bool spaceFound,
    QString const& spaceId,
    QString const& spaceName,
    QString const& currentTabUrl,
    bool requireFullControl,
    bool tabPausedOrTakenOver)
{
    PolicyDecision dec;
    if (!config || !config->automationEnabled()) {
        dec.status = QStringLiteral("denied");
        dec.reason = QStringLiteral("automation_disabled");
        dec.message = QStringLiteral("Local automation is disabled (automation.enabled = false).");
        return dec;
    }

    if (!spaceFound) {
        dec.status = QStringLiteral("error");
        dec.reason = QStringLiteral("space_not_found");
        dec.message = QStringLiteral("The requested Space was not found.");
        return dec;
    }

    dec.trust = config->spaceAutomationTrust(spaceId, spaceName);
    if (dec.trust == QStringLiteral("off")) {
        dec.status = QStringLiteral("denied");
        dec.reason = QStringLiteral("space_trust_off");
        dec.message = QStringLiteral("Automation access is turned off for this Space.");
        return dec;
    }

    if (requireFullControl && dec.trust != QStringLiteral("full-control")) {
        dec.status = QStringLiteral("denied");
        dec.reason = QStringLiteral("read_only_violation");
        dec.message = QStringLiteral("Interactive commands require Full Control trust on this Space.");
        return dec;
    }

    if (requireFullControl && tabPausedOrTakenOver) {
        dec.status = QStringLiteral("denied");
        dec.reason = QStringLiteral("paused_by_user");
        dec.message = QStringLiteral("Assistant control is paused or taken over by the user on this tab.");
        return dec;
    }

    if (!currentTabUrl.isEmpty()) {
        if (!validateAuthHttpUrl(currentTabUrl, dec.normalizedUrl, dec.host)) {
            dec.status = QStringLiteral("denied");
            dec.reason = QStringLiteral("domain_not_allowed");
            dec.message = QStringLiteral("Live tab automation requires a valid https:// URL (or http:// for localhost/127.0.0.1) without userinfo.");
            return dec;
        }
        dec.allowedDomains = config->spaceAutomationAllowedDomains(spaceId, spaceName);
        if (dec.allowedDomains.isEmpty() || !hostMatchesAllowlist(dec.host, dec.allowedDomains)) {
            dec.status = QStringLiteral("denied");
            dec.reason = QStringLiteral("domain_not_allowed");
            dec.message = QStringLiteral("Host '%1' is not in this Space's allowed_domains list.").arg(dec.host);
            return dec;
        }
    }

    dec.allowed = true;
    dec.status = QStringLiteral("ok");
    return dec;
}

PageAttentionKind AuthReadPolicy::classifyPageAttention(
    QString const& finalUrl,
    int httpStatusCode,
    QString const& pageTitle,
    QString const& bodyText,
    bool hasPasswordWall,
    bool hasCaptchaMarkers)
{
    QString const lowerTitle = pageTitle.toLower();
    QString const lowerBodySample = bodyText.left(4096).toLower();

    auto containsChallengeText = [](QString const& haystack) {
        static const QStringList kMarkers = {
            QStringLiteral("just a moment..."),
            QStringLiteral("verify you are human"),
            QStringLiteral("checking your browser before accessing"),
            QStringLiteral("attention required! | cloudflare"),
            QStringLiteral("cf-challenge"),
            QStringLiteral("cf-turnstile"),
            QStringLiteral("hcaptcha"),
            QStringLiteral("g-recaptcha"),
            QStringLiteral("challenges.cloudflare.com"),
            QStringLiteral("are you a robot"),
            QStringLiteral("complete the security check"),
        };
        for (QString const& marker : kMarkers) {
            if (haystack.contains(marker))
                return true;
        }
        return false;
    };

    if (hasCaptchaMarkers || containsChallengeText(lowerTitle) || containsChallengeText(lowerBodySample))
        return PageAttentionKind::Captcha;

    if (httpStatusCode == 401 || httpStatusCode == 403 || isLoginOrSsoUrl(finalUrl) || hasPasswordWall)
        return PageAttentionKind::LoginRequired;

    return PageAttentionKind::None;
}

PolicyDecision AuthReadPolicy::evaluateSpaceReadPolicy(
    RavelConfig const* config,
    bool spaceFound,
    QString const& spaceId,
    QString const& spaceName,
    QString const& rawUrl)
{
    PolicyDecision dec;
    if (!config || !config->automationEnabled()) {
        dec.status = QStringLiteral("denied");
        dec.reason = QStringLiteral("automation_disabled");
        dec.message = QStringLiteral("Local automation is disabled (automation.enabled = false).");
        return dec;
    }

    if (!spaceFound) {
        dec.status = QStringLiteral("error");
        dec.reason = QStringLiteral("space_not_found");
        dec.message = QStringLiteral("The requested Space was not found.");
        return dec;
    }

    dec.trust = config->spaceAutomationTrust(spaceId, spaceName);
    bool const allowAuth = config->spaceAutomationAllowAuth(spaceId, spaceName);
    if (dec.trust == QStringLiteral("off") || !allowAuth) {
        dec.status = QStringLiteral("denied");
        dec.reason = QStringLiteral("auth_not_allowed");
        dec.message = QStringLiteral("Signed-in reads are not allowed for this Space.");
        return dec;
    }

    if (!validateAuthHttpUrl(rawUrl, dec.normalizedUrl, dec.host)) {
        dec.status = QStringLiteral("denied");
        dec.reason = QStringLiteral("domain_not_allowed");
        dec.message = QStringLiteral("Signed-in reads require a valid https:// URL (or http:// for localhost/127.0.0.1) without userinfo.");
        return dec;
    }

    dec.allowedDomains = config->spaceAutomationAllowedDomains(spaceId, spaceName);
    if (dec.allowedDomains.isEmpty() || !hostMatchesAllowlist(dec.host, dec.allowedDomains)) {
        dec.status = QStringLiteral("denied");
        dec.reason = QStringLiteral("domain_not_allowed");
        dec.message = QStringLiteral("Host '%1' is not in this Space's allowed_domains list.").arg(dec.host);
        return dec;
    }

    dec.allowed = true;
    dec.status = QStringLiteral("ok");
    return dec;
}

PolicyDecision AuthReadPolicy::evaluateSpaceMutationPolicy(
    RavelConfig const* config,
    bool spaceFound,
    QString const& spaceId,
    QString const& spaceName,
    QString const& commandType)
{
    PolicyDecision dec;
    if (!config || !config->automationEnabled()) {
        dec.status = QStringLiteral("denied");
        dec.reason = QStringLiteral("automation_disabled");
        dec.message = QStringLiteral("Local automation is disabled (automation.enabled = false).");
        return dec;
    }

    if (!spaceFound) {
        dec.status = QStringLiteral("error");
        dec.reason = QStringLiteral("space_not_found");
        dec.message = QStringLiteral("The requested Space was not found.");
        return dec;
    }

    dec.trust = config->spaceAutomationTrust(spaceId, spaceName);
    if (dec.trust == QStringLiteral("off")) {
        dec.status = QStringLiteral("denied");
        dec.reason = QStringLiteral("auth_not_allowed");
        dec.message = QStringLiteral("Automation access is turned off for this Space.");
        return dec;
    }

    if (dec.trust == QStringLiteral("read-only") && isMutatingCommand(commandType)) {
        dec.status = QStringLiteral("denied");
        dec.reason = QStringLiteral("read_only_violation");
        dec.message = QStringLiteral("Command '%1' is blocked because this Space is set to read-only.").arg(commandType);
        return dec;
    }

    dec.allowed = true;
    dec.status = QStringLiteral("ok");
    return dec;
}

QString AuthReadPolicy::utcNowIso8601()
{
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

QString AuthReadPolicy::stripControlChars(QString const& input, bool keepNewlinesAndTabs)
{
    QString out;
    out.reserve(input.size());
    for (QChar const ch : input) {
        ushort const u = ch.unicode();
        if (u == '\n' || u == '\t') {
            out.append(keepNewlinesAndTabs ? ch : QLatin1Char(' '));
            continue;
        }
        if (u == '\r') {
            if (!keepNewlinesAndTabs)
                out.append(QLatin1Char(' '));
            continue;
        }
        if (u <= 0x1F || (u >= 0x7F && u <= 0x9F))
            continue;
        out.append(ch);
    }
    return keepNewlinesAndTabs ? out : out.trimmed();
}

QString AuthReadPolicy::truncateChars(QString const& input, int maxChars, bool* outTruncated)
{
    if (outTruncated)
        *outTruncated = false;
    if (maxChars <= 0 || input.size() <= maxChars)
        return input;
    if (outTruncated)
        *outTruncated = true;
    return input.left(maxChars);
}

QJsonObject AuthReadPolicy::buildDeniedOrErrorJson(
    QString const& status,
    QString const& reason,
    QString const& message,
    QString const& space,
    QString const& url,
    QString const& finalUrl)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("ok"), false);
    obj.insert(QStringLiteral("status"), status);
    obj.insert(QStringLiteral("reason"), reason);
    if (!message.isEmpty())
        obj.insert(QStringLiteral("message"), message);
    if (!space.isEmpty())
        obj.insert(QStringLiteral("space"), space);
    if (!url.isEmpty())
        obj.insert(QStringLiteral("url"), url);
    if (!finalUrl.isEmpty())
        obj.insert(QStringLiteral("final_url"), finalUrl);
    obj.insert(QStringLiteral("fetched_at"), utcNowIso8601());
    return obj;
}

QJsonObject AuthReadPolicy::buildNeedsAttentionJson(
    QString const& reason,
    QString const& space,
    QString const& url,
    QString const& finalUrl,
    bool surfaced)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("ok"), false);
    obj.insert(QStringLiteral("status"), QStringLiteral("needs_attention"));
    obj.insert(QStringLiteral("reason"), reason);
    obj.insert(QStringLiteral("space"), space);
    obj.insert(QStringLiteral("url"), url);
    obj.insert(QStringLiteral("final_url"), finalUrl);
    obj.insert(QStringLiteral("fetched_at"), utcNowIso8601());
    obj.insert(QStringLiteral("surfaced"), surfaced);
    return obj;
}

QJsonObject AuthReadPolicy::buildSuccessJson(
    QString const& space,
    QString const& url,
    QString const& finalUrl,
    QString const& title,
    QString const& markdown,
    QString const& text,
    QJsonObject const& embedded,
    bool includeEmbedded,
    bool truncated)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("ok"), true);
    obj.insert(QStringLiteral("status"), QStringLiteral("ok"));
    obj.insert(QStringLiteral("space"), space);
    obj.insert(QStringLiteral("url"), url);
    obj.insert(QStringLiteral("final_url"), finalUrl);
    obj.insert(QStringLiteral("title"), title);
    obj.insert(QStringLiteral("fetched_at"), utcNowIso8601());
    obj.insert(QStringLiteral("markdown"), markdown);
    obj.insert(QStringLiteral("text"), text);
    if (includeEmbedded)
        obj.insert(QStringLiteral("embedded"), embedded);
    if (truncated)
        obj.insert(QStringLiteral("truncated"), true);
    return obj;
}

}
