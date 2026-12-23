#include "config/RavelConfig.h"

#include "config/PublicWebUrl.h"

#include <AK/String.h>
#include <AK/StringView.h>
#include <LibURL/PublicSuffixData.h>

#include <QUrl>
#include <QUrlQuery>

namespace Ravel {

// Which site an address belongs to: site patterns for the per-site lists, sign-in pages and redirect links.

QString RavelConfig::normalizeFallbackDomainPattern(QString const& raw, bool* ok)
{
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return {};
    };

    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return fail();

    QString const lowered = trimmed.toLower();
    QString const host = lowered.startsWith(QStringLiteral("*.")) ? lowered.mid(2) : lowered;
    if (host.isEmpty()
        || host.startsWith(QLatin1Char('.'))
        || host.endsWith(QLatin1Char('.'))
        || host.contains(QStringLiteral(".."))
        || host.contains(QLatin1Char('*'))) {
        return fail();
    }

    for (QChar const ch : host) {
        ushort const u = ch.unicode();
        bool const validChar = (u >= 'a' && u <= 'z')
            || (u >= '0' && u <= '9')
            || u == '-'
            || u == '.';
        if (!validChar)
            return fail();
    }

    if (ok)
        *ok = true;
    return lowered;
}

QString RavelConfig::normalizeFallbackDomain(QString const& raw) const
{
    bool ok = false;
    QString const normalized = extractFallbackDomainFromUserInput(raw, &ok);
    return ok ? normalized : QString();
}

namespace {

bool is_bare_common_public_suffix(QString const& host)
{
    static const QSet<QString> kPublicSuffixes = {
        // Common multi-label ccTLD public suffixes
        QStringLiteral("co.uk"),
        QStringLiteral("org.uk"),
        QStringLiteral("gov.uk"),
        QStringLiteral("ac.uk"),
        QStringLiteral("me.uk"),
        QStringLiteral("net.uk"),
        QStringLiteral("com.au"),
        QStringLiteral("net.au"),
        QStringLiteral("org.au"),
        QStringLiteral("gov.au"),
        QStringLiteral("edu.au"),
        QStringLiteral("co.nz"),
        QStringLiteral("org.nz"),
        QStringLiteral("net.nz"),
        QStringLiteral("govt.nz"),
        QStringLiteral("ac.nz"),
        QStringLiteral("co.jp"),
        QStringLiteral("ne.jp"),
        QStringLiteral("or.jp"),
        QStringLiteral("go.jp"),
        QStringLiteral("ac.jp"),
        QStringLiteral("com.br"),
        QStringLiteral("org.br"),
        QStringLiteral("gov.br"),
        QStringLiteral("net.br"),
        QStringLiteral("co.in"),
        QStringLiteral("org.in"),
        QStringLiteral("gov.in"),
        QStringLiteral("com.cn"),
        QStringLiteral("org.cn"),
        QStringLiteral("gov.cn"),
        QStringLiteral("net.cn"),
        QStringLiteral("edu.cn"),
        QStringLiteral("com.mx"),
        QStringLiteral("com.sg"),
        QStringLiteral("com.hk"),
        QStringLiteral("com.tw"),
        QStringLiteral("co.kr"),
        QStringLiteral("co.za"),
        QStringLiteral("com.tr"),
        QStringLiteral("com.ar"),
        QStringLiteral("com.pl"),
        QStringLiteral("com.ua"),
        QStringLiteral("org.ua"),
        QStringLiteral("net.ua"),
        QStringLiteral("gov.ua"),
        QStringLiteral("co.at"),
        QStringLiteral("or.at"),
        QStringLiteral("com.es"),
        QStringLiteral("org.es"),
        QStringLiteral("nom.es"),
        QStringLiteral("co.ke"),
        QStringLiteral("or.ke"),
        QStringLiteral("com.pk"),
        QStringLiteral("org.pk"),
        QStringLiteral("net.pk"),
        QStringLiteral("com.co"),
        QStringLiteral("com.pe"),
        QStringLiteral("com.ve"),
        QStringLiteral("com.eg"),
        QStringLiteral("com.ng"),
        QStringLiteral("com.my"),
        QStringLiteral("com.ph"),
        QStringLiteral("com.vn"),
        QStringLiteral("co.id"),
        QStringLiteral("co.th"),
        QStringLiteral("co.il"),
        QStringLiteral("com.ru"),
        QStringLiteral("org.ru"),
        QStringLiteral("com.pt"),
        QStringLiteral("com.gr"),
        QStringLiteral("com.sa"),
        QStringLiteral("com.ae"),
        // Major multi-tenant hosting / PaaS private public suffixes
        QStringLiteral("github.io"),
        QStringLiteral("gitlab.io"),
        QStringLiteral("herokuapp.com"),
        QStringLiteral("blogspot.com"),
        QStringLiteral("ngrok.io"),
        QStringLiteral("ngrok-free.app"),
        QStringLiteral("azurestaticapps.net"),
        QStringLiteral("azurewebsites.net"),
        QStringLiteral("pages.dev"),
        QStringLiteral("workers.dev"),
        QStringLiteral("vercel.app"),
        QStringLiteral("netlify.app"),
        QStringLiteral("appspot.com"),
        QStringLiteral("amazonaws.com"),
        QStringLiteral("s3.amazonaws.com"),
        QStringLiteral("cloudfront.net"),
        QStringLiteral("firebaseapp.com"),
        QStringLiteral("web.app"),
        QStringLiteral("fly.dev"),
        QStringLiteral("onrender.com"),
        QStringLiteral("railway.app"),
        QStringLiteral("replit.dev"),
        QStringLiteral("surge.sh"),
    };
    if (kPublicSuffixes.contains(host))
        return true;

    QByteArray const utf8 = host.toUtf8();
    return URL::PublicSuffixData::is_matching_public_suffix(
        AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())),
        URL::PublicSuffixData::IncludeStarRule::Yes);
}

