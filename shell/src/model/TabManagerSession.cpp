#include "model/SafeStateFile.h"
#include "model/UrlDisplayParts.h"
#include "engine/RavelWebApplication.h"
#include "model/DownloadGuard.h"
#include "model/DownloadsManager.h"
#include "model/HistoryStore.h"
#include "model/SitePrefsStore.h"
#include "model/TabManager.h"
#include "model/TabManagerInternal.h"

#include "config/RavelConfig.h"
#include "config/LocalTrustStore.h"
#include "engine/FaviconPalette.h"
#include "engine/RavelWebViewItem.h"
#include "model/ErrorPageTitle.h"
#include "model/SessionStore.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>
#include <QTimer>
#include <QVariantMap>

#include <algorithm>
#include <iostream>

namespace Ravel {

using namespace TabManagerInternal;

namespace {

QString validatedFavicon(QString const& source)
{
    return isValidFaviconDataUrl(source) ? source : QString();
}

constexpr int kMaxSavedId = 1'000'000'000;

int numeric_suffix_for_prefix(QString const& value, QString const& prefix)
{
    if (!value.startsWith(prefix))
        return 0;
    bool ok = false;
    int const parsed = value.mid(prefix.size()).toInt(&ok);
    return (ok && parsed > 0 && parsed <= kMaxSavedId) ? parsed : 0;
}

QColor parse_optional_color(QString const& hex)
{
    QString const trimmed = hex.trimmed();
    if (trimmed.isEmpty())
        return {};
    QColor const c(trimmed);
    return (c.isValid() && c.alpha() > 0) ? c : QColor();
}

} // namespace

void TabManager::setSessionPathForTesting(QString const& path)
{
    m_sessionPathOverride = path.trimmed();
    if (m_sessionWriteProtected) {
        m_sessionWriteProtected = false;
        emit sessionWriteProtectedChanged();
    }
}

void TabManager::clearSessionNotice()
{
    if (m_sessionNotice.isEmpty())
        return;
    m_sessionNotice.clear();
    emit sessionNoticeChanged();
}

QString TabManager::sessionPath() const
{
    if (!m_sessionPathOverride.isEmpty())
        return m_sessionPathOverride;
    return SessionStore::defaultSessionPath();
}

void TabManager::setAutoSaveEnabled(bool enabled)
{
    if (m_autoSaveEnabled == enabled)
        return;
    m_autoSaveEnabled = enabled;
    if (!m_autoSaveEnabled)
        m_sessionSaveTimer.stop();
}

void TabManager::leaveSavedSessionAlone(bool leave)
{
    if (leave) {
        m_standaloneStart = captureSessionSnapshot();
        m_untouchedSession = sessionSnapshotToJson(*m_standaloneStart);
    } else {
        m_standaloneStart.reset();
        m_standaloneLinks.clear();
        m_untouchedSession.reset();
    }
}

void TabManager::loadActiveTabLeftAsleep()
{
    auto const* tab = tabById(m_activeTabId);
    if (tab && !tab->isLoaded && !tab->explicitlyUnloaded && !tab->leftForUser)
        activateTab(tab->id);
}

void TabManager::scheduleSessionSave()
{
    if (!m_autoSaveEnabled || m_restoringSession || m_sessionWriteProtected)
        return;
    m_sessionSaveTimer.start();
}

// The worker receives a value snapshot. It never sees the GUI's row handles,
// web views or upstream state.
struct SessionSnapshot {
    struct Tab {
        int id { 0 };
        QString title;
        QString url;
        QString faviconSource;
        QColor themeColor;
        bool isPinned { false };
        bool isEssential { false };
        QString groupId;
        QString stackId;
        QString splitGroupId;
        std::optional<SplitReturn> splitReturn;
        QString workspaceId;
        qint64 lastActiveMs { 0 };
        qint64 lastUsedMs { 0 };
        bool unloaded { false };
        QJsonObject resume;
        QString sleepLevel;
        QString sleepUnloadAfter;
        bool leftForUser { false };
        QString leftByAgent;
        bool miniRavelLink { false };
    };

