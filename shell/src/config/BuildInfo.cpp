#include "config/BuildInfo.h"

#include <QFile>
#include <QGuiApplication>
#include <QProcessEnvironment>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QStringList>
#include <QSysInfo>
#include <QUrl>
#include <QUrlQuery>
#include <QtGlobal>

#ifndef RAVEL_SHELL_VERSION
#    define RAVEL_SHELL_VERSION "0.0.0"
#endif
#ifndef RAVEL_CHANNEL
#    define RAVEL_CHANNEL "Development"
#endif
#ifndef RAVEL_LADYBIRD_REV
#    define RAVEL_LADYBIRD_REV ""
#endif
#ifndef RAVEL_LADYBIRD_DATE
#    define RAVEL_LADYBIRD_DATE ""
#endif
#ifndef RAVEL_BUILT_WITH
#    define RAVEL_BUILT_WITH "CMake"
#endif

namespace Ravel {

namespace {

QString graphics_api_name()
{
    switch (QQuickWindow::graphicsApi()) {
    case QSGRendererInterface::OpenGL:
        return QStringLiteral("OpenGL");
    case QSGRendererInterface::Vulkan:
        return QStringLiteral("Vulkan");
    case QSGRendererInterface::Software:
        return QStringLiteral("Software");
    case QSGRendererInterface::Null:
        return QStringLiteral("Null");
    default:
        return QStringLiteral("Other");
    }
}

} // namespace

BuildInfo::BuildInfo(bool, QObject* parent)
    : QObject(parent)
{
}

BuildInfo* BuildInfo::instance()
{
    static BuildInfo* s_instance = new BuildInfo(false, nullptr);
    return s_instance;
}

BuildInfo* BuildInfo::create(QQmlEngine*, QJSEngine*)
{
    BuildInfo* info = instance();
    QQmlEngine::setObjectOwnership(info, QQmlEngine::CppOwnership);
    return info;
}

QString BuildInfo::version() { return QStringLiteral(RAVEL_SHELL_VERSION); }

QString BuildInfo::channel()
{
    QString const c = QStringLiteral(RAVEL_CHANNEL).trimmed();
    return c.isEmpty() ? QStringLiteral("Development") : c;
}

QString BuildInfo::engineRevFull() { return QStringLiteral(RAVEL_LADYBIRD_REV).trimmed(); }

QString BuildInfo::engineRev() { return engineRevFull().left(7); }

QString BuildInfo::engineDate()
{
    // "2026-12-12T08:24:04Z" -> "2026-12-12"
    return QStringLiteral(RAVEL_LADYBIRD_DATE).trimmed().left(10);
}

QString BuildInfo::qtVersion() { return QString::fromLatin1(qVersion()); }

QString BuildInfo::builtWith()
{
    return QStringLiteral("%1 · %2-linux")
        .arg(QStringLiteral(RAVEL_BUILT_WITH), QSysInfo::buildCpuArchitecture());
}

QString BuildInfo::releaseNotesUrl() { return QStringLiteral("https://github.com/TheAirick/ravel/releases"); }

QString BuildInfo::repositoryUrl() { return QStringLiteral("https://github.com/TheAirick/ravel"); }

QString BuildInfo::websiteUrl() { return QStringLiteral("https://ravelbrowser.com"); }

QString BuildInfo::versionInfoText()
{
    QProcessEnvironment const env = QProcessEnvironment::systemEnvironment();
    auto envOr = [&](QString const& key) {
        QString const v = env.value(key).trimmed();
        return v.isEmpty() ? QStringLiteral("unknown") : v;
    };
    QString compositor = QStringLiteral("unknown");
    if (!env.value(QStringLiteral("HYPRLAND_INSTANCE_SIGNATURE")).isEmpty())
        compositor = QStringLiteral("Hyprland");
    else if (!env.value(QStringLiteral("SWAYSOCK")).isEmpty())
        compositor = QStringLiteral("Sway");
    else if (!env.value(QStringLiteral("NIRI_SOCKET")).isEmpty())
        compositor = QStringLiteral("niri");
    else if (!env.value(QStringLiteral("XDG_SESSION_DESKTOP")).trimmed().isEmpty())
        compositor = env.value(QStringLiteral("XDG_SESSION_DESKTOP")).trimmed();
    QString const platform = QGuiApplication::platformName();

    QStringList lines;
    lines << QStringLiteral("Ravel %1 (%2)").arg(version(), channel());
    lines << QStringLiteral("Web engine: Ladybird %1%2")
                 .arg(engineRev().isEmpty() ? QStringLiteral("unknown") : engineRev(),
                     engineDate().isEmpty() ? QString() : (QStringLiteral(" · ") + engineDate()));
    lines << QStringLiteral("Qt: %1").arg(qtVersion());
    lines << QStringLiteral("Built with: %1").arg(builtWith());
    lines << QStringLiteral("Compositor: %1 (%2)").arg(compositor, platform.isEmpty() ? QStringLiteral("unknown") : platform);
    lines << QStringLiteral("Desktop: %1").arg(envOr(QStringLiteral("XDG_CURRENT_DESKTOP")));
    lines << QStringLiteral("Graphics: %1").arg(graphics_api_name());
    return lines.join(QLatin1Char('\n'));
}

QString BuildInfo::reportProblemUrl()
{
    QUrl url(repositoryUrl() + QStringLiteral("/issues/new"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("body"),
        QStringLiteral("**What happened?**\n\n\n**What did you expect?**\n\n\n**Version**\n```\n%1\n```\n")
            .arg(versionInfoText()));
    url.setQuery(q);
    return url.toString(QUrl::FullyEncoded);
}

QString BuildInfo::licenseText(QString const& key)
{
    static QStringList const known {
        QStringLiteral("ladybird"),
        QStringLiteral("qt"),
        QStringLiteral("inter"),
        QStringLiteral("lucide"),
        QStringLiteral("tomlplusplus"),
        QStringLiteral("easylist"),
    };
    if (!known.contains(key))
        return {};
    QFile f(QStringLiteral(":/qt/qml/Ravel/Shell/licenses/%1.txt").arg(key));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(f.readAll());
}

} // namespace Ravel
