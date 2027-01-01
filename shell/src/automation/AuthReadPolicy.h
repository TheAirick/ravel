#pragma once

#include <array>
#include <functional>
#include <optional>
#include <vector>

#include "config/PublicWebUrl.h"

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>

namespace Ravel {

class RavelConfig;

enum class PageAttentionKind {
    None,
    LoginRequired,
    Captcha,
};

struct PolicyDecision {
    bool allowed { false };
    QString status;  // "ok" | "denied" | "error"
    QString reason;  // "automation_disabled" | "auth_not_allowed" | "domain_not_allowed" | "read_only_violation" | "space_not_found" | ...
    QString message;
    QString normalizedUrl;
    QString host;
    QString trust;
    QStringList allowedDomains;
};

// Pure Qt policy, URL/domain allowlist, redirect/login/CAPTCHA classification, and
// read-only guard logic for RAV-37 signed-in background reads.
class AuthReadPolicy {
public:
    // RAV-49 public web: only http(s) URLs whose host is a public DNS name or public IPv4
    // literal pass. localhost, loopback/private/link-local/CGNAT/reserved IPs (including
    // WHATWG IPv4 shorthands such as 2130706433 or 0x7f.1), single-label and local-only
    // names (.local, .internal, .lan, ...), userinfo, and every non-http(s) scheme are refused.
    static PublicWebCheck checkPublicWebUrl(QString const& rawUrl, QString& outNormalizedUrl, QString& outHost, QString& outMessage);
    // Resolves `host` and refuses it if ANY address is not globally routable.
    static PublicWebCheck resolvePublicWebHost(QString const& host, QString& outMessage);
    // One resolved address (IPv4 in host order, or 16 IPv6 bytes).
    struct ResolvedAddress {
        bool isV6 { false };
        quint32 v4 { 0 };
        std::array<quint8, 16> v6 {};
    };
    // Refuses `host` unless every answer is globally routable (nullopt or none = lookup failed).
    static PublicWebCheck checkResolvedAnswers(QString const& host, std::optional<std::vector<ResolvedAddress>> const& answers, QString& outMessage);
    // Test seam: replaces getaddrinfo for resolvePublicWebHost (nullopt = lookup failed).
    using HostResolverForTesting = std::function<std::optional<std::vector<ResolvedAddress>>(QString const& host)>;
    // Installing or clearing the hook also clears the live-tab lookup cache.
    static void setHostResolverForTesting(HostResolverForTesting resolver);
    // Live tabs never wait on DNS on the GUI thread. Verdicts from resolvePublicWebHost are
    // cached briefly (public or private answers for 60 s, failed lookups for 5 s; answers
    // with under 40 s left are refreshed in the background). A GUI-thread check that misses
    // the cache answers address_check_pending (fail closed) and starts one shared lookup;
    // AgentBridgeService never shows that to an agent: it waits for the lookup off the GUI
    // thread (bounded by the command's deadline) and runs the check again.
    static std::optional<PublicWebCheck> cachedPublicWebHost(QString const& host, QString& outMessage);
    // The hosts in `hosts` with no cached verdict (deduplicated; IPv4 literals need none).
    static QStringList hostsNeedingLookup(QStringList const& hosts);
    // Resolves `hosts` on worker threads and fills the cache, then calls `onDone` on the
    // application thread, unless `context` was given and has been destroyed by then.
    static void resolvePublicWebHostsInBackground(QStringList const& hosts, QObject* context, std::function<void()> onDone);
    static void clearHostCacheForTesting();
    static bool isHostLookupInFlightForTesting(QString const& host);
    // Hosts that GUI-thread checks found uncached since the last call (a lookup has already
    // been started for each). AgentBridgeService takes them around a synchronous check to
    // learn exactly which hosts to wait for before running it again.
    static QStringList takeHostsAwaitingLookup();
    static bool isPublicIpv6(quint8 const (&bytes)[16]);
    // Live tabs: allowlisted host, OR (Space web = "public" AND Space logins = "sandboxed"
    // AND the host is public). Only an explicit human grant admits an additional
    // public origin, for that one tab. Never apply it to a Space or a new page.
    enum class LiveScope { Space, SharedOrigin };
#if RAVEL_BUILD_TESTS
    // The in-process bridge and login gates use an explicitly listed local server.
    static inline QString sharedFixtureOrigin;
    static inline QString sharedAssetFixtureOrigin;
    // Test-only origin treated as public HTTPS for exercising the real SignedOutWorker.
    static inline QString publicLightweightFixtureOrigin;
    static bool isPublicFixture(QString const& url)
    {
        return !publicLightweightFixtureOrigin.isEmpty() && originFromUrl(url) == publicLightweightFixtureOrigin;
    }
#endif
    // Only for a resource of an already admitted document. Never authorizes a navigation.
    static bool allowSharedSubresource(RavelConfig const*, QString const& spaceId, QString const& url, QString& pendingHost);
    // `LiveHostCheck::Resolve` (used for open / navigate / read / interact) also resolves the
    // host and refuses names whose answers are local or private (e.g. 127.0.0.1.nip.io).
    // `Syntactic` skips DNS for hot paths that only filter what is listed or captured.
    enum class LiveHostCheck {
        Resolve,
        Syntactic,
    };
    // On the GUI thread `Resolve` only consults the cache; a miss returns false and sets
    // `*outLookupPending` (the caller should ask the agent to retry).
    static bool spaceAllowsLiveHost(RavelConfig const* config, QString const& spaceId, QString const& spaceName, QString const& host, LiveHostCheck check = LiveHostCheck::Resolve, bool* outLookupPending = nullptr, LiveScope scope = LiveScope::Space);
    static bool validateLiveTabUrl(RavelConfig const* config, QString const& spaceId, QString const& spaceName, QString const& rawUrl, QString& outNormalizedUrl, QString& outHost, LiveScope scope = LiveScope::Space);
    static bool validateAuthHttpUrl(QString const& rawUrl, QString& outNormalizedUrl, QString& outHost);
    static bool hostMatchesAllowlist(QString const& host, QStringList const& allowedDomains);
    static bool isTrustedFederatedSsoUrl(QString const& rawUrl);
    static bool isLoginOrSsoUrl(QString const& rawUrl);
    static bool isMutatingCommand(QString const& commandType);
    static bool isAllowedAutomationKey(QString const& keyName);

