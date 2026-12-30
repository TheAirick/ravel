#pragma once

#include <QFile>
#include <QString>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>

#include "SettingsRoutes.h"

namespace Ravel {

// Strip WHATWG URL ASCII tab / LF / CR before scheme or authority parsing so
// obfuscated inputs like `a\tbout:settings` or `ht\ttps://evil.com\@bank.com/`
// are interpreted identically to Ladybird's URL::Parser.
inline QString strip_ascii_tab_or_newline(QString const& raw)
{
    QString out;
    out.reserve(raw.size());
    for (QChar const ch : raw) {
        if (ch != QLatin1Char('\t') && ch != QLatin1Char('\r') && ch != QLatin1Char('\n'))
            out.append(ch);
    }
    return out;
}

// Strip C0/DEL/C1 control characters, Unicode BiDi overrides/isolates/marks (including
// U+061C ALM), and line/paragraph separators from URL display components (host, path,
// local filename) so `%E2%80%AE` or raw controls cannot spoof adjacent UI text (L4-111).
inline QString strip_url_display_controls(QString const& raw)
{
    QString out;
    out.reserve(raw.size());
    for (QChar const ch : raw) {
        ushort const u = ch.unicode();
        if (u < 0x20 || (u >= 0x7F && u <= 0x9F))
            continue;
        if ((u >= 0x202A && u <= 0x202E)
            || (u >= 0x2066 && u <= 0x2069)
            || u == 0x200E || u == 0x200F || u == 0x061C
            || u == 0x2028 || u == 0x2029) {
            continue;
        }
        out.append(ch);
    }
    return out;
}

inline QString clean_hover_url(QString const& raw)
{
    if (raw.size() > 8192)
        return {};
    QUrl const parsed(strip_url_display_controls(raw));
    return strip_url_display_controls(parsed.toString(QUrl::RemoveUserInfo | QUrl::FullyEncoded));
}

inline QString internal_page_for_url(QString const& url)
{
    QString const trimmed = strip_ascii_tab_or_newline(url.trimmed()).trimmed();
    if (trimmed.isEmpty())
        return {};

    qsizetype const hashIdx = trimmed.indexOf(QLatin1Char('#'));
    QString base = (hashIdx >= 0 ? trimmed.left(hashIdx) : trimmed).trimmed().toLower();
    while (base.endsWith(QLatin1Char('/')))
        base.chop(1);

    // Reject any userinfo ('@') in internal URLs as defense-in-depth against spoofing.
    if (base.contains(QLatin1Char('@')))
        return {};

    // Explicit allow-list of built-in internal Ravel pages. RAV-51: Settings also takes a
    // `/<page>[/<sub-page>]` path; unknown paths are normalized to General by SettingsRoutes.h.
    for (QLatin1StringView const prefix : {
             QLatin1StringView("ravel://settings"),
             QLatin1StringView("about:settings"),
             QLatin1StringView("about:preferences"),
             QLatin1StringView("chrome://settings") }) {
        if (base == prefix)
            return QStringLiteral("settings");
        if (base.startsWith(prefix) && base.size() > prefix.size() && base.at(prefix.size()) == QLatin1Char('/')
            && !base.contains(QLatin1Char('?')) && !base.contains(QLatin1Char('\\'))) {
            return QStringLiteral("settings");
        }
    }
    return {};
}

// RAV-98 (S3) + FIX-04 (DIFF-02 / L4-02 / PREFIX-04): Strict allowlist for top-level
// about: and internal resource: URLs loaded in a web view.
// Strips WHATWG ASCII tab/CR/LF BEFORE inspecting the scheme so `a\tbout:settings` and
// `res\tource://ladybird/` can never bypass the gate. Only about:blank, about:srcdoc, and
// about:certificate (when the view actually has a live certificate warning) are allowed.
// Every other about: host and every resource: URL is blocked unconditionally.
inline bool is_blocked_about_webui_url(QString const& rawUrl, bool hasCertificateWarning = false)
{
    QString const cleaned = strip_ascii_tab_or_newline(rawUrl.trimmed()).trimmed();
    if (cleaned.startsWith(QStringLiteral("resource:"), Qt::CaseInsensitive))
        return true;
    if (!cleaned.startsWith(QStringLiteral("about:"), Qt::CaseInsensitive))
        return false;

    QString rawPath = cleaned.mid(6);
    qsizetype end = rawPath.size();
    for (char sep : { '?', '#' }) {
        qsizetype const idx = rawPath.indexOf(QLatin1Char(sep));
        if (idx >= 0 && idx < end)
            end = idx;
    }
    rawPath = rawPath.left(end);

    QString const normalizedRaw = rawPath.trimmed().toLower();
    if (normalizedRaw == QStringLiteral("blank") || normalizedRaw == QStringLiteral("srcdoc"))
        return false;
    if (normalizedRaw == QStringLiteral("certificate"))
        return !hasCertificateWarning;
    return true;
}

// UI-03: Returns true when a web page (non-file origin) attempts a page-initiated
// navigation to a local `file:` URL, internal `ravel:` URL, `resource:` URL, or
// disallowed `about:` WebUI URL. Trusted user-typed address-bar navigations to
// `file://` and `ravel://settings` do not go through this page-initiated gate.
inline bool is_blocked_page_initiated_url(QString const& targetUrl, QString const& sourceUrl = QString())
{
    if (is_blocked_about_webui_url(targetUrl, /*hasCertificateWarning=*/false))
        return true;
    QString const cleaned = strip_ascii_tab_or_newline(targetUrl.trimmed()).trimmed();
    if (cleaned.startsWith(QStringLiteral("ravel:"), Qt::CaseInsensitive))
        return true;
    if (cleaned.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive)) {
        QString const src = strip_ascii_tab_or_newline(sourceUrl.trimmed()).trimmed();
        if (!src.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive))
            return true;
    }
    return false;
}

