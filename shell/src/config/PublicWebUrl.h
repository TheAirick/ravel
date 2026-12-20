#pragma once

#include <optional>

#include <QList>
#include <QString>
#include <QStringList>

namespace Ravel {

// RAV-49: outcome of the public-web URL guard (mirrors `ravel_ipc::public_web`).
enum class PublicWebCheck {
    Ok,
    InvalidUrl,
    NotPublic,
    Unresolvable,
};

// Shared pure-Qt private/local address and public-web URL guard used by both
// AuthReadPolicy (agent public-web allowlist) and RavelConfig (redirect-wrapper unwrapping).
namespace PublicWebUrl {

namespace detail {

inline bool hasAsciiControlOrSpace(QString const& value)
{
    for (QChar const ch : value) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f || ch.isSpace())
            return true;
    }
    return false;
}

inline bool hostIsOrSubdomainOf(QString const& host, QString const& suffix)
{
    return host == suffix || host.endsWith(QLatin1Char('.') + suffix);
}

inline bool hostEndsInNumber(QString const& host)
{
    QString const last = host.section(QLatin1Char('.'), -1);
    if (last.isEmpty())
        return false;
    bool allDigits = true;
    for (QChar const ch : last) {
        if (!ch.isDigit() || ch.unicode() > 0x7f) {
            allDigits = false;
            break;
        }
    }
    if (allDigits)
        return true;
    if (last.startsWith(QStringLiteral("0x"))) {
        for (QChar const ch : last.mid(2)) {
            ushort const u = ch.unicode();
            bool const hex = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f');
            if (!hex)
                return false;
        }
        return true;
    }
    return false;
}

inline std::optional<quint64> parseWhatwgIpv4Number(QString const& part)
{
    if (part.isEmpty())
        return std::nullopt;
    QString digits = part;
    int radix = 10;
    if (part.startsWith(QStringLiteral("0x"))) {
        digits = part.mid(2);
        radix = 16;
    } else if (part.size() > 1 && part.startsWith(QLatin1Char('0'))) {
        digits = part.mid(1);
        radix = 8;
    }
    if (digits.isEmpty())
        return quint64 { 0 };
    if (digits.size() > 32)
        return std::nullopt;
    bool ok = false;
    quint64 const value = digits.toULongLong(&ok, radix);
    if (!ok)
        return std::nullopt;
    return value;
}

// WHATWG "IPv4 parser": 1-4 decimal/octal/hex parts.
inline std::optional<quint32> parseWhatwgIpv4(QString const& host)
{
    QStringList const parts = host.split(QLatin1Char('.'));
    if (parts.isEmpty() || parts.size() > 4)
        return std::nullopt;
    QList<quint64> numbers;
    for (QString const& part : parts) {
        auto n = parseWhatwgIpv4Number(part);
        if (!n.has_value())
            return std::nullopt;
        numbers.append(*n);
    }
    for (qsizetype i = 0; i + 1 < numbers.size(); ++i) {
        if (numbers[i] > 255)
            return std::nullopt;
    }
    quint64 limit = 1;
    for (qsizetype i = 0; i < 5 - numbers.size(); ++i)
        limit *= 256;
    if (numbers.last() >= limit)
        return std::nullopt;
    quint64 value = numbers.last();
    for (qsizetype i = 0; i + 1 < numbers.size(); ++i) {
        quint64 mul = 1;
        for (qsizetype k = 0; k < 3 - i; ++k)
            mul *= 256;
        value += numbers[i] * mul;
    }
    if (value > 0xffffffffULL)
        return std::nullopt;
    return static_cast<quint32>(value);
}

inline QString ipv4ToString(quint32 a)
{
    return QStringLiteral("%1.%2.%3.%4").arg((a >> 24) & 0xff).arg((a >> 16) & 0xff).arg((a >> 8) & 0xff).arg(a & 0xff);
}

} // namespace detail

