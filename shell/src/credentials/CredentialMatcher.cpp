#include "credentials/CredentialMatcher.h"

#include "config/RavelConfig.h"
#include "config/TomlLite.h"
#include "model/UrlDisplayParts.h"

#include <AK/StringView.h>
#include <LibURL/Parser.h>
#include <LibURL/PublicSuffixData.h>

#include <QSet>
#include <QUrl>

#include <algorithm>

namespace Ravel {

namespace {

bool isIpv4Literal(QString const& host)
{
    QStringList const parts = host.split(QLatin1Char('.'), Qt::KeepEmptyParts);
    if (parts.size() != 4)
        return false;
    for (QString const& part : parts) {
        if (part.isEmpty() || part.size() > 3)
            return false;
        for (QChar const ch : part) {
            if (!ch.isDigit())
                return false;
        }
        bool ok = false;
        int const octet = part.toInt(&ok);
        if (!ok || octet < 0 || octet > 255)
            return false;
    }
    return true;
}

bool isIpv6Literal(QString const& host)
{
    QString inner = host;
    if (inner.startsWith(QLatin1Char('[')) && inner.endsWith(QLatin1Char(']')))
        inner = inner.mid(1, inner.size() - 2);
    if (!inner.contains(QLatin1Char(':')))
        return false;
    for (QChar const ch : inner) {
        ushort const u = ch.unicode();
        bool const ok = (u >= '0' && u <= '9')
            || (u >= 'a' && u <= 'f')
            || (u >= 'A' && u <= 'F')
            || u == ':'
            || u == '.';
        if (!ok)
            return false;
    }
    return true;
}

QSet<QString> const& multiPartPublicSuffixes()
{
    static QSet<QString> const kSuffixes = {
        // Common ccTLD multi-label public suffixes
        QStringLiteral("co.uk"),
        QStringLiteral("org.uk"),
        QStringLiteral("ac.uk"),
        QStringLiteral("gov.uk"),
        QStringLiteral("me.uk"),
        QStringLiteral("net.uk"),
        QStringLiteral("ltd.uk"),
        QStringLiteral("plc.uk"),
        QStringLiteral("co.at"),
        QStringLiteral("or.at"),
        QStringLiteral("gv.at"),
        QStringLiteral("ac.at"),
        QStringLiteral("com.es"),
        QStringLiteral("nom.es"),
        QStringLiteral("org.es"),
        QStringLiteral("gob.es"),
        QStringLiteral("edu.es"),
        QStringLiteral("co.ke"),
        QStringLiteral("or.ke"),
        QStringLiteral("ne.ke"),
        QStringLiteral("go.ke"),
        QStringLiteral("ac.ke"),
        QStringLiteral("com.pk"),
        QStringLiteral("net.pk"),
        QStringLiteral("org.pk"),
        QStringLiteral("edu.pk"),
        QStringLiteral("gov.pk"),
        QStringLiteral("com.au"),
        QStringLiteral("net.au"),
        QStringLiteral("org.au"),
        QStringLiteral("edu.au"),
        QStringLiteral("gov.au"),
        QStringLiteral("co.nz"),
        QStringLiteral("org.nz"),
        QStringLiteral("net.nz"),
        QStringLiteral("govt.nz"),
        QStringLiteral("co.jp"),
        QStringLiteral("ne.jp"),
        QStringLiteral("or.jp"),
        QStringLiteral("ac.jp"),
        QStringLiteral("go.jp"),
        QStringLiteral("com.br"),
        QStringLiteral("net.br"),
        QStringLiteral("org.br"),
        QStringLiteral("gov.br"),
        QStringLiteral("com.cn"),
        QStringLiteral("net.cn"),
        QStringLiteral("org.cn"),
        QStringLiteral("gov.cn"),
        QStringLiteral("com.mx"),
        QStringLiteral("org.mx"),
        QStringLiteral("gob.mx"),
        QStringLiteral("com.sg"),
        QStringLiteral("org.sg"),
        QStringLiteral("com.hk"),
        QStringLiteral("org.hk"),
        QStringLiteral("co.in"),
        QStringLiteral("net.in"),
        QStringLiteral("org.in"),
        QStringLiteral("gov.in"),
        QStringLiteral("co.kr"),
        QStringLiteral("or.kr"),
        QStringLiteral("go.kr"),
        QStringLiteral("co.za"),
        QStringLiteral("org.za"),
        QStringLiteral("gov.za"),
        QStringLiteral("co.il"),
        QStringLiteral("org.il"),
        QStringLiteral("com.tr"),
        QStringLiteral("org.tr"),
        QStringLiteral("com.tw"),
        QStringLiteral("org.tw"),
        QStringLiteral("com.ar"),
        QStringLiteral("com.ua"),
        QStringLiteral("com.pl"),
        QStringLiteral("co.id"),
        QStringLiteral("or.id"),
        QStringLiteral("com.my"),
        QStringLiteral("com.ph"),
        QStringLiteral("com.vn"),
        QStringLiteral("co.th"),
        QStringLiteral("com.co"),
        QStringLiteral("com.pe"),
        QStringLiteral("com.ve"),
        QStringLiteral("com.eg"),
        QStringLiteral("com.ng"),
        QStringLiteral("com.sa"),
        QStringLiteral("eu.org"),
        // High-risk multi-tenant hosting suffixes (PSL private section)
        QStringLiteral("github.io"),
        QStringLiteral("gitlab.io"),
        QStringLiteral("blogspot.com"),
        QStringLiteral("ngrok.io"),
        QStringLiteral("ngrok-free.app"),
        QStringLiteral("azurestaticapps.net"),
        QStringLiteral("azurewebsites.net"),
        QStringLiteral("pages.dev"),
        QStringLiteral("workers.dev"),
        QStringLiteral("netlify.app"),
        QStringLiteral("vercel.app"),
        QStringLiteral("herokuapp.com"),
        QStringLiteral("appspot.com"),
        QStringLiteral("web.app"),
        QStringLiteral("firebaseapp.com"),
        QStringLiteral("cloudfront.net"),
        QStringLiteral("amazonaws.com"),
        QStringLiteral("s3.amazonaws.com"),
        QStringLiteral("fly.dev"),
        QStringLiteral("onrender.com"),
        QStringLiteral("railway.app"),
        QStringLiteral("wordpress.com"),
        QStringLiteral("tumblr.com"),
        QStringLiteral("myshopify.com"),
        QStringLiteral("squarespace.com"),
        QStringLiteral("wixsite.com"),
        QStringLiteral("webflow.io"),
        QStringLiteral("duckdns.org"),
        QStringLiteral("ddns.net"),
        QStringLiteral("no-ip.org"),
    };
    return kSuffixes;
}

bool isValidHostnameSyntax(QString const& host)
{
    if (host.isEmpty() || host.size() > 253)
        return false;
    if (host.startsWith(QLatin1Char('.'))
        || host.endsWith(QLatin1Char('.'))
        || host.contains(QStringLiteral(".."))) {
        return false;
    }
    QStringList const labels = host.split(QLatin1Char('.'));
    for (QString const& label : labels) {
        if (label.isEmpty() || label.size() > 63)
            return false;
        if (label.startsWith(QLatin1Char('-')) || label.endsWith(QLatin1Char('-')))
            return false;
        for (QChar const ch : label) {
            ushort const u = ch.unicode();
            bool const valid = (u >= 'a' && u <= 'z')
                || (u >= '0' && u <= '9')
                || u == '-';
            if (!valid)
                return false;
        }
    }
    return true;
}

bool hasAtLeastTwoLabels(QString const& host)
{
    return host.contains(QLatin1Char('.'));
}

}

bool CredentialMatcher::isIpAddress(QString const& host)
{
    QString const lowered = host.trimmed().toLower();
    if (lowered.isEmpty())
        return false;
    return isIpv4Literal(lowered) || isIpv6Literal(lowered);
}

bool CredentialMatcher::isKnownPublicSuffix(QString const& normalizedHost)
{
    if (normalizedHost.isEmpty())
        return true;
    if (isIpAddress(normalizedHost) || normalizedHost == QStringLiteral("localhost"))
        return false;
    if (!hasAtLeastTwoLabels(normalizedHost))
        return true; // Bare TLD / single label (e.g. "com", "org", "at")
    if (multiPartPublicSuffixes().contains(normalizedHost))
        return true;
    // FIX-04 (L4-86): Delegate to pinned Ladybird's complete Mozilla Public Suffix List
    // (ICANN + private multi-tenant domains) with star-rule support.
    QByteArray const utf8 = normalizedHost.toUtf8();
    return URL::PublicSuffixData::is_matching_public_suffix(
        AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())),
        URL::PublicSuffixData::IncludeStarRule::Yes);
}