// WHATWG special-scheme backslash normalization: strips embedded tab/CR/LF first, then
// converts backslashes in the authority/path portion (before '?' or '#') of http/https/
// ws/wss/ftp URLs to '/' so `https://evil.com\@bank.com/` and `ht\ttps://evil.com\@bank.com/`
// match Ladybird's URL::Parser.
inline QString normalize_special_scheme_url(QString const& raw)
{
    QString const trimmed = strip_ascii_tab_or_newline(raw.trimmed()).trimmed();
    qsizetype const colonIdx = trimmed.indexOf(QLatin1Char(':'));
    if (colonIdx <= 0)
        return trimmed;

    QString const scheme = trimmed.left(colonIdx).toLower();
    bool const isSpecial = (scheme == QStringLiteral("http")
        || scheme == QStringLiteral("https")
        || scheme == QStringLiteral("ws")
        || scheme == QStringLiteral("wss")
        || scheme == QStringLiteral("ftp"));
    if (!isSpecial)
        return trimmed;

    qsizetype const afterColon = colonIdx + 1;
    if (afterColon >= trimmed.size())
        return trimmed;
    QChar const firstAfter = trimmed.at(afterColon);
    if (firstAfter != QLatin1Char('/') && firstAfter != QLatin1Char('\\'))
        return trimmed;

    qsizetype endIdx = trimmed.size();
    qsizetype const qIdx = trimmed.indexOf(QLatin1Char('?'), afterColon);
    if (qIdx >= 0 && qIdx < endIdx)
        endIdx = qIdx;
    qsizetype const hIdx = trimmed.indexOf(QLatin1Char('#'), afterColon);
    if (hIdx >= 0 && hIdx < endIdx)
        endIdx = hIdx;

    if (trimmed.indexOf(QLatin1Char('\\'), afterColon) < 0
        || trimmed.indexOf(QLatin1Char('\\'), afterColon) >= endIdx) {
        return trimmed;
    }

    QString normalized = trimmed;
    for (qsizetype i = afterColon; i < endIdx; ++i) {
        if (normalized.at(i) == QLatin1Char('\\'))
            normalized[i] = QLatin1Char('/');
    }
    return normalized;
}