    int sidebarWidth { 308 };
    bool sidebarCollapsed { false };
    bool pinnedCollapsed { false };
    QString activeWorkspaceId;
    QVector<WorkspaceEntry> workspaces;
    QVector<int> workspaceLastActive; // per workspace, agent-opened tabs already mapped to -1
    int nextWorkspaceId { 1 };
    QVector<TabGroupEntry> groups;
    QVector<TabStackEntry> stacks;
    QVector<SplitGroupEntry> splitGroups;
    QSet<int> agentOpenedTabIds;
    QStringList essentialSlots;
    QVector<Tab> tabs;
    int activeTabId { -1 };
    QVector<ArchivedTabEntry> archivedTabs;
};

std::shared_ptr<SessionSnapshot> TabManager::captureSessionSnapshot() const
{
    auto snap = std::make_shared<SessionSnapshot>();
    auto const* cfg = effectiveConfig();
    snap->sidebarWidth = cfg ? cfg->sidebarWidth() : 308;
    snap->sidebarCollapsed = cfg ? cfg->sidebarCollapsed() : false;
    snap->pinnedCollapsed = m_pinnedCollapsed;
    snap->activeWorkspaceId = m_currentWorkspaceId;

    snap->workspaces = m_workspaces;
    for (auto& ws : snap->workspaces) {
        if (jarFor(ws.id, false) != SessionJar::Shared)
            ws.startPageShortcuts.clear();
    }
    snap->workspaceLastActive.reserve(m_workspaces.size());
    for (auto const& ws : m_workspaces) {
        int savedLastActive = ws.lastActiveTabId;
        if (auto const* lastTab = tabById(savedLastActive); lastTab && (lastTab->agentOpened || lastTab->isDraftTab))
            savedLastActive = -1;
        snap->workspaceLastActive.append(savedLastActive);
    }
    snap->nextWorkspaceId = m_nextWorkspaceId;
    snap->groups = m_groups;
    snap->stacks = m_stacks;
    snap->splitGroups = m_splitGroups;
    snap->essentialSlots = m_essentialSlots;
    for (auto const& entry : m_archivedTabs) {
        if (!entry.sandboxed && entry.sessionJar == "shared" && jarFor(entry.workspaceId, false) == SessionJar::Shared)
            snap->archivedTabs.append(entry);
    }

    snap->tabs.reserve(m_tabs.size());
    for (auto const& tab : m_tabs) {
        // RAV-42 §1.2, RAV-67 & RAV-146: Agent-opened (unless left for the user) and untouched draft
        // tabs are ephemeral and excluded from session.json.
        // RAV-305: nor are links in Mini Ravel with separate logins, or ones opened while only Mini Ravel
        // runs, which leaves the saved session alone.
        bool const miniRavelNotSaved = (tab.miniRavelLink && (isTabSandboxedSession(tab) || m_standaloneStart))
            || m_standaloneLinks.contains(tab.id);
        // RAV-599: tabs in an assistant's folder are saved with it, as the person's. No
        // assistant outlives Ravel, so after a restart nobody else could want them.
        bool const inResearchFolder = m_researchOwners.contains(tab.groupId);
        if ((tab.agentOpened && !tab.leftForUser && !inResearchFolder) || tab.isDraftTab || miniRavelNotSaved) {
            snap->agentOpenedTabIds.insert(tab.id);
            continue;
        }
        SessionSnapshot::Tab t;
        t.id = tab.id;
        t.title = tab.title;
        t.url = tab.url;
        if (jarForTab(tab) == SessionJar::Shared) {
            t.faviconSource = tab.faviconSource;
            t.themeColor = tab.themeColor;
        }
        t.isPinned = tab.isPinned;
        t.isEssential = tab.isEssential;
        t.groupId = tab.groupId;
        t.stackId = tab.stackId;
        t.splitGroupId = tab.splitGroupId;
        if (!tab.splitGroupId.isEmpty() && splitReturnStands(tab))
            t.splitReturn = tab.splitReturn;
        t.workspaceId = tab.workspaceId;
        t.lastActiveMs = tab.lastActiveMs;
        t.lastUsedMs = tab.lastUsedMs;
        t.unloaded = tab.explicitlyUnloaded;
        // Smart resume across a restart (Erik's Q4 answer b): only the scroll and media position
        // of a tab Ravel unloaded, never form text or media URLs, and never for a sandboxed Space.
        // Taken here (a few small numbers) so the in-memory snapshot never leaves the GUI thread.
        if (!tab.isLoaded && tab.discardSnapshot.has_value() && jarForTab(tab) == SessionJar::Shared)
            t.resume = tab.discardSnapshot->toResumeJson();
        t.sleepLevel = tab.sleepLevel;
        t.sleepUnloadAfter = tab.sleepUnloadAfter;
        t.leftForUser = tab.leftForUser;
        t.leftByAgent = tab.leftByAgent;
        t.miniRavelLink = tab.miniRavelLink;
        snap->tabs.append(std::move(t));
    }
    // While main is hidden, reuse the original sleeping rows even if a link was
    // focused, closed or automatically returned to the sidebar. Keep unrelated edits.
    if (m_standaloneStart) {
        int index = 0;
        for (auto const& original : m_standaloneStart->tabs) {
            if (original.miniRavelLink && workspaceById(original.workspaceId))
                snap->tabs.insert(std::min<qsizetype>(index, snap->tabs.size()), original);
            ++index;
        }
    }
    // The page a link clicked in Ravel opened in Mini Ravel is no tab yet, but comes back like the others.
    if (!m_standaloneStart) {
        SessionSnapshot::Tab t;
        if (hasMiniRavelOwnPage() && !isPeekViewPrivate()) {
            t.url = m_peekWebView->url();
            t.title = m_peekWebView->title();
            t.faviconSource = m_peekWebView->faviconSource();
            t.workspaceId = resolvedPeekWorkspaceId();
        } else if (m_peekPageForRestart) {
            t.url = m_peekPageForRestart->first;
            t.workspaceId = m_peekPageForRestart->second;
        }
        if (isWebNavigableUrl(t.url) && !isWorkspaceSandboxed(t.workspaceId)) {
            t.id = m_nextTabId;
            t.lastActiveMs = QDateTime::currentMSecsSinceEpoch();
            t.lastUsedMs = m_peekUsedMs;
            t.miniRavelLink = true;
            snap->tabs.append(std::move(t));
        }
    }
    int savedActiveTabId = m_activeTabId;
    if (auto const* active = tabById(savedActiveTabId); active && (active->agentOpened || active->isDraftTab))
        savedActiveTabId = -1;
    snap->activeTabId = savedActiveTabId;
    return snap;
}

QJsonObject TabManager::sessionSnapshotToJson(SessionSnapshot const& snap)
{
    QJsonObject root;
    root.insert(QStringLiteral("version"), SessionStore::kSchemaVersion);

    QJsonObject sidebar;
    sidebar.insert(QStringLiteral("width"), snap.sidebarWidth);
    sidebar.insert(QStringLiteral("collapsed"), snap.sidebarCollapsed);
    sidebar.insert(QStringLiteral("pinnedCollapsed"), snap.pinnedCollapsed);
    root.insert(QStringLiteral("sidebar"), sidebar);

    root.insert(QStringLiteral("activeWorkspaceId"), snap.activeWorkspaceId);

    QJsonArray workspacesArr;
    for (int i = 0; i < snap.workspaces.size(); ++i) {
        auto const& ws = snap.workspaces.at(i);
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), ws.id);
        obj.insert(QStringLiteral("name"), ws.name);
        obj.insert(QStringLiteral("icon"), ws.icon);
        obj.insert(
            QStringLiteral("accent"),
            (ws.accent.isValid() && ws.accent.alpha() > 0) ? ws.accent.name(QColor::HexRgb) : QString());
        obj.insert(QStringLiteral("lastActiveTabId"), snap.workspaceLastActive.value(i, -1));
        obj.insert(QStringLiteral("profileKey"), ws.profileKey);
        if (!ws.startPageShortcuts.isEmpty()) {
            QJsonArray shortcutsArr;
            for (auto const& sc : ws.startPageShortcuts) {
                QJsonObject scObj;
                scObj.insert(QStringLiteral("url"), SessionStore::sanitizeSessionUrl(sc.url));
                scObj.insert(QStringLiteral("title"), sc.title == sc.url ? SessionStore::sanitizeSessionUrl(sc.url) : sc.title);
                if (isValidFaviconDataUrl(sc.faviconSource))
                    scObj.insert(QStringLiteral("faviconSource"), sc.faviconSource);
                shortcutsArr.append(scObj);
            }
            obj.insert(QStringLiteral("startPageShortcuts"), shortcutsArr);
        }
        workspacesArr.append(obj);
    }
    root.insert(QStringLiteral("workspaces"), workspacesArr);
    root.insert(QStringLiteral("nextWorkspaceId"), snap.nextWorkspaceId);

    QJsonArray groupsArr;
    for (auto const& grp : snap.groups) {
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), grp.id);
        obj.insert(QStringLiteral("name"), grp.name);
        obj.insert(
            QStringLiteral("color"),
            (grp.color.isValid() && grp.color.alpha() > 0) ? grp.color.name(QColor::HexRgb) : QString());
        obj.insert(QStringLiteral("isPinned"), grp.isPinned);
        obj.insert(QStringLiteral("isExpanded"), grp.isExpanded);
        if (!grp.isExpanded && !grp.collapsedKeptTabIds.isEmpty()) {
            QJsonArray keptArr;
            for (int keptId : grp.collapsedKeptTabIds) {
                if (!snap.agentOpenedTabIds.contains(keptId))
                    keptArr.append(keptId);
            }
            if (!keptArr.isEmpty())
                obj.insert(QStringLiteral("collapsedKeptTabIds"), keptArr);
        }
        obj.insert(QStringLiteral("parentGroupId"), grp.parentGroupId);
        obj.insert(QStringLiteral("workspaceId"), grp.workspaceId);
        obj.insert(QStringLiteral("viewMode"), grp.viewMode);
        if (grp.agentMode)
            obj.insert(QStringLiteral("agentMode"), agentModeName(*grp.agentMode));
        if (!grp.sleepLevel.isEmpty()) {
            obj.insert(QStringLiteral("sleep"), grp.sleepLevel);
            if (!grp.sleepUnloadAfter.isEmpty())
                obj.insert(QStringLiteral("unloadAfter"), grp.sleepUnloadAfter);
        }
        groupsArr.append(obj);
    }
    root.insert(QStringLiteral("groups"), groupsArr);

    QJsonArray stacksArr;
    for (auto const& st : snap.stacks) {
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), st.id);
        obj.insert(QStringLiteral("name"), st.name);
        obj.insert(QStringLiteral("isEssential"), st.isEssential);
        obj.insert(QStringLiteral("workspaceId"), st.workspaceId);
        obj.insert(QStringLiteral("mruTabId"), st.mruTabId);
        QJsonArray members;
        for (int memberId : st.memberTabIds)
            members.append(memberId);
        obj.insert(QStringLiteral("memberTabIds"), members);
        stacksArr.append(obj);
    }
    root.insert(QStringLiteral("stacks"), stacksArr);

    QJsonArray splitGroupsArr;
    for (auto const& sg : snap.splitGroups) {
        SplitLayout const layout = sg.only([&](int id) { return !snap.agentOpenedTabIds.contains(id); });
        if (layout.count() < 2)
            continue;
        QJsonArray paneIds;
        QJsonArray ratios;
        for (int i = 0; i < layout.count(); ++i) {
            paneIds.append(layout.paneTabIds.at(i));
            ratios.append(layout.paneRatios.at(i));
        }
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), sg.id);
        obj.insert(QStringLiteral("paneTabIds"), paneIds);
        obj.insert(QStringLiteral("paneRatios"), ratios);
        // RAV-309: only for a split that isn't a plain row. A Ravel from before it reads past this and
        // puts the first three pages side by side; a fourth becomes a tab of its own.
        if (!layout.isRow())
            obj.insert(QStringLiteral("layout"), layout.shapeToJson());
        obj.insert(QStringLiteral("workspaceId"), sg.workspaceId);
        obj.insert(QStringLiteral("isPinned"), sg.isPinned);
        obj.insert(QStringLiteral("groupId"), sg.groupId);
        splitGroupsArr.append(obj);
    }
    root.insert(QStringLiteral("splitGroups"), splitGroupsArr);

    QJsonArray essentialSlotsArr;
    for (auto const& slotKey : snap.essentialSlots)
        essentialSlotsArr.append(slotKey);
    root.insert(QStringLiteral("essentialSlots"), essentialSlotsArr);

    QJsonArray tabsArr;
    for (auto const& tab : snap.tabs) {
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), tab.id);
        obj.insert(QStringLiteral("title"), tab.title == tab.url ? SessionStore::sanitizeSessionUrl(tab.url) : tab.title);
        obj.insert(QStringLiteral("url"), SessionStore::sanitizeSessionUrl(tab.url));
        if (!tab.faviconSource.isEmpty())
            obj.insert(QStringLiteral("faviconSource"), validatedFavicon(tab.faviconSource));
        if (tab.themeColor.isValid() && tab.themeColor.alpha() > 0)
            obj.insert(QStringLiteral("themeColor"), tab.themeColor.name(QColor::HexRgb));
        obj.insert(QStringLiteral("isPinned"), tab.isPinned);
        obj.insert(QStringLiteral("isEssential"), tab.isEssential);
        obj.insert(QStringLiteral("groupId"), tab.groupId);
        obj.insert(QStringLiteral("stackId"), tab.stackId);
        obj.insert(QStringLiteral("splitGroupId"), tab.splitGroupId);
        if (tab.splitReturn) {
            QJsonArray above;
            for (int const id : tab.splitReturn->above)
                above.append(id);
            obj.insert(QStringLiteral("splitReturn"),
                QJsonObject { { QStringLiteral("groupId"), tab.splitReturn->groupId }, { QStringLiteral("above"), above } });
        }
        obj.insert(QStringLiteral("workspaceId"), tab.workspaceId);
        obj.insert(QStringLiteral("lastActiveMs"), tab.lastActiveMs);
        if (tab.lastUsedMs > 0)
            obj.insert(QStringLiteral("lastUsedMs"), tab.lastUsedMs);
        obj.insert(QStringLiteral("unloaded"), tab.unloaded);
        if (!tab.resume.isEmpty())
            obj.insert(QStringLiteral("resume"), tab.resume);
        if (!tab.sleepLevel.isEmpty()) {
            obj.insert(QStringLiteral("sleep"), tab.sleepLevel);
            if (!tab.sleepUnloadAfter.isEmpty())
                obj.insert(QStringLiteral("unloadAfter"), tab.sleepUnloadAfter);
        }
        if (tab.leftForUser) {
            obj.insert(QStringLiteral("leftForUser"), true);
            if (!tab.leftByAgent.isEmpty())
                obj.insert(QStringLiteral("leftByAgent"), tab.leftByAgent);
        }
        if (tab.miniRavelLink)
            obj.insert(QStringLiteral("miniRavel"), true); // an older Ravel shows it as an ordinary tab
        tabsArr.append(obj);
    }
    root.insert(QStringLiteral("tabs"), tabsArr);
    root.insert(QStringLiteral("activeTabId"), snap.activeTabId);

    QJsonArray archivedArr;
    for (auto const& arch : snap.archivedTabs) {
        QString const sanitizedArchUrl = SessionStore::sanitizeSessionUrl(arch.url);
        if (sanitizedArchUrl.isEmpty())
            continue;
        QJsonObject obj;
        obj.insert(QStringLiteral("archiveId"), arch.archiveId);
        obj.insert(QStringLiteral("title"), arch.title == arch.url ? SessionStore::sanitizeSessionUrl(arch.url) : arch.title);
        obj.insert(QStringLiteral("url"), sanitizedArchUrl);
        obj.insert(QStringLiteral("faviconSource"), validatedFavicon(arch.faviconSource));
        obj.insert(QStringLiteral("workspaceId"), arch.workspaceId);
        obj.insert(QStringLiteral("groupId"), arch.groupId);
        obj.insert(QStringLiteral("archivedAtMs"), arch.archivedAtMs);
        if (arch.sandboxed)
            obj.insert(QStringLiteral("sandboxed"), true);
        archivedArr.append(obj);
    }
    root.insert(QStringLiteral("archivedTabs"), archivedArr);

    return root;
}

