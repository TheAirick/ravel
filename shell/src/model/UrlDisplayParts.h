#pragma once

#include <QString>
#include <QUrl>
#include <QVariantMap>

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

    if (base == QStringLiteral("ravel://settings")
        || base == QStringLiteral("about:settings")
        || base == QStringLiteral("about:preferences")
        || base == QStringLiteral("chrome://settings")) {
        return QStringLiteral("settings");
    }
    return {};
}

inline QString display_host_for_url(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty() || trimmed.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) == 0)
        return {};
    if (internal_page_for_url(trimmed) == QStringLiteral("settings"))
        return QStringLiteral("Settings");
    if (trimmed.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive))
        return QStringLiteral("data");

    QUrl const parsed = QUrl::fromUserInput(trimmed);
    QString host = parsed.host();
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
// kind: "web" | "insecure" | "file" | "internal" | "data" | "blank"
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

    if (!internal_page_for_url(trimmed).isEmpty()
        || trimmed.startsWith(QStringLiteral("ravel://"), Qt::CaseInsensitive)
        || trimmed.startsWith(QStringLiteral("about:"), Qt::CaseInsensitive)) {
        QString const host = display_host_for_url(trimmed);
        out.insert(QStringLiteral("host"), host);
        out.insert(QStringLiteral("path"), QString());
        out.insert(QStringLiteral("kind"), QStringLiteral("internal"));
        out.insert(QStringLiteral("secure"), true);
        out.insert(QStringLiteral("showMore"), !host.isEmpty());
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

    QUrl const parsed = QUrl::fromUserInput(trimmed);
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
