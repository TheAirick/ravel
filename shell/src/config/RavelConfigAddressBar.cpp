#include "config/RavelConfig.h"

#include "config/TomlLite.h"
#include "config/WebAuthority.h"
#include "model/UrlDisplayParts.h"

#include <AK/String.h>
#include <AK/StringView.h>
#include <LibURL/Parser.h>
#include <LibURL/PublicSuffixData.h>

#include <QUrl>

#include <algorithm>
#include <arpa/inet.h>
#include <netinet/in.h>

namespace Ravel {

// What typed text means (an address or a search), how addresses are shown, and the search engines.

bool RavelConfig::isValidSearchEngine(QString const& engine)
{
    return engine == QStringLiteral("duckduckgo")
        || engine == QStringLiteral("kagi")
        || engine == QStringLiteral("google")
        || engine == QStringLiteral("brave")
        || engine == QStringLiteral("startpage")
        || engine == QStringLiteral("perplexity")
        || engine == QStringLiteral("custom");
}

bool RavelConfig::isValidSearchCustomUrl(QString const& url, QString* outError)
{
    auto setErr = [&](QString const& msg) {
        if (outError)
            *outError = msg;
        return false;
    };

    QString const trimmed = url.trimmed();
    if (trimmed.isEmpty())
        return setErr(QStringLiteral("Enter a search web address with %s"));

    // FIX-04 (ROUTE-02): Count Unicode scalar values (matching Rust `.chars().count()`)
    // and disallow multi-%s amplification.
    if (trimmed.toStdU32String().size() > 1024)
        return setErr(QStringLiteral("Search web address must be 1024 characters or fewer"));

    if (TomlLite::hasAsciiControlChars(trimmed))
        return setErr(QStringLiteral("Remove spaces or invalid characters"));

    for (QChar const ch : trimmed) {
        if (ch.isSpace())
            return setErr(QStringLiteral("Remove spaces or invalid characters"));
    }

    qsizetype const placeholderCount = trimmed.count(QStringLiteral("%s"));
    if (placeholderCount == 0)
        return setErr(QStringLiteral("Include %s where your search words go"));
    if (placeholderCount > 1)
        return setErr(QStringLiteral("Include %s only once"));

    qsizetype const schemeLen = WebAuthority::schemeLength(trimmed);
    if (!schemeLen)
        return setErr(QStringLiteral("Start with https:// (or http://localhost)"));

    QString const authority = WebAuthority::extract(trimmed, schemeLen);
    QString host;
    auto const error = WebAuthority::parseSettingsHost(authority, host);
    if (error == WebAuthority::SettingsError::Port && authority.count(QLatin1Char(':')) == 1)
        return setErr(QStringLiteral("Enter a valid port number"));
    if (error != WebAuthority::SettingsError::None)
        return setErr(QStringLiteral("Enter a valid website address"));

    if (schemeLen == 7 && host != QStringLiteral("localhost") && host != QStringLiteral("127.0.0.1"))
        return setErr(QStringLiteral("Start with https:// (or http://localhost)"));

    if (outError)
        outError->clear();
    return true;
}

QString RavelConfig::searchEngineDisplayNameFor(QString const& engine)
{
    if (engine == QStringLiteral("kagi"))
        return QStringLiteral("Kagi");
    if (engine == QStringLiteral("google"))
        return QStringLiteral("Google");
    if (engine == QStringLiteral("brave"))
        return QStringLiteral("Brave Search");
    if (engine == QStringLiteral("startpage"))
        return QStringLiteral("Startpage");
    if (engine == QStringLiteral("perplexity"))
        return QStringLiteral("Perplexity");
    if (engine == QStringLiteral("custom"))
        return QStringLiteral("Custom");
    return QStringLiteral("DuckDuckGo");
}

QString RavelConfig::searchTemplateForEngine(QString const& engine, QString const& customUrl)
{
    if (engine == QStringLiteral("kagi"))
        return QStringLiteral("https://kagi.com/search?q=%s");
    if (engine == QStringLiteral("google"))
        return QStringLiteral("https://www.google.com/search?q=%s");
    if (engine == QStringLiteral("brave"))
        return QStringLiteral("https://search.brave.com/search?q=%s");
    if (engine == QStringLiteral("startpage"))
        return QStringLiteral("https://www.startpage.com/sp/search?query=%s");
    if (engine == QStringLiteral("perplexity"))
        return QStringLiteral("https://www.perplexity.ai/search?q=%s");
    if (engine == QStringLiteral("custom")) {
        if (isValidSearchCustomUrl(customUrl))
            return customUrl.trimmed();
    }
    return QStringLiteral("https://duckduckgo.com/?q=%s");
}

namespace {

bool is_ipv4_host(QString const& host)
{
    QStringList const parts = host.split(QLatin1Char('.'));
    if (parts.size() != 4)
        return false;
    for (QString const& part : parts) {
        if (part.isEmpty() || part.size() > 3)
            return false;
        for (QChar const ch : part) {
            if (ch < QLatin1Char('0') || ch > QLatin1Char('9'))
                return false;
        }
        bool ok = false;
        int const octet = part.toInt(&ok);
        if (!ok || octet < 0 || octet > 255)
            return false;
    }
    return true;
}

bool is_valid_domain_host(QString const& host)
{
    if (host.isEmpty()
        || host.size() > 253
        || host.startsWith(QLatin1Char('.'))
        || host.endsWith(QLatin1Char('.'))
        || host.contains(QStringLiteral(".."))) {
        return false;
    }
    QStringList const labels = host.split(QLatin1Char('.'));
    if (labels.size() < 2)
        return false;
    for (QString const& label : labels) {
        if (label.isEmpty() || label.size() > 63
            || label.startsWith(QLatin1Char('-'))
            || label.endsWith(QLatin1Char('-'))) {
            return false;
        }
        for (QChar const ch : label) {
            ushort const u = ch.unicode();
            bool const ok = (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-';
            if (!ok)
                return false;
        }
    }
    QString const& tld = labels.last();
    if (tld.startsWith(QStringLiteral("xn--")))
        return tld.size() >= 6;
    if (tld.size() < 2)
        return false;
    for (QChar const ch : tld) {
        ushort const u = ch.unicode();
        if (u < 'a' || u > 'z')
            return false;
    }
    return true;
}

QString format_search_query_url(QString const& query, QString const& searchTemplate)
{
    QString effectiveTemplate = RavelConfig::isValidSearchCustomUrl(searchTemplate)
        ? searchTemplate.trimmed()
        : QStringLiteral("https://duckduckgo.com/?q=%s");
    QString const encoded = QString::fromLatin1(QUrl::toPercentEncoding(query));
    return effectiveTemplate.replace(QStringLiteral("%s"), encoded);
}

bool is_valid_ipv6_host(QString const& ipv6Host)
{
    if (ipv6Host.isEmpty() || !ipv6Host.contains(QLatin1Char(':')))
        return false;
    for (QChar const ch : ipv6Host) {
        ushort const u = ch.unicode();
        bool const ok = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') || u == ':' || u == '.';
        if (!ok)
            return false;
    }
    return true;
}

bool has_c0_or_c1_control(QString const& text)
{
    for (QChar const ch : text) {
        ushort const u = ch.unicode();
        if (u < 0x20 || (u >= 0x7f && u <= 0x9f))
            return true;
    }
    return false;
}

int count_unicode_code_points(QString const& text)
{
    int count = 0;
    for (qsizetype i = 0; i < text.size(); ++i) {
        if (text.at(i).isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate())
            ++i;
        ++count;
    }
    return count;
}

QString take_unicode_code_points(QString const& text, int maxCodePoints)
{
    if (maxCodePoints <= 0 || text.isEmpty())
        return {};
    int count = 0;
    qsizetype endIdx = 0;
    while (endIdx < text.size() && count < maxCodePoints) {
        if (text.at(endIdx).isHighSurrogate() && endIdx + 1 < text.size() && text.at(endIdx + 1).isLowSurrogate())
            endIdx += 2;
        else
            ++endIdx;
        ++count;
    }
    return text.left(endIdx);
}

bool is_common_schemeless_web_tld(QString const& tld)
{
    static QSet<QString> const kCommonWebTlds = {
        QStringLiteral("com"), QStringLiteral("org"), QStringLiteral("net"), QStringLiteral("edu"),
        QStringLiteral("gov"), QStringLiteral("mil"), QStringLiteral("int"), QStringLiteral("info"),
        QStringLiteral("biz"), QStringLiteral("io"), QStringLiteral("dev"), QStringLiteral("app"),
        QStringLiteral("ai"), QStringLiteral("co"), QStringLiteral("me"), QStringLiteral("tv"),
        QStringLiteral("gg"), QStringLiteral("xyz"), QStringLiteral("site"), QStringLiteral("online"),
        QStringLiteral("tech"), QStringLiteral("cloud"), QStringLiteral("page"), QStringLiteral("news"),
        QStringLiteral("blog"), QStringLiteral("shop"), QStringLiteral("store"), QStringLiteral("wiki"),
        QStringLiteral("live"), QStringLiteral("social"), QStringLiteral("fm"), QStringLiteral("ly"),
        QStringLiteral("to"), QStringLiteral("pub"), QStringLiteral("fyi"), QStringLiteral("wtf"),
        QStringLiteral("design"), QStringLiteral("media"), QStringLiteral("studio"), QStringLiteral("world"),
        QStringLiteral("club"), QStringLiteral("space"), QStringLiteral("network"), QStringLiteral("digital"),
        QStringLiteral("software"), QStringLiteral("guide"), QStringLiteral("tools"), QStringLiteral("codes"),
        QStringLiteral("games"),
        QStringLiteral("uk"), QStringLiteral("ca"), QStringLiteral("de"), QStringLiteral("fr"),
        QStringLiteral("jp"), QStringLiteral("au"), QStringLiteral("nz"), QStringLiteral("nl"),
        QStringLiteral("se"), QStringLiteral("no"), QStringLiteral("fi"), QStringLiteral("dk"),
        QStringLiteral("ch"), QStringLiteral("at"), QStringLiteral("be"), QStringLiteral("es"),
        QStringLiteral("it"), QStringLiteral("pt"), QStringLiteral("ie"), QStringLiteral("eu"),
        QStringLiteral("us"), QStringLiteral("mx"), QStringLiteral("kr"), QStringLiteral("sg"),
        QStringLiteral("hk"), QStringLiteral("tw"), QStringLiteral("cz"), QStringLiteral("gr"),
        QStringLiteral("il"), QStringLiteral("za"), QStringLiteral("is"), QStringLiteral("ua"),
        QStringLiteral("ro"), QStringLiteral("hu"), QStringLiteral("sk"), QStringLiteral("si"),
        QStringLiteral("ee"), QStringLiteral("lv"), QStringLiteral("lt"),
    };
    return kCommonWebTlds.contains(tld);
}

bool is_schemeless_web_domain(QString const& host)
{
    if (!is_valid_domain_host(host))
        return false;
    QStringList const labels = host.split(QLatin1Char('.'));
    if (labels.size() >= 3 && labels.first() == QStringLiteral("www"))
        return true;
    return is_common_schemeless_web_tld(labels.last());
}

}

QString RavelConfig::normalizeSearchQuery(QString const& rawText, int maxChars)
{
    if (maxChars <= 0 || rawText.isEmpty())
        return {};

    QString out;
    out.reserve(std::min<qsizetype>(rawText.size(), maxChars));
    int count = 0;
    bool pendingSpace = false;

    for (qsizetype i = 0; i < rawText.size() && count < maxChars; ++i) {
        char32_t cp = rawText.at(i).unicode();
        qsizetype width = 1;
        if (rawText.at(i).isHighSurrogate() && i + 1 < rawText.size() && rawText.at(i + 1).isLowSurrogate()) {
            cp = QChar::surrogateToUcs4(rawText.at(i), rawText.at(i + 1));
            width = 2;
        } else if (rawText.at(i).isSurrogate()) {
            continue;
        }

        if (cp == '\t' || cp == '\n' || cp == '\r' || cp == 0x2028 || cp == 0x2029 || QChar::isSpace(cp)) {
            if (!out.isEmpty())
                pendingSpace = true;
            i += width - 1;
            continue;
        }

        bool const control = cp < 0x20 || (cp >= 0x7f && cp <= 0x9f);
        bool const bidi = (cp >= 0x202a && cp <= 0x202e) || (cp >= 0x2066 && cp <= 0x2069) || cp == 0x200e
            || cp == 0x200f || cp == 0x061c;
        // Preserve ZWJ (U+200D) so multi-code-point emoji sequences remain intact.
        bool const invisible = cp == 0x200b || cp == 0x200c || (cp >= 0x2060 && cp <= 0x2064) || cp == 0xfeff
            || (cp >= 0xe0000 && cp <= 0xe007f) || cp == 0x00ad || (cp >= 0xfff9 && cp <= 0xfffb);
        if (control || bidi || invisible) {
            i += width - 1;
            continue;
        }

        if (pendingSpace) {
            if (count + 1 >= maxChars)
                break;
            out.append(QLatin1Char(' '));
            ++count;
            pendingSpace = false;
        }

        out.append(rawText.mid(i, width));
        ++count;
        i += width - 1;
    }

    return out.trimmed();
}

QString RavelConfig::shortenForLabel(QString const& rawText, int maxChars)
{
    if (maxChars <= 0)
        return {};
    QString const normalized = normalizeSearchQuery(rawText, std::max(maxChars + 16, 64));
    if (normalized.isEmpty())
        return {};
    if (count_unicode_code_points(normalized) <= maxChars)
        return normalized;
    int const limit = std::max(1, maxChars - 1);
    QString prefix = take_unicode_code_points(normalized, limit);
    bool const endsAtWordBoundary = prefix.endsWith(QLatin1Char(' '))
        || (prefix.size() < normalized.size() && normalized.at(prefix.size()) == QLatin1Char(' '));
    if (!endsAtWordBoundary) {
        qsizetype const lastSpace = prefix.lastIndexOf(QLatin1Char(' '));
        if (lastSpace > 0) {
            QString const atSpace = prefix.left(lastSpace);
            if (count_unicode_code_points(atSpace) >= std::max(1, limit / 2))
                prefix = atSpace;
        }
    }
    while (prefix.endsWith(QLatin1Char(' ')))
        prefix.chop(1);
    if (prefix.isEmpty())
        return {};
    prefix.append(QChar(0x2026));
    return prefix;
}

QString RavelConfig::searchUrlForQuery(QString const& rawQuery, QString const& searchTemplate)
{
    QString const clean = normalizeSearchQuery(rawQuery, 2048);
    if (clean.isEmpty())
        return {};
    return format_search_query_url(clean, searchTemplate);
}

QString RavelConfig::searchActionLabelFor(
    QString const& engine,
    QString const& customUrl,
    QString const& rawQuery,
    int maxQueryChars)
{
    QString const snippet = shortenForLabel(rawQuery, maxQueryChars);
    if (snippet.isEmpty())
        return {};
    QString engineLabel;
    QString const normEngine = engine.trimmed().toLower();
    if (normEngine == QStringLiteral("custom")) {
        if (isValidSearchCustomUrl(customUrl)) {
            engineLabel = display_host_for_url(customUrl);
            if (engineLabel.isEmpty())
                engineLabel = QStringLiteral("Search");
        } else {
            engineLabel = QStringLiteral("DuckDuckGo");
        }
    } else {
        engineLabel = searchEngineDisplayNameFor(normEngine);
    }
    return QStringLiteral("Search %1 for \u201C%2\u201D").arg(engineLabel, snippet);
}

QString RavelConfig::extractNavigableWebUrl(QString const& rawText)
{
    QString const trimmed = rawText.trimmed();
    if (trimmed.isEmpty() || has_c0_or_c1_control(trimmed))
        return {};

    for (QChar const ch : trimmed) {
        if (ch.isSpace() || ch.unicode() == 0x2028 || ch.unicode() == 0x2029)
            return {};
    }

    constexpr int kMaxNavigableUrlCodePoints = 2048;
    QString const clean = normalizeSearchQuery(trimmed, kMaxNavigableUrlCodePoints + 1);
    if (clean.isEmpty() || clean.contains(QLatin1Char(' '))
        || count_unicode_code_points(clean) > kMaxNavigableUrlCodePoints) {
        return {};
    }
    auto finalizeUrl = [](QString const& candidate) -> QString {
        return count_unicode_code_points(candidate) <= kMaxNavigableUrlCodePoints ? candidate : QString();
    };

    if (qsizetype const schemeLen = WebAuthority::schemeLength(clean)) {
        auto validAuthority = [](QString const& authority) {
            return !authority.isEmpty() && !authority.contains(QLatin1Char('@')) && !authority.contains(QLatin1Char('\\'));
        };
        if (!validAuthority(WebAuthority::extract(clean, schemeLen)))
            return {};

        QString const normalized = normalize_special_scheme_url(clean);
        qsizetype const schemeEnd = normalized.indexOf(QStringLiteral("://"));
        if (schemeEnd <= 0 || !validAuthority(WebAuthority::extract(normalized, schemeEnd + 3)))
            return {};

        QUrl const parsed(normalized, QUrl::TolerantMode);
        if (!parsed.isValid() || parsed.isRelative() || !parsed.userInfo().isEmpty())
            return {};
        QString const scheme = parsed.scheme().toLower();
        if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
            return {};
        int const port = parsed.port(-1);
        if (port != -1 && (port < 1 || port > 65535))
            return {};
        QString const host = parsed.host(QUrl::EncodeUnicode).toLower();
        if (host.isEmpty())
            return {};
        bool const validHost = (host == QStringLiteral("localhost"))
            || is_ipv4_host(host)
            || is_valid_ipv6_host(host)
            || is_valid_domain_host(host);
        return validHost ? finalizeUrl(normalized) : QString();
    }

    if (clean.contains(QStringLiteral("://")))
        return {};

    QString const authority = WebAuthority::extract(clean);
    if (authority.isEmpty() || authority.contains(QLatin1Char('@')) || authority.contains(QLatin1Char('\\')))
        return {};

    // Bracketed IPv6 host, e.g. `[::1]:8080` or `[::1]/status`
    if (authority.startsWith(QLatin1Char('['))) {
        qsizetype const closeBracket = authority.indexOf(QLatin1Char(']'));
        if (closeBracket > 1) {
            QString const ipv6Host = authority.mid(1, closeBracket - 1).toLower();
            QString const afterBracket = authority.mid(closeBracket + 1);
            bool const validAfter = afterBracket.isEmpty()
                || (afterBracket.startsWith(QLatin1Char(':')) && WebAuthority::validPort(afterBracket.mid(1)));
            if (validAfter && is_valid_ipv6_host(ipv6Host)) {
                bool const isLoopback = (ipv6Host == QStringLiteral("::1")
                    || ipv6Host == QStringLiteral("0:0:0:0:0:0:0:1"));
                return finalizeUrl((isLoopback ? QStringLiteral("http://") : QStringLiteral("https://")) + clean);
            }
        }
        return {};
    }

    qsizetype const colonIdx = authority.indexOf(QLatin1Char(':'));
    QString hostRaw = authority;
    if (colonIdx >= 0) {
        if (authority.indexOf(QLatin1Char(':'), colonIdx + 1) >= 0)
            return {};
        if (!WebAuthority::validPort(authority.mid(colonIdx + 1)))
            return {};
        hostRaw = authority.left(colonIdx);
    }

    QString const host = hostRaw.toLower();
    if (host == QStringLiteral("localhost")) {
        if (colonIdx < 0 && authority.size() >= clean.size())
            return {};
        return finalizeUrl(QStringLiteral("http://") + clean);
    }
    if (is_ipv4_host(host)) {
        bool const isLoopback = (host == QStringLiteral("127.0.0.1"));
        return finalizeUrl((isLoopback ? QStringLiteral("http://") : QStringLiteral("https://")) + clean);
    }
    if (is_schemeless_web_domain(host))
        return finalizeUrl(QStringLiteral("https://") + clean);
    return {};
}

namespace {

// "host:port/path?query" for a label: no scheme, "www.", default port or lone "/".
QString display_address(QUrl const& u, QString host)
{
    if (host.startsWith(QStringLiteral("www."), Qt::CaseInsensitive) && host.size() > 4)
        host = host.mid(4);
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        host = QLatin1Char('[') + host + QLatin1Char(']');

    QString display = host;
    QString const scheme = u.scheme().toLower();
    int const port = u.port(-1);
    bool const isDefaultPort = (port == -1)
        || (scheme == QStringLiteral("http") && port == 80)
        || (scheme == QStringLiteral("https") && port == 443);
    if (!isDefaultPort)
        display += QLatin1Char(':') + QString::number(port);

    QString const path = u.path(QUrl::FullyEncoded);
    if (!path.isEmpty() && path != QStringLiteral("/"))
        display += path;
    if (u.hasQuery())
        display += QLatin1Char('?') + u.query(QUrl::FullyEncoded);
    if (u.hasFragment())
        display += QLatin1Char('#') + u.fragment(QUrl::FullyEncoded);
    return display;
}

}

QString RavelConfig::formatOpenAddressLabel(QString const& rawUrl, int maxChars)
{
    QString const navigable = extractNavigableWebUrl(rawUrl);
    if (navigable.isEmpty())
        return {};
    QUrl const u(navigable, QUrl::TolerantMode);
    if (!u.isValid())
        return {};
    QString const display = display_address(u, u.host(QUrl::EncodeUnicode));

    QString const shortened = shortenForLabel(display, maxChars);
    if (shortened.isEmpty())
        return {};
    return QStringLiteral("Open \u201C%1\u201D").arg(shortened);
}

namespace {

// A full IPv6 address, without brackets.
bool is_full_ipv6(QString const& text)
{
    in6_addr parsed {};
    return text.contains(QLatin1Char(':')) && ::inet_pton(AF_INET6, text.toLatin1().constData(), &parsed) == 1;
}

QString ipv6_scheme(QString const& address)
{
    in6_addr parsed {};
    ::inet_pton(AF_INET6, address.toLatin1().constData(), &parsed);
    return IN6_IS_ADDR_LOOPBACK(&parsed) ? QStringLiteral("http://") : QStringLiteral("https://");
}

// Whether a site name (lower case, plain spelling) ends the way real ones do: in the engine's list of
// public endings, or one kept for private networks and testing.
bool has_real_ending(QString const& host)
{
    static QSet<QString> const kPrivateEndings = {
        QStringLiteral("corp"), QStringLiteral("example"), QStringLiteral("home"), QStringLiteral("internal"),
        QStringLiteral("intranet"), QStringLiteral("lan"), QStringLiteral("local"), QStringLiteral("localdomain"),
        QStringLiteral("localhost"), QStringLiteral("onion"), QStringLiteral("private"), QStringLiteral("test"),
    };
    if (kPrivateEndings.contains(host.section(QLatin1Char('.'), -1)))
        return true;
    QByteArray const utf8 = host.toUtf8();
    return URL::PublicSuffixData::find_matching_public_suffix(
        AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())),
        URL::PublicSuffixData::IncludeStarRule::No)
        .has_value();
}

// The plain (xn--) spelling of a site name in any alphabet, lower case; empty if it can't be one.
QString plain_host(QString const& host)
{
    bool const ascii = std::all_of(host.begin(), host.end(), [](QChar ch) { return ch.unicode() < 0x80; });
    return ascii ? host.toLower() : QString::fromLatin1(QUrl::toAce(host)).toLower();
}

bool is_single_label_lan_host(QString const& host)
{
    if (host.isEmpty() || host.size() > 63 || host.contains(QLatin1Char('.')))
        return false;
    if (host.startsWith(QLatin1Char('-')) || host.endsWith(QLatin1Char('-')))
        return false;
    bool allDigits = true;
    for (QChar const ch : host) {
        ushort const u = ch.unicode();
        bool const ok = (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-';
        if (!ok)
            return false;
        if (u < '0' || u > '9')
            allDigits = false;
    }
    return !allDigits;
}

bool is_executable_data_mime(QString const& lowerDataUrl)
{
    QString const rest = lowerDataUrl.mid(5).trimmed();
    qsizetype const comma = rest.indexOf(QLatin1Char(','));
    QString const meta = (comma >= 0 ? rest.left(comma) : rest).trimmed();
    qsizetype const semi = meta.indexOf(QLatin1Char(';'));
    QString const mime = (semi >= 0 ? meta.left(semi) : meta).trimmed();
    return mime == QStringLiteral("text/html")
        || mime == QStringLiteral("image/svg+xml")
        || mime == QStringLiteral("application/xhtml+xml")
        || mime == QStringLiteral("text/javascript")
        || mime == QStringLiteral("application/javascript")
        || mime == QStringLiteral("text/ecmascript");
}

}

QString RavelConfig::sanitizePastedAddress(QString const& raw)
{
    // FIX-04 (L4-79 / UI-04): Apply the full C0/DEL/C1/BiDi/ALM/Unicode-separator display
    // sanitization policy first, then strip leading javascript:/vbscript: prefixes to fixed
    // point, and block pasted file:// or executable data: URIs. Cap cleanly at 4096 code
    // units without splitting a UTF-16 surrogate pair.
    QString cleaned = strip_url_display_controls(raw);
    if (cleaned.size() > 4096) {
        qsizetype cut = 4096;
        if (cleaned.at(cut - 1).isHighSurrogate())
            --cut;
        cleaned.truncate(cut);
    }
    cleaned = cleaned.trimmed();
    if (cleaned.isEmpty())
        return {};

    for (;;) {
        QString const lower = cleaned.toLower();
        if (lower.startsWith(QStringLiteral("javascript:"))) {
            cleaned = cleaned.mid(11).trimmed();
        } else if (lower.startsWith(QStringLiteral("vbscript:"))) {
            cleaned = cleaned.mid(9).trimmed();
        } else {
            break;
        }
    }

    QString const finalLower = cleaned.toLower();
    if (finalLower.startsWith(QStringLiteral("file://"))
        || finalLower.startsWith(QStringLiteral("file:/"))) {
        return {};
    }
    if (finalLower.startsWith(QStringLiteral("data:")) && is_executable_data_mime(finalLower))
        return {};

    if (cleaned.size() > 4096) {
        qsizetype cut = 4096;
        if (cleaned.at(cut - 1).isHighSurrogate())
            --cut;
        cleaned.truncate(cut);
    }
    return cleaned;
}

QString RavelConfig::stripAddressControlChars(QString const& raw)
{
    return strip_url_display_controls(raw);
}

QVariantMap RavelConfig::classifyTypedInput(QString const& raw)
{
    QVariantMap out;
    TypedText const judged = judgeTypedText(raw);
    switch (judged.kind) {
    case TypedTextKind::Address:
        out.insert(QStringLiteral("kind"), QStringLiteral("address"));
        out.insert(QStringLiteral("url"), judged.url);
        return out;
    case TypedTextKind::Unclear:
        out.insert(QStringLiteral("kind"), QStringLiteral("unclear"));
        out.insert(QStringLiteral("url"), judged.url);
        return out;
    case TypedTextKind::InternalAddress:
        out.insert(QStringLiteral("kind"), QStringLiteral("internal"));
        out.insert(QStringLiteral("url"), judged.url);
        return out;
    case TypedTextKind::Search:
        break;
    }
    if (isSensitiveNonSearchInput(raw)) {
        out.insert(QStringLiteral("kind"), QStringLiteral("blocked"));
        out.insert(QStringLiteral("url"), QString());
        return out;
    }
    out.insert(QStringLiteral("kind"), QStringLiteral("search"));
    out.insert(QStringLiteral("url"), QString());
    return out;
}

bool RavelConfig::isSensitiveNonSearchInput(QString const& raw)
{
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('?')))
        return false;

    // Local filesystem paths must NEVER be leaked to an external search engine (ROUTE-01).
    if (trimmed.startsWith(QLatin1Char('/'))
        || trimmed.startsWith(QLatin1Char('\\'))
        || trimmed == QStringLiteral("~")
        || trimmed.startsWith(QStringLiteral("~/"))
        || trimmed.startsWith(QStringLiteral("./"))
        || trimmed.startsWith(QStringLiteral("../"))) {
        return true;
    }

    QString const lower = trimmed.toLower();
    if (lower.startsWith(QStringLiteral("javascript:")) || lower.startsWith(QStringLiteral("vbscript:")))
        return true;
    // Explicit non-web scheme:// with a non-empty target (e.g. postgres://user:pw@db, ssh://root@host)
    // must never fall back to external search. Bare "https://" with nothing behind it is not sensitive.
    qsizetype const sep = lower.indexOf(QStringLiteral("://"));
    if (sep > 0 && sep + 3 < lower.size()) {
        QString const scheme = lower.left(sep);
        bool validScheme = !scheme.isEmpty() && scheme.at(0).unicode() >= 'a' && scheme.at(0).unicode() <= 'z';
        for (qsizetype i = 1; validScheme && i < scheme.size(); ++i) {
            ushort const u = scheme.at(i).unicode();
            validScheme = (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '+' || u == '-' || u == '.';
        }
        if (validScheme
            && scheme != QStringLiteral("http")
            && scheme != QStringLiteral("https")
            && scheme != QStringLiteral("ravel")
            && scheme != QStringLiteral("file")) {
            return true;
        }
    }

    // Schemeless credential/DSN tokens like `admin:pw@192.168.1.1` (colon before '@' in the
    // authority token, no spaces) must never be sent to an external search engine.
    // Plain email addresses like `someone@example.com` have no ':' before '@' and still search.
    bool hasSpace = false;
    for (QChar const ch : trimmed) {
        if (ch.isSpace()) {
            hasSpace = true;
            break;
        }
    }
    if (!hasSpace) {
        qsizetype siteEnd = trimmed.size();
        for (QChar const ch : { QLatin1Char('/'), QLatin1Char('?'), QLatin1Char('#') }) {
            qsizetype const idx = trimmed.indexOf(ch);
            if (idx >= 0 && idx < siteEnd)
                siteEnd = idx;
        }
        QString const site = trimmed.left(siteEnd);
        qsizetype const atIdx = site.lastIndexOf(QLatin1Char('@'));
        if (atIdx > 0 && atIdx + 1 < site.size()) {
            qsizetype const colonIdx = site.indexOf(QLatin1Char(':'));
            if (colonIdx > 0 && colonIdx < atIdx)
                return true;
        }
    }

    return false;
}