QJsonObject TabManager::serializeSessionToJson() const
{
    return sessionSnapshotToJson(*captureSessionSnapshot());
}

bool TabManager::restoreSessionFromJson(QJsonObject const& root, bool deferAllTabs, bool allowNewerVersion)
{
    int const version = root.value(QStringLiteral("version")).toInt(-1);
    if (version < 1 || (!allowNewerVersion && version != SessionStore::kSchemaVersion))
        return false;
    if (!root.contains(QStringLiteral("tabs")) || !root.value(QStringLiteral("tabs")).isArray())
        return false;

    // An empty `tabs` array is still a real session (RAV-56 bug 3): agent tabs are never saved,
    // so a user whose last own tab closed while an agent tab was open saves zero tabs. Restore
    // Spaces, folders and the archive anyway, then open the welcome tab (end of this function).
    QJsonArray const tabsArr = root.value(QStringLiteral("tabs")).toArray();

    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();

    // 1. Workspaces (always guarantee at least one valid workspace)
    QVector<WorkspaceEntry> nextWorkspaces;
    QSet<QString> seenWorkspaceIds;
    int maxSpaceNum = 0;
    bool healedAutomationIcon = false;
    QJsonArray const workspacesArr = root.value(QStringLiteral("workspaces")).toArray();
    for (auto const& v : workspacesArr) {
        if (nextWorkspaces.size() >= 64)
            break;
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        QString const id = obj.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty() || id.size() > 128 || seenWorkspaceIds.contains(id)
            || (id.startsWith(QStringLiteral("space-")) && !numeric_suffix_for_prefix(id, QStringLiteral("space-"))))
            continue;
        seenWorkspaceIds.insert(id);
        maxSpaceNum = std::max(maxSpaceNum, numeric_suffix_for_prefix(id, QStringLiteral("space-")));

        WorkspaceEntry ws;
        ws.id = id;
        ws.name = obj.value(QStringLiteral("name")).toString().trimmed();
        if (ws.name.isEmpty())
            ws.name = (id == QStringLiteral("default")) ? QStringLiteral("Personal") : QStringLiteral("Space");
        ws.icon = obj.value(QStringLiteral("icon")).toString().trimmed();
        // Auto-heal legacy Automation Space created with literal "sparkle" icon text (RAV-37).
        if (ws.id.compare(QStringLiteral("automation"), Qt::CaseInsensitive) == 0
            && ws.icon == QStringLiteral("sparkle")) {
            ws.icon.clear();
            healedAutomationIcon = true;
        }
        ws.accent = parse_optional_color(obj.value(QStringLiteral("accent")).toString());
        ws.lastActiveTabId = obj.value(QStringLiteral("lastActiveTabId")).toInt(-1);
        ws.profileKey = obj.value(QStringLiteral("profileKey")).toString().trimmed();
        if (ws.profileKey.isEmpty())
            ws.profileKey = QStringLiteral("space-%1").arg(id);
        QJsonArray const scArr = obj.value(QStringLiteral("startPageShortcuts")).toArray();
        for (auto const& scVal : scArr) {
            if (!scVal.isObject() || ws.startPageShortcuts.size() >= kMaxStartPageShortcuts)
                continue;
            QJsonObject const scObj = scVal.toObject();
            QString const scUrl = normalize_start_page_shortcut_url(scObj.value(QStringLiteral("url")).toString());
            if (scUrl.isEmpty())
                continue;
            bool dup = false;
            for (auto const& existing : ws.startPageShortcuts) {
                if (existing.url == scUrl) {
                    dup = true;
                    break;
                }
            }
            if (dup)
                continue;
            StartPageShortcut sc;
            sc.url = scUrl;
            sc.title = scObj.value(QStringLiteral("title")).toString().left(512).trimmed();
            if (sc.title.isEmpty() || isErrorPageTitle(sc.title, scUrl))
                sc.title = displayHostForUrl(scUrl).left(512);
            sc.faviconSource = validatedFavicon(scObj.value(QStringLiteral("faviconSource")).toString().trimmed());
            ws.startPageShortcuts.append(std::move(sc));
        }
        if (jarFor(ws.id, false) != SessionJar::Shared)
            ws.startPageShortcuts.clear();
        nextWorkspaces.append(ws);
    }
    if (nextWorkspaces.isEmpty()) {
        WorkspaceEntry defaultSpace;
        defaultSpace.id = QStringLiteral("default");
        defaultSpace.name = QStringLiteral("Personal");
        defaultSpace.profileKey = QStringLiteral("space-default");
        nextWorkspaces.append(defaultSpace);
        seenWorkspaceIds.insert(defaultSpace.id);
    }
    QString const fallbackWorkspaceId = seenWorkspaceIds.contains(QStringLiteral("default"))
        ? QStringLiteral("default")
        : nextWorkspaces.first().id;

    // 2. Tab Groups
    QVector<TabGroupEntry> nextGroups;
    QSet<QString> seenGroupIds;
    int maxGroupNum = 0;
    QJsonArray const groupsArr = root.value(QStringLiteral("groups")).toArray();
    for (auto const& v : groupsArr) {
        if (nextGroups.size() >= 500)
            break;
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        QString const id = obj.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty() || id.size() > 128 || seenGroupIds.contains(id)
            || (id.startsWith(QStringLiteral("group-")) && !numeric_suffix_for_prefix(id, QStringLiteral("group-"))))
            continue;
        seenGroupIds.insert(id);
        maxGroupNum = std::max(maxGroupNum, numeric_suffix_for_prefix(id, QStringLiteral("group-")));

        TabGroupEntry grp;
        grp.id = id;
        grp.name = obj.value(QStringLiteral("name")).toString().trimmed();
        if (grp.name.isEmpty())
            grp.name = QStringLiteral("Folder");
        grp.color = parse_optional_color(obj.value(QStringLiteral("color")).toString());
        grp.isPinned = obj.value(QStringLiteral("isPinned")).toBool(false);
        grp.isExpanded = obj.value(QStringLiteral("isExpanded")).toBool(true);
        if (!grp.isExpanded) {
            QJsonArray const keptArr = obj.value(QStringLiteral("collapsedKeptTabIds")).toArray();
            for (auto const& kv : keptArr) {
                if (!kv.isDouble())
                    continue;
                double const raw = kv.toDouble(-1.0);
                int const keptId = kv.toInt(0);
                if (keptId > 0 && keptId <= kMaxSavedId && grp.collapsedKeptTabIds.size() < 2000 && std::floor(raw) == raw && !grp.collapsedKeptTabIds.contains(keptId))
                    grp.collapsedKeptTabIds.append(keptId);
            }
        }
        grp.parentGroupId = obj.value(QStringLiteral("parentGroupId")).toString().trimmed();
        QString const wsId = obj.value(QStringLiteral("workspaceId")).toString().trimmed();
        grp.workspaceId = seenWorkspaceIds.contains(wsId) ? wsId : fallbackWorkspaceId;
        if (grp.workspaceId == wsId)
            grp.agentMode = parseAgentMode(obj.value(QStringLiteral("agentMode")).toString());
        grp.viewMode = normalizeGroupViewMode(obj.value(QStringLiteral("viewMode")).toString());
        if (!normalizeSleepPair(obj.value(QStringLiteral("sleep")).toString(),
                obj.value(QStringLiteral("unloadAfter")).toString(), grp.sleepLevel, grp.sleepUnloadAfter)) {
            grp.sleepLevel.clear();
            grp.sleepUnloadAfter.clear();
        }
        nextGroups.append(grp);
    }
    QHash<QString, QString> parents;
    for (auto const& grp : std::as_const(nextGroups))
        parents.insert(grp.id, grp.parentGroupId);
    for (auto& grp : nextGroups) {
        QSet<QString> visited { grp.id };
        for (QString parent = grp.parentGroupId; !parent.isEmpty(); parent = parents.value(parent)) {
            if (!parents.contains(parent) || visited.contains(parent) || visited.size() > 8) {
                grp.parentGroupId.clear();
                break;
            }
            visited.insert(parent);
        }
    }

    // 3. Tabs
    QVector<TabEntry> nextTabs;
    QSet<int> seenTabIds;
    int maxTabId = 0;
    int nextFreeId = 1;
    for (auto const& v : tabsArr) {
        if (nextTabs.size() >= 2000)
            break;
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        int id = obj.value(QStringLiteral("id")).toInt(0);
        if (id <= 0 || id > kMaxSavedId || seenTabIds.contains(id)) {
            while (seenTabIds.contains(nextFreeId))
                ++nextFreeId;
            id = nextFreeId++;
        }
        seenTabIds.insert(id);
        maxTabId = std::max(maxTabId, id);

        QString const rawUrl = obj.value(QStringLiteral("url")).toString().trimmed();
        // Resolve known legacy Settings fragments to routes before dropping URL fragments.
        auto const route = rawUrl.startsWith("ravel://settings#") ? settingsUrlForRoute(rawUrl) : rawUrl;
        QString const sanitizedUrl = SessionStore::sanitizeSessionUrl(route);
        QString const rawTitle = obj.value(QStringLiteral("title")).toString().left(512).trimmed();
        QString const parsedInternal = internalPageForUrl(sanitizedUrl);
        // RAV-67 session migration: drop legacy empty / "Ravel — Start" / blank / about:srcdoc tabs
        // so starting on a Space with no real tabs calmly opens the Start Page.
        // Shared with SessionCookiesStore::sessionJsonHasRestorableTabs via SessionStore::isLegacyBlankSessionTab.
        bool const isLegacyStartTab = parsedInternal.isEmpty()
            && (sanitizedUrl.isEmpty()
                || SessionStore::isLegacyBlankSessionTab(rawUrl, rawTitle));
        if (isLegacyStartTab)
            continue;

        TabEntry tab;
        tab.id = id;
        tab.automationUserOnly = true; // A restored layout never authorizes a page.
        tab.url = sanitizedUrl;
        tab.initialUrl = tab.url;
        tab.title = rawTitle;
        if (tab.title.isEmpty() || isErrorPageTitle(rawTitle, tab.url)) { // saved before RAV-239
            tab.title = displayHostForUrl(tab.url).left(512);
            if (tab.title.isEmpty())
                tab.title = QStringLiteral("New Tab");
        }
        tab.faviconSource = validatedFavicon(obj.value(QStringLiteral("faviconSource")).toString());
        tab.themeColor = parse_optional_color(obj.value(QStringLiteral("themeColor")).toString());
        tab.isEssential = obj.value(QStringLiteral("isEssential")).toBool(false);
        tab.isPinned = tab.isEssential ? false : obj.value(QStringLiteral("isPinned")).toBool(false);
        QString const grpId = obj.value(QStringLiteral("groupId")).toString().trimmed();
        tab.groupId = (!tab.isEssential && seenGroupIds.contains(grpId)) ? grpId : QString();
        QString const wsId = obj.value(QStringLiteral("workspaceId")).toString().trimmed();
        tab.workspaceId = seenWorkspaceIds.contains(wsId) ? wsId : fallbackWorkspaceId;
        if (jarForTab(tab) != SessionJar::Shared) {
            tab.faviconSource.clear();
            tab.themeColor = {};
            tab.isEssential = false;
        }
        qint64 const savedLastActive = safeJsonTimestampMs(obj.value(QStringLiteral("lastActiveMs")));
        tab.lastActiveMs = savedLastActive > 0 ? savedLastActive : nowMs;
        tab.lastActivatedMs = tab.lastActiveMs;
        qint64 const savedLastUsed = safeJsonTimestampMs(obj.value(QStringLiteral("lastUsedMs")));
        tab.lastUsedMs = savedLastUsed > 0 ? savedLastUsed : 0;
        tab.isActive = false;
        tab.isLoaded = false;
        tab.explicitlyUnloaded = obj.value(QStringLiteral("unloaded")).toBool(false);
        if (!normalizeSleepPair(obj.value(QStringLiteral("sleep")).toString(),
                obj.value(QStringLiteral("unloadAfter")).toString(), tab.sleepLevel, tab.sleepUnloadAfter)) {
            tab.sleepLevel.clear();
            tab.sleepUnloadAfter.clear();
        }
        if (QJsonValue const saved = obj.value(QStringLiteral("splitReturn")); saved.isObject()) {
            SplitReturn back;
            back.groupId = saved.toObject().value(QStringLiteral("groupId")).toString();
            for (auto const& above : saved.toObject().value(QStringLiteral("above")).toArray())
                if (int const idAbove = above.toInt(-1); idAbove > 0 && idAbove <= kMaxSavedId && back.above.size() < 2000)
                    back.above.append(idAbove);
            tab.splitReturn = back;
        }
        applyInternalPageDefaults(tab);
        if (obj.value(QStringLiteral("leftForUser")).toBool(false)
            && !tab.isEssential
            && !tab.isPinned
            && tab.groupId.isEmpty()
            && tab.internalPage.isEmpty()) {
            tab.leftForUser = true;
            tab.agentOpened = true;
            tab.isMuted = true;
            tab.leftByAgent = sanitizeAgentName(obj.value(QStringLiteral("leftByAgent")).toString());
        } else {
            tab.leftForUser = false;
            tab.leftByAgent.clear();
        }
        tab.miniRavelLink = obj.value(QStringLiteral("miniRavel")).toBool(false)
            && !tab.leftForUser && !tab.isEssential && !tab.isPinned && tab.groupId.isEmpty() && tab.internalPage.isEmpty();
        tab.inMiniRavel = tab.miniRavelLink;
        // Smart resume across a restart (Q4 b): where the user was in a tab Ravel had unloaded.
        // The tab reloads with the site's time parameter, then the restore script puts the scroll
        // and media positions back once it has loaded.
        if (jarForTab(tab) == SessionJar::Shared && obj.value(QStringLiteral("resume")).isObject() && !tab.url.isEmpty() && tab.internalPage.isEmpty()) {
            DiscardSnapshot resume = DiscardSnapshot::fromResumeJson(obj.value(QStringLiteral("resume")).toObject(), tab.url);
            if (resume.valid) {
                QString const resumeUrl = resume.resumeUrl();
                if (!resumeUrl.isEmpty())
                    tab.initialUrl = resumeUrl;
                tab.discardSnapshot = std::move(resume);
            }
        }
        nextTabs.append(tab);
    }

    QHash<int, int> rows;
    for (int i = 0; i < nextTabs.size(); ++i)
        rows.insert(nextTabs.at(i).id, i);
    auto findNextTabIdx = [&](int tabId) { return rows.value(tabId, -1); };

    // 4. Stacks (validate >= 2 distinct existing members, bind stackId consistently)
    QVector<TabStackEntry> nextStacks;
    QSet<QString> seenStackIds;
    QSet<int> assignedStackTabs;
    int maxStackNum = 0;
    QJsonArray const stacksArr = root.value(QStringLiteral("stacks")).toArray();
    for (auto const& v : stacksArr) {
        if (nextStacks.size() >= 500)
            break;
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        QString const id = obj.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty() || id.size() > 128 || seenStackIds.contains(id)
            || (id.startsWith(QStringLiteral("stack-")) && !numeric_suffix_for_prefix(id, QStringLiteral("stack-"))))
            continue;
        bool const isEssential = obj.value(QStringLiteral("isEssential")).toBool(false);
        QString wsId = obj.value(QStringLiteral("workspaceId")).toString().trimmed();
        if (!isEssential && !seenWorkspaceIds.contains(wsId))
            wsId = fallbackWorkspaceId;

        QVector<int> validMembers;
        QJsonArray const membersArr = obj.value(QStringLiteral("memberTabIds")).toArray();
        for (auto const& mv : membersArr) {
            int const tid = mv.toInt(-1);
            if (tid <= 0 || assignedStackTabs.contains(tid) || validMembers.contains(tid))
                continue;
            int const tabIdx = findNextTabIdx(tid);
            if (tabIdx < 0)
                continue;
            TabEntry const& tab = nextTabs.at(tabIdx);
            if (tab.isEssential != isEssential)
                continue;
            if (!isEssential && !tab.isPinned)
                continue;
            validMembers.append(tid);
            if (validMembers.size() >= kMaxStackMembers)
                break;
        }
        if (validMembers.size() < 2)
            continue;

        seenStackIds.insert(id);
        maxStackNum = std::max(maxStackNum, numeric_suffix_for_prefix(id, QStringLiteral("stack-")));

        TabStackEntry st;
        st.id = id;
        st.name = obj.value(QStringLiteral("name")).toString().trimmed();
        if (st.name.isEmpty())
            st.name = QStringLiteral("Stack");
        st.isEssential = isEssential;
        st.workspaceId = isEssential ? QString() : wsId;
        st.memberTabIds = validMembers;
        int const savedMru = obj.value(QStringLiteral("mruTabId")).toInt(-1);
        st.mruTabId = validMembers.contains(savedMru) ? savedMru : validMembers.first();

        for (int memberId : validMembers) {
            assignedStackTabs.insert(memberId);
            int const tabIdx = findNextTabIdx(memberId);
            if (tabIdx >= 0)
                nextTabs[tabIdx].stackId = st.id;
        }
        nextStacks.append(st);
    }

    // 4b. Split Groups (RAV-29: validate >= 2 distinct existing non-Essential/non-Stack tabs in same workspace)
    QVector<SplitGroupEntry> nextSplitGroups;
    QSet<QString> seenSplitGroupIds;
    QSet<int> assignedSplitTabs;
    int maxSplitNum = 0;
    QJsonArray const splitGroupsArr = root.value(QStringLiteral("splitGroups")).toArray();
    for (auto const& v : splitGroupsArr) {
        if (nextSplitGroups.size() >= 500)
            break;
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        QString const id = obj.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty() || id.size() > 128 || seenSplitGroupIds.contains(id)
            || (id.startsWith(QStringLiteral("split-")) && !numeric_suffix_for_prefix(id, QStringLiteral("split-"))))
            continue;
        QString wsId = obj.value(QStringLiteral("workspaceId")).toString().trimmed();
        if (!seenWorkspaceIds.contains(wsId))
            wsId = fallbackWorkspaceId;
        bool const isPinned = obj.value(QStringLiteral("isPinned")).toBool(false);
        QString const grpId = obj.value(QStringLiteral("groupId")).toString().trimmed();
        QString const validGrpId = seenGroupIds.contains(grpId) ? grpId : QString();

        QVector<int> validPanes;
        QVector<int> paneAt; // for each saved place, the tab that is there, or -1
        QVector<qreal> rawRatios;
        QJsonArray const paneIdsArr = obj.value(QStringLiteral("paneTabIds")).toArray();
        QJsonArray const ratiosArr = obj.value(QStringLiteral("paneRatios")).toArray();
        for (int i = 0; i < paneIdsArr.size() && i < kMaxSplitPanes; ++i) {
            int const tid = paneIdsArr.at(i).toInt(-1);
            paneAt.append(-1);
            rawRatios.append(ratiosArr.at(i).toDouble(0.0));
            if (tid <= 0 || assignedSplitTabs.contains(tid) || assignedStackTabs.contains(tid) || validPanes.contains(tid))
                continue;
            int const tabIdx = findNextTabIdx(tid);
            if (tabIdx < 0)
                continue;
            TabEntry const& tab = nextTabs.at(tabIdx);
            if (tab.isEssential || !tab.stackId.isEmpty() || tab.workspaceId != wsId)
                continue;
            validPanes.append(tid);
            paneAt.last() = tid;
        }
        if (validPanes.size() < 2)
            continue;

        seenSplitGroupIds.insert(id);
        maxSplitNum = std::max(maxSplitNum, numeric_suffix_for_prefix(id, QStringLiteral("split-")));

        // Read as it was saved, then without the pages that are gone.
        SplitLayout saved;
        for (int i = 0; i < paneAt.size(); ++i)
            saved.paneTabIds.append(i);
        saved.paneRatios = rawRatios;
        saved.readShape(obj.value(QStringLiteral("layout")).toObject());

        SplitGroupEntry sg;
        static_cast<SplitLayout&>(sg) = saved.renamed([&](int place) { return paneAt.value(place, -1); });
        sg.id = id;
        sg.workspaceId = wsId;
        sg.isPinned = isPinned;
        sg.groupId = validGrpId;

        for (int paneId : validPanes) {
            assignedSplitTabs.insert(paneId);
            int const tabIdx = findNextTabIdx(paneId);
            if (tabIdx >= 0) {
                nextTabs[tabIdx].splitGroupId = sg.id;
                nextTabs[tabIdx].isPinned = sg.isPinned;
                nextTabs[tabIdx].groupId = sg.groupId;
                if (nextTabs[tabIdx].leftForUser) {
                    nextTabs[tabIdx].leftForUser = false;
                    nextTabs[tabIdx].leftByAgent.clear();
                    nextTabs[tabIdx].agentOpened = false;
                    nextTabs[tabIdx].isMuted = false;
                    nextTabs[tabIdx].agentTakenOver = true;
                    nextTabs[tabIdx].explicitlyUnloaded = false;
                }
            }
        }
        nextSplitGroups.append(sg);
    }

    for (auto& tab : nextTabs) {
        if (tab.splitGroupId.isEmpty())
            tab.splitReturn.reset();
        if (tab.splitReturn) {
            tab.splitReturn->workspaceId = tab.workspaceId;
            tab.splitReturn->nowPinned = tab.isPinned;
            tab.splitReturn->nowGroupId = tab.groupId;
        }
    }

    // 5. Essential slots ordering (honor saved order, then append any unindexed Essentials)
    QStringList nextEssentialSlots;
    QSet<QString> validEssentialKeys;
    for (auto const& tab : nextTabs) {
        if (tab.isEssential && tab.stackId.isEmpty())
            validEssentialKeys.insert(essential_tab_slot_key(tab.id));
    }
    for (auto const& st : nextStacks) {
        if (st.isEssential)
            validEssentialKeys.insert(essential_stack_slot_key(st.id));
    }
    QJsonArray const savedSlotsArr = root.value(QStringLiteral("essentialSlots")).toArray();
    for (auto const& sv : savedSlotsArr) {
        QString const key = sv.toString().trimmed();
        if (validEssentialKeys.contains(key) && !nextEssentialSlots.contains(key))
            nextEssentialSlots.append(key);
    }
    for (auto const& tab : nextTabs) {
        if (tab.isEssential && tab.stackId.isEmpty()) {
            QString const key = essential_tab_slot_key(tab.id);
            if (!nextEssentialSlots.contains(key))
                nextEssentialSlots.append(key);
        }
    }
    for (auto const& st : nextStacks) {
        if (st.isEssential) {
            QString const key = essential_stack_slot_key(st.id);
            if (!nextEssentialSlots.contains(key))
                nextEssentialSlots.append(key);
        }
    }

    // 6. Active workspace & active tab
    QString const savedWsId = root.value(QStringLiteral("activeWorkspaceId")).toString().trimmed();
    QString nextActiveWsId = seenWorkspaceIds.contains(savedWsId) ? savedWsId : fallbackWorkspaceId;
    if (jarFor(nextActiveWsId, false) != SessionJar::Shared) {
        for (auto const& ws : nextWorkspaces) {
            if (jarFor(ws.id, false) == SessionJar::Shared) {
                nextActiveWsId = ws.id;
                break;
            }
        }
    }

    for (auto& ws : nextWorkspaces) {
        if (ws.lastActiveTabId >= 0) {
            int const idx = findNextTabIdx(ws.lastActiveTabId);
            if (idx < 0 || nextTabs.at(idx).isEssential || nextTabs.at(idx).leftForUser || nextTabs.at(idx).miniRavelLink || nextTabs.at(idx).workspaceId != ws.id)
                ws.lastActiveTabId = -1;
        }
    }

    bool const hasExplicitActiveTabId = root.contains(QStringLiteral("activeTabId"));
    int nextActiveTabId = hasExplicitActiveTabId ? root.value(QStringLiteral("activeTabId")).toInt(-1) : -1;
    if (int const checkIdx = findNextTabIdx(nextActiveTabId); checkIdx < 0 || jarForTab(nextTabs.at(checkIdx)) != SessionJar::Shared || nextTabs.at(checkIdx).leftForUser || nextTabs.at(checkIdx).miniRavelLink) {
        nextActiveTabId = -1;
        if (!hasExplicitActiveTabId) {
            for (auto const& tab : nextTabs) {
                if (!tab.isEssential && !tab.explicitlyUnloaded && !tab.leftForUser && !tab.miniRavelLink && tab.workspaceId == nextActiveWsId) {
                    nextActiveTabId = tab.id;
                    break;
                }
            }
        }
    }

    QString activeSplitId;
    if (int const activeIdx = findNextTabIdx(nextActiveTabId); activeIdx >= 0)
        activeSplitId = nextTabs.at(activeIdx).splitGroupId;

    qint64 maxLoadedStamp = m_lastActivationStamp;
    for (auto const& tab : nextTabs)
        maxLoadedStamp = std::max({ maxLoadedStamp, tab.lastUsedMs, tab.lastActivatedMs });
    m_lastActivationStamp = std::min<qint64>(maxLoadedStamp, nowMs + 86'400'000 - 1);

    for (auto& tab : nextTabs) {
        bool const active = (tab.id == nextActiveTabId);
        bool const inActiveSplit = !activeSplitId.isEmpty() && tab.splitGroupId == activeSplitId;
        tab.isActive = active;
        if (active && tab.lastUsedMs <= 0)
            tab.lastUsedMs = nextActivationTimestamp();
        tab.userVisited = active;
        tab.lastVisitedMs = active ? tab.lastActivatedMs : 0;
        // Active tab (and all non-unloaded panes of an active split group!) load immediately
        // (unless caller defers all because a CLI URL will be activated next, or the tab was
        // explicitly unloaded before saving); all other restored tabs start lazily deferred.
        tab.isLoaded = jarForTab(tab) == SessionJar::Shared && (active || inActiveSplit) && !deferAllTabs && !tab.explicitlyUnloaded && !tab.leftForUser;
        if (!tab.internalPage.isEmpty()) {
            tab.isLoaded = true;
            tab.explicitlyUnloaded = false;
        }
        tab.lifecycleState = tab.isActive
            ? LifecycleState::Active
            : (tab.isLoaded ? LifecycleState::Awake : LifecycleState::Discarded);
    }

    // 7. Archived tabs
    QVector<ArchivedTabEntry> nextArchived;
    QSet<QString> seenArchiveIds;
    int maxArchiveNum = 0;
    QJsonArray const archivedArr = root.value(QStringLiteral("archivedTabs")).toArray();
    int freeArchiveId = 1;
    for (auto const& v : archivedArr) {
        if (nextArchived.size() >= 2000)
            break;
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        QString archId = obj.value(QStringLiteral("archiveId")).toString().trimmed();
        if (archId.isEmpty() || archId.size() > 128 || seenArchiveIds.contains(archId)
            || (archId.startsWith(QStringLiteral("archive-")) && !numeric_suffix_for_prefix(archId, QStringLiteral("archive-")))) {
            do {
                archId = QStringLiteral("archive-%1").arg(freeArchiveId++);
            } while (seenArchiveIds.contains(archId));
        }
        seenArchiveIds.insert(archId);
        maxArchiveNum = std::max(maxArchiveNum, numeric_suffix_for_prefix(archId, QStringLiteral("archive-")));

        QString const sanitizedArchUrl = SessionStore::sanitizeSessionUrl(obj.value(QStringLiteral("url")).toString());
        if (sanitizedArchUrl.isEmpty())
            continue;

        ArchivedTabEntry arch;
        arch.archiveId = archId;
        arch.url = sanitizedArchUrl;
        arch.title = obj.value(QStringLiteral("title")).toString().left(512).trimmed();
        if (arch.title.isEmpty() || isErrorPageTitle(arch.title, arch.url)) {
            arch.title = displayHostForUrl(arch.url).left(512);
            if (arch.title.isEmpty())
                arch.title = QStringLiteral("Archived Tab");
        }
        arch.faviconSource = validatedFavicon(obj.value(QStringLiteral("faviconSource")).toString());
        QString const wsId = obj.value(QStringLiteral("workspaceId")).toString().trimmed();
        arch.workspaceId = seenWorkspaceIds.contains(wsId) ? wsId : fallbackWorkspaceId;
        QString const grpId = obj.value(QStringLiteral("groupId")).toString().trimmed();
        arch.groupId = seenGroupIds.contains(grpId) ? grpId : QString();
        qint64 const savedArchMs = safeJsonTimestampMs(obj.value(QStringLiteral("archivedAtMs")));
        arch.archivedAtMs = savedArchMs > 0 ? savedArchMs : nowMs;
        arch.sandboxed = obj.value(QStringLiteral("sandboxed")).toBool(false);
        if (!arch.sandboxed && jarFor(arch.workspaceId, false) == SessionJar::Shared)
            nextArchived.append(arch);
    }

    // 8. Sidebar state
    QJsonObject const sidebarObj = root.value(QStringLiteral("sidebar")).toObject();
    bool const nextPinnedCollapsed = sidebarObj.value(QStringLiteral("pinnedCollapsed")).toBool(false);

    revokeAutomationShares();
    // Commit atomically into model state while suppressing redundant auto-save triggers.
    m_restoringSession = true;
    m_sessionSaveTimer.stop();

    for (auto& tab : m_tabs)
        disconnectTabConnections(tab);

    beginResetModel();
    m_workspaces.replace(std::move(nextWorkspaces), this);
    m_groups.replace(std::move(nextGroups), this);
    m_stacks.replace(std::move(nextStacks), this);
    m_splitGroups.replace(std::move(nextSplitGroups), this);
    m_essentialSlots = std::move(nextEssentialSlots);
    m_tabs.replace(std::move(nextTabs), this);
    m_miniRavelTabId = -1;
    m_miniRavelTabs.clear();
    for (auto& tab : m_tabs) {
        // Not in a file Ravel wrote: a stack or split shows its tabs in the sidebar.
        if (!tab.stackId.isEmpty() || !tab.splitGroupId.isEmpty() || isTabSandboxedSession(tab)
            || m_miniRavelTabs.size() >= kMaxMiniRavels)
            tab.inMiniRavel = tab.miniRavelLink = false;
        if (tab.miniRavelLink)
            m_miniRavelTabs.insert(tab.id);
    }
    scheduleMiniRavelsChanged();
    m_archivedTabs = std::move(nextArchived);
    m_lastArchivedIds.clear();
    m_lastClearedFolders.clear();
    m_tidyUndoState = {};
    m_currentWorkspaceId = nextActiveWsId;
    m_activeTabId = nextActiveTabId;
    m_previousVisitedTabId = -1;
    m_hoveredPaneTabId = -1;
    m_pinnedCollapsed = nextPinnedCollapsed;
    m_nextTabId = std::max(1, maxTabId + 1);
    m_nextGroupId = std::max(1, maxGroupNum + 1);
    m_nextStackId = std::max(1, maxStackNum + 1);
    m_nextSplitGroupId = std::max(1, maxSplitNum + 1);
    int const savedNextWsId = std::clamp(root.value(QStringLiteral("nextWorkspaceId")).toInt(1), 1, kMaxSavedId);
    int maxConfigSpaceNum = 0;
    if (auto* cfg = effectiveConfig()) {
        for (QString const& key : cfg->configuredAutomationSpaceKeys())
            maxConfigSpaceNum = std::max(maxConfigSpaceNum, numeric_suffix_for_prefix(key, QStringLiteral("space-")));
    }
    m_nextWorkspaceId = std::max({ 1, savedNextWsId, maxSpaceNum + 1, maxConfigSpaceNum + 1 });
    m_nextArchiveId = std::max(1, maxArchiveNum + 1);
    endResetModel();

    syncCollapsedKeptTabs();
    migrateLegacySpaceAutomationKeys();
    syncAutomationSpaceState(/*createdOnEnableTransition=*/false);

    if (auto* cfg = effectiveConfig()) {
        if (sidebarObj.contains(QStringLiteral("width")) && sidebarObj.value(QStringLiteral("width")).isDouble()) {
            int const savedWidth = sidebarObj.value(QStringLiteral("width")).toInt(0);
            if (savedWidth >= 180)
                cfg->setSidebarWidth(savedWidth);
        }
        if (sidebarObj.contains(QStringLiteral("collapsed")) && sidebarObj.value(QStringLiteral("collapsed")).isBool())
            cfg->setSidebarCollapsed(sidebarObj.value(QStringLiteral("collapsed")).toBool(false));
    }

    emit countChanged();
    emit pinnedCollapsedChanged();
    emit workspacesChanged();
    emit activeWorkspaceChanged();
    emit activeTabChanged();
    emit activeTabStateChanged();
    emit archiveChanged();
    emit archiveNoticeChanged();
    emit tidyNoticeChanged();
    emit structureChanged();

    m_restoringSession = false;
    if (m_activeTabId < 0) {
        enterRestingStartPage(/*quiet=*/true);
    } else {
        m_startPageHandoffTimer.stop();
        m_startPageState = QStringLiteral("none");
        m_draftReturnTabId = -1;
        m_quietResting = false;
        emit startPageStateChanged();
    }
    if (healedAutomationIcon)
        scheduleSessionSave();
    return true;
}

