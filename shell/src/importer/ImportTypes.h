#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>

namespace Ravel {

struct ImportLimits {
    static constexpr qint64 kMaxJsonBytes = 32LL * 1024 * 1024;
    static constexpr qint64 kMaxHtmlBytes = 32LL * 1024 * 1024;
    static constexpr qint64 kMaxLocalStateBytes = 4LL * 1024 * 1024;
    static constexpr qint64 kMaxPreferencesBytes = 8LL * 1024 * 1024;
    static constexpr qint64 kMaxIniBytes = 256LL * 1024;
    static constexpr qint64 kMaxPlacesBytes = 256LL * 1024 * 1024;
    static constexpr qint64 kMaxPlacesWalBytes = 64LL * 1024 * 1024;
    static constexpr int kMaxParsedNodes = 20000;
    static constexpr int kMaxImportedItems = 2000;
    static constexpr int kMaxImportedFolders = 200;
    static constexpr int kMaxImportedEssentials = 12;
    static constexpr int kMaxDepth = 16;
    static constexpr int kMaxUrlChars = 8192;
    static constexpr int kMaxTitleChars = 200;
    static constexpr int kMaxFolderNameChars = 80;
    static constexpr int kMaxProfilesPerRoot = 32;
    static constexpr qint64 kDiscoveryDeadlineMs = 3000;
    static constexpr qint64 kParseDeadlineMs = 10000;
    static constexpr qint64 kSnapshotDeadlineMs = 15000;
};

using CancelToken = std::shared_ptr<std::atomic_bool>;
using ImportProbeHook = std::function<void(QString const&)>;

inline CancelToken makeCancelToken()
{
    return std::make_shared<std::atomic_bool>(false);
}

inline bool isCancelled(CancelToken const& token)
{
    return token && token->load(std::memory_order_relaxed);
}

struct ImportEnv {
    QString home;       // $HOME
    QString configHome; // $XDG_CONFIG_HOME or home + "/.config"
    QString cacheHome;  // $XDG_CACHE_HOME or home + "/.cache"
    QString dataHome;   // $XDG_DATA_HOME or home + "/.local/share"
    QString root;       // optional containment root: when non-empty, every resolved path must stay inside root + '/'
};

enum class ImportProfileKind {
    Chromium,
    Firefox,
    Html,
    ArdiaSession,
};

inline QString importProfileKindToString(ImportProfileKind kind)
{
    switch (kind) {
    case ImportProfileKind::Chromium:
        return QStringLiteral("chromium");
    case ImportProfileKind::Firefox:
        return QStringLiteral("firefox");
    case ImportProfileKind::Html:
        return QStringLiteral("html");
    case ImportProfileKind::ArdiaSession:
        return QStringLiteral("ardia-session");
    }
    return QStringLiteral("chromium");
}

struct ImportProfile {
    QString sourceId;       // e.g. "brave:/abs/root:Default"
    QString browserId;      // e.g. "brave", "firefox", "html"
    QString browserName;    // e.g. "Brave", "Firefox", "bookmarks.html"
    QString profileDirName; // e.g. "Default", "m6u340vr.default-release"
    QString profileName;    // e.g. "Default profile", "Personal"
    QString packaging;      // "", "Flatpak", "Snap", "Beta", "Dev", "Nightly", "Snapshot"
    ImportProfileKind kind { ImportProfileKind::Chromium };
    QString rootPath;
    QString profilePath;
    QString bookmarksPath;        // Bookmarks JSON, places.sqlite, or HTML file
    QString accountBookmarksPath; // optional Chromium AccountBookmarks
    QString preferencesPath;      // optional Chromium Preferences
    bool isDefault { false };
    QString disabledReason;
};

struct ImportCounts {
    int folders { 0 };
    int bookmarks { 0 };
    int pinned { 0 };
    int essentials { 0 };
    int openTabs { 0 };
    int skippedUnsafe { 0 };
    int skippedCredentialed { 0 };
    int skippedTooDeep { 0 };
    int skippedOverLimit { 0 };
    bool truncated { false };
    bool walFallbackUsed { false };
};

struct ImportNode {
    enum class Kind {
        Folder,
        Bookmark,
    };

    Kind kind { Kind::Bookmark };
    QString title;
    QString url;
    QVector<ImportNode> children;
};

struct ImportTree {
    QString sourceId;
    QString browserName;
    QString profileName;
    ImportProfileKind kind { ImportProfileKind::Chromium };
    ImportNode toolbar { ImportNode::Kind::Folder, {}, {}, {} };
    ImportNode other { ImportNode::Kind::Folder, {}, {}, {} };
    ImportNode menu { ImportNode::Kind::Folder, {}, {}, {} };
    ImportNode mobile { ImportNode::Kind::Folder, {}, {}, {} };
    QStringList pinnedTabUrls;
    QVector<ImportNode> essentials;
    QVector<ImportNode> openTabs;
    ImportCounts counts;
    QString error;
    bool cancelled { false };
    bool timedOut { false };
};

struct ImportPlanFolder {
    QString key;       // planner-local id
    QString name;      // sanitized folder name
    QString parentKey; // empty for top-level folder
    bool forcePinned { false };
};

struct ImportPlanItem {
    QString url;
    QString title;
    QString folderKey; // empty for loose top-level item
    bool forcePinned { false };
    bool isEssential { false };
    bool forceToday { false };
};

struct ImportPlan {
    QVector<ImportPlanFolder> folders;
    QVector<ImportPlanItem> items;
    ImportCounts counts;
};

} // namespace Ravel