bool extract_host_from_user_url_input(QString const& raw, QString& outHost)
{
    outHost.clear();
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 2048)
        return false;

    for (QChar const ch : trimmed) {
        ushort const u = ch.unicode();
        if (u <= 0x20 || u == 0x7f || ch.isSpace())
            return false;
    }

    if (trimmed.startsWith(QLatin1Char('/')))
        return false;

    QString candidateUrl;
    qsizetype const schemeSep = trimmed.indexOf(QStringLiteral("://"));
    if (schemeSep >= 0) {
        QString const scheme = trimmed.left(schemeSep).toLower();
        if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
            return false;
        if (schemeSep + 3 >= trimmed.size() || trimmed.at(schemeSep + 3) == QLatin1Char('/'))
            return false;
        candidateUrl = trimmed;
    } else {
        qsizetype authEnd = trimmed.size();
        for (qsizetype i = 0; i < trimmed.size(); ++i) {
            QChar const c = trimmed.at(i);
            if (c == QLatin1Char('/') || c == QLatin1Char('?') || c == QLatin1Char('#')) {
                authEnd = i;
                break;
            }
        }
        QString const authority = trimmed.left(authEnd);
        if (authority.isEmpty() || authority.contains(QLatin1Char(':')))
            return false;
        candidateUrl = QStringLiteral("https://") + trimmed;
    }

    qsizetype const afterScheme = candidateUrl.indexOf(QStringLiteral("://")) + 3;
    qsizetype rawAuthEnd = candidateUrl.size();
    for (qsizetype i = afterScheme; i < candidateUrl.size(); ++i) {
        QChar const c = candidateUrl.at(i);
        if (c == QLatin1Char('/') || c == QLatin1Char('?') || c == QLatin1Char('#')) {
            rawAuthEnd = i;
            break;
        }
    }
    QString const rawAuthority = candidateUrl.mid(afterScheme, rawAuthEnd - afterScheme);
    if (rawAuthority.isEmpty()
        || rawAuthority.contains(QLatin1Char(':'))
        || rawAuthority.contains(QLatin1Char('@'))
        || rawAuthority.contains(QLatin1Char('\\'))) {
        return false;
    }

    QUrl const url(candidateUrl, QUrl::StrictMode);
    if (!url.isValid() || url.isRelative() || url.port() != -1)
        return false;
    if (!url.userInfo().isEmpty() || !url.userName().isEmpty() || !url.password().isEmpty())
        return false;

    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return false;

    QString host = url.host(QUrl::FullyEncoded).trimmed().toLower();
    if (host.isEmpty() || host.endsWith(QStringLiteral("..")))
        return false;
    if (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    if (host.isEmpty())
        return false;

    outHost = host;
    return true;
}

}

