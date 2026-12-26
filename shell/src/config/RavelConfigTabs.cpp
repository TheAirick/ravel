#include "config/RavelConfig.h"

#include "config/TomlLite.h"

namespace Ravel {

// The Tabs page: where tabs open and close, and the start page.

void RavelConfig::setNewTabPosition(QString const& position)
{
    if (position != QStringLiteral("bottom") && position != QStringLiteral("top"))
        return;
    if (m_state.newTabPosition == position)
        return;
    commitSetting(
        QStringLiteral("sidebar"),
        QStringLiteral("new_tab_position"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(position)),
        [position](ConfigState& s) { s.newTabPosition = position; });
}

void RavelConfig::setStackPopoverTrigger(QString const& trigger)
{
    if (trigger != QStringLiteral("click") && trigger != QStringLiteral("hover"))
        return;
    if (m_state.stackPopoverTrigger == trigger)
        return;
    commitSetting(
        QStringLiteral("sidebar"),
        QStringLiteral("stack_popover_trigger"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trigger)),
        [trigger](ConfigState& s) { s.stackPopoverTrigger = trigger; });
}

void RavelConfig::setCollapsedGroupShows(QString const& mode)
{
    if (mode != QStringLiteral("active-and-loaded")
        && mode != QStringLiteral("active")
        && mode != QStringLiteral("none")) {
        return;
    }
    if (m_state.collapsedGroupShows == mode)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("collapsed_group_shows"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [mode](ConfigState& s) { s.collapsedGroupShows = mode; });
}

void RavelConfig::setArchiveAfter(QString const& value)
{
    if (value != QStringLiteral("12h")
        && value != QStringLiteral("24h")
        && value != QStringLiteral("7d")
        && value != QStringLiteral("30d")
        && value != QStringLiteral("never")) {
        return;
    }
    if (m_state.archiveAfter == value)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("archive_after"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.archiveAfter = value; });
}

void RavelConfig::setCloseButtonBehavior(QString const& value)
{
    if (value != QStringLiteral("unload-then-close") && value != QStringLiteral("close"))
        return;
    if (m_state.closeButtonBehavior == value)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("close_button_behavior"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.closeButtonBehavior = value; });
}

void RavelConfig::setShowCloseOnActive(bool show)
{
    if (m_state.showCloseOnActive == show)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("show_close_on_active"),
        ConfigTomlValue::fromLiteral(show ? QStringLiteral("true") : QStringLiteral("false")),
        [show](ConfigState& s) { s.showCloseOnActive = show; });
}

void RavelConfig::setEssentialGlow(QString const& mode)
{
    if (mode != QStringLiteral("favicon")
        && mode != QStringLiteral("workspace")
        && mode != QStringLiteral("os-theme")
        && mode != QStringLiteral("none")) {
        return;
    }
    if (m_state.essentialGlow == mode)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("essential_glow"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [mode](ConfigState& s) { s.essentialGlow = mode; });
}

void RavelConfig::setLinkOpenPosition(QString const& position)
{
    if (position != QStringLiteral("below-active")
        && position != QStringLiteral("bottom")
        && position != QStringLiteral("top")) {
        return;
    }
    if (m_state.linkOpenPosition == position)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("link_open_position"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(position)),
        [position](ConfigState& s) { s.linkOpenPosition = position; });
}

void RavelConfig::setSwitchOnMiddleClick(bool enabled)
{
    if (m_state.switchOnMiddleClick == enabled)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("switch_on_middle_click"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.switchOnMiddleClick = enabled; });
}

void RavelConfig::setInheritFolder(bool inherit)
{
    if (m_state.inheritFolder == inherit)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("inherit_folder"),
        ConfigTomlValue::fromLiteral(inherit ? QStringLiteral("true") : QStringLiteral("false")),
        [inherit](ConfigState& s) { s.inheritFolder = inherit; });
}

void RavelConfig::setTabHoverCards(bool enabled)
{
    if (m_state.tabHoverCards == enabled)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("hover_cards"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.tabHoverCards = enabled; });
}