// WHATWG IPv4 number parser (pure QtCore, matching Ladybird URL::Parser) so octal, hex,
// and shorthand IPv4 forms (0177.0.0.1, 0x7f000001, 127.1, 2130706433) canonicalize to
// dotted-quad `a.b.c.d` consistently across DownloadGate, SiteControls, and CredentialMatcher.
inline QString canonicalize_whatwg_ipv4_host(QString const& host)
{
    if (host.isEmpty() || host.contains(QLatin1Char(':')))
        return host;
    QStringList parts = host.split(QLatin1Char('.'));
    if (!parts.isEmpty() && parts.last().isEmpty()) {
        if (parts.size() > 1)
            parts.removeLast();
        else
            return host;
    }
    if (parts.isEmpty() || parts.size() > 4)
        return host;

    auto parsePart = [](QString const& part, quint64& out) -> bool {
        if (part.isEmpty())
            return false;
        int base = 10;
        qsizetype start = 0;
        if (part.size() >= 2 && part.at(0) == QLatin1Char('0')
            && (part.at(1) == QLatin1Char('x') || part.at(1) == QLatin1Char('X'))) {
            base = 16;
            start = 2;
        } else if (part.size() >= 2 && part.at(0) == QLatin1Char('0')) {
            base = 8;
            start = 1;
        }
        if (start == part.size()) {
            out = 0;
            return base == 16;
        }
        quint64 val = 0;
        for (qsizetype i = start; i < part.size(); ++i) {
            ushort const u = part.at(i).unicode();
            int digit = -1;
            if (u >= '0' && u <= '9')
                digit = u - '0';
            else if (base == 16 && u >= 'a' && u <= 'f')
                digit = 10 + (u - 'a');
            else if (base == 16 && u >= 'A' && u <= 'F')
                digit = 10 + (u - 'A');
            if (digit < 0 || digit >= base)
                return false;
            if (val > 0xFFFFFFFFULL)
                return false;
            val = val * static_cast<quint64>(base) + static_cast<quint64>(digit);
        }
        out = val;
        return true;
    };

    quint64 nums[4] = {};
    for (qsizetype i = 0; i < parts.size(); ++i) {
        if (!parsePart(parts.at(i), nums[i]))
            return host;
    }
    for (qsizetype i = 0; i + 1 < parts.size(); ++i) {
        if (nums[i] > 255)
            return host;
    }
    quint64 const lastLimit = 1ULL << (8 * (5 - parts.size()));
    if (nums[parts.size() - 1] >= lastLimit)
        return host;

    quint64 ipv4 = nums[parts.size() - 1];
    for (qsizetype i = 0; i + 1 < parts.size(); ++i)
        ipv4 += nums[i] << (8 * (3 - i));

    return QStringLiteral("%1.%2.%3.%4")
        .arg((ipv4 >> 24) & 0xFF)
        .arg((ipv4 >> 16) & 0xFF)
        .arg((ipv4 >> 8) & 0xFF)
        .arg(ipv4 & 0xFF);
}

// Canonical WHATWG origin key (`scheme://ascii-host[:non-default-port]`) for http/https
// URLs (unwrapping `blob:http(s)://...` only when the inner scheme is http or https).
// Preserves scheme, `www.`, IPv6 brackets, and non-default ports; rejects port 0.
inline QString canonical_origin_key(QString const& rawUrl)
{
    QString candidate = strip_ascii_tab_or_newline(rawUrl.trimmed()).trimmed();
    if (candidate.isEmpty())
        return {};
    if (candidate.startsWith(QStringLiteral("blob:"), Qt::CaseInsensitive)) {
        candidate = normalize_special_scheme_url(candidate.mid(5));
        if (!candidate.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive)
            && !candidate.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
            return {};
        }
    }
    QString const normalized = normalize_special_scheme_url(candidate);
    QUrl parsed(normalized, QUrl::StrictMode);
    if (!parsed.isValid())
        parsed = QUrl(normalized, QUrl::TolerantMode);
    if (!parsed.isValid() || parsed.isRelative())
        return {};
    QString const scheme = parsed.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    QString host = strip_url_display_controls(parsed.host(QUrl::EncodeUnicode)).trimmed().toLower();
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    if (host.isEmpty())
        return {};
    host = canonicalize_whatwg_ipv4_host(host);
    int const port = parsed.port(-1);
    if (port != -1 && (port < 1 || port > 65535))
        return {};
    bool const isDefaultPort = (port == -1)
        || (scheme == QStringLiteral("http") && port == 80)
        || (scheme == QStringLiteral("https") && port == 443);
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        host = QLatin1Char('[') + host + QLatin1Char(']');
    if (isDefaultPort)
        return scheme + QStringLiteral("://") + host;
    return scheme + QStringLiteral("://") + host + QLatin1Char(':') + QString::number(port);
}