QString CredentialMatcher::normalizeHost(QString const& rawHostOrUrl)
{
    QString trimmed = rawHostOrUrl.trimmed();
    if (trimmed.isEmpty() || TomlLite::hasAsciiControlChars(trimmed))
        return {};

    // Reject wildcard patterns explicitly.
    if (trimmed.contains(QLatin1Char('*')))
        return {};

    QString host;
    if (trimmed.contains(QStringLiteral("://"))) {
        QString const normalizedUrl = normalize_special_scheme_url(trimmed);
        QUrl const parsed(normalizedUrl, QUrl::StrictMode);
        if (!parsed.isValid() || !parsed.userInfo().isEmpty())
            return {};
        QString const scheme = parsed.scheme().toLower();
        if (scheme != QStringLiteral("https") && scheme != QStringLiteral("http"))
            return {};
        host = parsed.host(QUrl::EncodeUnicode).toLower();
    } else {
        qsizetype const slashIdx = trimmed.indexOf(QLatin1Char('/'));
        if (slashIdx >= 0)
            trimmed = trimmed.left(slashIdx);
        qsizetype const bsIdx = trimmed.indexOf(QLatin1Char('\\'));
        if (bsIdx >= 0)
            return {};
        qsizetype const qIdx = trimmed.indexOf(QLatin1Char('?'));
        if (qIdx >= 0)
            trimmed = trimmed.left(qIdx);
        if (trimmed.contains(QLatin1Char('@')))
            return {};

        if (trimmed.startsWith(QLatin1Char('['))) {
            qsizetype const closeBracket = trimmed.indexOf(QLatin1Char(']'));
            if (closeBracket > 1)
                host = trimmed.mid(1, closeBracket - 1).toLower();
            else
                return {};
        } else {
            qsizetype const colonIdx = trimmed.indexOf(QLatin1Char(':'));
            if (colonIdx >= 0 && trimmed.indexOf(QLatin1Char(':'), colonIdx + 1) < 0)
                host = trimmed.left(colonIdx).toLower();
            else
                host = trimmed.toLower();
        }
    }

    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);

    if (host.isEmpty())
        return {};

    // FIX-04 (DIFF-07): Canonicalize WHATWG IPv4/IDN forms via Ladybird's URL::Parser so
    // octal/hex/shorthand IPv4 literals (0177.0.0.1, 127.1, 2130706433) never bypass IP matching.
    if (!isIpv6Literal(host)) {
        QByteArray const probe = (QStringLiteral("https://") + host + QLatin1Char('/')).toUtf8();
        if (auto parsed = URL::Parser::basic_parse(AK::StringView(probe.constData(), static_cast<size_t>(probe.size())));
            parsed.has_value() && !parsed->serialized_host().is_empty()) {
            AK::StringView const sv = parsed->serialized_host();
            host = QString::fromUtf8(sv.characters_without_null_termination(), static_cast<qsizetype>(sv.length())).toLower();
            while (host.endsWith(QLatin1Char('.')))
                host.chop(1);
        }
    }

    if (isIpAddress(host))
        return host;

    if (!isValidHostnameSyntax(host))
        return {};

    return host;
}

