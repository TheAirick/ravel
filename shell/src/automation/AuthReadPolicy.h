#pragma once

#include <QJsonObject>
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
    static bool validateAuthHttpUrl(QString const& rawUrl, QString& outNormalizedUrl, QString& outHost);
    static bool hostMatchesAllowlist(QString const& host, QStringList const& allowedDomains);
    static bool isTrustedFederatedSsoUrl(QString const& rawUrl);
    static bool isLoginOrSsoUrl(QString const& rawUrl);
    static bool isMutatingCommand(QString const& commandType);
    static bool isAllowedAutomationKey(QString const& keyName);
    static bool isAutomationSpaceIdentifier(QString const& spaceId, QString const& spaceName = QString());

    static PolicyDecision evaluateLiveTabPolicy(
        RavelConfig const* config,
        bool spaceFound,
        QString const& spaceId,
        QString const& spaceName,
        QString const& currentTabUrl,
        bool requireFullControl,
        bool tabPausedOrTakenOver = false);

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
    static QString stripControlChars(QString const& input, bool keepNewlinesAndTabs);
    static QString truncateChars(QString const& input, int maxChars, bool* outTruncated = nullptr);
    static QString sanitizePublicUrl(QString const& rawUrl);
    static QString originFromUrl(QString const& rawUrl);
    static QString sharedTextVisibilityJs();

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

    static QJsonObject buildNeedsAttentionJson(
        QString const& reason,
        QString const& space,
        QString const& url,
        QString const& finalUrl,
        bool surfaced);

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

}
