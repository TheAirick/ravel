#pragma once

#include "model/AgentMode.h"

#include "lifecycle/DiscardSnapshot.h"
#include "lifecycle/SleepPolicy.h"
#include "model/SplitLayout.h"
#include "model/StableList.h"

#include "credentials/CredentialManager.h"
#include "credentials/CredentialTypes.h"
#include "importer/ImportTypes.h"

#include <QAbstractListModel>
#include <QClipboard>
#include <QColor>
#include <QHash>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QQmlEngine>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>

Q_MOC_INCLUDE("config/RavelConfig.h")
Q_MOC_INCLUDE("engine/RavelWebViewItem.h")

namespace WebView {
class ViewImplementation;
}

namespace Ravel {

class RavelConfig;
class RavelWebViewItem;
class ReaderArticleModel;
class SessionWriter;
struct SessionSnapshot;
struct HeldLinkNavigation;

struct StartPageShortcut {
    QString url;
    QString title;
    QString faviconSource;
};

struct WorkspaceEntry {
    QString id;
    QString name;
    QString icon;
    QColor accent;
    int lastActiveTabId { -1 };
    QString profileKey;
    // RAV-67: custom Start Page shortcut tiles stored per Space and persisted in session.json.
    QVector<StartPageShortcut> startPageShortcuts;
};

struct TabStackEntry {
    QString id;
    QString name { QStringLiteral("Stack") };
    bool isEssential { false };
    QString workspaceId;
    int mruTabId { -1 };
    QVector<int> memberTabIds;
};

struct ArchivedTabEntry {
    QString archiveId;
    QString title;
    QString url;
    QString faviconSource;
    QString groupId;
    QString workspaceId;
    qint64 archivedAtMs { 0 };
    int originalTodayOrder { 0 };
    // RAV-57: archived from a Sandboxed Space. Kept with the entry (and in session.json) so it
    // stays hidden from palette.sock even if its Space later goes away or changes.
    bool sandboxed { false };
    QString sessionJar { QStringLiteral("shared") };
};

struct TabGroupEntry {
    QString id;
    QString name;
    QColor color;
    bool isPinned { false };
    bool isExpanded { true };
    QString parentGroupId;
    QString workspaceId { QStringLiteral("default") };
    QString viewMode { QStringLiteral("list") }; // RAV-43: "list" | "grid"
    // RAV-48: the folder's sleep level ("" = use default) and Unload-after time ("" = kind's time).
    // Stored with the folder in session.json so it follows renames, moves and restarts.
    QString sleepLevel;
    QString sleepUnloadAfter;
    // RAV-4: tab IDs kept visible under this folder while collapsed (persisted in session.json).
    QVector<int> collapsedKeptTabIds;
    std::optional<AgentMode> agentMode;
};

// RAV-43: strict normalizer shared by the invokable and session restore.
inline QString normalizeGroupViewMode(QString const& raw, bool* okOut = nullptr)
{
    QString const v = raw.trimmed().toLower();
    bool const ok = (v == QLatin1String("list") || v == QLatin1String("grid"));
    if (okOut)
        *okOut = ok;
    return v == QLatin1String("grid") ? QStringLiteral("grid") : QStringLiteral("list");
}

// The pages and where they stand (SplitLayout), and where the split itself lives.
struct SplitGroupEntry : SplitLayout {
    QString id;
    QString workspaceId { QStringLiteral("default") };
    bool isPinned { false };
    QString groupId;
};

enum class LifecycleState {
    Active,
    Awake,
    Frozen,
    Discarded,
    // RAV-48: running in its own scope at low CPU priority, memory squeezed (sleep level Doze).
    Dozing,
};

inline QString lifecycleStateToString(LifecycleState state)
{
    switch (state) {
    case LifecycleState::Active:
        return QStringLiteral("active");
    case LifecycleState::Awake:
        return QStringLiteral("awake");
    case LifecycleState::Frozen:
        return QStringLiteral("frozen");
    case LifecycleState::Discarded:
        return QStringLiteral("discarded");
    case LifecycleState::Dozing:
        return QStringLiteral("dozing");
    }
    return QStringLiteral("awake");
}

// RAV-51 §3.2: one Settings page visit in a Settings tab's own back/forward history.
struct SettingsHistoryEntry {
    QString url;
    qreal scrollY { 0.0 };
    QString query;
};

// RAV-309: a pinned tab that joined a split outside its place in Pinned, and how it gets back there.
struct SplitReturn {
    QString groupId;      // its pinned folder, or none
    QVector<int> above;   // the tabs above it there, nearest first
    // Where the split put it. When it is somewhere else by now the person moved it, and it stays there.
    QString workspaceId;
    bool nowPinned { false };
    QString nowGroupId;
};

struct TabEntry {
    int id { 0 };
    QString title;
    // RAV-239: the page the title names; empty means `url`. Runtime only.
    QString titleUrl;
    QString url;
    QString initialUrl;
    QString internalPage; // "" | "settings"
    bool skipStartPage { false };
    bool isLoading { false };
    qreal loadProgress { 0.0 };
    bool canGoBack { false };
    bool canGoForward { false };
    QString faviconSource;
    QColor themeColor;
    QString hoveredUrl;
    QString presentationMode { QStringLiteral("none") };
    bool isActive { false };
    bool isLoaded { true };
    bool explicitlyUnloaded { false };
    LifecycleState lifecycleState { LifecycleState::Awake };
    // Sticky restriction, never proof of access. Only the profile model owns admissions.
    bool automationUserOnly { false };
    QPointer<QObject> researchJob; // Live only. Never serialized or inferred from placement.
    quint64 automationGeneration { 0 };
    int automationHandle { -1 };
    int pausedAutomationHandle { -1 }; // Only for explaining a pause, never grants access.
    quint64 releasedGeneration { 0 }; // The admission an assistant had when the page became the person's.
    quint64 automationLoad { 0 }; // Bound to the admission that started this background load.
    quint64 automationDocument { 0 };
    // Its address left the site it was shared for. No assistant has it any more, but
    // their limits stay until the request for that address is decided.
    bool leavingSharedSite { false };
    bool automationWoke { false };
    bool agentActive { false };
    bool agentPaused { false };
    bool agentPausedForAttention { false };
    bool agentTakenOver { false };
    std::optional<AgentMode> agentModeOverride;
    std::optional<AgentPage> agentPage;
    PageRefresh agentPageRefresh { PageRefresh::None };
    bool agentOpened { false };
    bool agentLive { false };
    bool agentBusy { false };
    bool agentOpeningFullPage { false };
    bool agentModeAppliesNextPage { false };
    QString agentActivityStatus;
    QString agentAttention; // Session only, for Space access without a grant.
    bool unmuteWhenShown { false }; // An assistant's page is quiet until the person it now belongs to opens it.
    // RAV-146 / RAV-176: Agent tab marked "left for you" stays saved and asleep in its Space
    // until the user selects, pins, moves, or closes it.
    bool leftForUser { false };
    QString leftByAgent;
    // Strictly in-memory Stage-2 discard snapshot (NEVER written to session.json or disk).
    std::optional<DiscardSnapshot> discardSnapshot;
    bool isAudible { false };
    bool isMuted { false };
    bool isInPip { false };
    // RAV-192: the tab's own live page is on show in Mini Ravel. Runtime only, never saved: the tab
    // keeps its place in m_tabs, so a quit or crash brings it back exactly where it was.
    bool inMiniRavel { false };
    // RAV-305: a link that opened in a Mini Ravel of its own. It has no row in the sidebar, only in the
    // list of open Mini Ravels, until it is opened as a tab. Saved, unlike `inMiniRavel`.
    bool miniRavelLink { false };
    // Its window can be seen, as far as the desktop tells. Out of sight, it sleeps like any other tab.
    bool miniRavelInSight { false };
    // The address the link asked for, before the site sent it elsewhere.
    QString miniRavelAddress;
    bool htmlFullscreen { false };
    bool recentlySpawned { false };
    // Monotonic activation stamp for strict recent-sort ordering.
    qint64 lastActivatedMs { 0 };
    // RAV-135: monotonic timestamp updated only when the user actually activates/uses the tab
    // (0 = never used, e.g. imported or background tabs). Persisted in session.json for palette MRU.
    qint64 lastUsedMs { 0 };
    // RAV-67: tracks explicit user visits separately from background tab creation (Decision #1 & #2).
    bool userVisited { false };
    qint64 lastVisitedMs { 0 };
    // Wall-clock timestamp (ms since epoch) when the tab entered background / last became idle (RAV-7).
    qint64 lastIdleSinceMs { 0 };
    // Wall-clock timestamp (ms since epoch) updated on create/activate for Today auto-archive (§4.4).
    qint64 lastActiveMs { 0 };
    bool isEssential { false };
    bool isPinned { false };
    // RAV-48: the tab's own sleep level ("" = use default) and Unload-after time (session.json).
    QString sleepLevel;
    QString sleepUnloadAfter;
    QString stackId;
    QString splitGroupId;
    std::optional<SplitReturn> splitReturn;
    QString groupId;
    QString workspaceId { QStringLiteral("default") };
    // Tracks smart middle-click spawn chains (Opus spec §4.2).
    int spawnedFromTabId { -1 };
    QPointer<RavelWebViewItem> webView;
    QVector<QMetaObject::Connection> connections;
    // In-memory Native Reader Mode state (RAV-45; NEVER serialized to session.json or disk).
    QString readerState { QStringLiteral("off") }; // "off" | "loading" | "on"
    QPointer<ReaderArticleModel> readerModel;
    QString readerUrlNoFragment;
    quint64 readerRequestSeq { 0 };
    QString readerUnavailableUrl;
    QString readerUnavailableReason;
    // RAV-67: active transient draft tab ("website" new_tab_page mode); never saved or added to closed tabs.
    bool isDraftTab { false };
    // RAV-51: per-tab Settings history (in memory only; session restore keeps just the URL).
    QVector<SettingsHistoryEntry> settingsHistory;
    int settingsHistoryIndex { -1 };
    // RAV-51: the live Settings page says Back stays on the page (clears its search, or returns
    // to the narrow page list). Runtime only; never saved.
    bool settingsLocalBack { false };
    // RAV-116: live per-tab zoom synced from engine/SitePrefsStore (not serialized to session.json).
    double zoomLevel { 1.0 };

    // RAV-192: an ordinary tab gives up its sidebar row while its page is in Mini Ravel. Pinned tabs
    // and Essentials are saved spots, so their row or tile stays.
    bool awayInMiniRavel() const { return inMiniRavel && !isEssential && !isPinned; }
};

// Multi-tab model and controller exposed to QML.
// Holds live tab state, Essentials, Stacks, Tab Groups, Workspaces, Auto-Archive,
// and coordinates one RavelWebViewItem per open tab.
class TabManager : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(int activeTabId READ activeTabId NOTIFY activeTabChanged)
    Q_PROPERTY(int activeIndex READ activeIndex NOTIFY activeTabChanged)
    Q_PROPERTY(QString activeTitle READ activeTitle NOTIFY activeTabStateChanged)
    Q_PROPERTY(QString activeUrl READ activeUrl NOTIFY activeTabStateChanged)
    Q_PROPERTY(QString activeInternalPage READ activeInternalPage NOTIFY activeTabStateChanged)
    Q_PROPERTY(bool activeIsLoaded READ activeIsLoaded NOTIFY activeTabStateChanged)
    Q_PROPERTY(bool activeIsLoading READ activeIsLoading NOTIFY activeTabStateChanged)
    Q_PROPERTY(qreal activeLoadProgress READ activeLoadProgress NOTIFY activeTabStateChanged)
    Q_PROPERTY(bool activeCanGoBack READ activeCanGoBack NOTIFY activeTabStateChanged)
    Q_PROPERTY(bool activeCanGoForward READ activeCanGoForward NOTIFY activeTabStateChanged)
    Q_PROPERTY(QString activeHoveredUrl READ activeHoveredUrl NOTIFY activeTabStateChanged)
    Q_PROPERTY(int activeHoveredTabId READ activeHoveredTabId NOTIFY activeTabStateChanged)
    Q_PROPERTY(QString activePresentationMode READ activePresentationMode NOTIFY activeTabStateChanged)
    Q_PROPERTY(bool activeHtmlFullscreen READ activeHtmlFullscreen NOTIFY activeHtmlFullscreenChanged)
    Q_PROPERTY(double activeZoomLevel READ activeZoomLevel NOTIFY activeTabStateChanged)
    Q_PROPERTY(QString activeReaderState READ activeReaderState NOTIFY activeTabStateChanged)
    Q_PROPERTY(bool activeReaderOn READ activeReaderOn NOTIFY activeTabStateChanged)
    Q_PROPERTY(int activeReaderMinutes READ activeReaderMinutes NOTIFY activeTabStateChanged)
    Q_PROPERTY(bool activeReaderAvailable READ activeReaderAvailable NOTIFY activeTabStateChanged)
    Q_PROPERTY(bool activeReaderUnavailableHere READ activeReaderUnavailableHere NOTIFY activeTabStateChanged)
    Q_PROPERTY(QString activeReaderUnavailableReason READ activeReaderUnavailableReason NOTIFY activeTabStateChanged)
    Q_PROPERTY(int activeFindMatchIndex READ activeFindMatchIndex NOTIFY activeTabStateChanged)
    Q_PROPERTY(int activeFindMatchCount READ activeFindMatchCount NOTIFY activeTabStateChanged)
    Q_PROPERTY(QString activeSplitGroupId READ activeSplitGroupId NOTIFY activeTabStateChanged)
    Q_PROPERTY(bool activeTabIsSplit READ activeTabIsSplit NOTIFY activeTabStateChanged)
    Q_PROPERTY(QVariantList activeSplitPanes READ activeSplitPanes NOTIFY activeSplitPanesChanged)
    Q_PROPERTY(QVariantList activeSplitPaneIds READ activeSplitPaneIds NOTIFY activeSplitPaneIdsChanged)
    Q_PROPERTY(Ravel::RavelWebViewItem* activeWebView READ activeWebView NOTIFY activeTabChanged)
    Q_PROPERTY(bool pinnedCollapsed READ pinnedCollapsed WRITE setPinnedCollapsed NOTIFY pinnedCollapsedChanged)
    Q_PROPERTY(int pinnedCount READ pinnedCount NOTIFY structureChanged)
    Q_PROPERTY(int todayCount READ todayCount NOTIFY structureChanged)
    Q_PROPERTY(QString todaySortMode READ todaySortMode NOTIFY structureChanged)