inline QString display_host_for_url(QString const& rawUrl)
{
    QString const trimmed = strip_ascii_tab_or_newline(rawUrl.trimmed()).trimmed();
    if (trimmed.isEmpty() || trimmed.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) == 0)
        return {};
    if (internal_page_for_url(trimmed) == QStringLiteral("settings"))
        return QStringLiteral("Settings");
    // Unknown ravel://, resource://, or about: URLs (or ones containing userinfo) must NEVER
    // expose an attacker-controlled authority as a trusted bold hostname.
    if (trimmed.startsWith(QStringLiteral("ravel://"), Qt::CaseInsensitive))
        return QStringLiteral("ravel://");
    if (trimmed.startsWith(QStringLiteral("about:"), Qt::CaseInsensitive))
        return QStringLiteral("about:");
    if (trimmed.startsWith(QStringLiteral("resource:"), Qt::CaseInsensitive))
        return QStringLiteral("resource://");
    if (trimmed.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive))
        return QStringLiteral("data");
    if (trimmed.startsWith(QStringLiteral("blob:"), Qt::CaseInsensitive)) {
        QString const innerNorm = normalize_special_scheme_url(trimmed.mid(5));
        QUrl const inner(innerNorm, QUrl::StrictMode);
        QString const innerScheme = inner.scheme().toLower();
        if (inner.isValid() && !inner.isRelative()
            && (innerScheme == QStringLiteral("http") || innerScheme == QStringLiteral("https"))) {
            QString innerHost = strip_url_display_controls(inner.host(QUrl::EncodeUnicode));
            if (innerHost.startsWith(QStringLiteral("www."), Qt::CaseInsensitive) && innerHost.size() > 4)
                innerHost = innerHost.mid(4);
            if (!innerHost.isEmpty())
                return QStringLiteral("blob:") + innerHost;
        }
        return QStringLiteral("blob");
    }

    QString const normalized = normalize_special_scheme_url(trimmed);
    QUrl const parsed = QUrl::fromUserInput(normalized);
    if (parsed.isLocalFile() || trimmed.startsWith(QStringLiteral("file://"), Qt::CaseInsensitive)) {
        QString const fname = strip_url_display_controls(parsed.fileName());
        return fname.isEmpty() ? QStringLiteral("file") : fname;
    }

    // Use QUrl::EncodeUnicode (ASCII ACE / punycode) so IDN homographs like xn--80ak6aa92e.com
    // can never masquerade as ASCII brand domains in the URL pill.
    QString host = strip_url_display_controls(parsed.host(QUrl::EncodeUnicode));
    if (!host.isEmpty()) {
        if (host.startsWith(QStringLiteral("www."), Qt::CaseInsensitive) && host.size() > 4)
            host = host.mid(4);
        return host;
    }

    return strip_url_display_controls(trimmed);
}