RavelConfig::TypedText RavelConfig::judgeTypedText(QString const& rawInput)
{
    QString const trimmed = rawInput.trimmed();
    // `?query` always searches, even if the query looks like an address.
    if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('?')))
        return {};
    auto address = [](QString const& url) { return TypedText { TypedTextKind::Address, url }; };
    auto internal = [](QString const& url) { return TypedText { TypedTextKind::InternalAddress, url }; };

    // FIX-04 (ROUTE-01): Match explicit file://, file:/, and data: URIs BEFORE the space
    // rejection so space-containing local paths like `file:///home/u/My File.pdf` or
    // `data:text/plain,hello world` never leak to an external search engine.
    QString const lower = trimmed.toLower();
    if (lower.startsWith(QStringLiteral("file://")) || lower.startsWith(QStringLiteral("file:/"))) {
        QString encoded = trimmed;
        if (encoded.contains(QLatin1Char(' ')))
            encoded.replace(QLatin1Char(' '), QStringLiteral("%20"));
        return internal(encoded);
    }
    if (lower.startsWith(QStringLiteral("data:")))
        return internal(trimmed);

    for (QChar const ch : trimmed) {
        if (ch.isSpace())
            return {};
    }

    // Internal Ravel/about pages and written-out web addresses go there unchanged,
    // except about:settings (RAV-98 S3), which always maps to Ravel's own ravel://settings.
    if (lower == QStringLiteral("about:settings")
        || lower.startsWith(QStringLiteral("about:settings/"))
        || lower.startsWith(QStringLiteral("about:settings?"))
        || lower.startsWith(QStringLiteral("about:settings#"))) {
        QString const suffix = trimmed.mid(QStringLiteral("about:settings").size());
        if (suffix.startsWith(QLatin1Char('?')))
            return internal(QStringLiteral("ravel://settings"));
        return internal(QStringLiteral("ravel://settings") + suffix);
    }
    for (QLatin1StringView const web : { QLatin1StringView("https://"), QLatin1StringView("http://") }) {
        if (lower.startsWith(web)) // A scheme with nothing behind it leads nowhere.
            return lower.size() > web.size() ? address(trimmed) : TypedText {};
    }
    if (lower.startsWith(QStringLiteral("ravel://"))
        || lower.startsWith(QStringLiteral("about:"))
        || lower.startsWith(QStringLiteral("chrome://settings"))) {
        return internal(trimmed);
    }

    // Local filesystem paths and non-web scheme:// URIs never resolve as web addresses.
    if (isSensitiveNonSearchInput(trimmed))
        return {};

    // The site part ends at the first '/', '?', or '#'.
    qsizetype siteEnd = trimmed.size();
    for (QChar const sep : { QLatin1Char('/'), QLatin1Char('?'), QLatin1Char('#') }) {
        qsizetype const idx = trimmed.indexOf(sep);
        if (idx >= 0 && idx < siteEnd)
            siteEnd = idx;
    }
    QString const site = trimmed.left(siteEnd);
    if (site.isEmpty() || site.contains(QLatin1Char('@')))
        return {};

    // IPv6, e.g. `[::1]:8080/status`, or on its own without brackets.
    if (site.startsWith(QLatin1Char('['))) {
        qsizetype const close = site.indexOf(QLatin1Char(']'));
        if (close < 0)
            return {};
        QString const ipv6 = site.mid(1, close - 1);
        QString const after = site.mid(close + 1);
        bool const afterOk = after.isEmpty() || (after.startsWith(QLatin1Char(':')) && WebAuthority::validPort(after.mid(1)));
        return afterOk && is_full_ipv6(ipv6) ? address(ipv6_scheme(ipv6) + trimmed) : TypedText {};
    }
    if (site.count(QLatin1Char(':')) > 1) {
        // `a::b` is a valid address too, but far more likely code. Real ones have digits.
        bool const hasDigit = std::any_of(site.begin(), site.end(), [](QChar ch) { return ch.isDigit(); });
        if (!hasDigit || !is_full_ipv6(site))
            return {};
        return address(ipv6_scheme(site) + QLatin1Char('[') + site + QLatin1Char(']') + trimmed.mid(siteEnd));
    }

    QString host = site;
    bool hasPort = false;
    if (qsizetype const colon = site.indexOf(QLatin1Char(':')); colon >= 0) {
        if (!WebAuthority::validPort(site.mid(colon + 1)))
            return {};
        hasPort = true;
        host = site.left(colon);
    }
    host = plain_host(host);
    if (host == QStringLiteral("localhost") || host == QStringLiteral("127.0.0.1"))
        return address(QStringLiteral("http://") + trimmed);
    // FIX-04 (ROUTE-01): Single-label LAN hosts with explicit port or path (e.g. `nas:8080/a`,
    // `router/admin`) route locally over http:// instead of leaking internal hostnames to search.
    if ((hasPort || trimmed.mid(siteEnd).startsWith(QLatin1Char('/'))) && is_single_label_lan_host(host))
        return address(QStringLiteral("http://") + trimmed);
    QString const url = QStringLiteral("https://") + trimmed;
    if (is_ipv4_host(host))
        return address(url);
    if (!is_valid_domain_host(host))
        return {};
    // An unknown ending is an address only with something else that addresses have.
    bool const written = hasPort || trimmed.mid(siteEnd).startsWith(QLatin1Char('/'))
        || (host.startsWith(QStringLiteral("www.")) && host.count(QLatin1Char('.')) > 1);
    return written || has_real_ending(host) ? address(url) : TypedText { TypedTextKind::Unclear, url };
}