bool TabManager::loadSession(bool deferAllTabs)
{
    if (m_sessionWriteProtected) {
        m_sessionWriteProtected = false;
        emit sessionWriteProtectedChanged();
    }
    if (!m_sessionNotice.isEmpty()) {
        m_sessionNotice.clear();
        emit sessionNoticeChanged();
    }

    QString const path = sessionPath();
    // Consume the single-use receipt BEFORE loading any primary or backup. A crash
    // or interrupted write cannot turn an earlier approval into a new grant.
    auto const receiptPath = path + ".shares";
    auto const receipt = SafeStateFile::read(receiptPath, SafeStateFile::smallLimit, true);
    bool const approved = receipt.status == ReadFileStatus::Ok && LocalTrustStore::approved(
        "automation_shares", {}, receiptPath, LocalTrustStore::digest(receipt.rawBytes));
    bool const consumed = receipt.status == ReadFileStatus::Ok && SafeStateFile::remove(receiptPath);
    bool const validReceipt = approved && LocalTrustStore::approve("automation_shares", {}, receiptPath,
        LocalTrustStore::digest("consumed")) && consumed;
    SessionStore::LoadResult const res = SessionStore::inspectJsonFile(path, SessionStore::kSchemaVersion);
    if (res.status == SessionStore::LoadStatus::Missing)
        return false;

    if (res.status == SessionStore::LoadStatus::NewerVersion) {
        m_sessionWriteProtected = true;
        emit sessionWriteProtectedChanged();
        m_sessionSaveTimer.stop();
        bool const loadedReadable = restoreSessionFromJson(res.root, deferAllTabs, /*allowNewerVersion=*/true);
        m_sessionNotice = QStringLiteral(
            "Your saved tabs are from a newer Ravel, so this version won't overwrite them and changes made now won't be kept.");
        emit sessionNoticeChanged();
        std::cerr << "ravel-shell: session file uses newer schema version " << res.schemaVersion
                  << "; keeping file untouched on disk\n";
        return loadedReadable;
    }

    if (res.status == SessionStore::LoadStatus::Ok) {
        if (restoreSessionFromJson(res.root, deferAllTabs)) {
            if (validReceipt)
                restoreAutomationShares(receipt.rawBytes, res.rawBytes);
            if ((!QFileInfo::exists(SessionStore::lastGoodBackupPath(path))
                    || !QFileInfo::exists(SessionStore::dailyBackupPath(path, SessionStore::currentBackupDate())))
                && SessionStore::isMeaningfulSession(res.root)) {
                SessionStore::updateSessionBackups(path, res.rawBytes);
            }
            return true;
        }
    }

    // Damaged or unparseable session: keep the bad file aside and restore from the newest good backup.
    QString damagedPath;
    bool const quarantined = SessionStore::quarantineDamagedFile(path, &damagedPath);
    QString const err = res.error.isEmpty() ? QStringLiteral("saved session could not be read") : res.error;
    std::cerr << "ravel-shell: ignoring damaged session file (" << err.toStdString() << ")";
    if (quarantined)
        std::cerr << " — moved aside to " << damagedPath.toStdString();

    QStringList const candidates = SessionStore::listGoodBackupCandidates(path);
    for (QString const& candPath : candidates) {
        SessionStore::LoadResult const cand = SessionStore::inspectJsonFile(candPath, SessionStore::kSchemaVersion);
        if (cand.status != SessionStore::LoadStatus::Ok)
            continue;
        if (!restoreSessionFromJson(cand.root, deferAllTabs))
            continue;
        SessionStore::saveBytesToFile(path, cand.rawBytes, nullptr, SessionStore::DirSync::Yes);
        m_sessionNotice = QStringLiteral("Your tabs were restored from a backup.");
        emit sessionNoticeChanged();
        std::cerr << "; restored from backup " << candPath.toStdString() << "\n";
        return true;
    }

    std::cerr << "; starting fresh\n";
    return false;
}