// RAV-40 §2.2 + FIX-04 (L4-03 / L4-81 / L4-111): Two-tone URL pill display parts.
// Returns { host, path, kind, secure, showMore }
// kind: "web" | "insecure" | "file" | "internal" | "data" | "blob" | "unknown" | "blank"
// `secure` is true ONLY when the URL itself uses the https:// web scheme; blank and internal
// pages have their own separate presentation and never claim transport security.
// Live UI security badges MUST combine this with verified activeWebView.connectionSecure (UI-06).
inline QVariantMap url_display_parts(QString const& rawUrl)
{
    QVariantMap out;
    QString const trimmed = strip_ascii_tab_or_newline(rawUrl.trimmed()).trimmed();

    if (trimmed.isEmpty() || trimmed.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) == 0) {
        out.insert(QStringLiteral("host"), QString());
        out.insert(QStringLiteral("path"), QString());
        out.insert(QStringLiteral("kind"), QStringLiteral("blank"));
        out.insert(QStringLiteral("secure"), false);
        out.insert(QStringLiteral("showMore"), false);
        return out;
    }

    if (!internal_page_for_url(trimmed).isEmpty()) {
        QString const host = display_host_for_url(trimmed);
        out.insert(QStringLiteral("host"), host);
        // RAV-51: the pill reads "Settings / Appearance", never the raw URL.
        SettingsRoute const route = parse_settings_route(trimmed);
        QString const pageTitle = settings_page_title(route.page);
        out.insert(QStringLiteral("path"), pageTitle.isEmpty() ? QString() : (QStringLiteral(" / ") + pageTitle));
        out.insert(QStringLiteral("kind"), QStringLiteral("internal"));
        out.insert(QStringLiteral("secure"), false);
        out.insert(QStringLiteral("showMore"), !host.isEmpty());
        return out;
    }

    // Unknown ravel://, resource://, or about: URLs (including spoof attempts like
    // ravel://bank.com or ravel://settings@evil.com) are never granted the internal
    // "Ravel Page" badge, bold host, or Secure status.
    if (trimmed.startsWith(QStringLiteral("ravel://"), Qt::CaseInsensitive)
        || trimmed.startsWith(QStringLiteral("about:"), Qt::CaseInsensitive)
        || trimmed.startsWith(QStringLiteral("resource:"), Qt::CaseInsensitive)) {
        QString unknownHost = QStringLiteral("about:");
        if (trimmed.startsWith(QStringLiteral("ravel://"), Qt::CaseInsensitive))
            unknownHost = QStringLiteral("ravel://");
        else if (trimmed.startsWith(QStringLiteral("resource:"), Qt::CaseInsensitive))
            unknownHost = QStringLiteral("resource://");
        out.insert(QStringLiteral("host"), unknownHost);
        out.insert(QStringLiteral("path"), QString());
        out.insert(QStringLiteral("kind"), QStringLiteral("unknown"));
        out.insert(QStringLiteral("secure"), false);
        out.insert(QStringLiteral("showMore"), false);
        return out;
    }

    if (trimmed.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive)) {
        out.insert(QStringLiteral("host"), QStringLiteral("data"));
        out.insert(QStringLiteral("path"), QString());
        out.insert(QStringLiteral("kind"), QStringLiteral("data"));
        out.insert(QStringLiteral("secure"), false);
        out.insert(QStringLiteral("showMore"), true);
        return out;
    }

    if (trimmed.startsWith(QStringLiteral("blob:"), Qt::CaseInsensitive)) {
        QString const host = display_host_for_url(trimmed);
        out.insert(QStringLiteral("host"), host);
        out.insert(QStringLiteral("path"), QString());
        out.insert(QStringLiteral("kind"), QStringLiteral("blob"));
        out.insert(QStringLiteral("secure"), false);
        out.insert(QStringLiteral("showMore"), !host.isEmpty());
        return out;
    }

    QString const normalized = normalize_special_scheme_url(trimmed);
    QUrl const parsed = QUrl::fromUserInput(normalized);
    if (parsed.isLocalFile() || trimmed.startsWith(QStringLiteral("file://"), Qt::CaseInsensitive)) {
        QString const host = display_host_for_url(trimmed);
        out.insert(QStringLiteral("host"), host);
        out.insert(QStringLiteral("path"), QString());
        out.insert(QStringLiteral("kind"), QStringLiteral("file"));
        out.insert(QStringLiteral("secure"), false);
        out.insert(QStringLiteral("showMore"), !host.isEmpty());
        return out;
    }

    QString const host = display_host_for_url(trimmed);
    QString path = strip_url_display_controls(parsed.path(QUrl::PrettyDecoded));
    if (path == QStringLiteral("/")) {
        path.clear();
    } else if (path.size() > 1 && path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }

    QString const scheme = parsed.scheme().toLower();
    bool const isHttps = (scheme == QStringLiteral("https") && !host.isEmpty());
    bool const isHttp = (scheme == QStringLiteral("http") && !host.isEmpty());

    QString kind;
    if (host.isEmpty())
        kind = QStringLiteral("blank");
    else if (isHttps)
        kind = QStringLiteral("web");
    else if (isHttp)
        kind = QStringLiteral("insecure");
    else
        kind = QStringLiteral("unknown");

    out.insert(QStringLiteral("host"), host);
    out.insert(QStringLiteral("path"), (isHttps || isHttp) ? path : QString());
    out.insert(QStringLiteral("kind"), kind);
    out.insert(QStringLiteral("secure"), isHttps);
    out.insert(QStringLiteral("showMore"), isHttps || isHttp);
    return out;
}