namespace {

// Shortens the address of a site and what follows it. The path goes first; a site name that is still too
// long loses its start, so "paypal.com.….evil.com" can't pass for paypal.com.
QString shorten_address(QString site, QString const& rest, int maxChars, QString* shownSite = nullptr)
{
    // Leaves room for the row to be narrower than the label.
    qsizetype const maxSite = site.size() + rest.size() <= maxChars ? maxChars : maxChars * 2 / 3;
    if (site.size() > maxSite) {
        site = site.right(maxSite - 1);
        if (site.front().isLowSurrogate())
            site.remove(0, 1);
        site.prepend(QChar(0x2026));
    }
    if (shownSite)
        *shownSite = site;
    QString out = site + rest;
    if (out.size() > maxChars) {
        out.truncate(maxChars - 1);
        if (out.back().isHighSurrogate())
            out.chop(1);
        out.append(QChar(0x2026));
    }
    return out;
}

struct AddressParts {
    QString plainSite; // as the engine writes it
    QString shownSite; // as it was typed, so a name in another alphabet stays readable
    QString port; // ":8080", unless it is the usual one
    QString rest; // the path, query and fragment
};

// Splits a web address where the engine does. QUrl refuses some names the engine goes to, such as
// "a_b.example.com" (RAV-244).
AddressParts split_address(QString const& url)
{
    AddressParts parts;
    QByteArray const utf8 = url.toUtf8();
    auto text = [](StringView view) {
        return QString::fromUtf8(view.characters_without_null_termination(), static_cast<qsizetype>(view.length()));
    };
    auto const page = URL::Parser::basic_parse(StringView { utf8.constData(), static_cast<size_t>(utf8.size()) });
    if (page.has_value() && !page->host().has_value()) {
        // An email address, a blank page, data: there is no site to name, so all of it is shown (RAV-255).
        parts.rest = url;
        return parts;
    }
    if (page.has_value() && !page->serialized_host().is_empty()) {
        // FIX-04 (L4-85): Keep ASCII ACE punycode (never PrettyDecoded Unicode) so IDN
        // homographs like xn--80ak6aa92e.com never spoof brand names in "Go to ..." rows.
        parts.plainSite = parts.shownSite = text(page->serialized_host());
        if (page->port().has_value())
            parts.port = QLatin1Char(':') + QString::number(*page->port());
        if (QString const path = text(page->serialize_path()); path != QStringLiteral("/"))
            parts.rest = path;
        if (page->query().has_value())
            parts.rest += QLatin1Char('?') + text(*page->query());
        if (page->fragment().has_value())
            parts.rest += QLatin1Char('#') + text(*page->fragment());
        return parts;
    }
    // Not an address for the engine either. Still, only what stands where the site does is shown as one.
    qsizetype const scheme = url.indexOf(QStringLiteral("://"));
    qsizetype const start = scheme < 0 ? 0 : scheme + 3;
    qsizetype end = start;
    while (end < url.size() && !QStringLiteral("/\\?#").contains(url.at(end)))
        ++end;
    QString const site = url.mid(start, end - start);
    parts.plainSite = parts.shownSite = site.mid(site.lastIndexOf(QLatin1Char('@')) + 1);
    parts.rest = url.mid(end);
    return parts;
}

}