ParsedAutofillOrigin CredentialMatcher::parseEligibleOrigin(QString const& rawUrl)
{
    ParsedAutofillOrigin result;
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty() || TomlLite::hasAsciiControlChars(trimmed))
        return result;

    QString const normalized = normalize_special_scheme_url(trimmed);
    // Reject embedded userinfo (`@` in authority before `/`, `?`, `#`) as a phishing defense.
    qsizetype const sep = normalized.indexOf(QStringLiteral("://"));
    if (sep <= 0)
        return result;
    qsizetype const authStart = sep + 3;
    qsizetype authEnd = normalized.size();
    for (qsizetype i = authStart; i < normalized.size(); ++i) {
        QChar const c = normalized.at(i);
        if (c == QLatin1Char('/') || c == QLatin1Char('?') || c == QLatin1Char('#')) {
            authEnd = i;
            break;
        }
    }
    if (normalized.mid(authStart, authEnd - authStart).contains(QLatin1Char('@')))
        return result;

    QByteArray const utf8 = normalized.toUtf8();
    auto const parsed = URL::Parser::basic_parse(AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())));
    if (!parsed.has_value() || parsed->serialized_host().is_empty())
        return result;

    auto fromSv = [](AK::StringView sv) {
        return QString::fromUtf8(sv.characters_without_null_termination(), static_cast<qsizetype>(sv.length()));
    };
    QString const scheme = fromSv(parsed->scheme()).toLower();
    QString host = normalizeHost(fromSv(parsed->serialized_host()));
    if (host.isEmpty())
        return result;

    bool const isHttps = (scheme == QStringLiteral("https"));
    bool const isLocalDevHttp = (scheme == QStringLiteral("http"))
        && (host == QStringLiteral("localhost") || host == QStringLiteral("127.0.0.1") || host == QStringLiteral("::1"));
    if (!isHttps && !isLocalDevHttp)
        return result;

    int port = parsed->port().has_value() ? static_cast<int>(*parsed->port()) : -1;
    // UI-03: Reject explicit port 0 consistently with UrlDisplayParts::canonical_origin_key().
    if (port == 0)
        return result;
    if (isHttps && port == 443)
        port = -1;
    else if (!isHttps && port == 80)
        port = -1;

    result.eligible = true;
    result.scheme = scheme;
    result.host = host;
    result.port = port;
    QString const serializedHost = (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        ? (QLatin1Char('[') + host + QLatin1Char(']'))
        : host;
    if (port > 0)
        result.origin = QStringLiteral("%1://%2:%3").arg(scheme, serializedHost).arg(port);
    else
        result.origin = QStringLiteral("%1://%2").arg(scheme, serializedHost);
    return result;
}

