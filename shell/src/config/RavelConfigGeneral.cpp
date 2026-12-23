#include "config/RavelConfig.h"

#include "config/TomlLite.h"

#include <QUrl>

namespace Ravel {

// The General and Shortcuts pages: command palette, scrolling, Mini Ravel, actions and Vim keys. Search is in
// RavelConfigAddressBar.cpp.

bool RavelConfig::isValidPeekLinkTarget(QString const& value)
{
    return value == QStringLiteral("peek") || value == QStringLiteral("normal");
}

QString RavelConfig::normalizeVimHintChars(QString const& raw, bool* ok)
{
    static const QString kDefaultHintChars = QStringLiteral("asdfghjkl");
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return kDefaultHintChars;
    };

    QString const trimmed = raw.trimmed();
    if (trimmed.size() < 4 || trimmed.size() > 26)
        return fail();

    QString const lowered = trimmed.toLower();
    bool seen[26] {};
    for (QChar const ch : lowered) {
        ushort const u = ch.unicode();
        if (u < 'a' || u > 'z')
            return fail();
        int const idx = static_cast<int>(u - 'a');
        if (seen[idx])
            return fail();
        seen[idx] = true;
    }

    if (ok)
        *ok = true;
    return lowered;
}

bool RavelConfig::isExternalPaletteProvider(QString const& provider)
{
    return provider == QStringLiteral("runic")
        || provider == QStringLiteral("walker")
        || provider == QStringLiteral("vicinae")
        || provider == QStringLiteral("fuzzel")
        || provider == QStringLiteral("rofi")
        || provider == QStringLiteral("wofi")
        || provider == QStringLiteral("krunner")
        || provider == QStringLiteral("tofi")
        || provider == QStringLiteral("anyrun");
}

bool RavelConfig::isValidPaletteProvider(QString const& provider)
{
    return provider == QStringLiteral("builtin")
        || provider == QStringLiteral("auto")
        || provider == QStringLiteral("none")
        || isExternalPaletteProvider(provider);
}

void RavelConfig::setPaletteEnabled(bool enabled)
{
    if (m_state.paletteEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("palette"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.paletteEnabled = enabled; });
}

void RavelConfig::setPaletteProvider(QString const& provider)
{
    if (!isValidPaletteProvider(provider))
        return;
    if (m_state.paletteProvider == provider)
        return;
    commitSetting(
        QStringLiteral("palette"),
        QStringLiteral("provider"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(provider)),
        [provider](ConfigState& s) { s.paletteProvider = provider; });
}

void RavelConfig::setPaletteDisableBuiltinWhenExternal(bool disable)
{
    if (m_state.paletteDisableBuiltinWhenExternal == disable)
        return;
    commitSetting(
        QStringLiteral("palette"),
        QStringLiteral("disable_builtin_when_external"),
        ConfigTomlValue::fromLiteral(disable ? QStringLiteral("true") : QStringLiteral("false")),
        [disable](ConfigState& s) { s.paletteDisableBuiltinWhenExternal = disable; });
}

void RavelConfig::setPaletteShortcut(QString const& shortcut)
{
    QString const trimmed = shortcut.trimmed();
    if (trimmed.isEmpty() || TomlLite::hasAsciiControlChars(trimmed))
        return;
    if (m_state.paletteShortcut == trimmed)
        return;
    commitSetting(
        QStringLiteral("palette"),
        QStringLiteral("shortcut"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trimmed)),
        [trimmed](ConfigState& s) { s.paletteShortcut = trimmed; });
}

void RavelConfig::setActionsEnabled(bool enabled)
{
    if (m_state.actionsEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("actions"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.actionsEnabled = enabled; });
}

bool RavelConfig::setActionDisabled(QString const& actionId, bool disabled)
{
    QString const trimmed = actionId.trimmed();
    if (trimmed.isEmpty() || TomlLite::hasAsciiControlChars(trimmed))
        return false;

    bool const currentlyDisabled = m_state.actionsDisabled.contains(trimmed);
    if (currentlyDisabled == disabled)
        return false;

    QStringList updated = m_state.actionsDisabled;
    if (disabled)
        updated.append(trimmed);
    else
        updated.removeAll(trimmed);

    commitSetting(
        QStringLiteral("actions"),
        QStringLiteral("disabled"),
        ConfigTomlValue::fromStringArray(updated),
        [updated](ConfigState& s) { s.actionsDisabled = updated; });
    return true;
}

bool RavelConfig::isActionDisabled(QString const& actionId) const
{
    QString const trimmed = actionId.trimmed();
    return !trimmed.isEmpty() && m_state.actionsDisabled.contains(trimmed);
}

void RavelConfig::setVimEnabled(bool enabled)
{
    if (m_state.vimEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("vim"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.vimEnabled = enabled; });
}

bool RavelConfig::setVimHintChars(QString const& chars)
{
    bool ok = false;
    QString const clean = normalizeVimHintChars(chars, &ok);
    if (!ok)
        return false;
    if (m_state.vimHintChars == clean)
        return true;
    commitSetting(
        QStringLiteral("vim"),
        QStringLiteral("hint_chars"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(clean)),
        [clean](ConfigState& s) { s.vimHintChars = clean; });
    return true;
}

