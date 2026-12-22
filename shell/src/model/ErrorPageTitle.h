#pragma once

#include <QString>
#include <QUrl>

namespace Ravel {

// The title of the engine's own page for a visit that failed ("Can't reach example.com"), as it was saved
// before RAV-239. True only for the engine's exact words followed by the site of `url` itself, so a real page
// that merely starts the same way never matches.
inline bool isErrorPageTitle(QString const& title, QString const& url)
{
    QString const clean = title.trimmed();
    QString site;
    for (QString const& words : { QStringLiteral(u"Can\u2019t reach "), QStringLiteral(u"Can\u2019t connect securely to ") }) {
        if (clean.startsWith(words))
            site = clean.mid(words.size());
    }
    if (site.isEmpty())
        return false;

    QUrl const parsed(url);
    QString host = parsed.host(QUrl::FullyEncoded);
    if (host.isEmpty())
        return site == url;
    if (host.contains(QLatin1Char(':')))
        host = QLatin1Char('[') + host + QLatin1Char(']');
    int const port = parsed.port();
    QString const scheme = parsed.scheme();
    bool const usualPort = port < 0 || (scheme == QLatin1String("https") && port == 443)
        || (scheme == QLatin1String("http") && port == 80);
    if (!usualPort)
        host += QLatin1Char(':') + QString::number(port);
    return site.compare(host, Qt::CaseInsensitive) == 0;
}

}