bool CredentialMatcher::isOriginEligible(QString const& rawUrl)
{
    return parseEligibleOrigin(rawUrl).eligible;
}

bool CredentialMatcher::originsMatchExactly(QString const& urlA, QString const& urlB)
{
    ParsedAutofillOrigin const a = parseEligibleOrigin(urlA);
    ParsedAutofillOrigin const b = parseEligibleOrigin(urlB);
    return a.eligible && b.eligible && a.origin == b.origin;
}

bool CredentialMatcher::isSameSite(QString const& hostA, QString const& hostB)
{
    QString const a = normalizeHost(hostA);
    QString const b = normalizeHost(hostB);
    if (a.isEmpty() || b.isEmpty())
        return false;
    if (a == b)
        return true;
    if (isIpAddress(a) || isIpAddress(b))
        return false;
    QString const siteA = RavelConfig::registrableDomainForUrl(QStringLiteral("https://") + a);
    QString const siteB = RavelConfig::registrableDomainForUrl(QStringLiteral("https://") + b);
    return !siteA.isEmpty() && siteA == siteB && !isKnownPublicSuffix(siteA);
}

CredentialMatcher::FrameTrust CredentialMatcher::judgeFrame(
    QString const& pageOrigin,
    QString const& documentUrl,
    QString const& documentOrigin)
{
    QUrl const made(documentUrl.trimmed(), QUrl::StrictMode);
    QUrl const owner(documentOrigin.trimmed(), QUrl::StrictMode);
    auto isWeb = [](QUrl const& url) {
        QString const scheme = url.scheme().toLower();
        return url.isValid() && !url.host().isEmpty() && (scheme == QStringLiteral("https") || scheme == QStringLiteral("http"));
    };
    if (!isWeb(made) || !isWeb(owner))
        return FrameTrust::Unverifiable;

    ParsedAutofillOrigin const page = parseEligibleOrigin(pageOrigin);
    ParsedAutofillOrigin const frame = parseEligibleOrigin(documentOrigin);
    if (!page.eligible)
        return FrameTrust::Unverifiable;
    if (!frame.eligible)
        return isSameSite(page.host, owner.host(QUrl::FullyEncoded)) ? FrameTrust::NotSecure : FrameTrust::OtherSite;
    if (!originsMatchExactly(documentUrl, documentOrigin))
        return FrameTrust::Unverifiable;
    if (page.scheme != frame.scheme || !isSameSite(page.host, frame.host))
        return FrameTrust::OtherSite;
    return FrameTrust::Allowed;
}