bool TabManager::clearBrowsingData()
{
    revokeAutomationShares();
    if (!WebView::Application::is_initialized())
        return false;
    auto localSuccess = std::make_shared<bool>(false);
    RavelWebApplication::the().clearBrowsingData([self = QPointer<TabManager>(this), localSuccess](bool ok) {
        if (self) {
            // A completed promise can call us synchronously, before the local stores have flushed.
            QMetaObject::invokeMethod(self, [self, ok, localSuccess] {
                emit self->browsingDataClearFinished(ok && *localSuccess);
            }, Qt::QueuedConnection);
        }
    });
    clearSandbox();
    DownloadsManager::instance()->clearCompleted();
    bool ok = true;
    if (auto* prefs = qobject_cast<SitePrefsStore*>(DownloadGuard::instance()->sitePrefsStore()))
        ok = prefs->clearAll();
    *localSuccess = clearBrowsingHistory() && ok;
    return *localSuccess;
}

bool TabManager::clearBrowsingHistory()
{
    dismissWorkspaceMoveUndo();
    dismissTidyNotice();
    auto* history = HistoryStore::instance();
    history->clearHistory();
    bool ok = !history->persistenceEnabled() || history->saveNow();
    if (history->persistenceEnabled())
        ok = SessionStore::purgeBackups(history->historyPath()) && ok;
    forgetClosedSteps([](auto const&) { return true; });
    forgetArchivedTabsOf([](auto const&) { return true; });
    // Dropping the last KeptDiscardState calls forget_state_of_discarded_tab.
    for (auto& tab : m_tabs) {
        tab.discardSnapshot.reset();
        if (tab.webView)
            tab.webView->setPendingDiscardRestore(nullptr, {}, {});
    }
    emit browsingDataCleared();
    if (m_autoSaveEnabled) {
        ok = saveSessionNow() && ok;
        ok = SessionStore::purgeBackups(sessionPath()) && ok;
    }
    return ok;
}