    // Workspaces / Spaces (§4.3)
    Q_PROPERTY(bool privateContext READ privateContext NOTIFY privateContextChanged)
    Q_PROPERTY(QString activeWorkspaceId READ activeWorkspaceId NOTIFY activeWorkspaceChanged)
    Q_PROPERTY(QString activeWorkspaceName READ activeWorkspaceName NOTIFY activeWorkspaceChanged)
    Q_PROPERTY(QColor activeWorkspaceAccent READ activeWorkspaceAccent NOTIFY activeWorkspaceChanged)
    Q_PROPERTY(int workspaceCount READ workspaceCount NOTIFY workspacesChanged)
    Q_PROPERTY(int activeWorkspaceIndex READ activeWorkspaceIndex NOTIFY activeWorkspaceChanged)
    Q_PROPERTY(quint64 sharingRevision READ sharingRevision NOTIFY automationSharingChanged)
    Q_PROPERTY(bool hasAutomationSpace READ hasAutomationSpace NOTIFY workspacesChanged)

    // Auto-Archive & Clear/Tidy Undo Notices (§4.4 & SidebarTray)
    Q_PROPERTY(int lastArchivedCount READ lastArchivedCount NOTIFY archiveNoticeChanged)
    Q_PROPERTY(QString lastArchiveReason READ lastArchiveReason NOTIFY archiveNoticeChanged)
    Q_PROPERTY(int archivedCount READ archivedCount NOTIFY archiveChanged)
    Q_PROPERTY(QString tidyNoticeText READ tidyNoticeText NOTIFY tidyNoticeChanged)
    Q_PROPERTY(bool hasTidyUndo READ hasTidyUndo NOTIFY tidyNoticeChanged)
    Q_PROPERTY(int closedTabCount READ closedTabCount NOTIFY closedTabsChanged)
    Q_PROPERTY(int closedTabsRevision READ closedTabsRevision NOTIFY closedTabsChanged)
    Q_PROPERTY(bool hasWorkspaceMoveUndo READ hasWorkspaceMoveUndo NOTIFY workspaceMoveUndoChanged)
    Q_PROPERTY(QString lastWorkspaceMoveKind READ lastWorkspaceMoveKind NOTIFY workspaceMoveUndoChanged)
    // RAV-67: Start Page & draft lifecycle state ("none" | "resting" | "draft" | "handoff")
    Q_PROPERTY(QString startPageState READ startPageState NOTIFY startPageStateChanged)
    Q_PROPERTY(int draftReturnTabId READ draftReturnTabId NOTIFY startPageStateChanged)
    Q_PROPERTY(bool quietResting READ quietResting NOTIFY startPageStateChanged)
    Q_PROPERTY(QString sessionNotice READ sessionNotice NOTIFY sessionNoticeChanged)
    Q_PROPERTY(bool sessionWriteProtected READ sessionWriteProtected NOTIFY sessionWriteProtectedChanged)
    // RAV-92: actual QGuiApplication::focusWindow() (unlike Window.active, does not propagate across transientParent).
    Q_PROPERTY(QObject* focusWindow READ focusWindow NOTIFY focusWindowChanged)
    // RAV-192: the tab whose live page Mini Ravel is showing, or -1.
    Q_PROPERTY(int miniRavelTabId READ miniRavelTabId NOTIFY miniRavelTabChanged)
    Q_PROPERTY(QVariantList miniRavels READ miniRavels NOTIFY miniRavelsChanged)
    Q_PROPERTY(int miniRavelCount READ miniRavelCount NOTIFY miniRavelsChanged)
    Q_PROPERTY(int miniRavelLimit READ miniRavelLimit CONSTANT)
    Q_PROPERTY(bool peekSupportsPrivate READ peekSupportsPrivate WRITE setPeekSupportsPrivate NOTIFY peekSupportsPrivateChanged)
    // RAV-304: Ravel was started by a link and only Mini Ravel is open; Main.qml sets it.
    Q_PROPERTY(bool onlyMiniRavel MEMBER m_onlyMiniRavel NOTIFY onlyMiniRavelChanged)

public:
    static constexpr int kMaxStackMembers = 12;
    static constexpr int kMaxSplitPanes = SplitLayout::kMaxPages;
    static constexpr qreal kMinSplitPaneRatio = SplitLayout::kMinRatio;
    static constexpr int kMaxClosedTabs = 25;
    static constexpr int kMaxStartPageShortcuts = 24;

    enum Roles {
        TabIdRole = Qt::UserRole + 1,
        TitleRole,
        UrlRole,
        InitialUrlRole,
        SkipStartPageRole,
        IsLoadingRole,
        LoadProgressRole,
        CanGoBackRole,
        CanGoForwardRole,
        FaviconSourceRole,
        ThemeColorRole,
        HoveredUrlRole,
        IsActiveRole,
        IsLoadedRole,
        IsAudibleRole,
        IsMutedRole,
        IsInPipRole,
        InMiniRavelRole,
        RecentlySpawnedRole,
        IsEssentialRole,
        IsPinnedRole,
        StackIdRole,
        SplitGroupIdRole,
        GroupIdRole,
        WorkspaceIdRole,
        WorkspaceProfileKeyRole,
        InternalPageRole,
        LifecycleStateRole,
        AgentActiveRole,
        AgentPausedRole,
        AgentOpenedRole,
        AgentLiveRole,
        LeftForUserRole,
        LeftByAgentRole,
        WorkspaceSandboxedRole,
        PaneIndexRole,
        ReaderStateRole,
        ReaderOnRole,
        IsDraftRole,
        ZoomLevelRole,
    };
    Q_ENUM(Roles)

    explicit TabManager(QObject* parent = nullptr);
    ~TabManager() override;