QString RavelConfig::normalizeNewTabUrl(QString const& raw, QString* errorOut)
{
    auto failUrl = [&](QString const& msg) -> QString {
        if (errorOut)
            *errorOut = msg;
        return {};
    };
    if (errorOut)
        errorOut->clear();
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return {};
    for (QChar ch : trimmed) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f || ch.isSpace())
            return failUrl(QStringLiteral("Address cannot contain spaces or control characters."));
    }
    QString normalized;
    qsizetype const schemeSep = trimmed.indexOf(QStringLiteral("://"));
    if (schemeSep >= 0) {
        QString const scheme = trimmed.left(schemeSep).toLower();
        if (scheme != QLatin1String("http") && scheme != QLatin1String("https"))
            return failUrl(QStringLiteral("Use an https:// or http:// website address."));
        normalized = trimmed;
    } else {
        qsizetype firstEnd = trimmed.size();
        for (char sep : { '/', '?', '#' }) {
            qsizetype const idx = trimmed.indexOf(QLatin1Char(sep));
            if (idx >= 0 && idx < firstEnd)
                firstEnd = idx;
        }
        QString const firstSeg = trimmed.left(firstEnd);
        qsizetype const segColon = firstSeg.indexOf(QLatin1Char(':'));
        if (segColon >= 0) {
            QString const hostPart = firstSeg.left(segColon);
            QString const portPart = firstSeg.mid(segColon + 1);
            bool const validHost = hostPart.contains(QLatin1Char('.'))
                || hostPart.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0;
            bool validPort = !portPart.isEmpty();
            for (QChar ch : portPart) {
                if (ch.unicode() < '0' || ch.unicode() > '9') {
                    validPort = false;
                    break;
                }
            }
            if (!validHost || !validPort)
                return failUrl(QStringLiteral("Use an https:// or http:// website address."));
        } else if (firstSeg.isEmpty()
            || (!firstSeg.contains(QLatin1Char('.'))
                && firstSeg.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) != 0)) {
            return failUrl(QStringLiteral("Enter a website address such as kagi.com or https://example.com."));
        }
        normalized = QStringLiteral("https://") + trimmed;
    }
    QString const lower = normalized.toLower();
    qsizetype const schemeLen = lower.startsWith(QStringLiteral("https://")) ? 8 : 7;
    QString const rest = normalized.mid(schemeLen);
    qsizetype authEnd = rest.size();
    for (char sep : { '/', '?', '#' }) {
        qsizetype const idx = rest.indexOf(QLatin1Char(sep));
        if (idx >= 0 && idx < authEnd)
            authEnd = idx;
    }
    QString const authority = rest.left(authEnd);
    if (authority.isEmpty() || authority.contains(QLatin1Char('@')))
        return failUrl(QStringLiteral("Enter a valid website host without credentials."));
    if (authority.startsWith(QLatin1Char('[')))
        return failUrl(QStringLiteral("Use a hostname or IPv4 address."));
    QString hostRaw = authority;
    qsizetype const colonIdx = authority.indexOf(QLatin1Char(':'));
    if (colonIdx >= 0) {
        hostRaw = authority.left(colonIdx);
        QString const portStr = authority.mid(colonIdx + 1);
        bool portOk = false;
        int const portNum = portStr.toInt(&portOk);
        if (!portOk || portNum <= 0 || portNum > 65535)
            return failUrl(QStringLiteral("Website port number is invalid."));
    }
    QString const host = hostRaw.toLower();
    if (host.isEmpty() || host.startsWith(QLatin1Char('.')) || host.endsWith(QLatin1Char('.'))
        || host.contains(QStringLiteral(".."))) {
        return failUrl(QStringLiteral("Website hostname is invalid."));
    }
    for (QChar ch : host) {
        ushort const u = ch.unicode();
        bool const ok = (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-' || u == '.';
        if (!ok)
            return failUrl(QStringLiteral("Website hostname is invalid."));
    }
    return normalized;
}

void RavelConfig::setNewTabPage(QString const& page)
{
    if (page != QLatin1String("start-page")
        && page != QLatin1String("website")
        && page != QLatin1String("search-box")) {
        return;
    }
    if (m_state.newTabPage == page)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("new_tab_page"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(page)),
        [page](ConfigState& s) { s.newTabPage = page; });
}

bool RavelConfig::setNewTabUrl(QString const& url)
{
    QString err;
    QString const normalized = normalizeNewTabUrl(url, &err);
    if (!err.isEmpty())
        return false;
    if (m_state.newTabUrl == normalized)
        return true;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("new_tab_url"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(normalized)),
        [normalized](ConfigState& s) { s.newTabUrl = normalized; });
    return true;
}

bool RavelConfig::newTabUrlValid() const
{
    QString err;
    normalizeNewTabUrl(m_state.newTabUrl, &err);
    return err.isEmpty();
}

QString RavelConfig::newTabUrlError() const
{
    QString err;
    normalizeNewTabUrl(m_state.newTabUrl, &err);
    return err;
}

QString RavelConfig::validateNewTabUrl(QString const& url) const
{
    QString err;
    normalizeNewTabUrl(url, &err);
    return err;
}

void RavelConfig::setStartPageLayout(QString const& layout)
{
    if (layout != QLatin1String("search-only")
        && layout != QLatin1String("search-and-shortcuts")
        && layout != QLatin1String("full")) {
        return;
    }
    if (m_state.startPageLayout == layout)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("start_page_layout"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(layout)),
        [layout](ConfigState& s) { s.startPageLayout = layout; });
}

void RavelConfig::setStartPageShortcutLabels(bool show)
{
    if (m_state.startPageShortcutLabels == show)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("start_page_shortcut_labels"),
        ConfigTomlValue::fromLiteral(show ? QStringLiteral("true") : QStringLiteral("false")),
        [show](ConfigState& s) { s.startPageShortcutLabels = show; });
}

void RavelConfig::setStartPageShortcuts(QString const& shortcuts)
{
    if (shortcuts != QLatin1String("essentials")
        && shortcuts != QLatin1String("custom")
        && shortcuts != QLatin1String("both")) {
        return;
    }
    if (m_state.startPageShortcuts == shortcuts)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("start_page_shortcuts"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(shortcuts)),
        [shortcuts](ConfigState& s) { s.startPageShortcuts = shortcuts; });
}

}