bool TabManager::forgetOrigin(QString const& address)
{
    QUrl const url = QUrl::fromUserInput(address.trimmed());
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || (url.scheme() != "https" && url.scheme() != "http") || !WebView::Application::is_initialized())
        return false;
    auto const origin = canonical_origin_key(url.toString());
    if (origin.isEmpty())
        return false;
    for (auto const& key : m_grants.keys()) {
        auto const origins = m_grants.value(key).origins;
        if (std::any_of(origins.cbegin(), origins.cend(), [&](auto const& saved) { return canonical_origin_key(saved) == origin; }))
            revokeAutomationTarget(key);
    }
    if (!RavelWebApplication::the().forgetOrigin(origin))
        return false;
    auto* guard = DownloadGuard::instance();
    guard->forgetOrigin(origin);
    bool ok = true;
    if (auto* prefs = qobject_cast<SitePrefsStore*>(guard->sitePrefsStore()))
        ok = prefs->forgetOrigin(origin);
    auto* history = HistoryStore::instance();
    history->removeOrigin(origin);
    auto matches = [&](QString const& raw) {
        return canonical_origin_key(raw) == origin;
    };
    for (auto& tab : m_tabs) {
        if (matches(tab.url)) {
            tab.discardSnapshot.reset();
            if (tab.webView)
                tab.webView->setPendingDiscardRestore(nullptr, {}, {});
        }
    }
    forgetClosedSteps([&](auto const& rec) { return matches(rec.url); });
    if (m_archivedTabs.removeIf([&](auto const& entry) { return matches(entry.url); }) > 0)
        dismissArchiveNotice();
    emit archiveChanged();
    emit browsingDataCleared();
    if (history->persistenceEnabled()) {
        ok = history->saveNow() && ok;
        ok = SessionStore::purgeBackups(history->historyPath()) && ok;
    }
    if (m_autoSaveEnabled) {
        ok = saveSessionNow() && ok;
        ok = SessionStore::purgeBackups(sessionPath()) && ok;
    }
    return ok;
}

