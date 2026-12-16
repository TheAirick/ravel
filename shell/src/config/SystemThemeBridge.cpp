#include "config/SystemThemeBridge.h"

#include "config/RavelConfig.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QStandardPaths>
#include <QStyleHints>

#if defined(RAVEL_HAS_QT_DBUS)
#    include <QDBusArgument>
#    include <QDBusConnection>
#    include <QDBusMessage>
#    include <QDBusMetaType>
#    include <QDBusReply>
#endif

#include <cmath>

namespace Ravel {

namespace {

constexpr char const* kPortalService = "org.freedesktop.portal.Desktop";
constexpr char const* kPortalPath = "/org/freedesktop/portal/desktop";
constexpr char const* kPortalSettingsInterface = "org.freedesktop.portal.Settings";
constexpr char const* kAppearanceNamespace = "org.freedesktop.appearance";
constexpr char const* kColorSchemeKey = "color-scheme";
constexpr char const* kAccentColorKey = "accent-color";
constexpr char const* kGnomeInterfaceNamespace = "org.gnome.desktop.interface";
constexpr char const* kEnableAnimationsKey = "enable-animations";
constexpr char const* kKdeGlobalsNamespace = "org.kde.kdeglobals.KDE";
constexpr char const* kAnimationFactorKey = "AnimationDurationFactor";
constexpr int kPortalCallTimeoutMs = 500;

#if defined(RAVEL_HAS_QT_DBUS)
QVariant unwrap_dbus_variants(QVariant value)
{
    int depth = 0;
    while (depth < 4 && value.isValid() && value.userType() == qMetaTypeId<QDBusVariant>()) {
        value = value.value<QDBusVariant>().variant();
        ++depth;
    }
    return value;
}

bool read_portal_setting(QDBusConnection& bus, QString const& ns, QString const& key, QVariant& outValue)
{
    auto callMethod = [&](QString const& method) -> QDBusMessage {
        QDBusMessage req = QDBusMessage::createMethodCall(
            QString::fromLatin1(kPortalService),
            QString::fromLatin1(kPortalPath),
            QString::fromLatin1(kPortalSettingsInterface),
            method);
        req << ns << key;
        return bus.call(req, QDBus::Block, kPortalCallTimeoutMs);
    };

    QDBusMessage reply = callMethod(QStringLiteral("ReadOne"));
    if (reply.type() == QDBusMessage::ErrorMessage
        && reply.errorName() == QStringLiteral("org.freedesktop.DBus.Error.UnknownMethod")) {
        reply = callMethod(QStringLiteral("Read"));
    }

    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty())
        return false;

    outValue = unwrap_dbus_variants(reply.arguments().constFirst());
    return outValue.isValid();
}
#endif

}

SystemThemeBridge::SystemThemeBridge(QObject* parent)
    : QObject(parent)
{
}

SystemThemeBridge* SystemThemeBridge::instance()
{
    static SystemThemeBridge* s_instance = new SystemThemeBridge();
    return s_instance;
}

std::optional<bool> SystemThemeBridge::parsePortalColorScheme(quint32 raw)
{
    switch (raw) {
    case 1:
        return true; // Prefer dark
    case 2:
        return false; // Prefer light
    default:
        return std::nullopt; // 0 = No preference, or unrecognized
    }
}

std::optional<bool> SystemThemeBridge::parseColorSchemeVariant(QVariant const& value)
{
    QVariant unwrapped = value;
#if defined(RAVEL_HAS_QT_DBUS)
    unwrapped = unwrap_dbus_variants(unwrapped);
#endif
    if (!unwrapped.isValid())
        return std::nullopt;
    bool ok = false;
    quint32 const code = unwrapped.toUInt(&ok);
    if (!ok)
        return std::nullopt;
    return parsePortalColorScheme(code);
}

QColor SystemThemeBridge::parsePortalAccentColor(double r, double g, double b)
{
    if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b))
        return {};
    if (r < 0.0 || r > 1.0 || g < 0.0 || g > 1.0 || b < 0.0 || b > 1.0)
        return {};
    return QColor::fromRgbF(
        static_cast<float>(r),
        static_cast<float>(g),
        static_cast<float>(b),
        1.0f);
}