QString RavelConfig::extractFallbackDomainFromUserInput(QString const& raw, bool* ok)
{
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return {};
    };
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return fail();

    if (trimmed.startsWith(QStringLiteral("*.")))
        return normalizeFallbackDomainPattern(trimmed, ok);

    QString host;
    if (!extract_host_from_user_url_input(trimmed, host))
        return fail();

    if (host.startsWith(QStringLiteral("www."))) {
        QString const stripped = host.mid(4);
        if (!stripped.contains(QLatin1Char('.')) || is_bare_common_public_suffix(stripped))
            return fail();
        host = stripped;
    } else if (host != QStringLiteral("localhost")
        && host != QStringLiteral("127.0.0.1")
        && is_bare_common_public_suffix(host)) {
        return fail();
    }

    return normalizeFallbackDomainPattern(host, ok);
}

static bool isValidIpv4Literal(QString const& lowered)
{
    QStringList const parts = lowered.split(QLatin1Char('.'));
    if (parts.size() != 4)
        return false;
    for (QString const& part : parts) {
        if (part.isEmpty() || part.size() > 3)
            return false;
        if (part.size() > 1 && part.startsWith(QLatin1Char('0')))
            return false;
        bool ok = false;
        int const octet = part.toInt(&ok, 10);
        if (!ok || octet < 0 || octet > 255)
            return false;
        for (QChar const ch : part) {
            if (ch < QLatin1Char('0') || ch > QLatin1Char('9'))
                return false;
        }
    }
    return true;
}

static QString normalizeHostDomainPattern(QString const& raw, bool allowAnyIpv4, bool* ok)
{
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return {};
    };
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 253)
        return fail();

    QString const lowered = trimmed.toLower();
    if (lowered == QStringLiteral("localhost")
        || lowered == QStringLiteral("127.0.0.1")
        || (allowAnyIpv4 && isValidIpv4Literal(lowered))) {
        if (ok)
            *ok = true;
        return lowered;
    }

    if (lowered.startsWith(QLatin1Char('.'))
        || lowered.endsWith(QLatin1Char('.'))
        || lowered.contains(QStringLiteral(".."))) {
        return fail();
    }

    for (QChar const ch : lowered) {
        ushort const u = ch.unicode();
        bool const valid = (u >= 'a' && u <= 'z')
            || (u >= '0' && u <= '9')
            || u == '-'
            || u == '.';
        if (!valid)
            return fail();
    }

    QStringList const labels = lowered.split(QLatin1Char('.'));
    if (labels.size() < 2)
        return fail();

    for (QString const& label : labels) {
        if (label.isEmpty()
            || label.size() > 63
            || label.startsWith(QLatin1Char('-'))
            || label.endsWith(QLatin1Char('-'))) {
            return fail();
        }
    }

    QString const& tld = labels.last();
    if (tld.size() < 2)
        return fail();
    for (QChar const ch : tld) {
        ushort const u = ch.unicode();
        if (u < 'a' || u > 'z')
            return fail();
    }

    if (is_bare_common_public_suffix(lowered))
        return fail();

    if (ok)
        *ok = true;
    return lowered;
}

QString RavelConfig::normalizeAutomationDomainPattern(QString const& raw, bool* ok)
{
    return normalizeHostDomainPattern(raw, false, ok);
}

QString RavelConfig::extractAutomationDomainFromUserInput(QString const& raw, bool* ok)
{
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return {};
    };

    QString host;
    if (!extract_host_from_user_url_input(raw, host))
        return fail();

    if (host.startsWith(QStringLiteral("www."))) {
        QString const stripped = host.mid(4);
        if (!stripped.contains(QLatin1Char('.')))
            return fail();
        host = stripped;
    }

    return normalizeAutomationDomainPattern(host, ok);
}

QString RavelConfig::normalizeBoostDomain(QString const& raw, bool* ok)
{
    return normalizeAutomationDomainPattern(raw, ok);
}

QString RavelConfig::extractBoostDomainFromUserInput(QString const& raw, bool* ok)
{
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return {};
    };

    QString host;
    if (!extract_host_from_user_url_input(raw, host))
        return fail();

    return normalizeBoostDomain(host, ok);
}

QString RavelConfig::normalizePrivacySitePattern(QString const& raw, bool* ok)
{
    return normalizeHostDomainPattern(raw, true, ok);
}

