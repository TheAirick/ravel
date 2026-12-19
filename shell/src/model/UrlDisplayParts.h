#pragma once

#include <QString>
#include <QUrl>
#include <QVariantMap>

#include "SettingsRoutes.h"

namespace Ravel {

inline QString internal_page_for_url(QString const& url)
{
    QString const trimmed = url.trimmed();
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

// RAV-98 (S3): Strict allowlist for top-level about: URLs loaded in a web view.
// Only about:blank, about:srcdoc, and about:certificate (when the view actually has
// a live certificate warning) are allowed. Every other about: host — including
// settings, welcome, crashes, extensions, support, about, future WebUI pages, and
// percent-encoded, mixed-case, or path-suffixed variants — is blocked.
inline bool is_blocked_about_webui_url(QString const& rawUrl, bool hasCertificateWarning = false)
{
    QString const trimmed = rawUrl.trimmed();
    if (!trimmed.startsWith(QStringLiteral("about:"), Qt::CaseInsensitive))
        return false;

    QString rawPath = trimmed.mid(6);
    qsizetype end = rawPath.size();
    for (char sep : { '?', '#' }) {
        qsizetype const idx = rawPath.indexOf(QLatin1Char(sep));
        if (idx >= 0 && idx < end)
            end = idx;
    }
    rawPath = rawPath.left(end);

    // Strip WHATWG URL tab/newline characters, then percent-decode and normalize case.
    QString cleaned;
    cleaned.reserve(rawPath.size());
    for (QChar const ch : rawPath) {
        if (ch != QLatin1Char('\t') && ch != QLatin1Char('\r') && ch != QLatin1Char('\n'))
            cleaned.append(ch);
    }
    QString const normalizedRaw = cleaned.trimmed().toLower();
    QString const decoded = QUrl::fromPercentEncoding(normalizedRaw.toUtf8()).trimmed().toLower();
    if ((normalizedRaw == QStringLiteral("blank") && decoded == QStringLiteral("blank"))
        || (normalizedRaw == QStringLiteral("srcdoc") && decoded == QStringLiteral("srcdoc"))) {
        return false;
    }
    if (normalizedRaw == QStringLiteral("certificate") && decoded == QStringLiteral("certificate"))
        return !hasCertificateWarning;
    return true;
}

// WHATWG special-scheme backslash normalization: for http/https/ws/wss/ftp URLs,
// backslashes in the authority/path portion (before '?' or '#') act as '/' separators.
// Normalizing them before QUrl parsing prevents authority confusion like
// `https://evil.com\@bank.com/` from displaying `bank.com` while Ladybird loads `evil.com`.
inline QString normalize_special_scheme_url(QString const& trimmed)
{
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

inline QString display_host_for_url(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty() || trimmed.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) == 0)
        return {};
    if (internal_page_for_url(trimmed) == QStringLiteral("settings"))
        return QStringLiteral("Settings");
    // Unknown ravel:// or about: URLs (or ones containing userinfo) must NEVER expose
    // an attacker-controlled authority as a trusted bold hostname.
    if (trimmed.startsWith(QStringLiteral("ravel://"), Qt::CaseInsensitive))
        return QStringLiteral("ravel://");
    if (trimmed.startsWith(QStringLiteral("about:"), Qt::CaseInsensitive))
        return QStringLiteral("about:");
    if (trimmed.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive))
        return QStringLiteral("data");

    QString const normalized = normalize_special_scheme_url(trimmed);
    QUrl const parsed = QUrl::fromUserInput(normalized);
    // Use QUrl::EncodeUnicode (ASCII ACE / punycode) so IDN homographs like xn--80ak6aa92e.com
    // can never masquerade as ASCII brand domains in the URL pill.
    QString host = parsed.host(QUrl::EncodeUnicode);
    if (!host.isEmpty()) {
        if (host.startsWith(QStringLiteral("www."), Qt::CaseInsensitive) && host.size() > 4)
            host = host.mid(4);
        return host;
    }

    if (parsed.isLocalFile())
        return parsed.fileName().isEmpty() ? QStringLiteral("file") : parsed.fileName();

    return trimmed;
}

// RAV-40 §2.2: Two-tone URL pill display parts.
// Returns { host, path, kind, secure, showMore }
// kind: "web" | "insecure" | "file" | "internal" | "data" | "unknown" | "blank"
inline QVariantMap url_display_parts(QString const& rawUrl)
{
    QVariantMap out;
    QString const trimmed = rawUrl.trimmed();

    if (trimmed.isEmpty() || trimmed.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) == 0) {
        out.insert(QStringLiteral("host"), QString());
        out.insert(QStringLiteral("path"), QString());
        out.insert(QStringLiteral("kind"), QStringLiteral("blank"));
        out.insert(QStringLiteral("secure"), true);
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
        out.insert(QStringLiteral("secure"), true);
        out.insert(QStringLiteral("showMore"), !host.isEmpty());
        return out;
    }

    // Unknown ravel:// or about: URLs (including spoof attempts like ravel://bank.com or
    // ravel://settings@evil.com) are never granted the internal "Ravel Page" badge or bold host.
    if (trimmed.startsWith(QStringLiteral("ravel://"), Qt::CaseInsensitive)
        || trimmed.startsWith(QStringLiteral("about:"), Qt::CaseInsensitive)) {
        out.insert(QStringLiteral("host"),
            trimmed.startsWith(QStringLiteral("ravel://"), Qt::CaseInsensitive)
                ? QStringLiteral("ravel://")
                : QStringLiteral("about:"));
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
        out.insert(QStringLiteral("secure"), true);
        out.insert(QStringLiteral("showMore"), true);
        return out;
    }

    QString const normalized = normalize_special_scheme_url(trimmed);
    QUrl const parsed = QUrl::fromUserInput(normalized);
    if (parsed.isLocalFile() || trimmed.startsWith(QStringLiteral("file://"), Qt::CaseInsensitive)) {
        QString const host = display_host_for_url(trimmed);
        out.insert(QStringLiteral("host"), host);
        out.insert(QStringLiteral("path"), QString());
        out.insert(QStringLiteral("kind"), QStringLiteral("file"));
        out.insert(QStringLiteral("secure"), true);
        out.insert(QStringLiteral("showMore"), !host.isEmpty());
        return out;
    }

    QString const host = display_host_for_url(trimmed);
    QString path = parsed.path(QUrl::PrettyDecoded);
    if (path == QStringLiteral("/")) {
        path.clear();
    } else if (path.size() > 1 && path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }

    QString const scheme = parsed.scheme().toLower();
    bool const insecure = (scheme == QStringLiteral("http"));

    out.insert(QStringLiteral("host"), host);
    out.insert(QStringLiteral("path"), host.isEmpty() ? QString() : path);
    out.insert(QStringLiteral("kind"), host.isEmpty()
            ? QStringLiteral("blank")
            : (insecure ? QStringLiteral("insecure") : QStringLiteral("web")));
    out.insert(QStringLiteral("secure"), !insecure);
    out.insert(QStringLiteral("showMore"), !host.isEmpty());
    return out;
}

}