inline QString ipv4ToString(quint32 a)
{
    return QStringLiteral("%1.%2.%3.%4").arg((a >> 24) & 0xff).arg((a >> 16) & 0xff).arg((a >> 8) & 0xff).arg(a & 0xff);
}

inline bool isPublicIpv4(quint32 a)
{
    quint8 const o0 = (a >> 24) & 0xff;
    quint8 const o1 = (a >> 16) & 0xff;
    quint8 const o2 = (a >> 8) & 0xff;
    return !(o0 == 0
        || o0 == 10
        || (o0 == 100 && (o1 & 0xc0) == 64)
        || o0 == 127
        || (o0 == 169 && o1 == 254)
        || (o0 == 172 && (o1 & 0xf0) == 16)
        || (o0 == 192 && o1 == 0 && o2 == 0)
        || (o0 == 192 && o1 == 0 && o2 == 2)
        || (o0 == 192 && o1 == 88 && o2 == 99)
        || (o0 == 192 && o1 == 168)
        || (o0 == 198 && (o1 & 0xfe) == 18)
        || (o0 == 198 && o1 == 51 && o2 == 100)
        || (o0 == 203 && o1 == 0 && o2 == 113)
        || o0 >= 224);
}

inline bool isPublicIpv6(quint8 const (&b)[16])
{
    auto seg = [&](int i) -> quint16 { return static_cast<quint16>((b[2 * i] << 8) | b[2 * i + 1]); };
    auto embedded_v4 = [&]() -> quint32 {
        return (quint32(b[12]) << 24) | (quint32(b[13]) << 16) | (quint32(b[14]) << 8) | quint32(b[15]);
    };
    // ::ffff:a.b.c.d (IPv4-mapped)
    if (seg(0) == 0 && seg(1) == 0 && seg(2) == 0 && seg(3) == 0 && seg(4) == 0 && seg(5) == 0xffff)
        return isPublicIpv4(embedded_v4());
    // ::/96 (unspecified, loopback, IPv4-compatible)
    if (seg(0) == 0 && seg(1) == 0 && seg(2) == 0 && seg(3) == 0 && seg(4) == 0 && seg(5) == 0)
        return false;
    // 64:ff9b::/96 NAT64
    if (seg(0) == 0x64 && seg(1) == 0xff9b && seg(2) == 0 && seg(3) == 0 && seg(4) == 0 && seg(5) == 0)
        return isPublicIpv4(embedded_v4());
    quint16 const s0 = seg(0);
    return !((s0 & 0xfe00) == 0xfc00
        || (s0 & 0xffc0) == 0xfe80
        || (s0 & 0xffc0) == 0xfec0
        || (s0 & 0xff00) == 0xff00
        || (s0 == 0x2001 && seg(1) == 0x0db8)
        || (s0 == 0x2001 && seg(1) < 0x0200) // 2001::/23 IETF special-purpose, incl. Teredo 2001::/32
        || (s0 == 0x0100 && seg(1) == 0 && seg(2) == 0 && seg(3) == 0)
        || s0 == 0x2002);
}