QString RavelConfig::extractPrivacySiteFromUserInput(QString const& raw, bool* ok)
{
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return {};
    };

    QString host;
    if (!extract_host_from_user_url_input(raw, host))
        return fail();

    return normalizePrivacySitePattern(host, ok);
}

QString RavelConfig::siteHostForPrivacyUrl(QString const& urlStr)
{
    QUrl const url(urlStr.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return {};
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    QString host = url.host(QUrl::FullyEncoded).trimmed().toLower();
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    bool ok = false;
    QString const normalized = normalizePrivacySitePattern(host, &ok);
    return ok ? normalized : QString();
}

QString RavelConfig::normalizePeekSiteKey(QString const& raw, bool* ok)
{
    return normalizeHostDomainPattern(raw, true, ok);
}

QString RavelConfig::registrableDomainForUrl(QString const& urlStr)
{
    QUrl const url(urlStr.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return {};
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    QString host = url.host(QUrl::FullyEncoded).trimmed().toLower();
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    if (host.isEmpty())
        return {};
    if (host == QStringLiteral("localhost") || isValidIpv4Literal(host) || host.contains(QLatin1Char(':')))
        return host;

    QByteArray const utf8 = host.toUtf8();
    auto const registrable = URL::PublicSuffixData::find_matching_registrable_domain(
        AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())),
        URL::PublicSuffixData::IncludeStarRule::Yes);
    if (registrable.has_value()) {
        auto const view = registrable->bytes_as_string_view();
        QString const domain = QString::fromUtf8(view.characters_without_null_termination(), static_cast<qsizetype>(view.length())).toLower();
        if (!domain.isEmpty())
            return domain;
    }
    return host;
}

bool RavelConfig::isCrossSiteWebNavigation(QString const& sourceUrl, QString const& targetUrl)
{
    QString const sourceSite = registrableDomainForUrl(sourceUrl);
    QString const targetSite = registrableDomainForUrl(targetUrl);
    if (sourceSite.isEmpty() || targetSite.isEmpty())
        return false;
    return sourceSite != targetSite;
}