QColor SystemThemeBridge::parsePortalAccentVariant(QVariant const& value)
{
    QVariant unwrapped = value;
#if defined(RAVEL_HAS_QT_DBUS)
    unwrapped = unwrap_dbus_variants(unwrapped);
    if (unwrapped.canConvert<QDBusArgument>()) {
        QDBusArgument const arg = unwrapped.value<QDBusArgument>();
        if (arg.currentType() == QDBusArgument::StructureType) {
            double r = -1.0;
            double g = -1.0;
            double b = -1.0;
            arg.beginStructure();
            if (!arg.atEnd())
                arg >> r;
            if (!arg.atEnd())
                arg >> g;
            if (!arg.atEnd())
                arg >> b;
            arg.endStructure();
            return parsePortalAccentColor(r, g, b);
        }
    }
#endif
    if (unwrapped.canConvert<QVariantList>()) {
        QVariantList const list = unwrapped.toList();
        if (list.size() >= 3) {
            bool okR = false;
            bool okG = false;
            bool okB = false;
            double const r = list.at(0).toDouble(&okR);
            double const g = list.at(1).toDouble(&okG);
            double const b = list.at(2).toDouble(&okB);
            if (okR && okG && okB)
                return parsePortalAccentColor(r, g, b);
        }
    }
    return {};
}

std::optional<bool> SystemThemeBridge::colorSchemeFromQtStyleHints()
{
    auto const* hints = QGuiApplication::styleHints();
    if (!hints)
        return std::nullopt;
    switch (hints->colorScheme()) {
    case Qt::ColorScheme::Dark:
        return true;
    case Qt::ColorScheme::Light:
        return false;
    case Qt::ColorScheme::Unknown:
    default:
        return std::nullopt;
    }
}

std::optional<bool> SystemThemeBridge::parseEnableAnimationsVariant(QVariant const& value)
{
    QVariant unwrapped = value;
#if defined(RAVEL_HAS_QT_DBUS)
    unwrapped = unwrap_dbus_variants(unwrapped);
#endif
    if (!unwrapped.isValid())
        return std::nullopt;
    if (unwrapped.typeId() == QMetaType::Bool)
        return unwrapped.toBool();
    QString const text = unwrapped.toString().trimmed().toLower();
    if (text == QStringLiteral("true") || text == QStringLiteral("1"))
        return true;
    if (text == QStringLiteral("false") || text == QStringLiteral("0"))
        return false;
    return std::nullopt;
}

std::optional<bool> SystemThemeBridge::parseKdeAnimationFactor(QVariant const& value)
{
    QVariant unwrapped = value;
#if defined(RAVEL_HAS_QT_DBUS)
    unwrapped = unwrap_dbus_variants(unwrapped);
#endif
    if (!unwrapped.isValid())
        return std::nullopt;
    bool ok = false;
    double const factor = unwrapped.toString().trimmed().toDouble(&ok);
    if (!ok || !std::isfinite(factor) || factor < 0.0)
        return std::nullopt;
    return factor > 0.0;
}

std::optional<bool> SystemThemeBridge::readKdeGlobalsAnimations(QString const& path)
{
    if (path.isEmpty())
        return std::nullopt;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return std::nullopt;
    // Tiny INI reader: only `[KDE]` / `AnimationDurationFactor` matters, and kdeglobals is small.
    if (file.size() > 1024 * 1024)
        return std::nullopt;
    bool inKde = false;
    std::optional<bool> result;
    while (!file.atEnd()) {
        QString const line = QString::fromUtf8(file.readLine()).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')) || line.startsWith(QLatin1Char(';')))
            continue;
        if (line.startsWith(QLatin1Char('['))) {
            inKde = (line == QStringLiteral("[KDE]"));
            continue;
        }
        if (!inKde)
            continue;
        qsizetype const eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        QString key = line.left(eq).trimmed();
        // KDE allows `Key[$i]` (immutable) markers; ignore them.
        if (qsizetype const br = key.indexOf(QLatin1Char('[')); br > 0)
            key = key.left(br);
        if (key == QLatin1String(kAnimationFactorKey))
            result = parseKdeAnimationFactor(line.mid(eq + 1).trimmed());
    }
    return result;
}

QString SystemThemeBridge::kdeGlobalsPath()
{
    QString const base = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    if (base.isEmpty())
        return {};
    return QDir(base).filePath(QStringLiteral("kdeglobals"));
}