QString RavelConfig::goToAddressLabel(QString const& url, int maxChars, QString* plainName, QString* shownSite)
{
    AddressParts const parts = split_address(url);
    auto clean = [](QString const& text) { return normalizeSearchQuery(text, 4096); }; // drops invisible characters
    auto cleanSite = [&](QString const& site) {
        QString const out = clean(site);
        return out.startsWith(QStringLiteral("www."), Qt::CaseInsensitive) && out.size() > 4 ? out.mid(4) : out;
    };
    if (plainName)
        *plainName = parts.shownSite == parts.plainSite ? QString() : shorten_address(cleanSite(parts.plainSite), QString(), maxChars);
    return QStringLiteral("Go to %1").arg(shorten_address(cleanSite(parts.shownSite) + parts.port, clean(parts.rest), maxChars, shownSite));
}

QString RavelConfig::resolveAddressInput(QString const& rawInput, QString const& searchTemplate)
{
    TypedText const typed = judgeTypedText(rawInput);
    if (typed.kind == TypedTextKind::Address || typed.kind == TypedTextKind::InternalAddress)
        return typed.url;
    // FIX-04 (ROUTE-01): Never leak local paths (/..., ~/..., ./...), schemeless credentials
    // (user:pass@host), or non-web scheme:// URIs to an external search engine.
    if (isSensitiveNonSearchInput(rawInput))
        return {};
    QString query = rawInput.trimmed();
    if (query.startsWith(QLatin1Char('?')))
        query = query.mid(1).trimmed();
    // FIX-04 (ROUTE-02): Always normalize/bound search queries through searchUrlForQuery().
    return query.isEmpty() ? QString() : searchUrlForQuery(query, searchTemplate);
}