bool RavelConfig::isLikelyAuthOrOAuthUrl(QString const& urlStr)
{
    QUrl const url(urlStr.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return false;
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return false;

    QString const host = url.host(QUrl::FullyEncoded).trimmed().toLower();
    if (host.startsWith(QStringLiteral("accounts."))
        || host.startsWith(QStringLiteral("auth."))
        || host.startsWith(QStringLiteral("login."))
        || host.startsWith(QStringLiteral("signin."))
        || host.startsWith(QStringLiteral("sso."))
        || host.startsWith(QStringLiteral("idp."))
        || host.startsWith(QStringLiteral("oauth."))) {
        return true;
    }

    static QStringList const kAuthPrefixes = {
        QStringLiteral("login"),
        QStringLiteral("signin"),
        QStringLiteral("sign-in"),
        QStringLiteral("sign_in"),
        QStringLiteral("logout"),
        QStringLiteral("signout"),
        QStringLiteral("sign-out"),
        QStringLiteral("sign_out"),
        QStringLiteral("oauth"),
        QStringLiteral("auth"),
        QStringLiteral("authorize"),
        QStringLiteral("sso"),
        QStringLiteral("saml"),
        QStringLiteral("oidc"),
        QStringLiteral("openid"),
        QStringLiteral("idp"),
        QStringLiteral("consent"),
        QStringLiteral("accounts"),
        QStringLiteral("callback"),
        QStringLiteral("servicelogin"),
    };
    QStringList const segments = url.path().toLower().split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (QString const& seg : segments) {
        for (QString const& prefix : kAuthPrefixes) {
            if (seg == prefix)
                return true;
            if (seg.startsWith(prefix) && seg.size() > prefix.size()) {
                QChar const next = seg.at(prefix.size());
                if (next == QLatin1Char('-') || next == QLatin1Char('_')
                    || (next.unicode() >= '0' && next.unicode() <= '9')) {
                    return true;
                }
            }
        }
    }

    if (url.hasQuery()) {
        QUrlQuery const query(url);
        auto const items = query.queryItems(QUrl::FullyEncoded);
        for (auto const& item : items) {
            QString const key = item.first.trimmed().toLower();
            if (key == QStringLiteral("client_id")
                || key == QStringLiteral("redirect_uri")
                || key == QStringLiteral("response_type")
                || key == QStringLiteral("oauth_token")
                || key == QStringLiteral("samlrequest")) {
                return true;
            }
        }
    }
    return false;
}

QString RavelConfig::unwrapCrossSiteRedirectWrapper(QString const& sourceUrl, QString const& targetUrl)
{
    if (registrableDomainForUrl(sourceUrl).isEmpty() || registrableDomainForUrl(targetUrl).isEmpty())
        return {};
    if (isCrossSiteWebNavigation(sourceUrl, targetUrl))
        return {};

    QUrl const url(targetUrl.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.isRelative() || !url.hasQuery())
        return {};
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};

    QString const host = url.host(QUrl::FullyEncoded).trimmed().toLower();
    QStringList const segments = url.path().toLower().split(QLatin1Char('/'), Qt::SkipEmptyParts);

    auto isDeniedSegment = [](QString const& seg) -> bool {
        static QStringList const kDeniedPrefixes = {
            QStringLiteral("login"),
            QStringLiteral("signin"),
            QStringLiteral("sign-in"),
            QStringLiteral("sign_in"),
            QStringLiteral("logout"),
            QStringLiteral("signout"),
            QStringLiteral("sign-out"),
            QStringLiteral("sign_out"),
            QStringLiteral("oauth"),
            QStringLiteral("auth"),
            QStringLiteral("authorize"),
            QStringLiteral("sso"),
            QStringLiteral("saml"),
            QStringLiteral("oidc"),
            QStringLiteral("openid"),
            QStringLiteral("idp"),
            QStringLiteral("consent"),
            QStringLiteral("search"),
            QStringLiteral("find"),
            QStringLiteral("account"),
            QStringLiteral("accounts"),
            QStringLiteral("callback"),
            QStringLiteral("session"),
            QStringLiteral("servicelogin"),
        };
        for (QString const& denied : kDeniedPrefixes) {
            if (seg == denied)
                return true;
            if (seg.startsWith(denied) && seg.size() > denied.size()) {
                QChar const next = seg.at(denied.size());
                if (next == QLatin1Char('-') || next == QLatin1Char('_')
                    || (next.unicode() >= '0' && next.unicode() <= '9')) {
                    return true;
                }
            }
        }
        return false;
    };
    for (QString const& seg : segments) {
        if (isDeniedSegment(seg))
            return {};
    }

    bool const isWrapperHost = host.startsWith(QStringLiteral("l."))
        || host.startsWith(QStringLiteral("lm."))
        || host.startsWith(QStringLiteral("out."))
        || host.startsWith(QStringLiteral("away."))
        || host.startsWith(QStringLiteral("redirect."))
        || host.startsWith(QStringLiteral("redir."))
        || host.contains(QStringLiteral(".safelinks."));

    auto isStrongWrapperSegment = [](QString const& seg) -> bool {
        static QStringList const kWrapperSegments = {
            QStringLiteral("url"),
            QStringLiteral("redirect"),
            QStringLiteral("redir"),
            QStringLiteral("out"),
            QStringLiteral("away"),
            QStringLiteral("exit"),
            QStringLiteral("leave"),
            QStringLiteral("jump"),
            QStringLiteral("bounce"),
            QStringLiteral("deref"),
            QStringLiteral("l.php"),
            QStringLiteral("safelink"),
        };
        if (kWrapperSegments.contains(seg))
            return true;
        return seg.startsWith(QStringLiteral("url-redirect"))
            || seg.startsWith(QStringLiteral("url_redirect"))
            || seg.startsWith(QStringLiteral("link-redirect"))
            || seg.startsWith(QStringLiteral("link_redirect"));
    };
    auto isSingleSegmentWrapper = [](QString const& seg) -> bool {
        return seg == QStringLiteral("l")
            || seg == QStringLiteral("go")
            || seg == QStringLiteral("link");
    };
    bool isWrapperPath = false;
    if (!segments.isEmpty()) {
        isWrapperPath = isStrongWrapperSegment(segments.last())
            || (segments.size() == 1 && isSingleSegmentWrapper(segments.first()));
    }
    if (!isWrapperHost && !isWrapperPath)
        return {};

    // Reuse the shared public-web URL guard so public pages never unwrap into private/local
    // addresses (loopback, RFC1918, link-local, ULA, .local/.internal, single-label names)
    // and no page ever unwraps targets with userinfo (user:pass@).
    QUrl const parsedSource(sourceUrl.trimmed(), QUrl::StrictMode);
    QString const encodedSource = parsedSource.isValid()
        ? parsedSource.toString(QUrl::FullyEncoded)
        : sourceUrl.trimmed();
    QString srcNorm, srcHost, srcMsg;
    bool const sourceIsLocal = (PublicWebUrl::checkPublicWebUrl(encodedSource, srcNorm, srcHost, srcMsg) == PublicWebCheck::NotPublic);

    QUrlQuery const query(url);
    auto const items = query.queryItems(QUrl::FullyEncoded);
    for (auto const& item : items) {
        QString const key = item.first.trimmed().toLower();
        if (key != QStringLiteral("q")
            && key != QStringLiteral("url")
            && key != QStringLiteral("u")
            && key != QStringLiteral("target")
            && key != QStringLiteral("dest")
            && key != QStringLiteral("redirect")) {
            continue;
        }
        QString const decoded = QUrl::fromPercentEncoding(item.second.toUtf8()).trimmed();
        if (decoded.isEmpty())
            continue;
        QString resolvedUrl = decoded;
        QUrl candidate(decoded, QUrl::StrictMode);
        if (!candidate.isValid() || candidate.isRelative()) {
            // Gmail data-saferedirecturl often leaves single-encoded %20 etc. inside q=https://...
            // so percent-decoding produces raw spaces; re-encode cleanly while refusing control chars/backslashes.
            bool unsafeChars = false;
            for (QChar const ch : decoded) {
                ushort const u = ch.unicode();
                if (u <= 0x1F || u == 0x7F || u == '\\') {
                    unsafeChars = true;
                    break;
                }
            }
            if (unsafeChars)
                continue;
            QUrl const tolerant(decoded, QUrl::TolerantMode);
            if (!tolerant.isValid() || tolerant.isRelative())
                continue;
            QString const reencoded = tolerant.toString(QUrl::FullyEncoded);
            candidate = QUrl(reencoded, QUrl::StrictMode);
            if (!candidate.isValid() || candidate.isRelative())
                continue;
            resolvedUrl = reencoded;
        }
        QString const candScheme = candidate.scheme().toLower();
        if (candScheme != QStringLiteral("http") && candScheme != QStringLiteral("https"))
            continue;
        if (!candidate.userInfo().isEmpty())
            continue;
        if (registrableDomainForUrl(resolvedUrl).isEmpty())
            continue;

        QString const encodedCandidate = candidate.toString(QUrl::FullyEncoded);
        QString candNorm, candHost, candMsg;
        PublicWebCheck const candCheck = PublicWebUrl::checkPublicWebUrl(encodedCandidate, candNorm, candHost, candMsg);
        if (candCheck == PublicWebCheck::InvalidUrl)
            continue;
        if (candCheck == PublicWebCheck::NotPublic && !sourceIsLocal)
            continue;

        if (isCrossSiteWebNavigation(sourceUrl, resolvedUrl))
            return resolvedUrl;
    }
    return {};
}