bool TabManager::saveSessionNow()
{
    // Synchronous and durable (quit, update restart, imports, tests): the file is on disk,
    // fsynced and renamed into place before this returns. Any queued background save is
    // dropped (this one is newer) and an in-flight one is waited for, never overtaken.
    m_sessionSaveTimer.stop();
    if (m_restoringSession || m_sessionWriteProtected)
        return false;
    QString const path = sessionPath();
    if (path.isEmpty())
        return false;
    QJsonObject const root = serializeSessionToJson();
    if (m_untouchedSession) {
        if (root == *m_untouchedSession) {
            emit sessionSavedSync(); // what is on disk is already right; the logins are saved with it
            return true;
        }
        m_untouchedSession.reset();
    }
    bool const meaningful = SessionStore::isMeaningfulSession(root);
    QString err;
    bool const ok = m_sessionWriter->writeNow(path, SessionStore::encodeSession(root), &err, meaningful);
    if (ok)
        emit sessionSavedSync();
    else if (!err.isEmpty())
        std::cerr << "ravel-shell: failed to save session (" << err.toStdString() << ")\n";
    return ok;
}

void TabManager::saveSessionInBackground()
{
    // RAV-55 finding 6: the debounced save on tab, Space and folder changes. Only the snapshot
    // runs on the GUI thread; JSON building, encoding, the write and the fsync run on the
    // session writer's thread.
    m_sessionSaveTimer.stop();
    if (m_restoringSession || m_sessionWriteProtected)
        return;
    QString const path = sessionPath();
    if (path.isEmpty())
        return;
    QElapsedTimer t;
    t.start();
    std::shared_ptr<SessionSnapshot const> snap = captureSessionSnapshot();
    if (m_untouchedSession) {
        if (sessionSnapshotToJson(*snap) == *m_untouchedSession) {
            emit sessionSavedBackground();
            return;
        }
        m_untouchedSession.reset();
    }
    qint64 const ns = t.nsecsElapsed();
    m_sessionSnapshotCount++;
    m_sessionSnapshotNsTotal += ns;
    m_sessionSnapshotNsLast = ns;
    m_sessionSnapshotNsMax = std::max(m_sessionSnapshotNsMax, ns);
    if (m_debugSessionSave) {
        std::cerr << "ravel-shell: session snapshot on GUI thread " << (static_cast<double>(ns) / 1e6)
                  << " ms (" << snap->tabs.size() << " tabs), write queued\n";
    }
    m_sessionWriter->submitPayload(path, [snap = std::move(snap)]() -> SessionWriter::Payload {
        QJsonObject const root = sessionSnapshotToJson(*snap);
        return { SessionStore::encodeSession(root), SessionStore::isMeaningfulSession(root) };
    });
    emit sessionSavedBackground();
}

