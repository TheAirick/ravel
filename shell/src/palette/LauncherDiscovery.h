#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>

namespace Ravel {

struct DetectedLauncher {
    QString id;
    QString name;
    QString program;
    QString commandSnippet;

    QVariantMap toVariantMap() const;
    QJsonObject toJsonObject() const;

    bool operator==(DetectedLauncher const& other) const = default;
};

// Pure, zero-subprocess discovery of installed Linux application launchers / OS palettes
// (Runic Palette, Walker/Omarchy, Vicinae, Fuzzel, Rofi, Wofi, KRunner, Tofi, Anyrun).
class LauncherDiscovery final {
public:
    static QStringList systemPathDirs();
    static QStringList systemDataDirs();

    // Scans `pathDirs` (and optional `dataDirs`) deterministically in priority order.
    // Never invokes subprocesses and preserves clean non-canonical absolute paths.
    static QVector<DetectedLauncher> discover(
        QStringList const& pathDirs = systemPathDirs(),
        QStringList const& dataDirs = {});

    static QStringList supportedLauncherIds();
    static QString displayNameForId(QString const& id);
    static QString commandSnippetForId(QString const& id);
};

}