bool CredentialMatcher::hostsMatch(QString const& pageHostRaw, QString const& entryHostRaw)
{
    QString const pageHost = normalizeHost(pageHostRaw);
    QString const entryHost = normalizeHost(entryHostRaw);
    if (pageHost.isEmpty() || entryHost.isEmpty())
        return false;

    // Never match bare public suffixes or single-label TLDs.
    if (isKnownPublicSuffix(pageHost) || isKnownPublicSuffix(entryHost))
        return false;

    // IP addresses and localhost require strict exact equality.
    bool const pageIsIp = isIpAddress(pageHost);
    bool const entryIsIp = isIpAddress(entryHost);
    if (pageIsIp || entryIsIp)
        return pageIsIp && entryIsIp && pageHost == entryHost;

    if (pageHost == QStringLiteral("localhost") || entryHost == QStringLiteral("localhost"))
        return pageHost == entryHost;

    // (a) Exact host match.
    if (pageHost == entryHost)
        return true;

    // (b) Strict label-boundary subdomain of the stored entry host
    //     (e.g. stored "github.com" -> "login.github.com"; stored "bank.co.at" -> "login.bank.co.at").
    //     NEVER widens a stored subdomain to a sibling subdomain.
    if (pageHost.endsWith(QLatin1Char('.') + entryHost))
        return true;

    // (c) Exact "www." -> apex match ONLY (e.g. stored "www.bank.co.at" -> "bank.co.at",
    //     NEVER "evil.co.at").
    return entryHost == QStringLiteral("www.") + pageHost;
}

bool CredentialMatcher::entryMatchesOrigin(CredentialEntry const& entry, ParsedAutofillOrigin const& origin)
{
    if (!origin.eligible || !isValidItemId(entry.itemId))
        return false;
    for (QString const& h : entry.hosts) {
        if (hostsMatch(origin.host, h))
            return true;
    }
    return false;
}

QString CredentialMatcher::siblingHostOfEntry(CredentialEntry const& entry, ParsedAutofillOrigin const& origin)
{
    if (!origin.eligible || !isValidItemId(entry.itemId) || entryMatchesOrigin(entry, origin))
        return {};
    for (QString const& rawHost : entry.hosts) {
        QString const host = normalizeHost(rawHost);
        if (!host.isEmpty() && isSameSite(host, origin.host))
            return host;
    }
    return {};
}

QVector<CredentialEntry> CredentialMatcher::filterEntriesForOrigin(
    QVector<CredentialEntry> const& allEntries,
    ParsedAutofillOrigin const& origin)
{
    QVector<CredentialEntry> exactMatches;
    QVector<CredentialEntry> subdomainMatches;
    if (!origin.eligible)
        return exactMatches;

    for (CredentialEntry const& entry : allEntries) {
        if (!isValidItemId(entry.itemId))
            continue;
        bool isExact = false;
        bool isMatch = false;
        for (QString const& rawHost : entry.hosts) {
            QString const norm = normalizeHost(rawHost);
            if (norm.isEmpty())
                continue;
            if (norm == origin.host && !isKnownPublicSuffix(norm)) {
                isExact = true;
                isMatch = true;
                break;
            }
            if (hostsMatch(origin.host, norm))
                isMatch = true;
        }
        if (isExact)
            exactMatches.append(entry);
        else if (isMatch)
            subdomainMatches.append(entry);
    }

    auto byTitleThenUser = [](CredentialEntry const& a, CredentialEntry const& b) {
        int const cmp = a.title.compare(b.title, Qt::CaseInsensitive);
        if (cmp != 0)
            return cmp < 0;
        return a.username.compare(b.username, Qt::CaseInsensitive) < 0;
    };
    std::stable_sort(exactMatches.begin(), exactMatches.end(), byTitleThenUser);
    std::stable_sort(subdomainMatches.begin(), subdomainMatches.end(), byTitleThenUser);

    exactMatches.reserve(exactMatches.size() + subdomainMatches.size());
    for (CredentialEntry const& e : subdomainMatches)
        exactMatches.append(e);
    return exactMatches;
}

bool CredentialMatcher::isValidItemId(QString const& itemId)
{
    if (itemId.isEmpty() || itemId.size() > 512)
        return false;
    if (itemId.startsWith(QLatin1Char('-')))
        return false;
    if (TomlLite::hasAsciiControlChars(itemId))
        return false;
    return true;
}

QString CredentialMatcher::displayHostForUrl(QString const& rawUrl)
{
    ParsedAutofillOrigin const parsed = parseEligibleOrigin(rawUrl);
    if (parsed.eligible)
        return parsed.host;
    return {};
}

}