bool TabManager::waitForSessionWrites(int timeoutMs)
{
    return m_sessionWriter->waitForIdle(timeoutMs);
}

QVariantMap TabManager::sessionSaveStats() const
{
    auto const st = m_sessionWriter->stats();
    QVariantMap out;
    out.insert(QStringLiteral("snapshots"), m_sessionSnapshotCount);
    out.insert(QStringLiteral("snapshotMsLast"), static_cast<double>(m_sessionSnapshotNsLast) / 1e6);
    out.insert(QStringLiteral("snapshotMsMax"), static_cast<double>(m_sessionSnapshotNsMax) / 1e6);
    out.insert(QStringLiteral("snapshotMsMean"),
        m_sessionSnapshotCount > 0 ? static_cast<double>(m_sessionSnapshotNsTotal) / 1e6 / static_cast<double>(m_sessionSnapshotCount) : 0.0);
    out.insert(QStringLiteral("submitted"), st.submitted);
    out.insert(QStringLiteral("written"), st.written);
    out.insert(QStringLiteral("coalesced"), st.coalesced);
    out.insert(QStringLiteral("skippedIdentical"), st.skippedIdentical);
    out.insert(QStringLiteral("failed"), st.failed);
    out.insert(QStringLiteral("syncWrites"), st.syncWrites);
    out.insert(QStringLiteral("busy"), m_sessionWriter->busy());
    return out;
}

} // namespace Ravel