void RavelConfig::setSearchEngine(QString const& engine)
{
    QString const normalized = engine.trimmed().toLower();
    if (!isValidSearchEngine(normalized))
        return;
    if (m_state.searchEngine == normalized)
        return;
    commitSetting(
        QStringLiteral("search"),
        QStringLiteral("engine"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(normalized)),
        [normalized](ConfigState& s) { s.searchEngine = normalized; });
}

bool RavelConfig::setSearchCustomUrl(QString const& url)
{
    QString const trimmed = url.trimmed();
    if (!trimmed.isEmpty() && !isValidSearchCustomUrl(trimmed))
        return false;
    if (m_state.searchCustomUrl == trimmed)
        return true;
    commitSetting(
        QStringLiteral("search"),
        QStringLiteral("custom_url"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trimmed)),
        [trimmed](ConfigState& s) { s.searchCustomUrl = trimmed; });
    return true;
}

QString RavelConfig::searchEngineDisplayName() const
{
    return searchEngineDisplayNameFor(m_state.searchEngine);
}

QString RavelConfig::searchUrlTemplate() const
{
    return searchTemplateForEngine(m_state.searchEngine, m_state.searchCustomUrl);
}

bool RavelConfig::searchCustomUrlValid() const
{
    return isValidSearchCustomUrl(m_state.searchCustomUrl);
}