// Single-source-of-truth download filename sanitizer (L4-06 / L4-80) shared by
// DownloadsManager and DownloadGuard without cross-target link coupling.
// Strips control/format/BiDi/line-separator chars, path separators, embedded '..',
// and loops leading/trailing dot + Unicode whitespace stripping to a fixed point,
// then caps UTF-8 byte length safely inside Linux NAME_MAX.
inline QString sanitize_download_filename(QString const& rawName, qsizetype maxUtf8Bytes = 235)
{
    auto isDangerousChar = [](QChar ch) -> bool {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f)
            return true;
        auto const cat = ch.category();
        if (cat == QChar::Other_Control || cat == QChar::Other_Format)
            return true;
        return (u >= 0x202A && u <= 0x202E)
            || (u >= 0x2066 && u <= 0x2069)
            || u == 0x200E || u == 0x200F || u == 0x061C
            || u == 0x2028 || u == 0x2029;
    };

    auto truncateUtf8 = [](QString const& text, qsizetype limit) -> QString {
        if (limit <= 0)
            return {};
        if (QFile::encodeName(text).size() <= limit)
            return text;
        QString out;
        out.reserve(text.size());
        qsizetype usedBytes = 0;
        for (qsizetype i = 0; i < text.size();) {
            qsizetype step = 1;
            if (text.at(i).isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate())
                step = 2;
            QString const chunk = text.mid(i, step);
            qsizetype const chunkBytes = QFile::encodeName(chunk).size();
            if (usedBytes + chunkBytes > limit)
                break;
            out.append(chunk);
            usedBytes += chunkBytes;
            i += step;
        }
        return out;
    };

    QString stripped;
    stripped.reserve(rawName.size());
    for (QChar const ch : rawName) {
        if (!isDangerousChar(ch))
            stripped.append(ch);
    }

    qsizetype const lastSlash = std::max(stripped.lastIndexOf(QLatin1Char('/')), stripped.lastIndexOf(QLatin1Char('\\')));
    QString base = (lastSlash >= 0) ? stripped.mid(lastSlash + 1) : stripped;

    auto normalizeEdgeDotsAndSpaces = [](QString& name) {
        QString prev;
        do {
            prev = name;
            name = name.trimmed();
            while (name.startsWith(QLatin1Char('.')))
                name.remove(0, 1);
            while (name.endsWith(QLatin1Char('.')))
                name.chop(1);
            while (name.contains(QStringLiteral("..")))
                name.replace(QStringLiteral(".."), QStringLiteral("_"));
        } while (name != prev);
    };

    normalizeEdgeDotsAndSpaces(base);
    base.replace(QLatin1Char('/'), QLatin1Char('_'));
    base.replace(QLatin1Char('\\'), QLatin1Char('_'));
    normalizeEdgeDotsAndSpaces(base);

    if (base.isEmpty() || base == QStringLiteral(".") || base == QStringLiteral(".."))
        return QStringLiteral("download");

    if (QFile::encodeName(base).size() > maxUtf8Bytes) {
        qsizetype const dot = base.lastIndexOf(QLatin1Char('.'));
        if (dot > 0) {
            QString const ext = base.mid(dot);
            qsizetype const extBytes = QFile::encodeName(ext).size();
            if (extBytes > 1 && extBytes <= 32 && extBytes < maxUtf8Bytes) {
                QString stem = truncateUtf8(base.left(dot), maxUtf8Bytes - extBytes).trimmed();
                while (stem.endsWith(QLatin1Char('.')))
                    stem.chop(1);
                stem = stem.trimmed();
                if (stem.isEmpty())
                    stem = QStringLiteral("download");
                base = stem + ext;
            } else {
                base = truncateUtf8(base, maxUtf8Bytes);
                normalizeEdgeDotsAndSpaces(base);
            }
        } else {
            base = truncateUtf8(base, maxUtf8Bytes);
            normalizeEdgeDotsAndSpaces(base);
        }
    }

    normalizeEdgeDotsAndSpaces(base);
    if (base.isEmpty() || base == QStringLiteral(".") || base == QStringLiteral(".."))
        return QStringLiteral("download");

    return base;
}

}