QString RavelConfig::normalizeAutomationDomain(QString const& raw) const
{
    bool ok = false;
    QString const normalized = extractAutomationDomainFromUserInput(raw, &ok);
    return ok ? normalized : QString();
}

QString RavelConfig::normalizePrivacySite(QString const& raw) const
{
    bool ok = false;
    QString const normalized = extractPrivacySiteFromUserInput(raw, &ok);
    return ok ? normalized : QString();
}

QString RavelConfig::privacySiteHostForUrl(QString const& urlStr) const
{
    return siteHostForPrivacyUrl(urlStr);
}

bool RavelConfig::hostMatchesAutomationPattern(QString const& host, QString const& rawPattern)
{
    QString cleanHost = host.trimmed().toLower();
    while (cleanHost.endsWith(QLatin1Char('.')))
        cleanHost.chop(1);
    if (cleanHost.isEmpty())
        return false;

    bool ok = false;
    QString const cleanPattern = normalizeAutomationDomainPattern(rawPattern, &ok);
    if (!ok || cleanPattern.isEmpty())
        return false;

    if (cleanPattern == QStringLiteral("localhost") || cleanPattern == QStringLiteral("127.0.0.1"))
        return cleanHost == cleanPattern;

    return cleanHost == cleanPattern || cleanHost.endsWith(QLatin1Char('.') + cleanPattern);
}

}
