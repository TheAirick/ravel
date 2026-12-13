#pragma once

#include "credentials/CredentialTypes.h"

#include <QString>
#include <QVector>

namespace Ravel {

struct ParsedAutofillOrigin {
    bool eligible { false };
    QString scheme;
    QString host;
    int port { -1 };
    QString origin;
};

// Pure security boundary for autofill transport validation, strict host/eTLD+1
// boundary matching, navigation-race origin comparison, and item ID sanitization.
class CredentialMatcher {
public:
    static ParsedAutofillOrigin parseEligibleOrigin(QString const& rawUrl);
    static bool isOriginEligible(QString const& rawUrl);
    static bool originsMatchExactly(QString const& urlA, QString const& urlB);

    static bool isIpAddress(QString const& host);
    static QString normalizeHost(QString const& rawHostOrUrl);
    static QString effectiveDomain(QString const& normalizedHost);

    static bool hostsMatch(QString const& pageHost, QString const& entryHost);
    static bool entryMatchesOrigin(CredentialEntry const& entry, ParsedAutofillOrigin const& origin);

    // Returns matching metadata entries sorted with exact host matches before subdomain matches.
    static QVector<CredentialEntry> filterEntriesForOrigin(
        QVector<CredentialEntry> const& allEntries,
        ParsedAutofillOrigin const& origin);

    static bool isValidItemId(QString const& itemId);
    static QString displayHostForUrl(QString const& rawUrl);
};

}