void RavelConfig::setScrollingSmooth(bool enabled)
{
    if (m_state.scrollingSmooth == enabled)
        return;
    commitSetting(
        QStringLiteral("scrolling"),
        QStringLiteral("smooth"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.scrollingSmooth = enabled; });
}

void RavelConfig::setPeekEnabled(bool enabled)
{
    if (m_state.peekEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.peekEnabled = enabled; });
}

void RavelConfig::setPeekOpenExternalLinks(bool enabled)
{
    if (m_state.peekOpenExternalLinks == enabled)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("open_external_links_in_peek"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.peekOpenExternalLinks = enabled; });
}

void RavelConfig::setPeekNewTabLinks(bool enabled)
{
    if (m_state.peekNewTabLinks == enabled)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("new_tab_links"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.peekNewTabLinks = enabled; });
}

void RavelConfig::setPeekPinnedLinks(QString const& target)
{
    QString const clean = target.trimmed().toLower();
    if (!isValidPeekLinkTarget(clean) || m_state.peekPinnedLinks == clean)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("pinned_links"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(clean)),
        [clean](ConfigState& s) { s.peekPinnedLinks = clean; });
}

void RavelConfig::setPeekTabLinks(QString const& target)
{
    QString const clean = target.trimmed().toLower();
    if (!isValidPeekLinkTarget(clean) || m_state.peekTabLinks == clean)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("tab_links"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(clean)),
        [clean](ConfigState& s) { s.peekTabLinks = clean; });
}

QVariantMap RavelConfig::peekSiteOverridesVariant() const
{
    QVariantMap map;
    for (auto it = m_state.peekSiteOverrides.constBegin(); it != m_state.peekSiteOverrides.constEnd(); ++it)
        map.insert(it.key(), it.value());
    return map;
}

QString RavelConfig::peekSiteKeyForUrl(QString const& urlStr) const
{
    QString const site = registrableDomainForUrl(urlStr);
    if (site.isEmpty())
        return {};
    bool ok = false;
    QString const normalized = normalizePeekSiteKey(site, &ok);
    return ok ? normalized : QString();
}

QString RavelConfig::peekSiteOverrideForUrl(QString const& urlStr) const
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
    if (!host.isEmpty() && m_state.peekSiteOverrides.contains(host))
        return m_state.peekSiteOverrides.value(host);
    QString const key = peekSiteKeyForUrl(urlStr);
    if (!key.isEmpty() && m_state.peekSiteOverrides.contains(key))
        return m_state.peekSiteOverrides.value(key);
    return {};
}

bool RavelConfig::setPeekSiteOverrideForUrl(QString const& urlStr, QString const& target)
{
    QUrl const url(urlStr.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return false;
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return false;
    QString exactHost = url.host(QUrl::FullyEncoded).trimmed().toLower();
    while (exactHost.endsWith(QLatin1Char('.')))
        exactHost.chop(1);
    QString const key = peekSiteKeyForUrl(urlStr);
    if (key.isEmpty())
        return false;
    QString const clean = target.trimmed().toLower();
    if (clean.isEmpty() || clean == QStringLiteral("default")) {
        bool const hasExact = !exactHost.isEmpty() && exactHost != key && m_state.peekSiteOverrides.contains(exactHost);
        bool const hasKey = m_state.peekSiteOverrides.contains(key);
        if (!hasExact && !hasKey)
            return true;
        if (hasExact) {
            commitSetting(
                QStringLiteral("peek.sites"),
                exactHost,
                ConfigTomlValue::remove(),
                [exactHost](ConfigState& s) { s.peekSiteOverrides.remove(exactHost); });
        }
        if (hasKey) {
            commitSetting(
                QStringLiteral("peek.sites"),
                key,
                ConfigTomlValue::remove(),
                [key](ConfigState& s) { s.peekSiteOverrides.remove(key); });
        }
        return true;
    }
    if (!isValidPeekLinkTarget(clean))
        return false;
    QString const writeKey = (!exactHost.isEmpty() && m_state.peekSiteOverrides.contains(exactHost)) ? exactHost : key;
    if (m_state.peekSiteOverrides.value(writeKey) == clean)
        return true;
    commitSetting(
        QStringLiteral("peek.sites"),
        writeKey,
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(clean)),
        [writeKey, clean](ConfigState& s) { s.peekSiteOverrides.insert(writeKey, clean); });
    return true;
}

QString RavelConfig::effectiveCrossSiteLinkBehavior(QString const& sourceUrl, bool isPinnedOrEssential) const
{
    if (!m_state.peekEnabled)
        return QStringLiteral("normal");
    QString const siteOverride = peekSiteOverrideForUrl(sourceUrl);
    if (isValidPeekLinkTarget(siteOverride))
        return siteOverride;
    return isPinnedOrEssential ? m_state.peekPinnedLinks : m_state.peekTabLinks;
}

QString RavelConfig::effectiveNewTabLinkBehavior(QString const& sourceUrl) const
{
    if (!m_state.peekEnabled)
        return QStringLiteral("normal");
    QString const siteOverride = peekSiteOverrideForUrl(sourceUrl);
    if (isValidPeekLinkTarget(siteOverride))
        return siteOverride;
    return m_state.peekNewTabLinks ? QStringLiteral("peek") : QStringLiteral("normal");
}

}
