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

    // RAV-316: whether logins may go into a frame of a page.
    enum class FrameTrust {
        Allowed,
        OtherSite,    // another registrable domain (public suffix list), or another scheme
        NotSecure,    // plain http, where only https (or a local http page) may be filled
        Unverifiable, // a sandboxed, data:, blob:, srcdoc or about: frame: no site of its own to go by
    };
    // `documentUrl` is what the frame's document was made from, `documentOrigin` the origin the engine gave it
    // ("null" for an opaque one). Every frame between this one and the page has to be allowed too.
    static FrameTrust judgeFrame(QString const& pageOrigin, QString const& documentUrl, QString const& documentOrigin);
    // Two hosts of one site. A known shared suffix (github.io, pages.dev) is no site: there, only the same host is.
    static bool isSameSite(QString const& hostA, QString const& hostB);

    static bool isIpAddress(QString const& host);
    static bool isKnownPublicSuffix(QString const& normalizedHost);
    static CredentialHostRule hostRule(QString const& raw);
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

    // RAV-316: a host this entry is saved for that belongs to the same site as `origin`, though the entry isn't
    // offered there (hostsMatch() never widens to a sibling host). Empty if there is none. Only for saying so.
    static QString siblingHostOfEntry(CredentialEntry const& entry, ParsedAutofillOrigin const& origin);

    // Returns matching metadata entries sorted with exact host matches before subdomain matches.
    static QVector<CredentialEntry> filterEntriesForOrigin(
        QVector<CredentialEntry> const& allEntries,
        ParsedAutofillOrigin const& origin);

    static bool isValidItemId(QString const& itemId);
    static QString displayHostForUrl(QString const& rawUrl);
};

}