inline PublicWebCheck checkPublicWebUrl(QString const& rawUrl, QString& outNormalizedUrl, QString& outHost, QString& outMessage)
{
    outNormalizedUrl.clear();
    outHost.clear();
    outMessage.clear();

    auto invalid = [&](QString const& msg) {
        outMessage = msg;
        return PublicWebCheck::InvalidUrl;
    };
    auto notPublic = [&](QString const& msg) {
        outMessage = msg;
        return PublicWebCheck::NotPublic;
    };

    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return invalid(QStringLiteral("URL must not be empty"));
    if (detail::hasAsciiControlOrSpace(trimmed))
        return invalid(QStringLiteral("URL must not contain control characters or whitespace"));
    if (trimmed.contains(QLatin1Char('\\')))
        return invalid(QStringLiteral("URL must not contain backslashes"));

    QString const lower = trimmed.toLower();
    qsizetype schemeLen = 0;
    if (lower.startsWith(QStringLiteral("https://")))
        schemeLen = 8;
    else if (lower.startsWith(QStringLiteral("http://")))
        schemeLen = 7;
    else
        return invalid(QStringLiteral("public web access only opens http:// and https:// URLs (file:, ravel: and other schemes are blocked)"));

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
    if (authority.isEmpty())
        return invalid(QStringLiteral("URL is missing a host"));
    if (authority.contains(QLatin1Char('@')))
        return invalid(QStringLiteral("URL must not contain a username or password"));
    if (authority.startsWith(QLatin1Char('[')))
        return notPublic(QStringLiteral("IPv6 address literals are not allowed for public web access; use a hostname"));

    QString hostRaw = authority;
    qsizetype const colon = authority.indexOf(QLatin1Char(':'));
    if (colon >= 0) {
        hostRaw = authority.left(colon);
        QString const port = authority.mid(colon + 1);
        bool portOk = false;
        uint const portNum = port.toUInt(&portOk, 10);
        if (port.isEmpty() || port.size() > 5 || !portOk || portNum == 0 || portNum > 65535)
            return invalid(QStringLiteral("URL has an invalid port"));
        for (QChar const ch : port) {
            if (ch.unicode() < '0' || ch.unicode() > '9')
                return invalid(QStringLiteral("URL has an invalid port"));
        }
    }

    QString host = hostRaw.toLower();
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    if (host.isEmpty() || host.startsWith(QLatin1Char('.')) || host.contains(QStringLiteral("..")))
        return invalid(QStringLiteral("URL has an invalid host"));
    for (QChar const ch : host) {
        ushort const u = ch.unicode();
        bool const valid = (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-' || u == '.';
        if (!valid)
            return invalid(QStringLiteral("URL has an invalid host (use plain ASCII / punycode hostnames)"));
    }

    if (detail::hostEndsInNumber(host)) {
        auto const addr = detail::parseWhatwgIpv4(host);
        if (!addr.has_value())
            return invalid(QStringLiteral("URL host '%1' is not a valid IPv4 address").arg(host));
        if (!isPublicIpv4(*addr))
            return notPublic(QStringLiteral("'%1' is a local, private or reserved address; public web access only reaches public sites").arg(ipv4ToString(*addr)));
        outNormalizedUrl = trimmed;
        outHost = ipv4ToString(*addr);
        return PublicWebCheck::Ok;
    }

    if (!host.contains(QLatin1Char('.')))
        return notPublic(QStringLiteral("'%1' is a single-label (local network) name; public web access only reaches public sites").arg(host));

    static const QStringList kLocalOnlySuffixes = {
        QStringLiteral("localhost"), QStringLiteral("local"), QStringLiteral("localdomain"),
        QStringLiteral("internal"), QStringLiteral("intranet"), QStringLiteral("lan"),
        QStringLiteral("home"), QStringLiteral("home.arpa"), QStringLiteral("corp"),
        QStringLiteral("private"), QStringLiteral("test"), QStringLiteral("invalid"),
        QStringLiteral("onion"), QStringLiteral("arpa"),
    };
    for (QString const& suffix : kLocalOnlySuffixes) {
        if (detail::hostIsOrSubdomainOf(host, suffix))
            return notPublic(QStringLiteral("'%1' is a local-only name (.%2); public web access only reaches public sites").arg(host, suffix));
    }
    for (QString const& label : host.split(QLatin1Char('.'))) {
        if (label.isEmpty() || label.size() > 63 || label.startsWith(QLatin1Char('-')) || label.endsWith(QLatin1Char('-')))
            return invalid(QStringLiteral("URL host '%1' has an invalid label").arg(host));
    }

    outNormalizedUrl = trimmed;
    outHost = host;
    return PublicWebCheck::Ok;
}

} // namespace PublicWebUrl

} // namespace Ravel