bool SystemThemeBridge::isKdeDesktop()
{
    QString const desktops = qEnvironmentVariable("XDG_CURRENT_DESKTOP");
    return desktops.split(QLatin1Char(':'), Qt::SkipEmptyParts).contains(QStringLiteral("KDE"), Qt::CaseInsensitive);
}

std::optional<bool> SystemThemeBridge::combineAnimationSources(std::optional<bool> gnome, std::optional<bool> kdePortal,
    std::optional<bool> kdeFile, bool kdeDesktop)
{
    // The KDE portal and kdeglobals describe the same setting; the portal wins when it answers.
    // The file alone counts only on KDE, or when no portal answers at all.
    bool const useFile = kdeDesktop || !gnome.has_value();
    std::optional<bool> const kde = kdePortal.has_value() ? kdePortal : (useFile ? kdeFile : std::nullopt);
    if ((gnome.has_value() && !*gnome) || (kde.has_value() && !*kde))
        return false;
    if (gnome.has_value() || kde.has_value())
        return true;
    return std::nullopt;
}

void SystemThemeBridge::bindAndStart(RavelConfig* config)
{
    m_config = config;
    if (!m_started) {
        m_started = true;
        if (auto* hints = QGuiApplication::styleHints()) {
            connect(hints, &QStyleHints::colorSchemeChanged, this, &SystemThemeBridge::onQtColorSchemeChanged, Qt::UniqueConnection);
        }
        connect(&m_kdeWatcher, &QFileSystemWatcher::fileChanged, this, &SystemThemeBridge::onKdeGlobalsChanged);
        if (m_config)
            connect(m_config, &RavelConfig::configChanged, this, &SystemThemeBridge::onConfigChanged, Qt::UniqueConnection);
        subscribePortalSignals();
    }
    refreshFromSystem();
}

void SystemThemeBridge::refreshFromSystem()
{
    if (!m_hasTestOverride) {
        m_qtDarkMode = colorSchemeFromQtStyleHints();
        queryPortalOnce();
        // The two animation keys cost blocking portal calls at startup: only read them while
        // motion.mode follows the desktop (onConfigChanged picks them up when it switches).
        m_animationsQueried = false;
        if (followsDesktopMotion())
            queryAnimationSettings();
    }
    recomputeAndPush();
}

bool SystemThemeBridge::followsDesktopMotion() const
{
    return m_config && m_config->motionMode() == QStringLiteral("system");
}

void SystemThemeBridge::queryAnimationSettings()
{
    m_animationsQueried = true;
#if defined(RAVEL_HAS_QT_DBUS)
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (bus.isConnected()) {
        QVariant animVal;
        if (read_portal_setting(bus, QString::fromLatin1(kGnomeInterfaceNamespace), QString::fromLatin1(kEnableAnimationsKey), animVal))
            m_portalGnomeAnimations = parseEnableAnimationsVariant(animVal);
        QVariant factorVal;
        if (read_portal_setting(bus, QString::fromLatin1(kKdeGlobalsNamespace), QString::fromLatin1(kAnimationFactorKey), factorVal))
            m_portalKdeAnimations = parseKdeAnimationFactor(factorVal);
    }
#endif
    m_kdeFileAnimations = readKdeGlobalsAnimations(kdeGlobalsPath());
    watchKdeGlobals();
}

void SystemThemeBridge::onConfigChanged()
{
    if (m_hasTestOverride || m_animationsQueried || !followsDesktopMotion())
        return;
    queryAnimationSettings();
    recomputeAndPush();
}

void SystemThemeBridge::watchKdeGlobals()
{
    QString const path = kdeGlobalsPath();
    if (path.isEmpty() || !QFileInfo::exists(path))
        return;
    if (!m_kdeWatcher.files().contains(path))
        m_kdeWatcher.addPath(path);
}

void SystemThemeBridge::onKdeGlobalsChanged()
{
    if (m_hasTestOverride)
        return;
    m_kdeFileAnimations = readKdeGlobalsAnimations(kdeGlobalsPath());
    // KDE replaces the file atomically, which drops the watch; add it back.
    watchKdeGlobals();
    recomputeAndPush();
}