    int rowCount(QModelIndex const& parent = QModelIndex()) const override;
    QVariant data(QModelIndex const& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    int activeTabId() const { return m_activeTabId; }
    int activeIndex() const;
    QString activeTitle() const;
    QString activeUrl() const;
    QString activeInternalPage() const;
    bool activeIsLoaded() const;
    bool activeIsLoading() const;
    qreal activeLoadProgress() const;
    bool activeCanGoBack() const;
    bool activeCanGoForward() const;
    QString activeHoveredUrl() const;
    int activeHoveredTabId() const;
    QString activePresentationMode() const;
    bool activeHtmlFullscreen() const;
    double activeZoomLevel() const;
    QString activeReaderState() const;
    bool activeReaderOn() const;
    int activeReaderMinutes() const;
    bool activeReaderAvailable() const;
    bool activeReaderUnavailableHere() const;
    QString activeReaderUnavailableReason() const;
    qint64 lastReaderParseMs() const { return m_lastReaderParseMs; }
    int activeFindMatchIndex() const;
    int activeFindMatchCount() const;
    QString activeSplitGroupId() const;
    bool activeTabIsSplit() const;
    QVariantList activeSplitPanes() const;
    QVariantList activeSplitPaneIds() const;
    int paneIndexForTab(int tabId) const;
    RavelWebViewItem* activeWebView() const;

    bool pinnedCollapsed() const { return m_pinnedCollapsed; }
    void setPinnedCollapsed(bool collapsed);
    Q_INVOKABLE void togglePinnedCollapsed();

    int pinnedCount() const;
    int todayCount() const;
    QString todaySortMode() const { return m_todaySortMode; }
    QString currentWorkspaceId() const { return m_currentWorkspaceId; }
    QString activeWorkspaceId() const { return m_currentWorkspaceId; }
    QString activeWorkspaceName() const;
    QColor activeWorkspaceAccent() const;
    Q_INVOKABLE bool isWorkspaceSandboxed(QString const& workspaceId) const;
    bool canPromoteStagedNewTab(
        int sourceTabId,
        QString const& sourceSpaceId,
        bool isPrivate,
        RavelWebViewItem const* expectedSourceView = nullptr,
        std::optional<quint64> expectedSourceNavGen = std::nullopt) const;
    Q_INVOKABLE bool isAutomationWorkspace(QString const& workspaceId) const;
    Q_INVOKABLE bool isTabInSandboxedSpace(int tabId) const;
    bool privateContext() const { return isActiveContextSandboxed() || isAutomationWorkspace(m_currentWorkspaceId); }
    Q_INVOKABLE bool isActiveContextSandboxed() const;
    Q_INVOKABLE bool suggestionAllowed(QString const& id) const;
    Q_INVOKABLE QString workspaceIdForTab(int tabId) const;
    Q_INVOKABLE bool switchOnMiddleClick(int sourceTabId) const;
    Q_INVOKABLE QString defaultSharedWorkspaceId() const;
    bool isTabSandboxedSession(TabEntry const& tab) const;
    Q_INVOKABLE bool hasAnySandboxedSpace() const;
    // Someone asked to clear the Sandboxed logins: replaceSandboxLogins(), and the tabs archived in
    // Sandboxed Spaces are forgotten (RAV-282).
    Q_INVOKABLE void clearSandbox();
    Q_INVOKABLE bool clearBrowsingHistory();
    Q_INVOKABLE bool clearBrowsingData();
    Q_INVOKABLE bool forgetOrigin(QString const& address);
    // Starts a new private session. Every page of the old one moves to it, in tabs and in Mini Ravel, or
    // goes if its Space has none any more. The Archive stays: a changed setting can lead here too.
    void replaceSandboxLogins();
    // RAV-130: the agents' logins can only be kept while no other Space uses the private session.
    Q_INVOKABLE bool hasSandboxedSpaceBesidesAutomation() const;
    bool isStructureChangeActiveTabOnly() const { return m_structureChangeActiveTabOnly; }

    // Session-jar boundary helpers (RAV-47 §2.1)
    enum class SessionJar { Shared, PrivateSandbox, AutomationOwn };
    Q_INVOKABLE QString sessionJarForWorkspace(QString const& workspaceId) const;
    SessionJar jarFor(QString const& workspaceId, bool essential) const;
    SessionJar jarForTab(TabEntry const& t) const;
    Q_INVOKABLE int workspaceCount() const { return static_cast<int>(m_workspaces.size()); }
    int activeWorkspaceIndex() const;
    int lastArchivedCount() const { return static_cast<int>(m_lastArchivedIds.size()); }
    QString lastArchiveReason() const { return m_lastArchiveReason; }
    int archivedCount() const { return static_cast<int>(m_archivedTabs.size()); }
    QString tidyNoticeText() const { return m_tidyUndoState.summaryText; }
    bool hasTidyUndo() const { return !m_tidyUndoState.summaryText.isEmpty() && m_tidyUndoState.affectedCount > 0; }
    int closedTabCount() const { return static_cast<int>(m_closedTabs.size()); }
    int closedTabsRevision() const { return m_closedTabsRevision; }
    QString startPageState() const { return m_startPageState; }
    int draftReturnTabId() const { return m_draftReturnTabId; }
    bool quietResting() const { return m_quietResting; }

    Q_INVOKABLE int createTab(
        QString const& url = QString(),
        bool activate = true,
        int insertIndex = -1,
        bool skipStartPage = false,
        bool askedByPerson = false);
    Q_INVOKABLE int openProblemReport(QString const& url);
    Q_INVOKABLE int createTabInWorkspace(
        QString const& workspaceId,
        QString const& url = QString(),
        bool activate = true);
    Q_INVOKABLE int createAgentTab(
        QString const& workspaceId,
        QString const& url = QString(),
        bool leftForUser = false,
        QString const& leftByAgent = QString(),
        AgentMode start = AgentMode::Visual);
    Q_INVOKABLE bool leaveTabForUser(int tabId, QString const& agentName = QString());
    Q_INVOKABLE bool isTabLeftForUser(int tabId) const;
    Q_INVOKABLE QString tabLeftByAgent(int tabId) const;
    int leftForUserTabCount() const;
    static QString sanitizeAgentName(QString const& raw);
    Q_INVOKABLE bool copyTextToClipboard(QString const& text) const;
    Q_INVOKABLE void requestOpenInPeek(QString const& url = QString(), bool focusUrl = false);
    Q_INVOKABLE void requestOpenInPeekForSpace(
        QString const& url,
        bool focusUrl,
        QString const& workspaceId,
        bool isPrivate,
        bool fromEssential = false,
        bool askedByPerson = false);
    // Mini Ravel's next load is one the person asked for in Ravel itself (RAV-193).
    Q_INVOKABLE void expectPeekLoadAskedByPerson();
    // Opens a link the user clicked in a page, with the page's own navigation (RAV-189).
    void openLinkInPeek(
        QString const& url,
        std::shared_ptr<HeldLinkNavigation const> navigation,
        QString const& workspaceId,
        bool isPrivate,
        bool fromEssential, int sourceTabId);
    Q_INVOKABLE bool takePendingPeekFromEssential();
    Q_INVOKABLE void openInPeekFromSource(
        QString const& url,
        bool focusUrl = false,
        int sourceTabId = -1);
    // RAV-192: moving a tab's own live page into Mini Ravel and back (TabManagerMiniRavel.cpp).
    // The tab entry never leaves the model and its RavelWebViewItem is never recreated: only the
    // window that shows it changes, so nothing reloads.
    // The tab in the first Mini Ravel, the one that also shows the start page and links clicked in Ravel.
    int miniRavelTabId() const { return m_miniRavelTabId; }
    Q_INVOKABLE bool isTabInMiniRavel(int tabId) const { return m_miniRavelTabs.contains(tabId); }
    Q_INVOKABLE bool canMoveTabToMiniRavel(int tabId) const;
    // The user's "Open in Mini Ravel". MiniRavels.qml picks the window and calls hostTabInMiniRavel():
    // the first Mini Ravel while it shows no page, otherwise one made for this tab (`ownWindow`). No page
    // that is out already is sent back for it. False when there is no room.
    Q_INVOKABLE bool requestMoveTabToMiniRavel(int tabId);
    Q_INVOKABLE bool hostTabInMiniRavel(int tabId, bool ownWindow = false);
    // The first Mini Ravel is about to show the start page or Settings: its tab goes back to its own spot,
    // not shown, and a link gets another window.
    Q_INVOKABLE void returnMiniRavelTabQuietly();
    // The calls below are about the tab in the first Mini Ravel unless they name another.
    // "Open in <Space>". Live when the Space uses the same logins, otherwise a fresh load there.
    // Returns the tab now showing the page, or -1 while the page asks whether to leave the site.
    Q_INVOKABLE int openMiniRavelTabInSpace(QString const& workspaceId, int tabId = -1);
    // The same for a page that started in Mini Ravel: the page moves live into a new tab of the
    // Space, or returns -1 when it may not (different logins, crashed), and the caller loads fresh.
    Q_INVOKABLE int adoptMiniRavelPage(Ravel::RavelWebViewItem* view, QString const& workspaceId, bool activate = true);
    // Closing Mini Ravel: an ordinary tab closes (and can be reopened); a saved spot keeps its page.
    Q_INVOKABLE bool closeMiniRavelTab(int tabId = -1);
    // The Space, session and Essential state links from the page belong to.
    Q_INVOKABLE QVariantMap miniRavelTabContext(int tabId = -1) const;

    // RAV-305: all open Mini Ravels, the last used one first (TabManagerMiniRavelList.cpp). Each is a tab,
    // except a page that a link clicked in Ravel opened: that one has the id kMiniRavelOwnPage.
    static constexpr int kMiniRavelOwnPage = 0;
    static constexpr int kMaxMiniRavels = 12;
    QVariantList miniRavels() const;
    int miniRavelCount() const;
    int miniRavelLimit() const { return kMaxMiniRavels; }
    // Link tabs start asleep and load when their window opens. -1 means a
    // non-web address; -2 means no slot available in the requested session.
    Q_INVOKABLE int openMiniRavelLink(QString const& url, QString const& space, bool isPrivate, bool fromRavel);
    Q_INVOKABLE void cancelPendingPeekNavigation();
    // The open Mini Ravel with this address in this Space and login session, or -1.
    Q_INVOKABLE int miniRavelWithAddress(QString const& url, QString const& space, bool isPrivate) const;
    // The one to turn into a tab when there are too many, or -1 when there is room or each is needed.
    Q_INVOKABLE int miniRavelToMakeRoom() const;
    Q_INVOKABLE bool miniRavelIsNeeded(int id) const;
    Q_INVOKABLE bool miniRavelHasUnsentText(int id) const;
    Q_INVOKABLE void noteMiniRavelUsed(int id);
    Q_INVOKABLE void setMiniRavelInSight(int tabId, bool inSight);
    Q_INVOKABLE bool isMiniRavelInSight(int tabId) const;
    // Makes it an ordinary tab, in its Space and not shown. False when it isn't a tab yet.
    Q_INVOKABLE bool settleMiniRavel(int tabId);
    // The page that isn't a tab becomes one, live, in the same window, so it can sleep like the others.
    Q_INVOKABLE bool turnMiniRavelPageIntoTab();
    // A close returns the batch number for its toast, or zero if nothing can be
    // reopened. Undo returns IDs of awake pages that need their windows back.
    Q_INVOKABLE int closeMiniRavels(QList<int> const& tabIds);
    Q_INVOKABLE QList<int> undoCloseMiniRavels(int batch);
    // The page that isn't a tab goes away with the main window, but comes back as a sleeping row.
    Q_INVOKABLE void keepMiniRavelPageForRestart();
    // True when a page from (private) session `isPrivate` may move live into this Space.
    Q_INVOKABLE bool spaceSharesLogins(QString const& workspaceId, bool isPrivate) const;
    Q_INVOKABLE void registerPeekWebView(
        Ravel::RavelWebViewItem* view,
        QString const& workspaceId,
        bool isPrivate);
    Q_INVOKABLE void clearPeekWebView(Ravel::RavelWebViewItem* view = nullptr);
    bool peekSupportsPrivate() const { return m_peekSupportsPrivate; }
    Q_INVOKABLE void setPeekSupportsPrivate(bool supported);
    bool isTabAgentDriven(int tabId) const;
    bool maybeRouteCrossSiteLinkToPeek(
        int sourceTabId,
        QString const& targetUrl,
        std::shared_ptr<HeldLinkNavigation const> navigation = nullptr);
    int openUrlFromPeek(
        QString const& url,
        bool activate,
        QString const& peekSpaceId,
        bool peekIsPrivate);
    // RAV-304: a page in Mini Ravel asks for a new tab while the main window isn't open. A tab there would
    // open unseen, so the page gets a Mini Ravel of its own, in that Space. (One that a page opens itself,
    // like a sign-in window, goes through createPopupTabInWorkspace.) False: the main window is open.
    Q_INVOKABLE bool openNewTabInMiniRavel(QString const& url, QString const& workspaceId);
    Q_INVOKABLE int openUrlFromSource(
        QString const& url,
        bool activate,
        int sourceTabId,
        bool skipStartPage = false,
        bool askedByPerson = false);
    Q_INVOKABLE int createTabInGroup(
        QString const& groupId,
        QString const& url = QString(),
        bool activate = true);
    Q_INVOKABLE int duplicateTab(int tabId);
    Q_INVOKABLE bool activateTab(int tabId);
    Q_INVOKABLE bool closeTab(int tabId);
    Q_INVOKABLE bool closeTabFromAgent(int tabId);
    Q_INVOKABLE bool requestCloseTab(int tabId);
    Q_INVOKABLE bool requestUnloadTab(int tabId);
    bool requestSleepDiscardCheck(int tabId, std::function<void()> onApproved);
    Q_INVOKABLE bool answerBeforeUnload(int tabId, bool leave);
    Q_INVOKABLE bool prepareWindowClose();
    bool prepareQuitForCallback(std::function<void()> onApproved, std::function<void()> onCancelled = nullptr);
    bool prepareQuitWithPeekForCallback(
        QObject* rootObject,
        std::function<void()> onApproved,
        std::function<void()> onCancelled = nullptr);
    void recoverFromFailedRestart();
    Q_INVOKABLE int reopenLastClosedTab();
    Q_INVOKABLE int reopenClosedTabAt(int closedIndex);
    Q_INVOKABLE QVariantList closedTabsForWorkspace(QString const& workspaceId = QString(), int limit = 4) const;
    void clearClosedTabsForTesting();
    Q_INVOKABLE void cycleNextTab();
    Q_INVOKABLE void cyclePreviousTab();

    // RAV-67: Calm Start Page, Draft lifecycle & per-Space Start Page shortcuts
    Q_INVOKABLE void beginDraft();
    Q_INVOKABLE void promoteRestingToDraft();
    Q_INVOKABLE int commitDraft(QString const& rawUrl);
    // RAV-223: "Go to" in the command palette. Opens the address in a new tab of this Space, in the
    // start page's place if that is showing. -1 if no tab was made (Settings, or another browser took it).
    Q_INVOKABLE int openTypedAddress(QString const& url);
    Q_INVOKABLE bool cancelDraft();
    Q_INVOKABLE void finishStartPageHandoff();
    Q_INVOKABLE void enterRestingStartPage(bool quiet = false);
    Q_INVOKABLE bool promoteDraftTab(int tabId);
    Q_INVOKABLE bool isTabAwake(int tabId) const;
    Q_INVOKABLE bool isTabInCollapsedFolder(int tabId) const;
    Q_INVOKABLE bool isTabVisibleInCollapsedFolder(int tabId) const;
    Q_INVOKABLE bool isTabVisibleInSidebar(int tabId) const;
    bool isTabVisibleInCollapsedFolder(TabEntry const& tab, QString const& collapsedModeOverride = {}) const;
    bool isTabVisibleInSidebar(TabEntry const& tab, QString const& collapsedModeOverride = {}) const;
    Q_INVOKABLE int pickNextTabId(
        QString const& workspaceId,
        QSet<int> const& exclude = {},
        int preferredSplitSiblingId = -1,
        QString const& forWindowKey = QStringLiteral("main"),
        bool allowEssentials = true,
        int immediatePreviousTabId = -1,
        int closingTabId = -1) const;
    void registerWindowActiveTab(QString const& windowKey, int tabId);
    void unregisterWindowActiveTab(QString const& windowKey);
    QSet<int> activeTabIdsInOtherWindows(QString const& forWindowKey) const;
    Q_INVOKABLE bool addStartPageShortcut(
        QString const& url,
        QString const& title = QString(),
        QString const& faviconSource = QString(),
        QString const& workspaceId = QString());
    Q_INVOKABLE bool addTabToStartPage(int tabId);
    Q_INVOKABLE bool removeStartPageShortcut(QString const& url, QString const& workspaceId = QString());
    Q_INVOKABLE bool isUrlOnStartPage(QString const& url, QString const& workspaceId = QString()) const;
    Q_INVOKABLE QVariantList startPageShortcutsForWorkspace(QString const& workspaceId = QString()) const;
    Q_INVOKABLE static QString formatClosedRelativeTime(qint64 closedAtMs, qint64 nowMs = 0);

    Q_INVOKABLE void navigateActive(QString const& rawUrl);
    Q_INVOKABLE void goBack();
    Q_INVOKABLE void goForward();
    Q_INVOKABLE void reload();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void exitActiveHtmlFullscreen();
    Q_INVOKABLE bool toggleReaderMode(int tabId);
    Q_INVOKABLE bool enterReaderMode(int tabId);
    Q_INVOKABLE void exitReaderMode(int tabId, QString const& cause = QStringLiteral("user"));
    Q_INVOKABLE QObject* readerArticleModel(int tabId) const;
    Q_INVOKABLE bool toggleReaderModeActive();
    void setReaderExtractHookForTesting(std::function<void(int tabId, std::function<void(QString)>)> hook);
    void setTabUrlForTesting(int tabId, QString const& url);
    void setTabPresentationForTesting(int tabId, QString const& title, QString const& faviconSource);
    void bumpTabNavigationGenerationForTesting(int tabId);
    Q_INVOKABLE double tabZoomLevel(int tabId) const;
    Q_INVOKABLE double zoomInTab(int tabId, QString const& source = QStringLiteral("shortcut"));
    Q_INVOKABLE double zoomOutTab(int tabId, QString const& source = QStringLiteral("shortcut"));
    Q_INVOKABLE double resetZoomForTab(int tabId, QString const& source = QStringLiteral("shortcut"));
    Q_INVOKABLE double zoomInActive(QString const& source = QStringLiteral("shortcut"));
    Q_INVOKABLE double zoomOutActive(QString const& source = QStringLiteral("shortcut"));
    Q_INVOKABLE double resetZoomActive(QString const& source = QStringLiteral("shortcut"));
    void syncTabZoomLevel(int tabId, double zoomLevel);
    Q_INVOKABLE void findInActivePage(QString const& query, bool caseSensitive = false);
    Q_INVOKABLE void findNextInActivePage();
    Q_INVOKABLE void findPreviousInActivePage();
    Q_INVOKABLE void endFindInActivePage();
    Q_INVOKABLE void endFindInTab(int tabId);
    Q_INVOKABLE bool copyActiveUrl() const;
    Q_INVOKABLE QString sanitizedClipboardAddress() const;
    Q_INVOKABLE QVariantMap prepareClipboardPaste(bool useSelection = false) const;
#ifdef RAVEL_UNIT_TESTS
    static QVariantMap prepareClipboardPasteWithReaderForTesting(
        bool useSelection,
        bool supportsSelection,
        std::function<QString(QClipboard::Mode)> const& reader);
#endif

    Q_INVOKABLE void setTabPinned(int tabId, bool pinned, bool confirmBoundary = false);
    Q_INVOKABLE void setTabGroup(int tabId, QString const& groupId);
    Q_INVOKABLE void setTabLoaded(int tabId, bool loaded);
    Q_INVOKABLE bool unloadTab(int tabId);
    // RAV-56: the one rule for "can this tab be unloaded by hand?" (loaded, and not a Ravel page
    // such as Settings). unloadTab() refuses exactly the tabs this says no to, and the sidebar's
    // − / × button reads it through SidebarListModel's canUnload role, so a tab that can't be
    // unloaded always shows the close ×.
    static bool canUnloadEntry(TabEntry const& tab) { return tab.isLoaded && tab.internalPage.isEmpty(); }
    Q_INVOKABLE bool canUnloadTab(int tabId) const;
    Q_INVOKABLE bool isTabUnloaded(int tabId) const;
    // Trusted browser controls only. No corresponding automation socket verbs.
    // A target is folder:<stable folder ID>, tab:<ID> or essential:<named member ID>.
    quint64 sharingRevision() const { return m_sharingRevision; }
    Q_INVOKABLE QVariantMap automationSummary(QString const& target) const;
    Q_INVOKABLE QVariantList automationShares(QString const& space) const;
    Q_INVOKABLE QVariantMap tabAutomationSummary(int tabId) const;
    Q_INVOKABLE bool grantAutomation(QString const& target, QString const& level, QString const& duration);
    Q_INVOKABLE bool manageAutomation(QString const& target, QString const& action, quint64 generation);
    Q_INVOKABLE bool moveTabIntoSharedFolder(int tabId, QString const& groupId, quint64 generation);
    // UI-only snapshots for consent and before-unload revalidation. Never an access decision.
    Q_INVOKABLE QVariantList sharingSelection(QString const& target, int dropTab = -1) const;
    Q_INVOKABLE bool requestArchiveResearchFolder(QString const& groupId);
    Q_SIGNAL void commentThreadRequested(QString threadId, int tabId);
    using CommentSummary = std::function<QVariantMap(QString const&, QString const&, QString const&, int)>;
    void setCommentSummaryProvider(CommentSummary provider);
    enum class AutomationAccess { Denied, Space, Read, Browse, Control };
    QString sharedAutomationOrigin(int tabId, quint64 admission) const;
    AutomationAccess effectiveTabAutomationPolicy(int tabId, QObject const* job = nullptr, bool initialNetwork = false, bool* paused = nullptr) const;
    bool beginSharedLoad(int id, quint64 admission);
    void endSharedLoad(int id, quint64 admission);
    void noteAutomationWake(int id);
    void noteSharedActivity(int id, QObject* job = nullptr);
    int finishSharedActivity(QSet<int> const& ids, QObject const* job);
    void trimSharedActivity(int id, QObject const* job, int maxRemainingMs = 2500);
    bool hasActiveSharedActivity(QString const& workspaceId) const;
    void setMemoryProvider(std::function<qint64(int)> provider) { m_tabPrivateBytes = std::move(provider); }
    Q_INVOKABLE QVariantMap folderUsage(QString const& groupId) const;
    // The folder backend supplies its own authenticated, lifetime-bound
    // job object. Never accept a job ID or an agent name as a credential.
    QString createResearchFolder(QString const& space, QString const& name, QObject* job, QString const& creator);
    bool ownsResearchFolder(QString const& groupId, QObject const* job) const;
    QString automationFolderHandle(QString const& groupId, QObject const* job, QString* level = nullptr) const;
    // Internal only. No QML, socket or command-line opt-in before negotiation.
    void enableAgentModes() { m_agentModesEnabled = true; }
    static int agentModeMaxBackingRank(AgentMode mode);
    AgentMode resolvedFolderAgentMode(QString const& spaceId, QString const& groupId) const;
    AgentMode resolvedAgentMode(int tabId) const;
    bool setTabAgentMode(int tabId, std::optional<AgentMode>);
    bool setFolderAgentMode(QString const&, std::optional<AgentMode>);
    Q_INVOKABLE QVariantMap tabAgentModeInfo(int tabId) const;
    Q_INVOKABLE QVariantMap folderAgentModeInfo(QString const& groupId) const;
    Q_INVOKABLE QVariantMap setTabAgentModeChoice(int tabId, QString const& modeName);
    Q_INVOKABLE QVariantMap setFolderAgentModeChoice(QString const& groupId, QString const& modeName);
    Q_INVOKABLE QVariantMap setSpaceAgentModeChoice(QString const& spaceKey, QString const& modeName);
    Q_INVOKABLE bool showFullPageForTab(int tabId);
    // RAV-581: how a sleeping or crashed tab may start for an assistant.
    // Lightweight never starts one. Research folder tabs keep their own page state.
    bool prepareAgentWake(int tabId, AgentMode mode);
    // A person (or an allowed presentation) sees this page: lift every limit
    // and fetch the pictures, fonts and media an Interactive page left out.
    void showAgentPageInFull(int tabId);
    // Starts the reload that owes, unless it would lose something.
    void refreshAgentPage(int tabId);
    void setFullPageCueMsForTesting(int ms) { m_fullPageCueMs = ms; }
    Q_INVOKABLE void setTabAgentActivityStatus(int tabId, QString const& status);
    AgentPage::Decision advanceAgentPage(int tabId, QObject* job, AgentPage::Signal,
        std::optional<AgentMode> callMode = std::nullopt);
    int createAgentFolderTab(QString const& groupId, QString const& handle, QObject* job, QString const& url,
        std::optional<AgentMode> mode = {}, AgentMode start = AgentMode::Visual);
    bool prepareAgentMode(int id, QObject* job, std::optional<AgentMode>);
    bool updateLightweightTabMetadata(int id, QObject* job, QString const& title, QString const& finalUrl);
    bool canParkAgentNavigation(int id) const;
    bool navigateParkedAgentTab(int id, QObject* job, QString const& url);
    // Gives a pick to the person. On failure the tab stays as it was and `reason` says why.
    bool handOffResearchTab(int id, QObject* job, quint64 grant, quint64 document, QString* reason = nullptr);
    // The assistant is done: its folders (or only `groupId`) and every tab in them
    // belong to the person. Returns how many folders changed hands.
    int releaseResearchFolders(QObject const* job, QString const& groupId = {});
    bool releaseResearchTab(int id, QObject const* job);
    bool automationRestricted(int tabId) const;
    void finishAutomationSession();
    // A page on its way out of its shared site: the request for it was answered, or the new page opened.
    void mainFrameDecided(int tabId, QString const& url);
    void leftPageCommitted(int tabId, QString const& url);
    void revokeAutomationShares(QString const& spaceId = {});
    Q_INVOKABLE void setTabAgentActive(int tabId, bool active);
    Q_INVOKABLE bool isTabAgentActive(int tabId) const;
    Q_INVOKABLE bool isTabAgentPaused(int tabId) const;
    Q_INVOKABLE bool isTabAgentTakenOver(int tabId) const;
    Q_INVOKABLE void setTabAgentOpened(int tabId, bool opened);
    Q_INVOKABLE bool isTabAgentOpened(int tabId) const;
    Q_INVOKABLE void setTabAgentLive(int tabId, bool live);
    Q_INVOKABLE bool isTabAgentLive(int tabId) const;
    Q_INVOKABLE void setTabAgentBusy(int tabId, bool busy);
    Q_INVOKABLE void pauseAgentOnTab(int tabId);
    void pauseAgentForAttention(int tabId);
    Q_INVOKABLE void resumeAgentOnTab(int tabId);
    Q_INVOKABLE void takeOverAgentTab(int tabId);
    Q_INVOKABLE void clearAgentTakeOver(int tabId);
    Q_INVOKABLE void clearAllAgentStates();
    Q_INVOKABLE QString tabLifecycleState(int tabId) const;
    // RAV-48 sleep levels. `level` is "always-awake" | "doze" | "freeze" | "unload", or "" to use
    // the default; `unloadAfter` is "<n>m|h|d" (1 minute to 7 days), only used with "unload".
    Q_INVOKABLE bool setTabSleepLevel(int tabId, QString const& level, QString const& unloadAfter = QString());
    Q_INVOKABLE QString tabSleepLevel(int tabId) const;
    Q_INVOKABLE QString tabSleepUnloadAfter(int tabId) const;
    Q_INVOKABLE bool setGroupSleepLevel(QString const& groupId, QString const& level, QString const& unloadAfter = QString());
    Q_INVOKABLE QString groupSleepLevel(QString const& groupId) const;
    // Everything SleepPolicy needs to know about a tab, except the notification flag and rules.
    SleepFacts sleepFactsForTab(int tabId) const;
    void setTabLifecycleState(int tabId, LifecycleState state);
    bool discardTabWithSnapshot(int tabId, DiscardSnapshot snapshot);
    void setBeforeTabWakeCallback(std::function<void(int tabId)> callback);
    Q_INVOKABLE bool isTabInActiveSplit(int tabId) const;
    Q_INVOKABLE bool isTabEssential(int tabId) const;
    Q_INVOKABLE bool isTabPinned(int tabId) const;
    Q_INVOKABLE bool isTabStacked(int tabId) const;
    Q_INVOKABLE bool toggleTabMuted(int tabId);
    Q_INVOKABLE bool setTabMuted(int tabId, bool muted);
    Q_INVOKABLE void setTabInPip(int tabId, bool inPip);
    Q_INVOKABLE Ravel::RavelWebViewItem* webViewForTab(int tabId) const;
    void setTabAudibleForTesting(int tabId, bool audible);
    void setTabHtmlFullscreenForTesting(int tabId, bool fullscreen);
    void setTabFaviconForTesting(int tabId, QString const& faviconSource, QColor const& themeColor = QColor());
    void setTabLastActiveMsForTesting(int tabId, qint64 lastActiveMs);
    void setTabLastActivatedMsForTesting(int tabId, qint64 lastActivatedMs);
    void setDiscardBlockersHookForTesting(std::function<quint32(int tabId)> hook);
#ifdef RAVEL_UNIT_TESTS
    struct CloseHooksForTesting {
        std::function<bool(int tabId)> isLiveWebTab;
        std::function<bool(int tabId)> needsBeforeUnloadCheck;
        std::function<void(int tabId)> requestClose;
        std::function<void(int tabId)> requestClosePreflight;
        std::function<void(int tabId)> requestCloseWithoutPrompting;
        std::function<void(int tabId, bool leave)> answerBeforeUnload;
        std::function<void(int tabId, bool reloadNow)> restoreDrainedTab;
    };
    void setCloseHooksForTesting(CloseHooksForTesting hooks);
#endif
    void setCloseTimeoutMsForTesting(int timeoutMs);
    void notifyBeforeUnloadRequestedForTesting(int tabId);
    void notifyEngineClosedForTesting(int tabId);
    void notifyPreflightCompletedForTesting(int tabId, bool approved);
    void notifyBeforeUnloadDismissedForTesting(int tabId);
    // RAV-48 "Wake now": a woken tab starts its hidden timer again, so it isn't put back to sleep
    // on the next sweep.
    void restartTabIdleTimer(int tabId, qint64 nowMs);
    // RAV-30: Play or PiP from the mini player, PiP, MPRIS or a media key wakes a sleeping tab
    // where it is, without showing it or switching Space: a frozen tab thaws, an unloaded one loads
    // again in its own view (its own Space's session, Sandboxed included) through smart resume.
    // Its hidden timer starts again. False for a closed tab or an internal page.
    Q_INVOKABLE bool wakeTabInBackground(int tabId);
    // The media position (seconds) an unloaded tab's smart-resume point holds, or -1 when the tab
    // is loaded or has none.
    double tabResumeMediaSeconds(int tabId) const;
    // Asks the unloaded tab's smart resume to play its media at the saved time (or not). `seq` comes
    // back in the page's window.__ravelPlayResult. False when the tab has no resume point left.
    bool setResumePlaybackOnRestore(int tabId, bool play, quint64 seq = 0);
    void setConfigForTesting(Ravel::RavelConfig* cfg);
    int previousVisitedTabIdForTesting() const { return m_previousVisitedTabId; }
    int hoveredPaneTabIdForTesting() const { return m_hoveredPaneTabId; }
    void setHoveredPaneTabIdForTesting(int tabId) { m_hoveredPaneTabId = tabId; }
    bool hasLastWorkspaceSandboxedForTesting(QString const& workspaceId) const
    {
        return m_lastWorkspaceSandboxed.contains(workspaceId);
    }
    bool lastWorkspaceSandboxedForTesting(QString const& workspaceId) const
    {
        return m_lastWorkspaceSandboxed.value(workspaceId, false);
    }

    // Essentials & Stacks (§2.5, §3.1–§3.6)
    Q_INVOKABLE void setTabEssential(int tabId, bool essential, bool confirmBoundary = false);
    Q_INVOKABLE bool promoteTabToEssentialAt(int tabId, int targetSlotIndex);
    Q_INVOKABLE QString stackTabs(int targetTabId, int draggedTabId);
    Q_INVOKABLE bool unstackTab(int tabId);
    Q_INVOKABLE bool unstackAll(QString const& stackId);
    Q_INVOKABLE bool renameStack(QString const& stackId, QString const& newName);
    Q_INVOKABLE bool closeStack(QString const& stackId);
    Q_INVOKABLE bool requestCloseStack(QString const& stackId);
    Q_INVOKABLE bool activateStack(QString const& stackId);
    Q_INVOKABLE QVariantList stackMembers(QString const& stackId) const;
    Q_INVOKABLE bool reorderEssentialSlot(int fromSlotIndex, int toSlotIndex);

    // Drag-and-drop moves & reordering (§3.6)
    Q_INVOKABLE bool moveTabToPinned(int tabId, int targetIndex = -1, QString const& workspaceId = QString());
    Q_INVOKABLE bool moveTabToToday(int tabId, int targetIndex = -1, QString const& workspaceId = QString());
    Q_INVOKABLE bool moveTabIntoGroup(int tabId, QString const& groupId);
    Q_INVOKABLE bool moveStackIntoGroup(QString const& stackId, QString const& groupId);
    Q_INVOKABLE bool reorderTabRelative(int draggedTabId, int targetTabId, bool insertAfter);
    Q_INVOKABLE bool reorderStackRelative(QString const& draggedStackId, int targetTabId, bool insertAfter);

    // Spaces: moving tabs & folders (RAV-47 §2.2)
    Q_INVOKABLE QVariantMap checkMoveToWorkspace(QString const& kind, QString const& id, QString const& workspaceId, QVariantMap const& options = {}) const;
    Q_INVOKABLE QVariantMap moveTabToWorkspace(int tabId, QString const& workspaceId, QVariantMap const& options = {});
    Q_INVOKABLE QVariantMap moveStackToWorkspace(QString const& stackId, QString const& workspaceId, QVariantMap const& options = {});
    Q_INVOKABLE QVariantMap moveSplitGroupToWorkspace(QString const& splitGroupId, QString const& workspaceId, QVariantMap const& options = {});
    Q_INVOKABLE QVariantMap moveGroupToWorkspace(QString const& groupId, QString const& workspaceId, QVariantMap const& options = {});
    Q_INVOKABLE bool openTabInSpace(int tabId);
    Q_INVOKABLE bool openStackInSpace(QString const& stackId);
    Q_INVOKABLE QVariantList moveDestinationsFor(QString const& kind, QString const& id) const;
    Q_INVOKABLE bool undoLastWorkspaceMove(bool confirmBoundary = false);
    Q_INVOKABLE void dismissWorkspaceMoveUndo();
    bool hasWorkspaceMoveUndo() const { return m_workspaceMoveUndo.valid; }
    QString lastWorkspaceMoveKind() const { return m_lastWorkspaceMoveKind; }
    Q_INVOKABLE QString groupWorkspaceId(QString const& groupId) const;
    Q_INVOKABLE QString workspaceNameForId(QString const& workspaceId) const;
    Q_INVOKABLE QColor workspaceAccentForId(QString const& workspaceId) const;
    Q_INVOKABLE int workspaceLastActiveTabId(QString const& workspaceId) const;
    Q_INVOKABLE int workspacePinnedCount(QString const& workspaceId) const;
    Q_INVOKABLE int workspaceTodayCount(QString const& workspaceId) const;
    Q_INVOKABLE int nonAutomationWorkspaceCount() const;

    // Multi-Pane Split View (RAV-29)
    Q_INVOKABLE QString splitTabs(int targetTabId, int draggedTabId, bool insertBefore = false, bool activate = true);
    Q_INVOKABLE int createSplitWithNewTab(int sourceTabId, QString const& url = QString(), bool activate = true, bool agentOpened = false,
        AgentMode start = AgentMode::Visual);
    Q_INVOKABLE bool setSplitPaneRatios(QString const& splitGroupId, QVariantList const& ratios, bool commitSession = true);
    // RAV-309: moves the gap between two pages that share a line, or between their two lines. `share` is
    // what the first gets of the two together. Any page of each side will do, so an unloaded page that
    // isn't on screen doesn't matter.
    Q_INVOKABLE bool resizeSplit(QString const& splitGroupId, int beforeTabId, int afterTabId, qreal share, bool commitSession = true);
    Q_INVOKABLE void commitSplitPaneRatios();
    Q_INVOKABLE bool resetSplitPaneRatios(QString const& splitGroupId);
    Q_INVOKABLE bool setSplitPaneOrder(QString const& splitGroupId, QVariantList const& tabIds);
    // One place "left", "right", "up" or "down"; false when no page is there.
    Q_INVOKABLE bool moveSplitPane(int tabId, QString const& side);
    Q_INVOKABLE bool tradeSplitPanes(int tabId, int otherTabId);
    // The two pages of a split of two.
    Q_INVOKABLE bool swapSplitPanes(QString const& splitGroupId);
    // RAV-309: a tab put next to a page, on its "left", "right", "top" or "bottom" side; one more page in
    // the split, or a page of it that moves. dropPreview() says what that would give, without doing it:
    // the pages on screen as in activeSplitPanes, or why it can't be: "full", "room", "essential",
    // "stack" (the page is in another one than the tab), or "no" for a tab that never goes there.
    // Joining a split may unpin a tab, take it out of its folder, or both.
    Q_INVOKABLE QString splitChanges(int targetTabId, int draggedTabId) const;
    Q_INVOKABLE QVariantMap dropPreview(int targetTabId, int draggedTabId, QString const& side) const;
    Q_INVOKABLE QString placeBesidePage(int targetTabId, int draggedTabId, QString const& side);
    Q_INVOKABLE QVariantList tradePreview(int tabId, int otherTabId) const;
    // Lays out two, three or four tabs of one Space as one split in the usual shape for that many: side
    // by side, one large with two beside it, or two by two in reading order. The first is in front.
    Q_INVOKABLE QString layOutTabs(QVariantList const& tabIds, bool activate = true);
    Q_INVOKABLE QVariantMap splitInfo(int tabId) const;
    Q_INVOKABLE bool unsplitTab(int tabId, bool keepInFront = false);
    Q_INVOKABLE bool closeSplitGroup(QString const& splitGroupId);
    Q_INVOKABLE bool requestCloseSplitGroup(QString const& splitGroupId);
    Q_INVOKABLE bool setSplitGroupPinned(QString const& splitGroupId, bool pinned);
    Q_INVOKABLE bool setSplitGroupFolder(QString const& splitGroupId, QString const& groupId);
    Q_INVOKABLE bool reorderSplitGroupRelative(QString const& draggedSplitGroupId, int targetTabId, bool insertAfter);
    Q_INVOKABLE void focusNextSplitPane();
    Q_INVOKABLE void focusPreviousSplitPane();

    // Workspaces / Spaces (§4.3)
    Q_INVOKABLE QString createWorkspace(
        QString const& name,
        QString const& icon = QString(),
        QColor const& accent = QColor());
    Q_INVOKABLE bool updateWorkspace(
        QString const& id,
        QString const& name,
        QString const& icon,
        QColor const& accent);
    Q_INVOKABLE bool deleteWorkspace(QString const& id);
    Q_INVOKABLE bool requestDeleteWorkspace(QString const& id);
    Q_INVOKABLE int workspaceVisibleIndex(QString const& workspaceId) const;
    Q_INVOKABLE bool moveWorkspace(QString const& workspaceId, int targetVisibleIndex);
    Q_INVOKABLE bool moveWorkspaceByDelta(QString const& workspaceId, int delta);
    Q_INVOKABLE bool switchWorkspace(QString const& id);
    Q_INVOKABLE bool switchWorkspaceByIndex(int index);
    Q_INVOKABLE void nextWorkspace();
    Q_INVOKABLE void previousWorkspace();
    Q_INVOKABLE QString profileKeyForWorkspace(QString const& workspaceId) const;
    Q_INVOKABLE bool spaceNeedsAttention(QString const& workspaceId) const;
    void setTabAttention(int tabId, QString const& reason);
    void setSpaceAttention(QString const& workspaceId, QString const& reason);
    void clearSpaceAttention(QString const& workspaceId);
    void setWorkspaceLastActiveTab(QString const& workspaceId, int tabId);
    bool hasAutomationSpace() const;
    Q_INVOKABLE bool isAutomationSpaceEffectivelyEnabled() const;
    Q_INVOKABLE int visibleWorkspaceCount() const;
    Q_INVOKABLE QString ensureAutomationSpace();
    Q_INVOKABLE void migrateLegacySpaceAutomationKeys();

    // Today Tab Auto-Archive (§4.4)
    Q_INVOKABLE int runAutoArchivePass(qint64 nowMs = -1);
    Q_INVOKABLE int undoLastArchive();
    Q_INVOKABLE int restoreArchivedTab(QString const& archiveId);
    Q_INVOKABLE bool forgetArchivedTab(QString const& archiveId);
    Q_INVOKABLE void dismissArchiveNotice();
    Q_INVOKABLE QVariantList archivedTabs(QString const& filterQuery = QString()) const;
    Q_INVOKABLE static qint64 archiveThresholdMsForSetting(QString const& archiveAfter);
    void computeArchiveWarning(TabEntry const& tab, qint64 nowMs, qreal& outFraction, int& outMinutesRemaining) const;

    // Tab Group registry (§2.6 & §4.1)
    Q_INVOKABLE QString createGroup(
        QString const& name,
        bool isPinned = false,
        QColor const& color = QColor(),
        QString const& parentGroupId = QString());
    Q_INVOKABLE bool renameGroup(QString const& groupId, QString const& newName);
    Q_INVOKABLE bool setGroupColor(QString const& groupId, QColor const& color);
    Q_INVOKABLE bool toggleGroupExpanded(QString const& groupId);
    Q_INVOKABLE bool setGroupExpanded(QString const& groupId, bool expanded);
    Q_INVOKABLE bool setGroupViewMode(QString const& groupId, QString const& mode);
    Q_INVOKABLE bool toggleGroupViewMode(QString const& groupId);
    Q_INVOKABLE QString groupViewMode(QString const& groupId) const;
    Q_INVOKABLE bool setGroupPinned(QString const& groupId, bool pinned);
    Q_INVOKABLE bool closeGroup(QString const& groupId);
    Q_INVOKABLE bool requestCloseGroup(QString const& groupId);
    Q_INVOKABLE QString addTabToNewGroup(int tabId, QString const& name = QString());
    Q_INVOKABLE QVariantList groupsForPicker(QString const& workspaceId = QString()) const;

    // Today section utilities (§2.8–§2.9)
    Q_INVOKABLE int clearTodayTabs();
    Q_INVOKABLE bool requestClearTodayTabs();
    Q_INVOKABLE void sortTodayTabs(QString const& mode);
    Q_INVOKABLE int tidyTodayTabs();
    Q_INVOKABLE int undoLastTidy();
    Q_INVOKABLE void dismissTidyNotice();

    Q_INVOKABLE int indexOfTab(int tabId) const;
    Q_INVOKABLE void attachWebView(int tabId, Ravel::RavelWebViewItem* view);
    Q_INVOKABLE void detachWebView(int tabId, Ravel::RavelWebViewItem* view);
    Q_INVOKABLE void bindToWebApplication();
    Q_INVOKABLE void focusActiveWebView();
    void fillAutofillCredential(
        int tabId,
        QString const& expectedOrigin,
        std::shared_ptr<CredentialSecret> secret,
        bool totpOnly,
        QString const& fieldKind,
        QString const& fieldToken,
        CredentialManager::FillDone done);

    // RAV-44 / RAV-46: Single-transaction deferred batch import (0 WebContent spawns)
    struct ImportApplyResult {
        QString batchId;
        int addedTabs { 0 };
        int addedEssentials { 0 };
        int addedPinnedTabs { 0 };
        int addedOpenTabs { 0 };
        int addedFolders { 0 };
        int mergedFolders { 0 };
        int skippedDuplicates { 0 };
        int skippedOverLimit { 0 };
        QVector<int> createdTabIds;
        QVector<int> createdEssentialTabIds;
        QStringList createdGroupIds;
    };
    ImportApplyResult applyImportPlan(
        QString const& workspaceId,
        bool pinned,
        QVector<ImportPlanFolder> const& folders,
        QVector<ImportPlanItem> const& items);
    bool undoImportBatch(QString const& batchId);
    QString findImportTargetGroup(
        QString const& workspaceId,
        QString const& parentGroupId,
        QString const& name,
        bool pinned) const;
    QSet<QString> importDedupKeysForWorkspace(QString const& workspaceId) const;

    // Automatic XDG session persistence with lazy background restore (§RAV-4)
    QJsonObject serializeSessionToJson() const;
    bool restoreSessionFromJson(QJsonObject const& root, bool deferAllTabs = false, bool allowNewerVersion = false);
    void setSessionPathForTesting(QString const& path);
    Q_INVOKABLE QString sessionPath() const;
    Q_INVOKABLE bool loadSession(bool deferAllTabs = false);
    Q_INVOKABLE bool saveSessionNow();
    QString sessionNotice() const { return m_sessionNotice; }
    Q_INVOKABLE void clearSessionNotice();
    bool sessionWriteProtected() const { return m_sessionWriteProtected; }
    QObject* focusWindow() const;
    // RAV-55: the debounced save. Snapshot on the GUI thread, encode + write + fsync on the
    // session writer's thread. Coalesces with a write already in flight.
    void saveSessionInBackground();
    // Blocks until background session writes have finished (tests and verify modes).
    Q_INVOKABLE bool waitForSessionWrites(int timeoutMs = 10000);
    // GUI-thread snapshot timings and writer counters (RAV-55 measurements and tests).
    Q_INVOKABLE QVariantMap sessionSaveStats() const;
    Q_INVOKABLE void setAutoSaveEnabled(bool enabled);
    Q_INVOKABLE bool isAutoSaveEnabled() const { return m_autoSaveEnabled; }
    // RAV-304: while only Mini Ravel is open, session.json is left exactly as it is. It is written again
    // once the main window opens (`leave` false), or before that when the saved tabs really changed (an
    // import from Mini Ravel's Settings, an agent's tab left for the user).
    Q_INVOKABLE void leaveSavedSessionAlone(bool leave);
    // Loads what a full start would have loaded, after a loadSession(deferAllTabs) that nothing followed.
    Q_INVOKABLE void loadActiveTabLeftAsleep();

    Q_INVOKABLE static QString displayHostForUrl(QString const& rawUrl);
    Q_INVOKABLE static bool isUrlInsecure(QString const& rawUrl);
    Q_INVOKABLE static QString internalPageForUrl(QString const& url);
    Q_INVOKABLE static QString internalSectionForUrl(QString const& url);
    Q_INVOKABLE static bool isInternalUrl(QString const& url);
    Q_INVOKABLE static bool isWebNavigableUrl(QString const& url);
    Q_INVOKABLE static QString normalizeInternalUrl(QString const& url);
    Q_INVOKABLE int openSettings(QString const& section = QString(), QString const& workspaceId = QString());
    Q_INVOKABLE bool toggleSettings(QString const& section = QString());
    Q_INVOKABLE void setInternalPageSection(int tabId, QString const& section);
    // RAV-51 §3.2–3.3: Settings routes and per-tab Settings history.
    Q_INVOKABLE static QString internalAnchorForUrl(QString const& url);
    Q_INVOKABLE static QString settingsUrlForRoute(QString const& route);
    Q_INVOKABLE static QStringList settingsPageSlugs();
    Q_INVOKABLE bool settingsNavigate(int tabId, QString const& route, bool push = true);
    Q_INVOKABLE bool settingsBack(int tabId);
    Q_INVOKABLE bool settingsForward(int tabId);
    Q_INVOKABLE bool settingsCanGoBack(int tabId) const;
    Q_INVOKABLE bool settingsCanGoForward(int tabId) const;
    Q_INVOKABLE int settingsHistoryLength(int tabId) const;
    Q_INVOKABLE int settingsHistoryIndex(int tabId) const;
    Q_INVOKABLE QVariantList settingsHistoryEntries(int tabId) const;
    Q_INVOKABLE void settingsSaveViewState(int tabId, qreal scrollY, QString const& query);
    Q_INVOKABLE void setSettingsLocalBack(int tabId, bool pending);
    Q_INVOKABLE QVariantMap settingsViewState(int tabId) const;
    static constexpr int kSettingsHistoryCap = 50;

    int tabIdForPageView(WebView::ViewImplementation const* pageView) const;
    bool isPeekWebView(RavelWebViewItem const* view) const;
    bool isPeekPageView(WebView::ViewImplementation const* pageView) const;
    QString resolvedPeekWorkspaceId() const;
    bool isPeekViewPrivate() const;
    void resolvePeekTargetForTab(int sourceTabId, QString& spaceIdOut, bool& isPrivateOut) const;
    int createPopupTabInWorkspace(QString const& workspaceId, bool activate);
    TabEntry const* tabAt(int index) const;
    TabEntry const* tabById(int tabId) const;
    StableList<TabEntry> const& tabs() const { return m_tabs; }
    QVector<ArchivedTabEntry> const& archivedTabEntries() const { return m_archivedTabs; }
    StableList<TabGroupEntry> const& groups() const { return m_groups; }
    TabGroupEntry const* groupById(QString const& groupId) const;
    StableList<TabStackEntry> const& stacks() const { return m_stacks; }
    TabStackEntry const* stackById(QString const& stackId) const;
    TabEntry const* representativeTabForStack(TabStackEntry const& stack) const;
    StableList<SplitGroupEntry> const& splitGroups() const { return m_splitGroups; }
    SplitGroupEntry const* splitGroupById(QString const& splitGroupId) const;
    QStringList const& essentialSlots() const { return m_essentialSlots; }
    StableList<WorkspaceEntry> const& workspaces() const { return m_workspaces; }
    WorkspaceEntry const* workspaceById(QString const& workspaceId) const;
    int workspaceTabCount(QString const& workspaceId) const;
    RavelConfig* effectiveConfig() const;

signals:
    void visualPicksReady(int count);
    void visualPicksNoticeReady(int count, QString const& folderId, QString const& folderName, int firstTabId);
    void countChanged();
    void activeTabChanged();
    void activeTabStateChanged();
    void activeHtmlFullscreenChanged();
    void tabZoomChanged(int tabId, double zoomLevel);
    void tabZoomActionCompleted(int tabId, double zoomLevel, QString const& source);
    void tabZoomResetRequested(int tabId, QString const& url, bool isPrivate);
    void activeSplitPanesChanged();
    void activeSplitPaneIdsChanged();
    void splitRatiosChanged();
    void pinnedCollapsedChanged();
    void structureChanged();
    void activeWorkspaceChanged();
    void privateContextChanged();
    void workspacesChanged();
    void workspaceDeleted(QString const& workspaceId);
    void workspaceLeftSandbox(QString const& workspaceId);
    void archiveNoticeChanged();
    void archiveChanged();
    void tidyNoticeChanged();
    void closedTabsChanged();
    void startPageStateChanged();
    void draftStarted();
    void draftFocusRequested();
    void draftCancelled();
    void startPageShortcutsChanged();
    void tabCreated(int tabId, bool activated);
    void tabClosed(int tabId);
    // RAV-192: Mini Ravel should take over this tab's live page (see hostTabInMiniRavel).
    void moveTabToMiniRavelRequested(int tabId);
    void miniRavelHostingStarting(int tabId);
    void miniRavelTabChanged();
    void miniRavelsChanged();
    void miniRavelRoomRequested();
    void miniRavelUndoEnded();
    void miniRavelSightChanged(int tabId);
    void miniRavelWindowOpened(QObject* window); // sent by MiniRavels.qml for each window it makes
    // The first Mini Ravel shows something else now, so this link needs a window of its own.
    void miniRavelNeedsWindow(int tabId);
    // A page in Mini Ravel opened this one, so it needs a window of its own.
    void miniRavelNewTabOpened(int tabId);
    void linkRoutedToMiniRavel(int sourceTabId);
    // Just before and just after the page leaves Mini Ravel. `how`: "shown" (now in the main
    // window), "quiet" (back in its spot, not shown) or "closed" (its tab is closing).
    void miniRavelTabLeaving(int tabId, QString const& how);
    void miniRavelTabLeft(int tabId, QString const& how);
    // The page in Mini Ravel needs the user (Leave site question, or the user asked for it again).
    void miniRavelRaiseRequested(int tabId);
    // Mini Ravel's own page is in a session its Space doesn't use any more (RAV-130).
    void miniRavelPageMustClose();
    void tabUnloaded(int tabId);
    void windowCloseApproved();
    void windowCloseCancelled();
    void bulkCloseCancelled();
    void beforeUnloadPromptShown(int tabId);
    void tabWebViewAttached(int tabId, Ravel::RavelWebViewItem* view);
    void tabWebViewDetaching(int tabId);
    void tabLifecycleStateChanged(int tabId, QString const& state);
    void sleepLevelsChanged();
    void automationAccessEnded(int tabId);
    void automationSharingChanged();
    void automationSharingEnded(QString target, QString name);
    void tabAgentActiveChanged(int tabId, bool active);
    void tabAgentPausedChanged(int tabId, bool paused);
    void tabAgentTakenOver(int tabId);
    void tabLeftForUserChanged(int tabId, bool leftForUser);
    void spaceAttentionChanged(QString const& workspaceId);
    void tabSpawnedInBackground(int tabId);
    void tabsImported(QString batchId, int count);
    void openInPeekRequested(QString const& url, bool focusUrl);
    void openInPeekForSpaceRequested(QString const& url, bool focusUrl, QString const& workspaceId, bool isPrivate);
    void peekSupportsPrivateChanged();
    void onlyMiniRavelChanged();
    void internalPageFocusRequested(int tabId);
    void problemReportOpened();
    void internalPageErrorToast(QString const& message);
    // Emitted right before a Settings tab's history moves so the page can save its scroll/search.
    void settingsHistoryAboutToMove(int tabId);
    // Sidebar Back / Alt+Left on a Settings tab whose page handles Back itself (settingsLocalBack).
    void settingsBackRequested(int tabId);
    void readerFocusRequested(int tabId);
    void readerUnavailable(int tabId, QString const& reason);
    void readerExited(int tabId, QString const& cause);
    void tabsMovedToWorkspace(QString const& workspaceId, QVariantList const& tabIds, QString const& title, bool crossedBoundary);
    void workspaceMoveUndoChanged();
    void sessionBoundaryUnloaded(int tabId, bool fromSandboxed);
    // RAV-54: Clear Sandbox replaced the private session; PrivateSessionKeeper drops the old one.
    void boundaryConfirmationRequested(QString const& operation, int tabId, QString const& destination);
    void browsingDataCleared();
    void browsingDataClearFinished(bool success);
    void privateSessionReset();
    // RAV-130: a settings change arrived and no tab has moved to its new session yet.
    void loginsPolicyAboutToApply();
    void sessionNoticeChanged();
    void sessionWriteProtectedChanged();
    // RAV-81: emitted when session.json is saved so SessionCookiesStore stays in step.
    void sessionSavedSync();
    void sessionSavedBackground();
    void focusWindowChanged();

private:
    bool m_agentModesEnabled { true };
    int m_fullPageCueMs { 15000 };
    struct CreateTabOptions {
        QString url;
        bool activate { true };
        int insertIndex { -1 };
        bool skipStartPage { false };
        bool isPinned { false };
        bool isEssential { false };
        bool isDraftTab { false };
        bool automationUserOnly { false };
        QPointer<QObject> folderJob;
        std::optional<AgentMode> requestedMode;
        QString folderHandle;
        // How far an assistant's new page may start. Lightweight stays asleep,
        // Smart and Interactive leave out pictures, fonts and media.
        AgentMode start { AgentMode::Visual };
        bool agentOpened { false };
        bool leftForUser { false };
        QString leftByAgent;
        bool startUnloaded { false };
        bool isMuted { false };
        QString groupId;
        QString workspaceId { QStringLiteral("default") };
        int spawnedFromTabId { -1 };
        bool recentlySpawned { false };
        bool askedByPerson { false }; // in Ravel itself, not in a page (RAV-193)
        QString titleOverride;
        QString faviconOverride;
        bool miniRavelLink { false }; // RAV-305
    };

    int createTabInternal(CreateTabOptions const& opts);
    bool admitNewFolderTab(TabEntry&, CreateTabOptions const&);
    void issueAutomationHandle(TabEntry&);
    void applyInternalPageDefaults(TabEntry& entry) const;
    void applySettingsHistoryUrl(int row, QString const& url);
    int findIndexById(int tabId) const;
    TabEntry* mutableTabById(int tabId);
    int findGroupIndexById(QString const& groupId) const;
    TabGroupEntry* mutableGroupById(QString const& groupId);
    int findStackIndexById(QString const& stackId) const;
    TabStackEntry* mutableStackById(QString const& stackId);
    int findSplitGroupIndexById(QString const& splitGroupId) const;
    SplitGroupEntry* mutableSplitGroupById(QString const& splitGroupId);
    int findWorkspaceIndexById(QString const& workspaceId) const;
    WorkspaceEntry* mutableWorkspaceById(QString const& workspaceId);
    qint64 nextActivationTimestamp();
    void disconnectTabConnections(TabEntry& entry);
    bool isLiveWebTab(TabEntry const& tab) const;
    bool needsBeforeUnloadCheckForTab(TabEntry const& tab) const;
    void focusTabForBeforeUnload(int tabId);
    void handleTabCloseRequested(int tabId);
    void handleTabBeforeUnloadRequested(int tabId);
    void handleTabBeforeUnloadAnswered(int tabId, bool leave);
    void handleTabBeforeUnloadDismissed(int tabId);
    void handleTabWebContentCrashed(int tabId);
    void cancelPendingTabCloseTimer(int tabId);
    void finishSmartDiscardCheck(int tabId, bool approved);
    void cancelSingleTabPendingCloses(QSet<int> const* filterIds = nullptr);
    void advanceQuitPreflight();
    void handleQuitPreflightResult(int tabId, quint64 generation, bool approved);
    void beginQuitDrain();
    void finishDrainedQuitTab(int tabId);
    void finishBatchClose();
    void onQuitTimeout();
    bool requestBulkClose(QVector<int> candidateTabIds, std::function<void()> commitAction);
    enum class BatchCloseKind {
        None,
        WindowClose,
        RestartCallback,
        BulkClose,
    };
    enum class BatchStartOutcome {
        NoLiveTabsImmediate,
        AsyncInFlight,
        CompletedSynchronously,
    };
    BatchStartOutcome startQuitOrRestartBatch(
        BatchCloseKind kind,
        std::function<void()> onApproved,
        std::function<void()> onCancelled);
    int clearTodayTabsByIds(QSet<int> const* onlyTabIds, int restoreActiveTabId = -1);
    void exitTabHtmlFullscreen(int tabId);
    static QString stripUrlFragment(QString const& rawUrl);
    static bool isSamePage(QString const& a, QString const& b);
    static QString urlOrigin(QString const& rawUrl);
    bool isReaderAvailableForTab(TabEntry const& tab, QString* unavailableCodeOut = nullptr) const;
    void clearReaderModelSilent(TabEntry& entry);
    void resetStaleReaderLoading(int tabId, quint64 requestSeq);
    void handleReaderExtractionResult(
        int tabId,
        quint64 requestSeq,
        quint64 navGenSnapshot,
        QString const& urlSnapshot,
        QString const& urlNoFragmentSnapshot,
        QString const& originSnapshot,
        RavelWebViewItem* viewSnapshot,
        QString const& rawJson);
    void syncTabFromWebView(int tabId, RavelWebViewItem* view);
    static QString titleFromWebView(TabEntry& tab, RavelWebViewItem const* view);
    void emitRowDataChanged(int row, QList<int> const& roles);
    QStringList visibleWorkspaceIds() const;
    int computeSpawnInsertIndex(
        int sourceTabId,
        QString& outGroupId,
        bool& outIsPinned,
        QString& outWorkspaceId) const;
    void removeTabFromStackInternal(int tabId, bool insertBesideInEssentials);
    void removeTabFromSplitInternal(int tabId);
    // The page of its split to show after `tabId`: the nearest one that is awake, or -1.
    int nearestAwakeSplitPage(int tabId) const;
    static bool splitReturnStands(TabEntry const& tab);
    std::optional<SplitReturn> splitReturnFor(int tabId, TabEntry const& target) const;
    // Every pinned tab that is no longer in the split it joined goes back to its place in Pinned. Runs on
    // structureChanged, before anyone else hears of it, so no way out of a split can be missed.
    void returnTabsFromSplits();
    void wakeSplitGroupPanes(QString const& splitGroupId);
    // The pages of a split that are awake, so on screen.
    SplitLayout shownSplitLayout(SplitLayout const& layout) const;
    QVariantList panesOnScreen(SplitLayout const& shown) const;
    QString splitRefusal(int targetTabId, int draggedTabId, bool leavesStack = false) const;
    // `wakePanes` is off for a split an assistant makes in the background: its sleeping pages wake when the person looks.
    QString joinSplit(int targetTabId, int draggedTabId, std::function<std::optional<SplitLayout>(SplitLayout const&)> const& place, bool activate,
        bool wakePanes = true);
    bool applySplitLayout(QString const& splitGroupId, SplitLayout const& next);
    void moveSplitRowsInOrder(QVector<int> const& order);
    void cycleTabBy(int delta);
    void cycleWorkspaceBy(int delta);
    void focusSplitPaneBy(int delta);
    bool moveTabToSection(int tabId, int targetIndex, QString const& workspaceId, bool pinned);
    void moveTabRowsBeside(QVector<int> const& ids, int anchorId, bool after);
    void moveTabRowBeside(int tabId, int otherTabId, bool after);
    SplitLayout frontLayout() const;
    bool isTabAwake(TabEntry const& tab) const;
    bool isTabInCollapsedFolder(TabEntry const& tab) const;
    TabGroupEntry const* outermostCollapsedAncestor(TabEntry const& tab) const;
    bool isTabInGroupSubtree(TabEntry const& tab, QString const& groupId) const;
    QVector<int> activeTabIdsInGroupSubtree(QString const& groupId) const;
    bool recordActiveTabInCollapsedAncestors(int tabId);
    void pruneCollapsedKeptTabs();
    void syncCollapsedKeptTabs();
    bool closeTabInternal(int tabId, bool quiet, int miniRavelUndo = 0);
    struct LentTab {
        int id;
        QString workspaceId;
        int order;
    };
    void removeTodayTabs(QVector<int> const& ids, QVector<ArchivedTabEntry>& entries, QVector<LentTab>& lentTabs, bool clearing);
    bool teardownAndRemoveClosingTab(int tabId);
    int createDraftWebsiteTab(QString const& url);
    int newTabInsertIndexForWorkspace(QString const& workspaceId) const;
    void removeUntouchedDraftTabs(int* adjustIndex = nullptr);
    void deactivateActiveTabInternal();
    // RAV-192: ends hosting; `how` is "shown" | "quiet" | "closed" (see miniRavelTabLeft).
    void endMiniRavelHosting(int tabId, QString const& how);
    void returnMiniRavelTab(int tabId);
    int createMiniRavelTab(QString const& url, QString const& workspaceId);
    void scheduleMiniRavelsChanged();
    bool hasMiniRavelOwnPage() const;
    bool admitMiniRavel();
    bool isTabInPrivateSession(int tabId) const;
    int openFreshFromMiniRavel(int tabId, QString const& workspaceId);
    void showNextAfterLeaving(int preferredSplitSiblingId = -1, QSet<int> const& exclude = {}, bool quiet = false);
    void unloadForSessionBoundary(int tabId);
    bool sameSpaceOrEssentialSource(TabEntry const& dragged, QString const& targetWs) const;
    QString createGroupInWorkspace(
        QString const& name,
        bool isPinned,
        QColor const& color,
        QString const& parentGroupId,
        QString const& workspaceId);

    struct MoveUnit {
        QVector<int> tabIds;
        QStringList groupIds;
        QStringList stackIds;
        QStringList splitGroupIds;
        QString sourceWorkspaceId;
        QString leadGroupId;
        QString kind;
        bool sourceEssential { false };
        bool isPinned { false };
        bool isGroupMove { false };
    };
    MoveUnit collectMoveUnit(QString const& kind, QString const& id) const;
    QVariantMap validateMoveToWorkspace(MoveUnit const& unit, QString const& dest, QVariantMap const& options, bool preflightOnly) const;
    QVariantMap applyWorkspaceMove(MoveUnit const& unit, QString const& dest, QVariantMap const& options);

    struct WorkspaceMoveUndoTab {
        int tabId { -1 };
        QString workspaceId;
        bool isPinned { false };
        QString groupId;
        QString stackId;
        QString splitGroupId;
        bool isEssential { false };
        int essentialSlotIndex { -1 };
        QString essentialSlotKey;
        int row { -1 };
        // Post-move fingerprint (I-1: refuse undo if mutated since move)
        QString postWorkspaceId;
        bool postIsPinned { false };
        QString postGroupId;
        QString postStackId;
        QString postSplitGroupId;
        bool postIsEssential { false };
    };
    struct WorkspaceMoveUndoGroup {
        QString groupId;
        QString workspaceId;
        QString parentGroupId;
        bool isPinned { false };
        int groupIndex { -1 };
        // Post-move fingerprint (I-1)
        QString postWorkspaceId;
        QString postParentGroupId;
        bool postIsPinned { false };
    };
    struct WorkspaceMoveUndoStack {
        TabStackEntry entry;
        // Post-move fingerprint (I-1)
        bool existedPostMove { true };
        QString postWorkspaceId;
        QVector<int> postMemberTabIds;
    };
    struct WorkspaceMoveUndoStackSibling {
        int tabId { -1 };
        QString prevStackId;
        QString postWorkspaceId;
        bool postIsPinned { false };
        QString postGroupId;
        QString postStackId;
        QString postSplitGroupId;
        bool postIsEssential { false };
        QString tempStandaloneEssentialKey;
    };
    struct WorkspaceMoveUndoSplit {
        QString splitGroupId;
        QString workspaceId;
        bool isPinned { false };
        QString groupId;
        // Post-move fingerprint (I-1)
        QString postWorkspaceId;
        bool postIsPinned { false };
        QString postGroupId;
        QVector<int> postPaneTabIds;
    };
    struct WorkspaceMoveUndoState {
        bool valid { false };
        QString sourceWorkspaceId;
        int sourcePrevLastActiveTabId { -1 };
        QString destWorkspaceId;
        int destPrevLastActiveTabId { -1 };
        bool crossedBoundary { false };
        QVector<WorkspaceMoveUndoTab> tabs;
        QVector<WorkspaceMoveUndoGroup> groups;
        QVector<WorkspaceMoveUndoStack> stacks;
        QVector<WorkspaceMoveUndoStackSibling> stackSiblings;
        QVector<WorkspaceMoveUndoSplit> splits;
        QHash<QString, QVector<int>> groupPrevCollapsedKept;
        QHash<QString, QString> archivedPrevWorkspace;
    };
    QVector<int> visibleTabOrderForActiveWorkspace() const;
    void connectConfigSignals();
    void seedWorkspacePolicySnapshot(WorkspaceEntry const& ws);
    void resetWorkspacePolicySnapshots();
    void syncAutomationSpaceState(bool createdOnEnableTransition);
    void scheduleSessionSave();
    void notifyBeforeTabWake(int tabId);
    enum class AgentReset { Claim, TakeOver, Clear };
    bool applyAgentModeChange(TabEntry& tab, QList<int>& ended);
    void forgetAgentPage(TabEntry& tab);
    void setParkedAddress(int row, QString const& url);
    void resetAgentState(int row, AgentReset mode, QList<int> roles = {});
    bool claimLeftForUserTabIfNeeded(int tabId, QList<int> roles = {});
    bool isProtectedFromAutoArchive(TabEntry const& tab, QString const& activeSplitId) const;
    static QString tidyGroupNameForHost(QString const& normalizedHost);

    struct TidyTabBackup {
        int tabId { -1 };
        bool wasPinned { false };
        QString prevGroupId;
        int prevIndex { -1 };
    };

    struct TidyUndoState {
        QString workspaceId;
        QVector<TidyTabBackup> tabBackups;
        QStringList createdGroupIds;
        QString prevSortMode;
        QString summaryText;
        int affectedCount { 0 };
    };

    // One closed tab, as Reopen Closed Tab needs it.
    struct ClosedTabRecord {
        QString url;
        QString title;
        QString faviconSource;
        QString workspaceId;
        QString groupId;
        QString stackId;
        QString stackName;
        int stackSiblingTabId { -1 };
        int stackMemberIndex { -1 };
        SplitLayout split; // the split it was a page of, with it
        int splitTabId { -1 }; // its number there
        std::optional<SplitReturn> splitReturn;
        bool isPinned { false };
        bool isEssential { false };
        bool sandboxed { false };
        QString sessionJar { QStringLiteral("shared") };
        int index { -1 };
        qint64 closedAtMs { 0 };
        // RAV-305: which closeMiniRavels() closed it (0 = none), and whether it was an awake link there.
        int miniRavelUndo { 0 };
        QString miniRavelUndoUrl; // cleared after ten seconds, never used by history
        bool miniRavelLink { false };
        bool wasLoaded { false };
    };

    // A folder that is gone, and where it was among the folders.
    struct RemovedFolder {
        TabGroupEntry folder;
        int index { -1 };
    };

    // One line in Recently Closed and one Ctrl+Shift+T: a tab, or a split, a stack (RAV-265) or a folder
    // with all its tabs (RAV-268) closed as a whole.
    struct ClosedTabsStep {
        enum class Kind { Tab, Split, Stack, Folder };
        Kind kind { Kind::Tab };
        // In pane or stack order, for a folder in sidebar order, never empty. They share a Space, so they
        // share its logins too.
        QVector<ClosedTabRecord> tabs;
        int shownIndex { 0 }; // which of them was in front
        SplitLayout layout; // of a split, with places in `tabs` for pages
        int essentialSlot { -1 };

        // Only for a folder: the folder itself first, then the ones inside it. A folder's
        // collapsedKeptTabIds, and every number in Inside, is a place in `tabs`.
        QVector<RemovedFolder> folders;
        struct Inside {
            QVector<int> tabs;
            QString stackId; // with its name and the tab last used in it
            QString stackName;
            int stackShown { -1 };
        };
        QVector<SplitLayout> splits;
        QVector<Inside> stacks;

        ClosedTabRecord const& first() const { return tabs.first(); }
    };

    int reopenClosedStepAtIndex(int closedIdx);
    int reopenClosedTab(ClosedTabRecord const& rec);
    int reopenClosedTogether(ClosedTabsStep const& step);
    int reopenClosedFolder(ClosedTabsStep const& step);
    int clearDraftsBeforeReopening(ClosedTabsStep const& step);
    void attachReopenedStack(QVector<int> const& ids, TabStackEntry stack, int essentialSlot);
    void attachReopenedSplit(SplitLayout const& layout);
    void rejoinReopenedSplit(ClosedTabRecord const& rec, int tabId);
    std::optional<ClosedTabRecord> closedRecordForTab(int tabId) const;
    ClosedTabsStep closedStepForTabs(ClosedTabsStep::Kind kind, QVector<int> const& tabIds, int preferredShownTabId) const;
    ClosedTabsStep closedStepForFolder(QString const& groupId) const;
    int frontTabAmong(QVector<int> const& tabIds) const;
    void closeGroupMembers(ClosedTabsStep::Kind kind, QVector<int> const& ids, ClosedTabsStep step, QSet<int> const& memberSet = {});
    void rememberClosedStep(ClosedTabsStep step);
    void forgetClosedSteps(std::function<bool(ClosedTabRecord const&)> const& matches);
    // Also from Undo, with the folders it would bring back. False when nothing was archived there.
    bool forgetArchivedTabsOf(std::function<bool(QString const& workspaceId)> const& matches);

    struct ImportBatchRecord {
        QString batchId;
        QString workspaceId;
        QVector<int> createdTabIds;
        QVector<int> createdEssentialTabIds;
        QStringList createdGroupIds;
    };

    void refreshActiveLayoutSignals();
    QVariantList m_cachedActiveSplitPaneIds;
    bool m_cachedActiveHtmlFullscreen { false };
    QHash<int, int> m_cachedPaneIndices;
    bool m_refreshingLayoutSignals { false };
    bool m_layoutRefreshPending { false };
    friend struct AutomationGrantTests;
    friend struct AutomationGrantVerify;
    struct AutomationGrant {
        QString folderHandle;
        QString space;
        QString profile;
        QString level;
        QString login;
        QStringList domains;
        QString trust;
        QHash<int, QString> origins;
        QHash<int, QString> attention;
        bool matchesOrigin(int id, QString const& origin) const;
        QSet<int> freshFolderPages;
        QHash<int, QString> stacks;
        QVector<int> essentialMembers;
        qint64 deadline { 0 };
        quint64 generation { 0 };
        bool paused { false };
    };
    // All windows, including floating and split pages, use this one profile model.
    struct ResearchOwner {
        QString folderHandle;
        QPointer<QObject> job;
        QString creator;
        QString space;
        QString login;
    };
    QHash<QString, ResearchOwner> m_researchOwners;
    QHash<QString, AutomationGrant> m_grants;
    QTimer m_sharingTimer;
    struct VisualActivity {
        QPointer<QObject> job;
        qint64 until;
    };
    QHash<int, QList<VisualActivity>> m_activity;
    QTimer m_activityTimer;
    quint64 m_sharingRevision { 0 };
    quint64 m_nextAuthorityGeneration { 0 };
    bool m_changingAuthority { false };
    QSet<int> m_retiringAutomation;
    QSet<int> m_issuedAutomationHandles;
    bool m_automationSessionFinished { false };
    CommentSummary m_commentSummary;
    std::function<qint64(int)> m_tabPrivateBytes;
    static qint64 bootTimeMs();
    QString automationTarget(TabEntry const&) const;
    bool matchesAutomationTarget(TabEntry const&, QString const& target) const;
    QString targetWorkspace(QString const&) const;
    QString sharingBlock(QString const& space, QString const& level) const;
    QString admittedOrigin(TabEntry const& tab, QString const& space, bool humanShare = true) const;
    bool currentGrant(QString const& target, AutomationGrant const&) const;
    void refreshAutomationShares();
    // What becomes of a tab an assistant opened, once its admission is retired.
    enum class AutomationEnd {
        Keep, // A pause, a new grant, a move into a share, or a page still leaving its site. Nothing changes hands.
        Release, // No assistant has the tab any more: it is the person's.
        ReleaseFolder, // The same for an assistant's own folder, where nobody is left to resume a pause.
    };
    void invalidateAutomation(QSet<int> const& ids, AutomationEnd end = AutomationEnd::Keep);
    void withdrawAutomation(int tabId, bool userOnly = false, AutomationEnd end = AutomationEnd::Release);
    void withdrawAutomationMembers(QVector<int> const& members, bool userOnly = false, AutomationEnd end = AutomationEnd::Release);
    void revokeAutomationTarget(QString const& target, bool expired = false);
    void automationPageChanging(int tabId, QString const& nextUrl);
    void leaveSharedSite(int tabId);
    void releaseLeftPage(int tabId);
    void publishSharingChange();
    void restoreAutomationShares(QByteArray const& bytes, QByteArray const& session);
    StableList<TabEntry> m_tabs;
    StableList<TabGroupEntry> m_groups;
    StableList<TabStackEntry> m_stacks;
    StableList<SplitGroupEntry> m_splitGroups;
    QStringList m_essentialSlots;
    StableList<WorkspaceEntry> m_workspaces;
    QVector<ArchivedTabEntry> m_archivedTabs;
    QVector<ClosedTabsStep> m_closedTabs;
    QStringList m_lastArchivedIds;
    QVector<RemovedFolder> m_lastClearedFolders; // emptied by Clear; its Undo brings them back too
    QString m_lastArchiveReason { QStringLiteral("archived") };
    TidyUndoState m_tidyUndoState;
    WorkspaceMoveUndoState m_workspaceMoveUndo;
    QString m_lastWorkspaceMoveKind;
    QVector<ImportBatchRecord> m_importBatches;
    int m_nextImportBatchId { 1 };
    int m_nextTabId { 1 };
    int m_nextGroupId { 1 };
    int m_nextStackId { 1 };
    int m_nextSplitGroupId { 1 };
    int m_nextWorkspaceId { 1 };
    int m_nextArchiveId { 1 };
    int m_activeTabId { -1 };
    int m_hoveredPaneTabId { -1 };
    qint64 m_lastActivationStamp { 0 };
    QString m_startPageState { QStringLiteral("resting") };
    int m_draftReturnTabId { -1 };
    int m_previousVisitedTabId { -1 };
    bool m_quietResting { false };
    QTimer m_startPageHandoffTimer;
    QHash<QString, int> m_windowActiveTabs;
    int m_miniRavelTabId { -1 };
    QSet<int> m_miniRavelTabs; // every tab in a Mini Ravel, with that one
    int m_landingMiniRavelTabId { -1 }; // on its way to the main window, so a Space switch may pick it
    int m_miniRavelUndoBatch { 0 };
    bool m_miniRavelsChangePending { false };
    qint64 m_peekUsedMs { 0 };
    std::optional<QPair<QString, QString>> m_peekPageForRestart; // address and Space
    int m_closedTabsRevision { 0 };
    bool m_pinnedCollapsed { false };
    QString m_currentWorkspaceId { QStringLiteral("default") };
    QString m_todaySortMode { QStringLiteral("manual") };
    bool m_boundToWebApp { false };
    bool m_peekSupportsPrivate { true };
    bool m_onlyMiniRavel { false };
    bool m_pendingPeekFromEssential { false };
    QPointer<RavelConfig> m_configOverride;
    QMetaObject::Connection m_configChangedConn;
    QMetaObject::Connection m_configSidebarWidthConn;
    QMetaObject::Connection m_configSidebarCollapsedConn;
    QTimer m_autoArchiveTimer;
    QTimer m_archiveNoticeTimer;
    QTimer m_tidyNoticeTimer;
    QTimer m_sessionSaveTimer;
    QString m_sessionPathOverride;
    std::shared_ptr<SessionSnapshot> captureSessionSnapshot() const;
    static QJsonObject sessionSnapshotToJson(SessionSnapshot const& snap);
    std::unique_ptr<SessionWriter> m_sessionWriter;
    bool m_debugSessionSave { false };
    qint64 m_sessionSnapshotCount { 0 };
    qint64 m_sessionSnapshotNsTotal { 0 };
    qint64 m_sessionSnapshotNsLast { 0 };
    qint64 m_sessionSnapshotNsMax { 0 };
    bool m_autoSaveEnabled { false };
    bool m_restoringSession { false };
    bool m_sessionWriteProtected { false };
    std::optional<QJsonObject> m_untouchedSession; // see leaveSavedSessionAlone
    std::shared_ptr<SessionSnapshot const> m_standaloneStart;
    QSet<int> m_standaloneLinks;
    QString m_sessionNotice;
    QHash<QString, bool> m_lastWorkspaceSandboxed;
    QHash<QString, bool> m_lastWorkspaceAllowAuth;
    bool m_lastAutomationSpaceConfigEnabled { true };
    bool m_lastAutomationSpaceEffective { false };
    QHash<QString, QString> m_spaceAttention;
    std::function<void(int tabId)> m_beforeTabWakeCallback;
    std::function<void(int tabId, std::function<void(QString)>)> m_readerExtractHook;
    std::function<quint32(int tabId)> m_discardBlockersHookForTesting;
    QHash<int, quint64> m_testNavGenOverrides;
    qint64 m_lastReaderParseMs { -1 };

    static constexpr int kDefaultCloseTimeoutMs = 3000;
    enum class QuitPhase {
        Idle,
        Preflight,
        Draining,
        Approved,
    };
private Q_SLOTS:
    void onPeekRestartCheckApproved();
    void onPeekRestartCheckCancelled();

private:
    struct PendingTabClose {
        QPointer<QTimer> timer;
        bool promptShowing { false };
        bool unloadOnly { false };
        std::function<void()> smartDiscardAction;
        QString returnWorkspaceId;
        int returnTabId { -1 };
    };
    bool handlePendingTabClose(TabEntry const& tab, bool closing);
    void armPendingTabClose(int tabId, PendingTabClose pending, bool preflight = false);
    QHash<int, PendingTabClose> m_pendingTabCloses;
    QPointer<QObject> m_peekRestartWindow;
    std::function<void()> m_peekRestartApprovedAction;
    std::function<void()> m_peekRestartCancelAction;
    QuitPhase m_quitPhase { QuitPhase::Idle };
    BatchCloseKind m_batchCloseKind { BatchCloseKind::None };
    QVector<int> m_batchTargetTabIds;
    std::function<void()> m_batchCommitAction;
    std::function<void()> m_batchCancelAction;
    QVector<int> m_quitPreflightQueue;
    int m_quitCurrentTabId { -1 };
    quint64 m_quitPreflightGeneration { 0 };
    QSet<int> m_quitTimedOutTabs;
    QSet<int> m_quitDrainingTabs;
    QVector<int> m_restartDrainedTabIds;
    QTimer m_quitTimer;
    int m_closeTimeoutMs { kDefaultCloseTimeoutMs };
#ifdef RAVEL_UNIT_TESTS
    CloseHooksForTesting m_closeHooksForTesting;
#endif
    bool m_structureChangeActiveTabOnly { false };
    QPointer<RavelWebViewItem> m_peekWebView;
    QString m_peekWorkspaceId;
    bool m_peekPrivateSession { false };
};

}