    static PolicyDecision evaluateOpenVisiblePolicy(
        RavelConfig const* config,
        bool spaceFound,
        QString const& spaceId,
        QString const& spaceName,
        QString const& rawUrl,
        LiveHostCheck hostCheck = LiveHostCheck::Resolve);

    static PolicyDecision evaluateLiveTabPolicy(
        RavelConfig const* config,
        bool spaceFound,
        QString const& spaceId,
        QString const& spaceName,
        QString const& currentTabUrl,
        bool requireFullControl,
        bool tabPausedOrTakenOver = false,
        LiveHostCheck hostCheck = LiveHostCheck::Resolve,
        QString const& sharedOrigin = {});

    static PageAttentionKind classifyPageAttention(
        QString const& finalUrl,
        int httpStatusCode,
        QString const& pageTitle,
        QString const& bodyText,
        bool hasPasswordWall,
        bool hasCaptchaMarkers);

    static PolicyDecision evaluateSpaceReadPolicy(
        RavelConfig const* config,
        bool spaceFound,
        QString const& spaceId,
        QString const& spaceName,
        QString const& rawUrl);

    static PolicyDecision evaluateSpaceMutationPolicy(
        RavelConfig const* config,
        bool spaceFound,
        QString const& spaceId,
        QString const& spaceName,
        QString const& commandType);

    static QString utcNowIso8601();
    static bool validateAgentCssSelector(QString const& selector);
    static QString stripControlChars(QString const& input, bool keepNewlinesAndTabs);
    static QString truncateChars(QString const& input, int maxChars, bool* outTruncated = nullptr);
    static QString sanitizePublicUrl(QString const& rawUrl);
    static QString originFromUrl(QString const& rawUrl);
    // Compare two origins only. Public address resolution still applies to each host.
    static bool sameSharedSite(QString const& origin, QString const& destination);
    static QString sharedTextVisibilityJs();
    static QString sharedCaptchaDetectJs();
    // ravelSignInState(R, pageText): "login" (a password is asked for), "code" (a one-time code) or
    // "none". Needs sharedTextVisibilityJs().
    static QString sharedSignInDetectJs();

    static QJsonObject buildUntrustedMeta(
        QString const& urlOrOrigin,
        QStringList const& fields,
        int hiddenTextFiltered = 0);

    static QJsonObject buildDeniedOrErrorJson(
        QString const& status,
        QString const& reason,
        QString const& message,
        QString const& space = QString(),
        QString const& url = QString(),
        QString const& finalUrl = QString());

    // RAV-259: for a page refused because the check itself couldn't run, not because of a CAPTCHA.
    static QString captchaCheckFailedMessage();
    // RAV-291: a read that found nothing at all is an error, never an empty success.
    static bool isEmptySuccess(QJsonObject const& result);
    static QJsonObject buildPageEmptyJson(QString const& space, QString const& url, QString const& finalUrl);
    static QJsonObject buildNeedsAttentionJson(
        QString const& reason,
        QString const& space,
        QString const& url,
        QString const& finalUrl,
        bool surfaced,
        QString const& message = QString());

    static void attachVisibleCaptchaNotice(QJsonObject& res, bool attentionRequested);
    static void attachSignInNotice(QJsonObject& res, bool attentionRequested);

    static QJsonObject buildSuccessJson(
        QString const& space,
        QString const& url,
        QString const& finalUrl,
        QString const& title,
        QString const& markdown,
        QString const& text,
        QJsonObject const& embedded,
        bool includeEmbedded,
        bool truncated = false,
        int hiddenTextFiltered = 0);
};

// Also used by the standalone WebView test targets, which do not link the policy service.
inline QString AuthReadPolicy::stripControlChars(QString const& input, bool keepNewlinesAndTabs)
{
    QString out;
    out.reserve(input.size());
    qsizetype const len = input.size();
    for (qsizetype i = 0; i < len; ++i) {
        QChar const ch = input.at(i);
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
        // Strip C0, DEL, C1 controls.
        if (u <= 0x1F || (u >= 0x7F && u <= 0x9F))
            continue;
        // RAV-42 §4.2: Strip zero-width, bidi override/isolate, and BOM characters.
        if (u == 0x061C || u == 0x00AD || (u >= 0xFE00 && u <= 0xFE0F)
            || (u >= 0x200B && u <= 0x200F)
            || (u >= 0x202A && u <= 0x202E)
            || (u >= 0x2060 && u <= 0x2064)
            || (u >= 0x2066 && u <= 0x2069)
            || u == 0xFEFF) {
            continue;
        }
        // RAV-42 §4.2: Strip Unicode tag characters U+E0000..U+E007F (UTF-16: 0xDB40 + 0xDC00..0xDC7F).
        if (u == 0xDB40 && i + 1 < len) {
            ushort const low = input.at(i + 1).unicode();
            if ((low >= 0xDC00 && low <= 0xDC7F) || (low >= 0xDD00 && low <= 0xDDEF)) {
                ++i;
                continue;
            }
        }
        out.append(ch);
    }
    return keepNewlinesAndTabs ? out : out.trimmed();
}

}
