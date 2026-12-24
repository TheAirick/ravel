#pragma once

#include "palette/LauncherDiscovery.h"

#include <QJsonArray>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

Q_MOC_INCLUDE("config/FallbackLauncher.h")
Q_MOC_INCLUDE("config/RavelConfig.h")
Q_MOC_INCLUDE("lifecycle/TabLifecycleManager.h")
Q_MOC_INCLUDE("model/HistoryStore.h")
Q_MOC_INCLUDE("model/TabManager.h")
Q_MOC_INCLUDE("model/WorkspacesModel.h")

namespace Ravel {

class FallbackLauncher;
class HistoryStore;
class RavelConfig;
class TabLifecycleManager;
class TabManager;
class WorkspacesModel;

struct PaletteItemResult {
    QString id;
    QString kind; // "tab" | "history" | "space" | "archive" | "action"; QML rows also "search" | "navigate"
    QString title;
    QString subtitle;
    QString workspace;
    QString workspaceAccent;
    QString favicon;
    QString shortcut;
    QStringList badges;
    int score { 0 };
    // Tabs only: why a tab due to unload stays loaded ("still loading", ...), else empty.
    QString keptLoaded {};
    QString unloadedReason {};
    bool isActive { false };
    bool isPinned { false };
    bool isEssential { false };
    bool isAsleep { false };

    QVariantMap toVariantMap() const;
    QJsonObject toJsonObject() const;
};

// Shared live search & action execution engine powering both the built-in Ctrl+K
// CommandPalette and the sub-10ms OS Palette Provider Unix socket (`palette.sock`).
class PaletteProvider : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QVariantList detectedLaunchers READ detectedLaunchers NOTIFY launchersChanged)
    Q_PROPERTY(QString topDetectedLauncherId READ topDetectedLauncherId NOTIFY launchersChanged)
    Q_PROPERTY(QString topDetectedLauncherName READ topDetectedLauncherName NOTIFY launchersChanged)
    Q_PROPERTY(QString effectivePaletteProvider READ effectivePaletteProvider NOTIFY stateChanged)
    Q_PROPERTY(bool builtinPaletteActive READ builtinPaletteActive NOTIFY stateChanged)
    Q_PROPERTY(QString activeLauncherCommand READ activeLauncherCommand NOTIFY stateChanged)
    Q_PROPERTY(QString activeLauncherName READ activeLauncherName NOTIFY stateChanged)