QString RavelConfig::searchCustomUrlError() const
{
    QString err;
    isValidSearchCustomUrl(m_state.searchCustomUrl, &err);
    return err;
}

QString RavelConfig::validateSearchCustomUrl(QString const& url) const
{
    QString err;
    isValidSearchCustomUrl(url, &err);
    return err;
}

QVariantList RavelConfig::searchEnginePresets() const
{
    return {
        QVariantMap {
            { QStringLiteral("value"), QStringLiteral("kagi") },
            { QStringLiteral("label"), QStringLiteral("Kagi") },
            { QStringLiteral("template"), QStringLiteral("https://kagi.com/search?q=%s") },
        },
        QVariantMap {
            { QStringLiteral("value"), QStringLiteral("duckduckgo") },
            { QStringLiteral("label"), QStringLiteral("DuckDuckGo") },
            { QStringLiteral("template"), QStringLiteral("https://duckduckgo.com/?q=%s") },
        },
        QVariantMap {
            { QStringLiteral("value"), QStringLiteral("google") },
            { QStringLiteral("label"), QStringLiteral("Google") },
            { QStringLiteral("template"), QStringLiteral("https://www.google.com/search?q=%s") },
        },
        QVariantMap {
            { QStringLiteral("value"), QStringLiteral("brave") },
            { QStringLiteral("label"), QStringLiteral("Brave Search") },
            { QStringLiteral("template"), QStringLiteral("https://search.brave.com/search?q=%s") },
        },
        QVariantMap {
            { QStringLiteral("value"), QStringLiteral("startpage") },
            { QStringLiteral("label"), QStringLiteral("Startpage") },
            { QStringLiteral("template"), QStringLiteral("https://www.startpage.com/sp/search?query=%s") },
        },
        QVariantMap {
            { QStringLiteral("value"), QStringLiteral("perplexity") },
            { QStringLiteral("label"), QStringLiteral("Perplexity") },
            { QStringLiteral("template"), QStringLiteral("https://www.perplexity.ai/search?q=%s") },
        },
        QVariantMap {
            { QStringLiteral("value"), QStringLiteral("custom") },
            { QStringLiteral("label"), QStringLiteral("Custom") },
            { QStringLiteral("template"), QString() },
        },
    };
}

QString RavelConfig::searchUrlForQuery(QString const& rawQuery) const
{
    return searchUrlForQuery(rawQuery, searchUrlTemplate());
}

QString RavelConfig::searchActionLabel(QString const& rawQuery, int maxQueryChars) const
{
    return searchActionLabelFor(m_state.searchEngine, m_state.searchCustomUrl, rawQuery, maxQueryChars);
}

QString RavelConfig::resolveAddressInput(QString const& rawInput) const
{
    return resolveAddressInput(rawInput, searchUrlTemplate());
}

QString RavelConfig::displayHostForUrl(QString const& rawUrl)
{
    return display_host_for_url(rawUrl);
}

QVariantMap RavelConfig::urlDisplayParts(QString const& rawUrl)
{
    return url_display_parts(rawUrl);
}

}
