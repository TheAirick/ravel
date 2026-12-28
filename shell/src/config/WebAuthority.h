#pragma once

#include <QString>

namespace Ravel::WebAuthority {

inline qsizetype schemeLength(QString const& url)
{
    QString const lower = url.toLower();
    if (lower.startsWith(QStringLiteral("https://")))
        return 8;
    if (lower.startsWith(QStringLiteral("http://")))
        return 7;
    return 0;
}

// Inspect the raw authority before QUrl can normalize it.
inline QString extract(QString const& url, qsizetype start = 0)
{
    qsizetype end = start;
    for (; end < url.size(); ++end) {
        QChar const c = url.at(end);
        if (c == QLatin1Char('/') || c == QLatin1Char('?') || c == QLatin1Char('#'))
            break;
    }
    return url.mid(start, end - start);
}

inline bool hasOnlyHostChars(QString const& lowerHost)
{
    for (QChar const ch : lowerHost) {
        ushort const u = ch.unicode();
        if (!((u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-' || u == '.'))
            return false;
    }
    return true;
}

// Settings historically use QString's integer syntax. Navigation and
// public web checks additionally require at most five ASCII digits.
inline bool validSettingsPort(QString const& text)
{
    bool ok = false;
    int const port = text.toInt(&ok);
    return ok && port >= 1 && port <= 65535;
}

inline bool validPort(QString const& text)
{
    if (text.isEmpty() || text.size() > 5)
        return false;
    for (QChar const ch : text) {
        if (ch < QLatin1Char('0') || ch > QLatin1Char('9'))
            return false;
    }
    return validSettingsPort(text);
}

enum class SettingsError { None, Authority, Ipv6, Port, Host };

inline SettingsError parseSettingsHost(QString const& authority, QString& host)
{
    if (authority.isEmpty() || authority.contains(QLatin1Char('@')))
        return SettingsError::Authority;
    if (authority.startsWith(QLatin1Char('[')))
        return SettingsError::Ipv6;
    qsizetype const colon = authority.indexOf(QLatin1Char(':'));
    if (colon >= 0 && !validSettingsPort(authority.mid(colon + 1)))
        return SettingsError::Port;
    host = (colon < 0 ? authority : authority.left(colon)).toLower();
    if (host.isEmpty() || host.startsWith(QLatin1Char('.')) || host.endsWith(QLatin1Char('.'))
        || host.contains(QStringLiteral("..")) || !hasOnlyHostChars(host))
        return SettingsError::Host;
    return SettingsError::None;
}

}
