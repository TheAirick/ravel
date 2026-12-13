#include "palette/LauncherDiscovery.h"

#include <QDir>
#include <QFileInfo>

namespace Ravel {

namespace {

struct LauncherSpec {
    char const* id;
    char const* name;
    std::initializer_list<char const*> binaries;
    char const* commandSnippet;
};

constexpr LauncherSpec kLaunchers[] = {
    {
        "runic",
        "Runic Palette",
        { "runic", "runic-palette" },
        "ravel palette list --json",
    },
    {
        "walker",
        "Walker (Omarchy)",
        { "walker" },
        "ravel palette list --dmenu | walker --dmenu --placeholder 'Ravel > ' | cut -f1 | xargs -r ravel palette exec",
    },
    {
        "vicinae",
        "Vicinae",
        { "vicinae" },
        "ravel palette list --dmenu | vicinae dmenu --placeholder 'Ravel > ' | cut -f1 | xargs -r ravel palette exec",
    },
    {
        "fuzzel",
        "Fuzzel",
        { "fuzzel" },
        "ravel palette list --dmenu | fuzzel --dmenu --prompt 'Ravel > ' | cut -f1 | xargs -r ravel palette exec",
    },
    {
        "rofi",
        "Rofi",
        { "rofi" },
        "ravel palette list --dmenu | rofi -dmenu -p 'Ravel' | cut -f1 | xargs -r ravel palette exec",
    },
    {
        "wofi",
        "Wofi",
        { "wofi" },
        "ravel palette list --dmenu | wofi --dmenu --prompt 'Ravel' | cut -f1 | xargs -r ravel palette exec",
    },
    {
        "krunner",
        "KRunner",
        { "krunner" },
        "ravel palette list --json",
    },
    {
        "tofi",
        "Tofi",
        { "tofi" },
        "ravel palette list --dmenu | tofi --prompt-text 'Ravel > ' | cut -f1 | xargs -r ravel palette exec",
    },
    {
        "anyrun",
        "Anyrun",
        { "anyrun" },
        "ravel palette list --dmenu | anyrun --plugins libstdin.so | cut -f1 | xargs -r ravel palette exec",
    },
};

QString findExecutableInPathDirs(QString const& binaryName, QStringList const& pathDirs)
{
    if (binaryName.isEmpty() || binaryName.contains(QLatin1Char('/')))
        return {};

    for (QString const& rawDir : pathDirs) {
        QString const dir = rawDir.trimmed();
        if (dir.isEmpty())
            continue;
        QString const candidate = QDir(dir).filePath(binaryName);
        QFileInfo const info(candidate);
        // Preserve non-canonical absolute path so NixOS /run/current-system/sw/bin symlinks stay stable.
        if (info.exists() && info.isFile() && info.isExecutable())
            return QDir::cleanPath(info.absoluteFilePath());
    }
    return {};
}

}

QVariantMap DetectedLauncher::toVariantMap() const
{
    return {
        { QStringLiteral("id"), id },
        { QStringLiteral("name"), name },
        { QStringLiteral("program"), program },
        { QStringLiteral("commandSnippet"), commandSnippet },
    };
}

QJsonObject DetectedLauncher::toJsonObject() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), id);
    obj.insert(QStringLiteral("name"), name);
    obj.insert(QStringLiteral("program"), program);
    obj.insert(QStringLiteral("command_snippet"), commandSnippet);
    return obj;
}

QStringList LauncherDiscovery::systemPathDirs()
{
    QString const rawPath = QString::fromLocal8Bit(qgetenv("PATH"));
    QStringList dirs;
    for (QString const& entry : rawPath.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        QString const trimmed = entry.trimmed();
        if (!trimmed.isEmpty() && !dirs.contains(trimmed))
            dirs.append(trimmed);
    }
    return dirs;
}

QStringList LauncherDiscovery::systemDataDirs()
{
    QStringList dirs;
    QString const dataHome = QString::fromLocal8Bit(qgetenv("XDG_DATA_HOME")).trimmed();
    if (!dataHome.isEmpty())
        dirs.append(dataHome);
    else
        dirs.append(QDir::homePath() + QStringLiteral("/.local/share"));

    QString const dataDirs = QString::fromLocal8Bit(qgetenv("XDG_DATA_DIRS")).trimmed();
    QString const effective = dataDirs.isEmpty()
        ? QStringLiteral("/usr/local/share:/usr/share")
        : dataDirs;
    for (QString const& entry : effective.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        QString const trimmed = entry.trimmed();
        if (!trimmed.isEmpty() && !dirs.contains(trimmed))
            dirs.append(trimmed);
    }
    return dirs;
}

QVector<DetectedLauncher> LauncherDiscovery::discover(
    QStringList const& pathDirs,
    QStringList const& dataDirs)
{
    Q_UNUSED(dataDirs);

    QVector<DetectedLauncher> results;
    results.reserve(static_cast<qsizetype>(std::size(kLaunchers)));

    for (LauncherSpec const& spec : kLaunchers) {
        QString foundProgram;
        for (char const* bin : spec.binaries) {
            foundProgram = findExecutableInPathDirs(QString::fromLatin1(bin), pathDirs);
            if (!foundProgram.isEmpty())
                break;
        }
        if (!foundProgram.isEmpty()) {
            results.append(DetectedLauncher {
                .id = QString::fromLatin1(spec.id),
                .name = QString::fromLatin1(spec.name),
                .program = foundProgram,
                .commandSnippet = QString::fromLatin1(spec.commandSnippet),
            });
        }
    }

    return results;
}

QStringList LauncherDiscovery::supportedLauncherIds()
{
    QStringList ids;
    ids.reserve(static_cast<qsizetype>(std::size(kLaunchers)));
    for (LauncherSpec const& spec : kLaunchers)
        ids.append(QString::fromLatin1(spec.id));
    return ids;
}

QString LauncherDiscovery::displayNameForId(QString const& id)
{
    for (LauncherSpec const& spec : kLaunchers) {
        if (id == QLatin1StringView(spec.id))
            return QString::fromLatin1(spec.name);
    }
    if (id == QStringLiteral("builtin"))
        return QStringLiteral("Built-in");
    if (id == QStringLiteral("auto"))
        return QStringLiteral("Auto");
    if (id == QStringLiteral("none"))
        return QStringLiteral("Off");
    return id;
}

QString LauncherDiscovery::commandSnippetForId(QString const& id)
{
    for (LauncherSpec const& spec : kLaunchers) {
        if (id == QLatin1StringView(spec.id))
            return QString::fromLatin1(spec.commandSnippet);
    }
    return {};
}

}
