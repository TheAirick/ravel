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

// Pure fail-closed security boundary for autofill transport validation, strict
// host boundary matching (no unknown-suffix eTLD+1 widening), navigation-race
// origin comparison, and item ID sanitization.
class CredentialMatcher {
public:
    static ParsedAutofillOrigin parseEligibleOrigin(QString const& rawUrl);
    static bool isOriginEligible(QString const& rawUrl);
    static bool originsMatchExactly(QString const& urlA, QString const& urlB);

    static bool isIpAddress(QString const& host);
    static bool isKnownPublicSuffix(QString const& normalizedHost);
    static QString normalizeHost(QString const& rawHostOrUrl);

    // Strictly fail-closed host matching:
    // (a) Exact match: pageHost == entryHost
    // (b) Subdomain of stored entry host: pageHost.endsWith("." + entryHost) when
    //     entryHost is not an IP, has >= 2 labels, and is not a known public suffix
    // (c) Exact "www." -> apex match: entryHost == "www." + pageHost when
    //     pageHost is not an IP, has >= 2 labels, and is not a known public suffix
    // NEVER widens a stored subdomain to a sibling subdomain via eTLD+1.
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
