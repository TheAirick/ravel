#pragma once

// RAV-51 §3.3: Settings deep links.
//
//   ravel://settings[/<page>[/<sub-page>]][#<setting>]
//
// Pure, Qt-Core-only helpers so the URL tests can exercise them without the shell.
// The page list is the single C++ source of truth for which Settings pages exist.
// To add a page (for example RAV-48's Performance engine or Rules), add its slug to
// settings_page_slugs() and its title to settings_page_title(), then add the matching
// entry to the rail table in SettingsPage.qml (see docs/design/rav-51-settings.md §11).

#include <QChar>
#include <QString>
#include <QStringList>

namespace Ravel {

struct SettingsRoute {
    QString page;   // always one of settings_page_slugs()
    QString sub;    // "" or one of settings_sub_page_slugs(page)
    QString anchor; // "" or [a-z0-9-]{1,48}
};

inline QStringList const& settings_page_slugs()
{
    static QStringList const slugs {
        QStringLiteral("general"),
        QStringLiteral("appearance"),
        QStringLiteral("tabs"),
        QStringLiteral("performance"),
        QStringLiteral("passwords"),
        QStringLiteral("privacy"),
        QStringLiteral("boosts"),
        QStringLiteral("media"),
        QStringLiteral("fallback"),
        QStringLiteral("shortcuts"),
        QStringLiteral("automation"),
        QStringLiteral("rules"),
        QStringLiteral("about"),
    };
    return slugs;
}

inline QStringList settings_sub_page_slugs(QString const& page)
{
    if (page == QStringLiteral("general"))
        return { QStringLiteral("import") };
    if (page == QStringLiteral("about"))
        return { QStringLiteral("licenses") };
    return {};
}

inline QString settings_page_title(QString const& page, QString const& sub = QString())
{
    if (page == QStringLiteral("general") && sub == QStringLiteral("import"))
        return QStringLiteral("Import");
    if (page == QStringLiteral("about") && sub == QStringLiteral("licenses"))
        return QStringLiteral("Open-source licenses");
    if (page == QStringLiteral("general"))
        return QStringLiteral("General");
    if (page == QStringLiteral("appearance"))
        return QStringLiteral("Appearance");
    if (page == QStringLiteral("tabs"))
        return QStringLiteral("Tabs");
    if (page == QStringLiteral("performance"))
        return QStringLiteral("Performance");
    if (page == QStringLiteral("passwords"))
        return QStringLiteral("Passwords & Autofill");
    if (page == QStringLiteral("privacy"))
        return QStringLiteral("Privacy");
    if (page == QStringLiteral("boosts"))
        return QStringLiteral("Site Boosts");
    if (page == QStringLiteral("media"))
        return QStringLiteral("Media");
    if (page == QStringLiteral("fallback"))
        return QStringLiteral("Fallback Browser");
    if (page == QStringLiteral("shortcuts"))
        return QStringLiteral("Shortcuts");
    if (page == QStringLiteral("automation"))
        return QStringLiteral("Automation");
    if (page == QStringLiteral("rules"))
        return QStringLiteral("Rules");
    if (page == QStringLiteral("about"))
        return QStringLiteral("About");
    return {};
}

inline bool is_valid_settings_anchor(QString const& anchor)
{
    if (anchor.isEmpty() || anchor.size() > 48)
        return false;
    for (QChar const c : anchor) {
        bool const ok = (c >= QLatin1Char('a') && c <= QLatin1Char('z'))
            || (c >= QLatin1Char('0') && c <= QLatin1Char('9'))
            || c == QLatin1Char('-');
        if (!ok)
            return false;
    }
    return true;
}

// Pre-RAV-51 `ravel://settings#<section>` links (and old session files) are rewritten.
inline bool legacy_settings_section_route(QString const& section, SettingsRoute& out)
{
    static QStringList const samePage {
        QStringLiteral("appearance"),
        QStringLiteral("tabs"),
        QStringLiteral("media"),
        QStringLiteral("passwords"),
        QStringLiteral("fallback"),
        QStringLiteral("automation"),
        QStringLiteral("shortcuts"),
    };
    if (samePage.contains(section)) {
        out = { section, QString(), QString() };
        return true;
    }
    if (section == QStringLiteral("import")) {
        out = { QStringLiteral("general"), QStringLiteral("import"), QString() };
        return true;
    }
    if (section == QStringLiteral("search")) {
        out = { QStringLiteral("general"), QString(), QStringLiteral("search-engine") };
        return true;
    }
    return false;
}

// Splits "<page>[/<sub>][#anchor]" (or any settings URL / alias) into a safe route.
// Unknown pages land on General; unknown sub-pages are dropped; bad anchors are dropped.
inline SettingsRoute parse_settings_route_parts(QString path, QString fragment)
{
    SettingsRoute route { QStringLiteral("general"), QString(), QString() };
    fragment = fragment.trimmed().toLower();
    QStringList segments;
    for (QString const& seg : path.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        QString const clean = seg.trimmed().toLower();
        if (!clean.isEmpty())
            segments.append(clean);
    }

    if (segments.isEmpty()) {
        if (fragment.isEmpty())
            return route;
        SettingsRoute legacy;
        if (legacy_settings_section_route(fragment, legacy))
            return legacy;
        if (is_valid_settings_anchor(fragment))
            route.anchor = fragment;
        return route;
    }

    if (!settings_page_slugs().contains(segments.first())) {
        // `ravel://settings/evil`, `ravel://settings/../general`: always General, never an error page.
        return route;
    }
    route.page = segments.first();
    if (segments.size() >= 2 && settings_sub_page_slugs(route.page).contains(segments.at(1)))
        route.sub = segments.at(1);
    if (is_valid_settings_anchor(fragment))
        route.anchor = fragment;
    return route;
}

// `url` must already be known to be a settings URL (internal_page_for_url == "settings"),
// or a bare route such as "appearance", "general/import" or "appearance#theme-glass-opacity".
inline SettingsRoute parse_settings_route(QString const& url)
{
    QString const trimmed = url.trimmed();
    qsizetype const hashIdx = trimmed.indexOf(QLatin1Char('#'));
    QString base = (hashIdx >= 0 ? trimmed.left(hashIdx) : trimmed);
    QString const fragment = hashIdx >= 0 ? trimmed.mid(hashIdx + 1) : QString();
    QString const lower = base.toLower();
    static QStringList const prefixes {
        QStringLiteral("ravel://settings"),
        QStringLiteral("about:settings"),
        QStringLiteral("about:preferences"),
        QStringLiteral("chrome://settings"),
    };
    bool matchedPrefix = false;
    for (QString const& prefix : prefixes) {
        if (lower == prefix || lower.startsWith(prefix + QLatin1Char('/'))) {
            base = base.mid(prefix.size());
            matchedPrefix = true;
            break;
        }
    }
    if (!matchedPrefix) {
        // Bare route from QML or the palette: "import" and "search" are pre-RAV-51 section names.
        QString const bare = base.trimmed().toLower();
        SettingsRoute legacy;
        if (!bare.contains(QLatin1Char('/')) && !settings_page_slugs().contains(bare)
            && legacy_settings_section_route(bare, legacy)) {
            return legacy;
        }
    }
    return parse_settings_route_parts(base, fragment);
}

inline QString settings_route_path(SettingsRoute const& route)
{
    QString path = route.page.isEmpty() ? QStringLiteral("general") : route.page;
    if (!route.sub.isEmpty())
        path += QLatin1Char('/') + route.sub;
    return path;
}

inline QString settings_url_for_route(SettingsRoute const& route)
{
    QString url = QStringLiteral("ravel://settings/") + settings_route_path(route);
    if (!route.anchor.isEmpty())
        url += QLatin1Char('#') + route.anchor;
    return url;
}

} // namespace Ravel