void SystemThemeBridge::setPortalValuesForTesting(std::optional<bool> portalDarkMode, QColor const& portalAccent)
{
    m_hasTestOverride = true;
    m_portalDarkMode = portalDarkMode;
    m_portalAccent = portalAccent.isValid() ? portalAccent : QColor();
    m_qtDarkMode = std::nullopt;
    recomputeAndPush();
}

void SystemThemeBridge::clearTestingOverrides()
{
    m_hasTestOverride = false;
    m_portalDarkMode = std::nullopt;
    m_portalAccent = QColor();
    m_qtDarkMode = colorSchemeFromQtStyleHints();
    recomputeAndPush();
}

void SystemThemeBridge::queryPortalOnce()
{
#if defined(RAVEL_HAS_QT_DBUS)
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        m_portalConnected = false;
        return;
    }

    QVariant schemeVal;
    bool const gotScheme = read_portal_setting(
        bus,
        QString::fromLatin1(kAppearanceNamespace),
        QString::fromLatin1(kColorSchemeKey),
        schemeVal);
    if (gotScheme)
        m_portalDarkMode = parseColorSchemeVariant(schemeVal);

    QVariant accentVal;
    bool const gotAccent = read_portal_setting(
        bus,
        QString::fromLatin1(kAppearanceNamespace),
        QString::fromLatin1(kAccentColorKey),
        accentVal);
    if (gotAccent)
        m_portalAccent = parsePortalAccentVariant(accentVal);

    m_portalConnected = gotScheme || gotAccent;
#else
    m_portalConnected = false;
#endif
}

void SystemThemeBridge::subscribePortalSignals()
{
#if defined(RAVEL_HAS_QT_DBUS)
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return;

    bus.connect(
        QString::fromLatin1(kPortalService),
        QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kPortalSettingsInterface),
        QStringLiteral("SettingChanged"),
        this,
        SLOT(onPortalSettingChanged(QString, QString, QDBusVariant)));
#endif
}

#if defined(RAVEL_HAS_QT_DBUS)
void SystemThemeBridge::onPortalSettingChanged(QString const& ns, QString const& key, QDBusVariant const& value)
{
    if (m_hasTestOverride)
        return;
    if (ns == QLatin1String(kGnomeInterfaceNamespace) && key == QLatin1String(kEnableAnimationsKey)) {
        m_portalGnomeAnimations = parseEnableAnimationsVariant(QVariant::fromValue(value));
        recomputeAndPush();
        return;
    }
    if (ns == QLatin1String(kKdeGlobalsNamespace) && key == QLatin1String(kAnimationFactorKey)) {
        m_portalKdeAnimations = parseKdeAnimationFactor(QVariant::fromValue(value));
        recomputeAndPush();
        return;
    }
    if (ns != QLatin1String(kAppearanceNamespace))
        return;

    if (key == QLatin1String(kColorSchemeKey)) {
        m_portalConnected = true;
        m_portalDarkMode = parseColorSchemeVariant(QVariant::fromValue(value));
        recomputeAndPush();
    } else if (key == QLatin1String(kAccentColorKey)) {
        m_portalConnected = true;
        m_portalAccent = parsePortalAccentVariant(QVariant::fromValue(value));
        recomputeAndPush();
    }
}
#endif

void SystemThemeBridge::onQtColorSchemeChanged()
{
    if (m_hasTestOverride)
        return;
    m_qtDarkMode = colorSchemeFromQtStyleHints();
    recomputeAndPush();
}

void SystemThemeBridge::recomputeAndPush()
{
    std::optional<bool> nextDark = m_portalDarkMode;
    if (!nextDark.has_value())
        nextDark = m_qtDarkMode;

    QColor const nextAccent = m_portalAccent.isValid() ? m_portalAccent : QColor();

    bool const changed = (m_effectiveDarkMode != nextDark) || (m_effectiveAccent != nextAccent);
    m_effectiveDarkMode = nextDark;
    m_effectiveAccent = nextAccent;
    m_effectiveAnimations = combineAnimationSources(m_portalGnomeAnimations, m_portalKdeAnimations, m_kdeFileAnimations, isKdeDesktop());

    if (m_config) {
        m_config->setOsThemeState(m_effectiveDarkMode, m_effectiveAccent);
        m_config->setOsAnimationsEnabled(m_effectiveAnimations);
    }

    if (changed)
        emit osThemeChanged(m_effectiveDarkMode.value_or(true), m_effectiveAccent);
}

}