public:
    static constexpr int kDefaultSearchLimit = 40;
    static constexpr int kMaxSearchLimit = 200;

    // Non-default constructor ensures Qt6 QML_SINGLETON always routes via create() -> instance().
    explicit PaletteProvider(bool standaloneForTesting, QObject* parent = nullptr);
    ~PaletteProvider() override = default;

    static PaletteProvider* instance();
    static PaletteProvider* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    Q_INVOKABLE void bind(
        Ravel::TabManager* tabManager,
        Ravel::RavelConfig* config = nullptr,
        Ravel::TabLifecycleManager* lifecycleManager = nullptr,
        Ravel::FallbackLauncher* fallbackLauncher = nullptr,
        Ravel::WorkspacesModel* workspacesModel = nullptr,
        Ravel::HistoryStore* historyStore = nullptr);

    QVariantList detectedLaunchers() const;
    QVector<DetectedLauncher> const& detectedLauncherList() const { return m_detectedLaunchers; }
    QString topDetectedLauncherId() const;
    QString topDetectedLauncherName() const;
    QString effectivePaletteProvider() const;
    bool builtinPaletteActive() const;
    QString activeLauncherCommand() const;
    QString activeLauncherName() const;

    Q_INVOKABLE void refreshLaunchers();
    Q_INVOKABLE QString displayNameForProvider(QString const& providerId) const;

    // Fast in-memory fuzzy search across open tabs, Spaces, archived tabs, and allow-listed actions.
    // `forSocket`: results for palette.sock (any local process), see searchJson().
    QVector<PaletteItemResult> searchItems(
        QString const& query = QString(),
        QString const& kind = QStringLiteral("all"),
        int limit = kDefaultSearchLimit,
        bool forSocket = false) const;
    Q_INVOKABLE QVariantList search(
        QString const& query = QString(),
        QString const& kind = QStringLiteral("all"),
        int limit = kDefaultSearchLimit) const;
    Q_INVOKABLE QVariantMap buildWebSearchItem(QString const& query) const;
    // RAV-223: the "Go to theverge.com" row for typed text that is, or could be, an address; empty
    // for anything else. `isAddress` in it: true goes above the search row, false below it.
    // Opened with TabManager::openTypedAddress(), never through execute().
    Q_INVOKABLE QVariantMap buildGoToItem(QString const& query) const;
    // The "Switch to tab" row for a tab (not the one you're on) already on that exact address, or empty.
    Q_INVOKABLE QVariantMap openTabItemForAddress(QString const& query) const;
    Q_INVOKABLE QVariantList searchCommandPalette(
        QString const& query = QString(),
        QString const& kind = QStringLiteral("all"),
        int limit = kDefaultSearchLimit) const;
    // palette.sock results (RAV-57 M5/L2): nothing from Sandboxed Spaces (nor anything at all with
    // the launcher switch off), and every text field cleaned of control and bidi-override
    // characters and capped, so a page title can't spoof a launcher. Titles and addresses only:
    // palette.sock never returns page content.
    QJsonArray searchJson(
        QString const& query = QString(),
        QString const& kind = QStringLiteral("all"),
        int limit = kDefaultSearchLimit) const;

    // palette_exec from palette.sock: execute() plus the same Space rules as searchJson(); also
    // refuses action:open-fallback while a Sandboxed tab is active.
    QVariantMap executeFromSocket(QString const& itemId);

    // True when palette.sock must not show or act on this Space.
    bool isWorkspaceHiddenFromSocket(QString const& workspaceId) const;

    static constexpr int kMaxSocketTextChars = 300;
    static QString sanitizeSocketText(QString const& text, int maxChars = kMaxSocketTextChars);

    // Validates and executes an allow-listed palette item ID (`tab:<id>`, `space:<id>`,
    // `archive:<id>`, `action:<slug>`). Never executes arbitrary URLs or shell commands.
    Q_INVOKABLE QVariantMap execute(QString const& itemId);

    static bool isValidKindFilter(QString const& kind);
    static QString normalizeKindFilter(QString const& kind);
    static bool isAllowedActionSlug(QString const& slug);
    // score_text_match() (model/TextMatch.h).
    static int scoreFuzzyMatch(QString const& queryLower, QString const& candidate);

    void setLauncherSearchDirsForTesting(QStringList const& pathDirs, QStringList const& dataDirs = {});
    void setHistoryStoreForTesting(HistoryStore* store);
    void clearTestingOverrides();

signals:
    void launchersChanged();
    void stateChanged();
    void newTabRequested();
    void openSettingsRequested(QString const& section);
    void openPeekRequested();
    void showMiniRavelRequested(int id);
    void openMiniRavelsAsTabsRequested();
    void closeMiniRavelsRequested();
    void toggleSidebarRequested();
    void openArchiveRequested();
    void newSpaceRequested();
    void organizeSpacesRequested();
    void moveActiveTabToSpaceRequested();
    void openFallbackRequested();
    void openSiteControlsRequested();
    void raiseMainWindowRequested();

private:
    RavelConfig* effectiveConfig() const;
    HistoryStore* effectiveHistoryStore() const;
    void syncTopLauncherToConfig();

    QPointer<TabManager> m_tabManager;
    QPointer<RavelConfig> m_configOverride;
    QPointer<TabLifecycleManager> m_lifecycleManager;
    QPointer<FallbackLauncher> m_fallbackLauncher;
    QPointer<WorkspacesModel> m_workspacesModel;
    QPointer<HistoryStore> m_historyStore;
    QMetaObject::Connection m_configConn;

    bool m_hasTestSearchDirs { false };
    QStringList m_testPathDirs;
    QStringList m_testDataDirs;
    QVector<DetectedLauncher> m_detectedLaunchers;
};

}
