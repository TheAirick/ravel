#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace Ravel {

struct BrowserCandidate {
    QString id;              // "ardia-nightly.desktop" | "path:helium"
    QString name;            // "Ardia Nightly"
    QString configValue;     // written to fallback.browser: "ardia-nightly.desktop" | "helium"
    QString program;         // absolute, canonical executable path
    QString desktopFilePath; // original .desktop path (for %k expansion), empty for PATH entries
    QStringList argTemplate; // Exec tokens after program, with field codes intact
    QString kind;            // "desktop" | "path"
    QString detail;          // "Flatpak" | "AppImage" | short path
    bool isSystemDefault { false };
    bool autoEligible { true };
};

struct DiscoveryEnv {
    QStringList dataDirs;        // XDG_DATA_HOME first, then XDG_DATA_DIRS
    QStringList configDirs;      // XDG_CONFIG_HOME first, then XDG_CONFIG_DIRS
    QStringList pathDirs;        // PATH split by ':'
    QStringList currentDesktops; // XDG_CURRENT_DESKTOP split by ':'
    QString selfExecutable;      // QCoreApplication::applicationFilePath()
    QString locale;              // optional locale e.g. "en_US"
};

struct LaunchSpec {
    QString program;
    QStringList args;
    QString displayName;
    QString commandPreview;
};

class BrowserDiscovery {
public:
    static constexpr int kMaxDesktopFiles = 4000;
    static constexpr qint64 kMaxDesktopFileBytes = 64 * 1024;
    static constexpr qint64 kMaxMimeappsFileBytes = 256 * 1024;

    static DiscoveryEnv systemDiscoveryEnv();

    // Known PATH binaries that are NOT browser launchers (e.g. ~/.local/bin/ardia is Ardia's
    // control CLI, so invoking `ardia <url>` fails; Ardia must come from ardia.desktop).
    static bool isKnownNonLauncher(QString const& bareName);

    // Returns true if programPath refers to Ravel itself or a desktop URL dispatcher
    // (xdg-open, gio, gtk-launch, etc.) that could loop back into Ravel.
    static bool isSelfOrDispatcherProgram(QString const& programPath, QString const& selfExecutable = QString());

    // Returns true if programPath is an interactive/command shell (sh, bash, etc.).
    static bool isShellProgram(QString const& programPath);

    static QString displayNameForProgram(QString const& programPath);
    static QString formatCommandPreview(QString const& program, QStringList const& argTemplate);

    // Pure, thread-safe discovery scan (safe to run off the GUI thread).
    static QVector<BrowserCandidate> discoverBrowsers(DiscoveryEnv const& env);

    // Picks the Auto fallback candidate: system default (if autoEligible) > priority list > alphabetical.
    // Never picks Ravel or non-autoEligible browsers (such as Ladybird).
    static std::optional<BrowserCandidate> resolveAuto(QVector<BrowserCandidate> const& candidates);

    // Resolves any of the 5 fallback.browser value forms into an argv-only LaunchSpec:
    // 1. "auto" / ""
    // 2. Desktop entry ID ending in ".desktop" (no '/')
    // 3. Existing executable path (spaces allowed)
    // 4. Multi-token command line (QProcess::splitCommand; shells rejected)
    // 5. Bare executable name resolved on pathDirs
    static std::optional<LaunchSpec> resolveLaunch(
        QString const& configValue,
        QString const& url,
        QVector<BrowserCandidate> const& cachedCandidates,
        DiscoveryEnv const& env);
};

}
