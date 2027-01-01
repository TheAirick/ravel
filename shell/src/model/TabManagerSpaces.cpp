#include "model/TabManager.h"
#include "model/TabManagerInternal.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "lifecycle/DiscardBridge.h"

#include <LibWebView/Application.h>

#include <QHash>
#include <QScopedValueRollback>
#include <QSet>
#include <QVariantMap>

#include <algorithm>

namespace Ravel {

using namespace TabManagerInternal;

void TabManager::seedWorkspacePolicySnapshot(WorkspaceEntry const& ws)
{
    m_lastWorkspaceSandboxed.insert(ws.id, isWorkspaceSandboxed(ws.id));
    if (auto* cfg = effectiveConfig())
        m_lastWorkspaceAllowAuth.insert(ws.id, cfg->spaceAutomationAllowAuth(ws.id, ws.name));
}

void TabManager::resetWorkspacePolicySnapshots()
{
    m_lastWorkspaceSandboxed.clear();
    m_lastWorkspaceAllowAuth.clear();
    for (auto const& ws : m_workspaces)
        seedWorkspacePolicySnapshot(ws);
}

void TabManager::syncAutomationSpaceState(bool createdOnEnableTransition)
{
    auto* cfg = effectiveConfig();
    bool const nowCfgAutoSpace = cfg && cfg->automationSpaceEnabled();
    bool const nowEffective = isAutomationSpaceEffectivelyEnabled();
    bool const toggledAutoSpaceOn = createdOnEnableTransition
        && nowEffective
        && !m_lastAutomationSpaceConfigEnabled
        && nowCfgAutoSpace;

    m_lastAutomationSpaceConfigEnabled = nowCfgAutoSpace;
    m_lastAutomationSpaceEffective = nowEffective;

    if (!createdOnEnableTransition)
        resetWorkspacePolicySnapshots();

    if (!nowEffective) {
        // If user is currently viewing the disabled/hidden Automation Space, switch cleanly
        // to the first visible non-automation Space (creating a default Personal Space as
        // defense-in-depth if none exists so activeWorkspaceId is never stranded).
        if (isAutomationWorkspace(m_currentWorkspaceId)) {
            QString fallbackNonAutoId;
            for (auto const& ws : m_workspaces) {
                if (!isAutomationWorkspace(ws.id)) {
                    fallbackNonAutoId = ws.id;
                    break;
                }
            }
            if (fallbackNonAutoId.isEmpty()) {
                WorkspaceEntry defaultSpace;
                defaultSpace.id = workspaceById(QStringLiteral("default"))
                    ? QStringLiteral("space-%1").arg(m_nextWorkspaceId++)
                    : QStringLiteral("default");
                defaultSpace.name = QStringLiteral("Personal");
                defaultSpace.icon.clear();
                defaultSpace.accent = QColor();
                defaultSpace.lastActiveTabId = -1;
                defaultSpace.profileKey = QStringLiteral("space-") + defaultSpace.id;
                m_workspaces.prepend(defaultSpace);
                seedWorkspacePolicySnapshot(defaultSpace);
                fallbackNonAutoId = defaultSpace.id;
                emit workspacesChanged();
                scheduleSessionSave();
            }
            switchWorkspace(fallbackNonAutoId);
        }

        // Unload background tabs in the Automation Space cleanly so it consumes zero
        // background WebContent RAM while off, preserving tabs and config non-destructively.
        QVector<int> autoTabIds;
        for (auto const& tab : m_tabs) {
            if (!tab.isEssential && isAutomationWorkspace(tab.workspaceId))
                autoTabIds.append(tab.id);
        }
        for (int tid : autoTabIds) {
            setTabAgentLive(tid, false);
            setTabAgentActive(tid, false);
            setTabAgentBusy(tid, false);
            if (auto const* t = tabById(tid); t && t->isLoaded && t->internalPage.isEmpty())
                unloadTab(tid);
        }
        for (auto const& ws : m_workspaces) {
            if (isAutomationWorkspace(ws.id))
                clearSpaceAttention(ws.id);
        }
        return;
    }

    if (toggledAutoSpaceOn)
        ensureAutomationSpace();
}


QString TabManager::activeWorkspaceName() const
{
    auto const* ws = workspaceById(m_currentWorkspaceId);
    return ws ? ws->name : QStringLiteral("Personal");
}

QColor TabManager::activeWorkspaceAccent() const
{
    return workspaceAccentForId(m_currentWorkspaceId);
}

int TabManager::activeWorkspaceIndex() const
{
    return findWorkspaceIndexById(m_currentWorkspaceId);
}

QString TabManager::profileKeyForWorkspace(QString const& workspaceId) const
{
    if (auto const* ws = workspaceById(workspaceId); ws && !ws->profileKey.isEmpty())
        return ws->profileKey;
    return QStringLiteral("space-default");
}

bool TabManager::spaceNeedsAttention(QString const& workspaceId) const
{
    return !m_spaceAttention.value(workspaceId).isEmpty();
}

void TabManager::setSpaceAttention(QString const& workspaceId, QString const& reason)
{
    if (workspaceId.isEmpty() || findWorkspaceIndexById(workspaceId) < 0)
        return;
    QString const cleanReason = reason.trimmed().isEmpty() ? QStringLiteral("attention") : reason.trimmed();
    setTabAttention(workspaceById(workspaceId)->lastActiveTabId, cleanReason);
    if (m_spaceAttention.value(workspaceId) != cleanReason) {
        m_spaceAttention.insert(workspaceId, cleanReason);
        emit spaceAttentionChanged(workspaceId);
    }
}

void TabManager::setTabAttention(int id, QString const& reason)
{
    auto* tab = mutableTabById(id);
    if (!tab)
        return;
    auto const workspaceId = tab->workspaceId;
    auto grant = m_grants.find(automationTarget(*tab));
    if (grant != m_grants.end() && grant->origins.contains(id)) {
        if (grant->attention.value(id) == reason)
            return;
        if (reason.isEmpty())
            grant->attention.remove(id);
        else
            grant->attention.insert(id, reason);
    } else if (tab->agentOpened || isAutomationWorkspace(workspaceId)) {
        if (tab->agentAttention == reason)
            return;
        tab->agentAttention = reason;
        if (reason.isEmpty())
            tab->agentPausedForAttention = false;
    } else {
        return;
    }
    publishSharingChange();
    emit spaceAttentionChanged(workspaceId);
}

void TabManager::clearSpaceAttention(QString const& workspaceId)
{
    bool changed = false;
    for (auto& tab : m_tabs) {
        if (tab.workspaceId == workspaceId && (!tab.agentAttention.isEmpty() || tab.agentPausedForAttention)) {
            tab.agentAttention.clear();
            tab.agentPausedForAttention = false;
            changed = true;
        }
    }
    for (auto& grant : m_grants) {
        changed |= grant.space == workspaceId && !grant.attention.isEmpty();
        if (grant.space == workspaceId)
            grant.attention.clear();
    }
    if (m_spaceAttention.remove(workspaceId) > 0 || changed) {
        publishSharingChange();
        emit spaceAttentionChanged(workspaceId);
    }
}

void TabManager::setWorkspaceLastActiveTab(QString const& workspaceId, int tabId)
{
    auto* ws = mutableWorkspaceById(workspaceId);
    auto const* tab = tabById(tabId);
    if (!ws || !tab || tab->isEssential || tab->workspaceId != workspaceId)
        return;
    ws->lastActiveTabId = tabId;
}

bool TabManager::isWorkspaceSandboxed(QString const& workspaceId) const
{
    auto* cfg = effectiveConfig();
    if (!cfg || workspaceId.isEmpty())
        return false;
    QString wsName;
    if (auto const* ws = workspaceById(workspaceId))
        wsName = ws->name;
    return cfg->spaceLoginsMode(workspaceId, wsName) == QStringLiteral("sandboxed");
}

bool TabManager::isAutomationWorkspace(QString const& workspaceId) const
{
    // Identify the dedicated system Automation Space strictly by its canonical workspace ID
    // ("automation"), never by an arbitrary user Space's display name.
    QString const target = workspaceId.trimmed();
    return !target.isEmpty() && target.compare(QStringLiteral("automation"), Qt::CaseInsensitive) == 0;
}

bool TabManager::isTabSandboxedSession(TabEntry const& tab) const
{
    // RAV-130: this holds for the whole Automation Space, whoever opened the tab, so a person who takes
    // over an agent's tab to sign it in signs in the agent.
    return isWorkspaceSandboxed(tab.workspaceId);
}

bool TabManager::isTabInSandboxedSpace(int tabId) const
{
    auto const* tab = tabById(tabId);
    if (!tab)
        return false;
    return isTabSandboxedSession(*tab);
}

bool TabManager::canPromoteStagedNewTab(
    int sourceTabId,
    QString const& sourceSpaceId,
    bool isPrivate,
    RavelWebViewItem const* expectedSourceView,
    std::optional<quint64> expectedSourceNavGen) const
{
    QString const cleanSpace = sourceSpaceId.trimmed();
    if (!cleanSpace.isEmpty()) {
        if (!workspaceById(cleanSpace) || isWorkspaceSandboxed(cleanSpace) != isPrivate)
            return false;
    }
    if (sourceTabId >= 0) {
        auto const* srcTab = tabById(sourceTabId);
        if (!srcTab)
            return false;
        if (workspaceIdForTab(sourceTabId) != cleanSpace)
            return false;
        if (isTabSandboxedSession(*srcTab) != isPrivate)
            return false;
        if (expectedSourceView != nullptr && (srcTab->webView != expectedSourceView || expectedSourceView->crashed()))
            return false;
        if (expectedSourceNavGen.has_value()
            && (!srcTab->webView || srcTab->webView->crashed()
                || srcTab->webView->navigationGeneration() != *expectedSourceNavGen)) {
            return false;
        }
    }
    return true;
}

QString TabManager::defaultSharedWorkspaceId() const
{
    if (!m_currentWorkspaceId.isEmpty()
        && !isWorkspaceSandboxed(m_currentWorkspaceId)
        && !isAutomationWorkspace(m_currentWorkspaceId)) {
        return m_currentWorkspaceId;
    }
    if (workspaceById(QStringLiteral("default")) && !isWorkspaceSandboxed(QStringLiteral("default")))
        return QStringLiteral("default");
    for (auto const& ws : m_workspaces) {
        if (!isAutomationWorkspace(ws.id) && !isWorkspaceSandboxed(ws.id))
            return ws.id;
    }
    return {};
}

QString TabManager::workspaceIdForTab(int tabId) const
{
    if (auto const* tab = tabById(tabId)) {
        if (tab->isEssential)
            return defaultSharedWorkspaceId();
        return tab->workspaceId;
    }
    return m_currentWorkspaceId;
}

bool TabManager::hasAnySandboxedSpace() const
{
    bool const autoSpaceVisible = isAutomationSpaceEffectivelyEnabled();
    for (auto const& ws : m_workspaces) {
        if (isAutomationWorkspace(ws.id) && !autoSpaceVisible)
            continue;
        if (isWorkspaceSandboxed(ws.id))
            return true;
    }
    return false;
}

bool TabManager::hasSandboxedSpaceBesidesAutomation() const
{
    return std::any_of(m_workspaces.cbegin(), m_workspaces.cend(), [this](WorkspaceEntry const& ws) {
        return !isAutomationWorkspace(ws.id) && isWorkspaceSandboxed(ws.id);
    });
}

void TabManager::clearSandbox()
{
    dismissWorkspaceMoveUndo();
    dismissTidyNotice();
    // Before the pages below reload: Undo can't bring one back into the new logins.
    if (forgetArchivedTabsOf([this](QString const& workspaceId) { return jarFor(workspaceId, false) == SessionJar::PrivateSandbox; }))
        emit structureChanged();
    replaceSandboxLogins();
}

void TabManager::replaceSandboxLogins()
{
    revokeAutomationShares("automation");
    if (WebView::Application::is_initialized())
        RavelWebApplication::the().reset_private_browsing_session();
    // RAV-54: let PrivateSessionKeeper drop the wiped jar before the views below are recreated.
    emit privateSessionReset();
    // Tabs closed with those logins go with them (RAV-281).
    forgetClosedSteps([](ClosedTabRecord const& rec) { return rec.sessionJar == "sandbox"; });

    // A user Sandbox reserves the only private session. Retire Automation
    // pages at this boundary instead of recreating them into an empty view
    // that Mini Ravel could later mistake for an already open address.
    bool const automationCanUsePrivateSession = isAutomationSpaceEffectivelyEnabled()
        && !hasSandboxedSpaceBesidesAutomation();
    QList<int> toUnload;
    QList<QPointer<RavelWebViewItem>> toReload;
    QSet<RavelWebViewItem const*> tabViews;
    for (auto const& tab : m_tabs) {
        if (tab.webView)
            tabViews.insert(tab.webView);
        // A tab whose Space changes its logins right now moves (or has yet to move) by itself.
        if (!tab.internalPage.isEmpty() || !isTabSandboxedSession(tab))
            continue;
        bool const unavailable = !automationCanUsePrivateSession && isAutomationWorkspace(tab.workspaceId);
        if (tab.isLoaded ? unavailable : tab.discardSnapshot.has_value())
            toUnload.append(tab.id);
        else if (tab.webView && tab.webView->hasLivePageView() && tab.webView->isPageViewPrivate())
            toReload.append(tab.webView);
    }
    // Pages that belong to no tab: Mini Ravel's.
    bool closeMiniRavelPage = false;
    for (auto* view : RavelWebViewRegistry::instance()->views()) {
        if (tabViews.contains(view) || !view->hasLivePageView() || !view->isPageViewPrivate())
            continue;
        QString const spaceId = resolvedPeekWorkspaceId();
        if (isPeekWebView(view) && (!isWorkspaceSandboxed(spaceId) || (!automationCanUsePrivateSession && isAutomationWorkspace(spaceId))))
            closeMiniRavelPage = true;
        else
            toReload.append(view);
    }
    for (int tabId : toUnload)
        unloadForSessionBoundary(tabId);
    for (auto const& view : toReload) {
        if (view)
            view->recreatePageView();
    }
    if (closeMiniRavelPage) {
        emit miniRavelPageMustClose();
        if (m_peekWebView && m_peekWebView->isPageViewPrivate())
            m_peekWebView->unloadPageView();
    }
}

QString TabManager::sessionJarForWorkspace(QString const& workspaceId) const
{
    auto const jar = jarFor(workspaceId, false);
    if (jar == SessionJar::AutomationOwn)
        return QStringLiteral("automation");
    return jar == SessionJar::PrivateSandbox ? QStringLiteral("sandbox") : QStringLiteral("shared");
}

TabManager::SessionJar TabManager::jarFor(QString const& workspaceId, bool) const
{
    if (isAutomationWorkspace(workspaceId) || (effectiveConfig() && effectiveConfig()->spaceKeepsLogins(workspaceId)))
        return SessionJar::AutomationOwn;
    return isWorkspaceSandboxed(workspaceId) ? SessionJar::PrivateSandbox : SessionJar::Shared;
}

TabManager::SessionJar TabManager::jarForTab(TabEntry const& t) const
{
    return jarFor(t.workspaceId, t.isEssential);
}

bool TabManager::sameSpaceOrEssentialSource(TabEntry const& dragged, QString const& targetWs) const
{
    return (dragged.isEssential && jarForTab(dragged) == jarFor(targetWs, false)) || dragged.workspaceId == targetWs;
}

void TabManager::unloadForSessionBoundary(int tabId)
{
    // Mini Ravel can't keep showing a page that is about to be put away (RAV-192).
    returnMiniRavelTab(tabId);
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].internalPage.isEmpty())
        return;

    bool const wasLoaded = m_tabs[row].isLoaded;
    if (wasLoaded)
        notifyBeforeTabWake(tabId);
    exitTabHtmlFullscreen(tabId);
    if (auto const* pre = tabById(tabId); pre && pre->readerState != QStringLiteral("off"))
        exitReaderMode(tabId, QStringLiteral("space-move"));

    int const resolvedRow = findIndexById(tabId);
    if (resolvedRow < 0)
        return;

    TabEntry& target = m_tabs[resolvedRow];
    if (!target.url.isEmpty())
        target.initialUrl = target.url;
    target.isLoaded = false;
    // B3: explicitlyUnloaded stays false so wakeSplitGroupPanes wakes sibling panes together.
    target.explicitlyUnloaded = false;
    target.lifecycleState = LifecycleState::Discarded;
    target.discardSnapshot.reset();
    target.isLoading = false;
    target.loadProgress = 0.0;
    target.isAudible = false;
    target.isInPip = false;
    target.hoveredUrl.clear();

    // B2: synchronously mark the web view deferred BEFORE any workspaceId/isEssential flip.
    // The tab's kept sessionStorage and history belong to the session it leaves.
    if (target.webView) {
        target.webView->setPendingDiscardRestore(nullptr, {}, {});
        target.webView->setDeferredLoad(true);
    }

    emitRowDataChanged(resolvedRow, {
        IsLoadedRole,
        LifecycleStateRole,
        IsLoadingRole,
        LoadProgressRole,
        IsAudibleRole,
        IsInPipRole,
        HoveredUrlRole,
        InitialUrlRole,
    });
    emit tabLifecycleStateChanged(tabId, lifecycleStateToString(LifecycleState::Discarded));
    if (wasLoaded)
        emit tabUnloaded(tabId);
}


// ============================================================================
// Spaces: Moving Tabs & Folders (RAV-47)
// ============================================================================

TabManager::MoveUnit TabManager::collectMoveUnit(QString const& kind, QString const& id) const
{
    MoveUnit unit;
    QString const normalizedKind = kind.trimmed().toLower();

    if (normalizedKind == QLatin1String("tab")) {
        bool ok = false;
        int const tabId = id.toInt(&ok);
        if (!ok)
            return unit;
        auto const* tab = tabById(tabId);
        if (!tab)
            return unit;
        // I1: a tab in a split carries the whole split; a non-Essential stacked tab carries the whole stack.
        if (!tab->splitGroupId.isEmpty())
            return collectMoveUnit(QStringLiteral("split"), tab->splitGroupId);
        if (!tab->isEssential && !tab->stackId.isEmpty())
            return collectMoveUnit(QStringLiteral("stack"), tab->stackId);

        unit.kind = QStringLiteral("tab");
        unit.tabIds.append(tabId);
        unit.sourceEssential = tab->isEssential;
        unit.sourceWorkspaceId = tab->isEssential ? QString() : tab->workspaceId;
        unit.isPinned = tab->isEssential ? false : tab->isPinned;
        return unit;
    }

    if (normalizedKind == QLatin1String("stack")) {
        auto const* st = stackById(id);
        // I2: Essential stacks cannot be moved.
        if (!st || st->isEssential || st->memberTabIds.isEmpty())
            return unit;
        QSet<int> memberSet(st->memberTabIds.begin(), st->memberTabIds.end());
        for (auto const& tab : m_tabs) {
            if (memberSet.contains(tab.id))
                unit.tabIds.append(tab.id);
        }
        if (unit.tabIds.isEmpty())
            return unit;
        unit.kind = QStringLiteral("stack");
        unit.stackIds.append(st->id);
        unit.sourceWorkspaceId = st->workspaceId;
        unit.isPinned = true;
        return unit;
    }

    if (normalizedKind == QLatin1String("split")) {
        auto const* sg = splitGroupById(id);
        if (!sg || sg->paneTabIds.isEmpty())
            return unit;
        QSet<int> paneSet(sg->paneTabIds.begin(), sg->paneTabIds.end());
        for (auto const& tab : m_tabs) {
            if (paneSet.contains(tab.id))
                unit.tabIds.append(tab.id);
        }
        if (unit.tabIds.isEmpty())
            return unit;
        unit.kind = QStringLiteral("split");
        unit.splitGroupIds.append(sg->id);
        unit.sourceWorkspaceId = sg->workspaceId;
        unit.isPinned = sg->isPinned;
        return unit;
    }

    if (normalizedKind == QLatin1String("group")) {
        auto const* grp = groupById(id);
        if (!grp)
            return unit;
        unit.kind = QStringLiteral("group");
        unit.isGroupMove = true;
        unit.leadGroupId = grp->id;
        unit.sourceWorkspaceId = grp->workspaceId;
        unit.isPinned = grp->isPinned;
        unit.groupIds.append(grp->id);
        for (auto const& g : m_groups) {
            if (g.parentGroupId == grp->id)
                unit.groupIds.append(g.id);
        }
        QSet<QString> const groupSet(unit.groupIds.begin(), unit.groupIds.end());
        QSet<int> tabSet;
        for (auto const& tab : m_tabs) {
            if (!tab.isEssential && groupSet.contains(tab.groupId))
                tabSet.insert(tab.id);
        }
        // I4: Expand to whole stacks and splits until fixed point.
        QSet<QString> stackSet;
        QSet<QString> splitSet;
        bool changed = true;
        while (changed) {
            changed = false;
            QVector<int> const currentIds(tabSet.begin(), tabSet.end());
            for (int tid : currentIds) {
                auto const* tab = tabById(tid);
                if (!tab)
                    continue;
                if (!tab->stackId.isEmpty() && !stackSet.contains(tab->stackId)) {
                    if (auto const* st = stackById(tab->stackId); st && !st->isEssential) {
                        stackSet.insert(st->id);
                        unit.stackIds.append(st->id);
                        for (int mid : st->memberTabIds) {
                            if (!tabSet.contains(mid) && tabById(mid)) {
                                tabSet.insert(mid);
                                changed = true;
                            }
                        }
                    }
                }
                if (!tab->splitGroupId.isEmpty() && !splitSet.contains(tab->splitGroupId)) {
                    if (auto const* sg = splitGroupById(tab->splitGroupId)) {
                        splitSet.insert(sg->id);
                        unit.splitGroupIds.append(sg->id);
                        for (int pid : sg->paneTabIds) {
                            if (!tabSet.contains(pid) && tabById(pid)) {
                                tabSet.insert(pid);
                                changed = true;
                            }
                        }
                    }
                }
            }
        }
        for (auto const& tab : m_tabs) {
            if (tabSet.contains(tab.id))
                unit.tabIds.append(tab.id);
        }
        return unit;
    }

    return unit;
}

QVariantMap TabManager::validateMoveToWorkspace(
    MoveUnit const& unit,
    QString const& dest,
    QVariantMap const& options,
    bool preflightOnly) const
{
    auto makeResult = [&](bool ok,
                          QString const& code,
                          bool crossing,
                          QString const& fromJar,
                          QString const& toJar,
                          bool needsConfirm = false) -> QVariantMap {
        QVariantMap res;
        res.insert(QStringLiteral("ok"), ok);
        res.insert(QStringLiteral("code"), code);
        res.insert(QStringLiteral("movedTabIds"), QVariantList {});
        res.insert(QStringLiteral("workspaceId"), dest);
        res.insert(QStringLiteral("crossedBoundary"), crossing);
        res.insert(QStringLiteral("fromJar"), fromJar);
        res.insert(QStringLiteral("toJar"), toJar);
        res.insert(QStringLiteral("needsConfirm"), needsConfirm);
        res.insert(QStringLiteral("tabCount"), static_cast<int>(unit.tabIds.size()));
        res.insert(QStringLiteral("isGroup"), unit.isGroupMove);
        if (needsConfirm) {
            QVariantList members;
            for (int id : unit.tabIds)
                members.append(id);
            res.insert(QStringLiteral("memberIds"), members);
            res.insert(QStringLiteral("sourceWorkspaceId"), unit.sourceWorkspaceId);
        }
        if (auto const* ws = workspaceById(dest)) {
            res.insert(QStringLiteral("destName"), ws->name);
            res.insert(QStringLiteral("destSandboxed"), isWorkspaceSandboxed(ws->id));
            auto* cfg = effectiveConfig();
            res.insert(QStringLiteral("destOwnLogins"), cfg && cfg->spaceKeepsLogins(ws->id));
        } else {
            res.insert(QStringLiteral("destName"), QString());
            res.insert(QStringLiteral("destSandboxed"), false);
        }
        return res;
    };

    auto jarToString = [](SessionJar jar) -> QString {
        if (jar == SessionJar::AutomationOwn)
            return QStringLiteral("automation");
        return jar == SessionJar::PrivateSandbox ? QStringLiteral("sandbox") : QStringLiteral("shared");
    };

    if (unit.tabIds.isEmpty() && unit.groupIds.isEmpty())
        return makeResult(false, QStringLiteral("not-found"), false, QString(), QString());

    SessionJar fromJar = unit.sourceEssential
        ? SessionJar::Shared
        : jarFor(unit.sourceWorkspaceId, false);
    SessionJar const destJar = jarFor(dest, false);
    QString fromJarStr = jarToString(fromJar);
    QString const toJarStr = jarToString(destJar);

    auto const* destWs = workspaceById(dest);
    if (!destWs)
        return makeResult(false, QStringLiteral("invalid-destination"), false, fromJarStr, toJarStr);

    if (isAutomationWorkspace(dest) && !isAutomationSpaceEffectivelyEnabled())
        return makeResult(false, QStringLiteral("invalid-destination"), false, fromJarStr, toJarStr);

    for (int tid : unit.tabIds) {
        auto const* tab = tabById(tid);
        if (tab && (tab->agentBusy || (tab->agentActive && !tab->agentPaused && !tab->agentTakenOver))) {
            auto result = makeResult(false, QStringLiteral("assistant-active"), false, fromJarStr, toJarStr);
            if (unit.isGroupMove)
                result.insert("message", tr("Pause agents before moving this folder."));
            return result;
        }
    }

    bool const hasAnchor = options.contains(QStringLiteral("anchorTabId"))
        && options.value(QStringLiteral("anchorTabId")).toInt() > 0;
    QString const targetGroupId = options.value(QStringLiteral("targetGroupId")).toString();
    bool const hasTargetGroup = !targetGroupId.isEmpty();
    QString const section = options.value(QStringLiteral("section")).toString().trimmed().toLower();
    bool const hasSection = (section == QLatin1String("pinned") || section == QLatin1String("today"));
    bool const hasPlacement = hasAnchor || hasTargetGroup || hasSection;

    if (!unit.sourceEssential && dest == unit.sourceWorkspaceId && !hasPlacement)
        return makeResult(false, QStringLiteral("same-space"), false, fromJarStr, toJarStr);

    QSet<int> const unitTabSet(unit.tabIds.begin(), unit.tabIds.end());
    if (hasAnchor) {
        int const anchorId = options.value(QStringLiteral("anchorTabId")).toInt();
        auto const* anchorTab = tabById(anchorId);
        if (!anchorTab || anchorTab->isEssential || anchorTab->workspaceId != dest || unitTabSet.contains(anchorId))
            return makeResult(false, QStringLiteral("invalid-anchor"), false, fromJarStr, toJarStr);
    }

    if (hasTargetGroup) {
        if (unit.isGroupMove)
            return makeResult(false, QStringLiteral("invalid-anchor"), false, fromJarStr, toJarStr);
        auto const* targetGrp = groupById(targetGroupId);
        if (!targetGrp || targetGrp->workspaceId != dest)
            return makeResult(false, QStringLiteral("invalid-anchor"), false, fromJarStr, toJarStr);
    }

    bool crossing = fromJar != destJar;
    for (int tid : unit.tabIds) {
        if (auto const* tab = tabById(tid)) {
            SessionJar const tabJar = jarForTab(*tab);
            if (tabJar != destJar) {
                crossing = true;
                fromJar = tabJar;
                fromJarStr = jarToString(fromJar);
                break;
            }
        }
    }

    bool const confirmBoundary = options.value(QStringLiteral("confirmBoundary")).toBool();
    if (crossing && !confirmBoundary) {
        if (preflightOnly)
            return makeResult(true, QStringLiteral("needs-confirm"), true, fromJarStr, toJarStr, true);
        return makeResult(false, QStringLiteral("needs-confirm"), true, fromJarStr, toJarStr, true);
    }

    return makeResult(true, QStringLiteral("ok"), crossing, fromJarStr, toJarStr, false);
}

QVariantMap TabManager::checkMoveToWorkspace(
    QString const& kind,
    QString const& id,
    QString const& workspaceId, QVariantMap const& options) const
{
    MoveUnit const unit = collectMoveUnit(kind, id);
    return validateMoveToWorkspace(unit, workspaceId, options, /*preflightOnly=*/true);
}

QVariantMap TabManager::moveTabToWorkspace(
    int tabId,
    QString const& workspaceId,
    QVariantMap const& options)
{
    MoveUnit const unit = collectMoveUnit(QStringLiteral("tab"), QString::number(tabId));
    return applyWorkspaceMove(unit, workspaceId, options);
}

QVariantMap TabManager::moveStackToWorkspace(
    QString const& stackId,
    QString const& workspaceId,
    QVariantMap const& options)
{
    MoveUnit const unit = collectMoveUnit(QStringLiteral("stack"), stackId);
    return applyWorkspaceMove(unit, workspaceId, options);
}

QVariantMap TabManager::moveSplitGroupToWorkspace(
    QString const& splitGroupId,
    QString const& workspaceId,
    QVariantMap const& options)
{
    MoveUnit const unit = collectMoveUnit(QStringLiteral("split"), splitGroupId);
    return applyWorkspaceMove(unit, workspaceId, options);
}

QVariantMap TabManager::moveGroupToWorkspace(
    QString const& groupId,
    QString const& workspaceId,
    QVariantMap const& options)
{
    MoveUnit const unit = collectMoveUnit(QStringLiteral("group"), groupId);
    return applyWorkspaceMove(unit, workspaceId, options);
}

static void changeTabWorkspace(TabEntry& tab, QString const& workspaceId)
{
    if (tab.workspaceId == workspaceId)
        return;
    // A same-login move keeps the view, including its network callback.
    if (tab.webView)
        tab.webView->setInteractiveAgentPage(false);
    tab.agentPage.reset();
    tab.agentModeOverride.reset();
    tab.agentOpeningFullPage = false;
    tab.agentModeAppliesNextPage = false;
    tab.agentActivityStatus.clear();
    tab.workspaceId = workspaceId;
}

QVariantMap TabManager::applyWorkspaceMove(
    MoveUnit const& unit,
    QString const& dest,
    QVariantMap const& options)
{
    // Step 1: Validate with zero mutation prior to this point.
    QVariantMap validation = validateMoveToWorkspace(unit, dest, options, /*preflightOnly=*/false);
    if (!validation.value(QStringLiteral("ok")).toBool())
        return validation;

    bool const crossing = validation.value(QStringLiteral("crossedBoundary")).toBool();
    bool const activateOption = options.value(QStringLiteral("activate")).toBool();
    int const previouslyActiveTabId = m_activeTabId;

    bool const hasAnchor = options.contains(QStringLiteral("anchorTabId"))
        && options.value(QStringLiteral("anchorTabId")).toInt() > 0;
    int const anchorTabId = hasAnchor ? options.value(QStringLiteral("anchorTabId")).toInt() : -1;
    bool const insertAfter = options.value(QStringLiteral("insertAfter"), true).toBool();
    QString const targetGroupId = options.value(QStringLiteral("targetGroupId")).toString();
    bool const hasTargetGroup = !targetGroupId.isEmpty();
    QString const section = options.value(QStringLiteral("section")).toString().trimmed().toLower();

    QSet<int> const unitTabSet(unit.tabIds.begin(), unit.tabIds.end());
    QSet<QString> const unitGroupSet(unit.groupIds.begin(), unit.groupIds.end());

    // Step 2: Snapshot for single-level undo.
    WorkspaceMoveUndoState undoSnap;
    undoSnap.valid = true;
    undoSnap.sourceWorkspaceId = unit.sourceWorkspaceId;
    if (auto const* srcWs = workspaceById(unit.sourceWorkspaceId))
        undoSnap.sourcePrevLastActiveTabId = srcWs->lastActiveTabId;
    undoSnap.destWorkspaceId = dest;
    if (auto const* dstWs = workspaceById(dest))
        undoSnap.destPrevLastActiveTabId = dstWs->lastActiveTabId;
    undoSnap.crossedBoundary = crossing;

    QSet<QString> recordedStackIds;
    QSet<int> recordedSiblingIds;
    for (int tid : unit.tabIds) {
        int const row = findIndexById(tid);
        if (row < 0)
            continue;
        TabEntry const& t = m_tabs.at(row);
        WorkspaceMoveUndoTab ut;
        ut.tabId = t.id;
        ut.workspaceId = t.workspaceId;
        ut.isPinned = t.isPinned;
        ut.groupId = t.groupId;
        ut.stackId = t.stackId;
        ut.splitGroupId = t.splitGroupId;
        ut.isEssential = t.isEssential;
        ut.row = row;
        if (t.isEssential) {
            QString const key = t.stackId.isEmpty()
                ? essential_tab_slot_key(t.id)
                : essential_stack_slot_key(t.stackId);
            ut.essentialSlotKey = key;
            ut.essentialSlotIndex = m_essentialSlots.indexOf(key);
            if (!t.stackId.isEmpty() && !recordedStackIds.contains(t.stackId)) {
                if (auto const* essSt = stackById(t.stackId)) {
                    recordedStackIds.insert(t.stackId);
                    WorkspaceMoveUndoStack us;
                    us.entry = *essSt;
                    undoSnap.stacks.append(us);
                    for (int sibId : essSt->memberTabIds) {
                        if (!unitTabSet.contains(sibId) && !recordedSiblingIds.contains(sibId)) {
                            recordedSiblingIds.insert(sibId);
                            WorkspaceMoveUndoStackSibling sib;
                            sib.tabId = sibId;
                            sib.prevStackId = essSt->id;
                            undoSnap.stackSiblings.append(sib);
                        }
                    }
                }
            }
        }
        undoSnap.tabs.append(ut);
    }
    for (int gi = 0; gi < m_groups.size(); ++gi) {
        TabGroupEntry const& g = m_groups.at(gi);
        if (unitGroupSet.contains(g.id)) {
            WorkspaceMoveUndoGroup ug;
            ug.groupId = g.id;
            ug.workspaceId = g.workspaceId;
            ug.parentGroupId = g.parentGroupId;
            ug.isPinned = g.isPinned;
            ug.groupIndex = gi;
            undoSnap.groups.append(ug);
        }
        if (!g.isExpanded) {
            bool relevant = unitGroupSet.contains(g.id);
            if (!relevant) {
                for (int keptId : g.collapsedKeptTabIds) {
                    if (unitTabSet.contains(keptId)) {
                        relevant = true;
                        break;
                    }
                }
            }
            if (relevant)
                undoSnap.groupPrevCollapsedKept.insert(g.id, g.collapsedKeptTabIds);
        }
    }
    for (QString const& sid : unit.stackIds) {
        if (recordedStackIds.contains(sid))
            continue;
        if (auto const* st = stackById(sid)) {
            recordedStackIds.insert(sid);
            WorkspaceMoveUndoStack us;
            us.entry = *st;
            undoSnap.stacks.append(us);
        }
    }
    for (QString const& sgId : unit.splitGroupIds) {
        if (auto const* sg = splitGroupById(sgId)) {
            WorkspaceMoveUndoSplit usg;
            usg.splitGroupId = sg->id;
            usg.workspaceId = sg->workspaceId;
            usg.isPinned = sg->isPinned;
            usg.groupId = sg->groupId;
            undoSnap.splits.append(usg);
        }
    }
    if (!unitGroupSet.isEmpty() && dest != unit.sourceWorkspaceId) {
        for (auto const& arch : m_archivedTabs) {
            if (unitGroupSet.contains(arch.groupId) && arch.workspaceId != dest)
                undoSnap.archivedPrevWorkspace.insert(arch.archiveId, arch.workspaceId);
        }
    }

    if (dest != unit.sourceWorkspaceId) {
        for (auto const& group : unit.groupIds)
            revokeAutomationTarget("folder:" + group);
        for (int id : unit.tabIds)
            withdrawAutomation(id, unit.isGroupMove);
    }

    // Moving a paused tab takes it back without activating it. Revoke the old
    // assistant's access before the tab can acquire its destination's logins.
    if (dest != unit.sourceWorkspaceId) {
        for (int tid : unit.tabIds) {
            int const row = findIndexById(tid);
            if (row >= 0 && m_tabs[row].agentPaused)
                resetAgentState(row, AgentReset::Claim, {});
        }
    }

    // Step 3: Exit transient state. A page in Mini Ravel only stays there while it is on its way to
    // the main window with the same logins (RAV-192).
    for (int tid : unit.tabIds) {
        if (crossing || !activateOption)
            returnMiniRavelTab(tid);
        exitTabHtmlFullscreen(tid);
    }
    if (unitTabSet.contains(m_hoveredPaneTabId))
        m_hoveredPaneTabId = -1;
    QString const activeSplitBefore = activeSplitGroupId();
    bool const affectedActiveSplit = !activeSplitBefore.isEmpty() && unit.splitGroupIds.contains(activeSplitBefore);

    // Step 4: Active-tab fallback before mutating/unloading so WebCanvasFrame never flashes.
    if (!activateOption && dest != m_currentWorkspaceId && unitTabSet.contains(m_activeTabId))
        showNextAfterLeaving(-1, unitTabSet, /*quiet=*/false);

    // Step 5: Boundary unload synchronously BEFORE workspaceId/isEssential flips (B1-B3).
    if (crossing) {
        for (int tid : unit.tabIds)
            unloadForSessionBoundary(tid);
    }

    // Step 6: Rewrite membership.
    bool targetPinned = unit.sourceEssential ? false : unit.isPinned;
    QString destGroupId;
    if (hasTargetGroup) {
        if (auto const* tg = groupById(targetGroupId)) {
            targetPinned = tg->isPinned;
            destGroupId = tg->id;
        }
    } else if (hasAnchor) {
        if (auto const* at = tabById(anchorTabId)) {
            targetPinned = at->isPinned;
            destGroupId = at->groupId;
        }
    } else if (section == QLatin1String("pinned")) {
        targetPinned = true;
    } else if (section == QLatin1String("today")) {
        targetPinned = false;
    }

    if (unit.sourceEssential) {
        for (int tid : unit.tabIds) {
            int const r = findIndexById(tid);
            if (r < 0)
                continue;
            if (!m_tabs.at(r).stackId.isEmpty())
                removeTabFromStackInternal(tid, /*insertBesideInEssentials=*/false);
            else
                m_essentialSlots.removeAll(essential_tab_slot_key(tid));
        }
    }

    // Moving a pinned stack into Today dissolves the stack (Today tabs never stack).
    if (!targetPinned && !unit.stackIds.isEmpty()) {
        for (QString const& sid : unit.stackIds) {
            int const sIdx = findStackIndexById(sid);
            if (sIdx >= 0) {
                QVector<int> const members = m_stacks.at(sIdx).memberTabIds;
                m_stacks.remove(sIdx, this);
                for (int mid : members) {
                    if (int const mr = findIndexById(mid); mr >= 0)
                        m_tabs[mr].stackId.clear();
                }
            }
        }
    } else {
        for (QString const& sid : unit.stackIds) {
            if (auto* st = mutableStackById(sid))
                st->workspaceId = dest;
        }
    }

    for (QString const& gid : unit.groupIds) {
        if (auto* g = mutableGroupById(gid)) {
            g->workspaceId = dest;
            g->isPinned = targetPinned;
            if (gid == unit.leadGroupId && dest != unit.sourceWorkspaceId)
                g->parentGroupId.clear();
        }
    }

    for (QString const& sgId : unit.splitGroupIds) {
        if (auto* sg = mutableSplitGroupById(sgId)) {
            sg->workspaceId = dest;
            sg->isPinned = targetPinned;
            if (unit.isGroupMove) {
                if (!unitGroupSet.contains(sg->groupId))
                    sg->groupId = unit.leadGroupId;
            } else {
                sg->groupId = destGroupId;
            }
        }
    }

    QVector<int> clearedLeftTabIds;
    bool clearedAnyLeft = false;
    for (int tid : unit.tabIds) {
        int const r = findIndexById(tid);
        if (r < 0)
            continue;
        bool const wasLeft = m_tabs[r].leftForUser;
        bool const wasAgentOpened = m_tabs[r].agentOpened;
        changeTabWorkspace(m_tabs[r], dest);
        m_tabs[r].isEssential = false;
        m_tabs[r].isPinned = targetPinned;
        if (wasLeft || (wasAgentOpened && !isAutomationWorkspace(dest))) {
            m_tabs[r].leftForUser = false;
            m_tabs[r].leftByAgent.clear();
            m_tabs[r].agentOpened = false;
            m_tabs[r].agentActive = false;
            m_tabs[r].agentPaused = false;
            m_tabs[r].agentLive = false;
            m_tabs[r].agentBusy = false;
            if (wasAgentOpened && m_tabs[r].isMuted) {
                m_tabs[r].isMuted = false;
                if (m_tabs[r].webView)
                    m_tabs[r].webView->setMuted(false);
            }
            bool const nowSandboxed = isTabSandboxedSession(m_tabs[r]);
            if (m_tabs[r].webView && m_tabs[r].webView->privateSession() != nowSandboxed)
                m_tabs[r].webView->setPrivateSession(nowSandboxed);
            if (wasLeft) {
                m_tabs[r].agentTakenOver = true;
                clearedLeftTabIds.append(tid);
                clearedAnyLeft = true;
            }
        }
        if (unit.isGroupMove) {
            if (!unitGroupSet.contains(m_tabs[r].groupId))
                m_tabs[r].groupId = unit.leadGroupId;
        } else {
            m_tabs[r].groupId = destGroupId;
        }
    }

    // Step 7: Reposition in m_tabs using beginMoveRows/endMoveRows only (keeps WebViews alive).
    if (!unit.tabIds.isEmpty()) {
        int resolvedAnchorId = -1;
        bool resolvedInsertAfter = true;

        if (hasAnchor) {
            resolvedAnchorId = anchorTabId;
            resolvedInsertAfter = insertAfter;
            if (auto const* at = tabById(anchorTabId)) {
                if (!at->splitGroupId.isEmpty()) {
                    int edgeRow = findIndexById(anchorTabId);
                    for (int i = 0; i < m_tabs.size(); ++i) {
                        if (m_tabs.at(i).splitGroupId == at->splitGroupId)
                            edgeRow = insertAfter ? std::max(edgeRow, i) : std::min(edgeRow, i);
                    }
                    if (edgeRow >= 0 && edgeRow < m_tabs.size())
                        resolvedAnchorId = m_tabs.at(edgeRow).id;
                } else if (!at->stackId.isEmpty()) {
                    int edgeRow = findIndexById(anchorTabId);
                    for (int i = 0; i < m_tabs.size(); ++i) {
                        if (m_tabs.at(i).stackId == at->stackId)
                            edgeRow = insertAfter ? std::max(edgeRow, i) : std::min(edgeRow, i);
                    }
                    if (edgeRow >= 0 && edgeRow < m_tabs.size())
                        resolvedAnchorId = m_tabs.at(edgeRow).id;
                }
            }
        } else {
            // Default placement: after the last row in targetGroup (if given), else last row of dest in same section, else last row of dest.
            if (hasTargetGroup) {
                for (int i = static_cast<int>(m_tabs.size()) - 1; i >= 0; --i) {
                    auto const& cand = m_tabs.at(i);
                    if (!unitTabSet.contains(cand.id) && !cand.isEssential
                        && cand.workspaceId == dest && cand.groupId == destGroupId) {
                        resolvedAnchorId = cand.id;
                        break;
                    }
                }
            }
            if (resolvedAnchorId < 0) {
                for (int i = static_cast<int>(m_tabs.size()) - 1; i >= 0; --i) {
                    auto const& cand = m_tabs.at(i);
                    if (!unitTabSet.contains(cand.id) && !cand.isEssential
                        && cand.workspaceId == dest && cand.isPinned == targetPinned) {
                        resolvedAnchorId = cand.id;
                        break;
                    }
                }
            }
            if (resolvedAnchorId < 0) {
                for (int i = static_cast<int>(m_tabs.size()) - 1; i >= 0; --i) {
                    auto const& cand = m_tabs.at(i);
                    if (!unitTabSet.contains(cand.id) && !cand.isEssential && cand.workspaceId == dest) {
                        resolvedAnchorId = cand.id;
                        break;
                    }
                }
            }
            resolvedInsertAfter = true;
        }

        if (resolvedAnchorId >= 0) {
            moveTabRowsBeside(unit.tabIds, resolvedAnchorId, resolvedInsertAfter);
        } else {
            // Destination has no other tabs: move unit rows to the end of m_tabs in relative order.
            for (int tid : unit.tabIds) {
                int const fromRow = findIndexById(tid);
                int const desiredRow = static_cast<int>(m_tabs.size()) - 1;
                if (fromRow >= 0 && fromRow != desiredRow) {
                    beginMoveRows(QModelIndex(), fromRow, fromRow, QModelIndex(), desiredRow + 1);
                    m_tabs.move(fromRow, desiredRow);
                    endMoveRows();
                }
            }
        }
    }

    // Move carried TabGroupEntry items to the end of m_groups so empty folders append last.
    if (!unitGroupSet.isEmpty() && dest != unit.sourceWorkspaceId) {
        QVector<TabGroupEntry> carried;
        QVector<TabGroupEntry> remaining;
        remaining.reserve(m_groups.size());
        for (auto const& g : m_groups) {
            if (unitGroupSet.contains(g.id))
                carried.append(g);
            else
                remaining.append(g);
        }
        remaining.append(carried);
        m_groups.replace(std::move(remaining), this);
    }

    // Step 8: Space bookkeeping.
    if (!unit.sourceEssential && dest != unit.sourceWorkspaceId) {
        if (auto* srcWs = mutableWorkspaceById(unit.sourceWorkspaceId);
            srcWs && unitTabSet.contains(srcWs->lastActiveTabId)) {
            srcWs->lastActiveTabId = -1;
        }
    }
    if (unitTabSet.contains(previouslyActiveTabId)) {
        if (auto* dstWs = mutableWorkspaceById(dest))
            dstWs->lastActiveTabId = previouslyActiveTabId;
    }
    if (!unitGroupSet.isEmpty() && dest != unit.sourceWorkspaceId) {
        bool archivedChanged = false;
        if (crossing) {
            forgetClosedSteps([&](ClosedTabRecord const& rec) { return unitGroupSet.contains(rec.groupId); });
            archivedChanged = m_archivedTabs.removeIf([&](ArchivedTabEntry const& entry) {
                if (!unitGroupSet.contains(entry.groupId))
                    return false;
                m_lastArchivedIds.removeAll(entry.archiveId);
                return true;
            }) > 0;
        }
        for (auto& arch : m_archivedTabs) {
            if (unitGroupSet.contains(arch.groupId) && arch.workspaceId != dest) {
                arch.workspaceId = dest;
                archivedChanged = true;
            }
        }
        for (auto& step : m_closedTabs) {
            for (auto& closed : step.tabs) {
                if (unitGroupSet.contains(closed.groupId) && closed.workspaceId != dest)
                    closed.workspaceId = dest;
            }
        }
        if (archivedChanged)
            emit archiveChanged();
    }
    if (hasTidyUndo()) {
        bool tidyAffected = false;
        for (auto const& b : m_tidyUndoState.tabBackups) {
            if (unitTabSet.contains(b.tabId)) {
                tidyAffected = true;
                break;
            }
        }
        if (!tidyAffected) {
            for (QString const& cg : m_tidyUndoState.createdGroupIds) {
                if (unitGroupSet.contains(cg)) {
                    tidyAffected = true;
                    break;
                }
            }
        }
        if (tidyAffected)
            dismissTidyNotice();
    }

    // Record post-move fingerprints for I-1 undo mutation detection & dissolved stack sibling restore.
    for (auto& ut : undoSnap.tabs) {
        if (auto const* t = tabById(ut.tabId)) {
            ut.postWorkspaceId = t->workspaceId;
            ut.postIsPinned = t->isPinned;
            ut.postGroupId = t->groupId;
            ut.postStackId = t->stackId;
            ut.postSplitGroupId = t->splitGroupId;
            ut.postIsEssential = t->isEssential;
        }
    }
    for (auto& ug : undoSnap.groups) {
        if (auto const* g = groupById(ug.groupId)) {
            ug.postWorkspaceId = g->workspaceId;
            ug.postParentGroupId = g->parentGroupId;
            ug.postIsPinned = g->isPinned;
        }
    }
    for (auto& usg : undoSnap.splits) {
        if (auto const* sg = splitGroupById(usg.splitGroupId)) {
            usg.postWorkspaceId = sg->workspaceId;
            usg.postIsPinned = sg->isPinned;
            usg.postGroupId = sg->groupId;
            usg.postPaneTabIds = sg->paneTabIds;
        }
    }
    for (auto& us : undoSnap.stacks) {
        if (auto const* st = stackById(us.entry.id)) {
            us.existedPostMove = true;
            us.postWorkspaceId = st->workspaceId;
            us.postMemberTabIds = st->memberTabIds;
        } else {
            us.existedPostMove = false;
            us.postWorkspaceId.clear();
            us.postMemberTabIds.clear();
        }
    }
    for (auto& sib : undoSnap.stackSiblings) {
        if (auto const* t = tabById(sib.tabId)) {
            sib.postWorkspaceId = t->workspaceId;
            sib.postIsPinned = t->isPinned;
            sib.postGroupId = t->groupId;
            sib.postStackId = t->stackId;
            sib.postSplitGroupId = t->splitGroupId;
            sib.postIsEssential = t->isEssential;
            if (t->isEssential && t->stackId.isEmpty()) {
                QString const standaloneKey = essential_tab_slot_key(t->id);
                if (m_essentialSlots.contains(standaloneKey))
                    sib.tempStandaloneEssentialKey = standaloneKey;
            }
        }
    }

    m_workspaceMoveUndo = std::move(undoSnap);
    m_lastWorkspaceMoveKind = unit.kind;

    // Step 9: Emit signals.
    QList<int> changedRoles {
        IsEssentialRole,
        IsPinnedRole,
        GroupIdRole,
        StackIdRole,
        SplitGroupIdRole,
        WorkspaceIdRole,
        WorkspaceProfileKeyRole,
        WorkspaceSandboxedRole,
        LeftForUserRole,
        LeftByAgentRole,
        AgentOpenedRole,
        IsMutedRole,
    };
    if (crossing) {
        changedRoles.append({
            IsLoadedRole,
            LifecycleStateRole,
            IsLoadingRole,
            LoadProgressRole,
            IsAudibleRole,
            IsInPipRole,
            HoveredUrlRole,
            InitialUrlRole,
        });
    }
    QVariantList movedIds;
    movedIds.reserve(unit.tabIds.size());
    for (int tid : unit.tabIds) {
        movedIds.append(tid);
        if (int const r = findIndexById(tid); r >= 0)
            emitRowDataChanged(r, changedRoles);
    }

    QString leadTitle;
    if (unit.isGroupMove) {
        if (auto const* grp = groupById(unit.leadGroupId))
            leadTitle = grp->name;
    } else if (!unit.tabIds.isEmpty()) {
        if (auto const* lead = tabById(unit.tabIds.first()))
            leadTitle = lead->title;
    }

    for (int tid : clearedLeftTabIds) {
        emit tabLeftForUserChanged(tid, false);
        emit tabAgentTakenOver(tid);
    }
    if (clearedAnyLeft)
        scheduleSessionSave();
    emit workspaceMoveUndoChanged();
    emit workspacesChanged();
    emit structureChanged();
    if (affectedActiveSplit || activeSplitGroupId() != activeSplitBefore)
        emit activeTabStateChanged();
    emit tabsMovedToWorkspace(dest, movedIds, leadTitle, crossing);

    // Step 10: Optional activate ("Move & go").
    if (activateOption) {
        QScopedValueRollback landing(m_landingMiniRavelTabId);
        if (!unit.tabIds.isEmpty() && isTabInMiniRavel(unit.tabIds.first())) {
            // Land on the page itself, not on another tab of the Space first.
            m_landingMiniRavelTabId = unit.tabIds.first();
            setWorkspaceLastActiveTab(dest, unit.tabIds.first());
        }
        switchWorkspace(dest);
        if (!unit.tabIds.isEmpty())
            activateTab(unit.tabIds.first());
    }

    validation.insert(QStringLiteral("ok"), true);
    validation.insert(QStringLiteral("code"), QStringLiteral("ok"));
    validation.insert(QStringLiteral("movedTabIds"), movedIds);
    return validation;
}

bool TabManager::openTabInSpace(int tabId)
{
    auto const* tab = tabById(tabId);
    if (!tab)
        return false;
    if (tab->isEssential)
        return activateTab(tabId);
    QString const targetWs = tab->workspaceId;
    if (!targetWs.isEmpty() && targetWs != m_currentWorkspaceId) {
        if (!switchWorkspace(targetWs))
            return false;
    }
    return activateTab(tabId);
}

bool TabManager::openStackInSpace(QString const& stackId)
{
    auto const* st = stackById(stackId);
    if (!st || st->memberTabIds.isEmpty())
        return false;
    if (!st->isEssential && !st->workspaceId.isEmpty() && st->workspaceId != m_currentWorkspaceId) {
        if (!switchWorkspace(st->workspaceId))
            return false;
    }
    return activateStack(stackId);
}

QVariantList TabManager::moveDestinationsFor(QString const& kind, QString const& id) const
{
    QVariantList result;
    if (visibleWorkspaceCount() < 2)
        return result;

    MoveUnit const unit = collectMoveUnit(kind, id);
    if (unit.tabIds.isEmpty() && unit.groupIds.isEmpty())
        return result;

    auto* cfg = effectiveConfig();
    QColor const defaultAccent = cfg ? cfg->accent() : QColor(QStringLiteral("#7AA2F7"));

    for (auto const& ws : m_workspaces) {
        if (isAutomationWorkspace(ws.id) && !isAutomationSpaceEffectivelyEnabled())
            continue;
        if (!unit.sourceEssential && ws.id == unit.sourceWorkspaceId)
            continue;
        QVariantMap const pre = validateMoveToWorkspace(unit, ws.id, {}, /*preflightOnly=*/true);
        QVariantMap entry;
        entry.insert(QStringLiteral("workspaceId"), ws.id);
        entry.insert(QStringLiteral("name"), ws.name);
        entry.insert(QStringLiteral("icon"), ws.icon);
        entry.insert(QStringLiteral("accent"), (ws.accent.isValid() && ws.accent.alpha() > 0) ? ws.accent : defaultAccent);
        entry.insert(QStringLiteral("isSandboxed"), isWorkspaceSandboxed(ws.id));
        entry.insert(QStringLiteral("needsConfirm"), pre.value(QStringLiteral("needsConfirm")).toBool());
        entry.insert(QStringLiteral("blockedReason"), pre.value(QStringLiteral("ok")).toBool() ? QString() : pre.value(QStringLiteral("code")).toString());
        result.append(entry);
    }
    return result;
}

bool TabManager::undoLastWorkspaceMove(bool confirmBoundary)
{
    if (!m_workspaceMoveUndo.valid)
        return false;

    if (!confirmBoundary && m_workspaceMoveUndo.crossedBoundary) {
        auto const original = m_workspaceMoveUndo.sourceWorkspaceId.isEmpty()
            ? defaultSharedWorkspaceId() : m_workspaceMoveUndo.sourceWorkspaceId;
        if (!original.isEmpty())
            emit boundaryConfirmationRequested("undo", -1, original);
        return false;
    }

    // I-2: Validate source and destination Spaces still exist before mutating anything.
    if (m_workspaceMoveUndo.destWorkspaceId.isEmpty() || !workspaceById(m_workspaceMoveUndo.destWorkspaceId)) {
        dismissWorkspaceMoveUndo();
        return false;
    }
    if (!m_workspaceMoveUndo.sourceWorkspaceId.isEmpty() && !workspaceById(m_workspaceMoveUndo.sourceWorkspaceId)) {
        dismissWorkspaceMoveUndo();
        return false;
    }

    QSet<int> snapTabIds;
    for (auto const& ut : m_workspaceMoveUndo.tabs)
        snapTabIds.insert(ut.tabId);
    QSet<QString> snapGroupIds;
    for (auto const& ug : m_workspaceMoveUndo.groups)
        snapGroupIds.insert(ug.groupId);
    QSet<QString> snapSplitIds;
    for (auto const& usg : m_workspaceMoveUndo.splits)
        snapSplitIds.insert(usg.splitGroupId);
    QSet<QString> snapStackIds;
    for (auto const& us : m_workspaceMoveUndo.stacks)
        snapStackIds.insert(us.entry.id);

    // I-1: Validate all snapshot entities still exist AND match their post-move fingerprints.
    for (auto const& ut : m_workspaceMoveUndo.tabs) {
        int const row = findIndexById(ut.tabId);
        if (row < 0) {
            dismissWorkspaceMoveUndo();
            return false;
        }
        TabEntry const& cur = m_tabs.at(row);
        if ((cur.agentActive && !cur.agentPaused && !cur.agentTakenOver)
            || cur.workspaceId != ut.postWorkspaceId
            || cur.isPinned != ut.postIsPinned
            || cur.groupId != ut.postGroupId
            || cur.stackId != ut.postStackId
            || cur.splitGroupId != ut.postSplitGroupId
            || cur.isEssential != ut.postIsEssential) {
            dismissWorkspaceMoveUndo();
            return false;
        }
        if (!ut.workspaceId.isEmpty() && !workspaceById(ut.workspaceId)) {
            dismissWorkspaceMoveUndo();
            return false;
        }
        if (!ut.groupId.isEmpty() && !snapGroupIds.contains(ut.groupId)) {
            auto const* oldFolder = groupById(ut.groupId);
            // A stacked or split tab cannot simply follow its old folder to the other section
            // (stacks are Pinned-only, splits carry their own flag), so that undo is refused.
            if (!oldFolder
                || (oldFolder->isPinned != ut.isPinned && (!ut.stackId.isEmpty() || !ut.splitGroupId.isEmpty()))) {
                dismissWorkspaceMoveUndo();
                return false;
            }
        }
        if (!ut.splitGroupId.isEmpty() && !snapSplitIds.contains(ut.splitGroupId) && !splitGroupById(ut.splitGroupId)) {
            dismissWorkspaceMoveUndo();
            return false;
        }
    }
    for (auto const& ug : m_workspaceMoveUndo.groups) {
        auto const* curG = groupById(ug.groupId);
        if (!curG
            || curG->workspaceId != ug.postWorkspaceId
            || curG->parentGroupId != ug.postParentGroupId
            || curG->isPinned != ug.postIsPinned
            || (!ug.workspaceId.isEmpty() && !workspaceById(ug.workspaceId))
            || (!ug.parentGroupId.isEmpty() && !snapGroupIds.contains(ug.parentGroupId) && !groupById(ug.parentGroupId))) {
            dismissWorkspaceMoveUndo();
            return false;
        }
    }
    for (auto const& usg : m_workspaceMoveUndo.splits) {
        auto const* curSg = splitGroupById(usg.splitGroupId);
        if (!curSg
            || curSg->workspaceId != usg.postWorkspaceId
            || curSg->isPinned != usg.postIsPinned
            || curSg->groupId != usg.postGroupId
            || curSg->paneTabIds != usg.postPaneTabIds) {
            dismissWorkspaceMoveUndo();
            return false;
        }
    }
    for (auto const& us : m_workspaceMoveUndo.stacks) {
        auto const* curSt = stackById(us.entry.id);
        if (us.existedPostMove) {
            if (!curSt
                || curSt->workspaceId != us.postWorkspaceId
                || curSt->memberTabIds != us.postMemberTabIds) {
                dismissWorkspaceMoveUndo();
                return false;
            }
        } else {
            if (curSt != nullptr) {
                dismissWorkspaceMoveUndo();
                return false;
            }
        }
    }
    for (auto const& sib : m_workspaceMoveUndo.stackSiblings) {
        auto const* curSib = tabById(sib.tabId);
        if (!curSib
            || curSib->workspaceId != sib.postWorkspaceId
            || curSib->isPinned != sib.postIsPinned
            || curSib->groupId != sib.postGroupId
            || curSib->stackId != sib.postStackId
            || curSib->splitGroupId != sib.postSplitGroupId
            || curSib->isEssential != sib.postIsEssential) {
            dismissWorkspaceMoveUndo();
            return false;
        }
        if (!sib.tempStandaloneEssentialKey.isEmpty()
            && !m_essentialSlots.contains(sib.tempStandaloneEssentialKey)) {
            dismissWorkspaceMoveUndo();
            return false;
        }
    }

    // Probes B2/B3: Refuse undo if any non-snapshot tab, subgroup, split group, or stack
    // now references a moved folder ID or moved tab ID (prevents cross-Space dangling refs).
    if (!snapGroupIds.isEmpty()) {
        for (auto const& tab : m_tabs) {
            if (!snapTabIds.contains(tab.id) && !tab.groupId.isEmpty() && snapGroupIds.contains(tab.groupId)) {
                dismissWorkspaceMoveUndo();
                return false;
            }
        }
        for (auto const& grp : m_groups) {
            if (!snapGroupIds.contains(grp.id) && !grp.parentGroupId.isEmpty() && snapGroupIds.contains(grp.parentGroupId)) {
                dismissWorkspaceMoveUndo();
                return false;
            }
        }
    }
    for (auto const& sg : m_splitGroups) {
        if (snapSplitIds.contains(sg.id))
            continue;
        if (!sg.groupId.isEmpty() && snapGroupIds.contains(sg.groupId)) {
            dismissWorkspaceMoveUndo();
            return false;
        }
        for (int pid : sg.paneTabIds) {
            if (snapTabIds.contains(pid)) {
                dismissWorkspaceMoveUndo();
                return false;
            }
        }
    }
    for (auto const& st : m_stacks) {
        if (snapStackIds.contains(st.id))
            continue;
        for (int mid : st.memberTabIds) {
            if (snapTabIds.contains(mid)) {
                dismissWorkspaceMoveUndo();
                return false;
            }
        }
    }

    // The snapshot restores placement only. A new admission at the destination
    // must end too, before any signal announces the undo.
    for (auto const& group : snapGroupIds)
        revokeAutomationTarget("folder:" + group);
    for (int id : snapTabIds)
        withdrawAutomation(id, true);
    WorkspaceMoveUndoState const snap = std::move(m_workspaceMoveUndo);
    m_workspaceMoveUndo = {};
    emit workspaceMoveUndoChanged();

    // If the active tab goes back to a Space that is not on screen, pick a new active tab in
    // the Space on screen first, as moveTabToWorkspace does (RAV-56 bug 10).
    for (auto const& ut : snap.tabs) {
        if (ut.tabId != m_activeTabId || ut.isEssential || ut.workspaceId == m_currentWorkspaceId)
            continue;
        showNextAfterLeaving(-1, snapTabIds);
        break;
    }

    // B-1: Compare current jar against restored jar for EVERY restored tab and unload before flipping.
    bool anyUnloadedOnUndo = false;
    for (auto const& ut : snap.tabs) {
        auto const* curTab = tabById(ut.tabId);
        if (!curTab)
            continue;
        SessionJar const currentJar = jarForTab(*curTab);
        if (curTab->agentPaused && curTab->workspaceId != ut.workspaceId)
            resetAgentState(findIndexById(ut.tabId), AgentReset::Claim, {});
        SessionJar const restoredJar = jarFor(ut.workspaceId, ut.isEssential);
        if (currentJar != restoredJar) {
            unloadForSessionBoundary(ut.tabId);
            anyUnloadedOnUndo = true;
        }
    }

    // Restore groups.
    for (auto const& ug : snap.groups) {
        if (auto* g = mutableGroupById(ug.groupId)) {
            g->workspaceId = ug.workspaceId;
            g->parentGroupId = ug.parentGroupId;
            g->isPinned = ug.isPinned;
        }
    }
    if (!snap.groups.isEmpty()) {
        QVector<WorkspaceMoveUndoGroup> sortedGroups = snap.groups;
        std::sort(sortedGroups.begin(), sortedGroups.end(), [](auto const& a, auto const& b) {
            return a.groupIndex < b.groupIndex;
        });
        for (auto const& ug : sortedGroups) {
            int const curIdx = findGroupIndexById(ug.groupId);
            if (curIdx < 0)
                continue;
            int const targetIdx = std::clamp(ug.groupIndex, 0, static_cast<int>(m_groups.size()) - 1);
            if (curIdx != targetIdx)
                m_groups.move(curIdx, targetIdx);
        }
    }

    // Restore stacks.
    for (auto const& us : snap.stacks) {
        if (auto* existing = mutableStackById(us.entry.id)) {
            *existing = us.entry;
        } else {
            m_stacks.append(us.entry);
        }
    }

    // Restore remaining sibling(s) of any Essential/Pinned stack dissolved by the move (I-1 Probe E).
    for (auto const& sib : snap.stackSiblings) {
        int const sibRow = findIndexById(sib.tabId);
        if (sibRow >= 0)
            m_tabs[sibRow].stackId = sib.prevStackId;
        if (!sib.tempStandaloneEssentialKey.isEmpty()) {
            QString const stackKey = essential_stack_slot_key(sib.prevStackId);
            int const tempSlotIdx = m_essentialSlots.indexOf(sib.tempStandaloneEssentialKey);
            if (tempSlotIdx >= 0) {
                if (m_essentialSlots.contains(stackKey))
                    m_essentialSlots.removeAt(tempSlotIdx);
                else
                    m_essentialSlots[tempSlotIdx] = stackKey;
            }
        }
    }

    // Restore splits.
    for (auto const& usg : snap.splits) {
        if (auto* sg = mutableSplitGroupById(usg.splitGroupId)) {
            sg->workspaceId = usg.workspaceId;
            sg->isPinned = usg.isPinned;
            sg->groupId = usg.groupId;
        }
    }

    // Restore tab metadata and Essential slots.
    QSet<int> snapTabSet;
    for (auto const& ut : snap.tabs) {
        snapTabSet.insert(ut.tabId);
        int const r = findIndexById(ut.tabId);
        if (r < 0)
            continue;
        changeTabWorkspace(m_tabs[r], ut.workspaceId);
        m_tabs[r].isPinned = ut.isPinned;
        // The old folder may have moved between Pinned and Today while the Undo toast was up:
        // the tab takes the folder's kind (RAV-56 bug 9). Folders in the snapshot are already back.
        if (!ut.isEssential && !ut.groupId.isEmpty()) {
            if (auto const* folder = groupById(ut.groupId))
                m_tabs[r].isPinned = folder->isPinned;
        }
        m_tabs[r].groupId = ut.groupId;
        m_tabs[r].stackId = ut.stackId;
        m_tabs[r].splitGroupId = ut.splitGroupId;
        m_tabs[r].isEssential = ut.isEssential;
        if (ut.isEssential && !ut.essentialSlotKey.isEmpty() && !m_essentialSlots.contains(ut.essentialSlotKey)) {
            int const insertAt = (ut.essentialSlotIndex >= 0)
                ? std::clamp(ut.essentialSlotIndex, 0, static_cast<int>(m_essentialSlots.size()))
                : static_cast<int>(m_essentialSlots.size());
            m_essentialSlots.insert(insertAt, ut.essentialSlotKey);
        }
    }

    // Restore exact row order via beginMoveRows/endMoveRows.
    if (!snap.tabs.isEmpty()) {
        QVector<int> desiredOrder;
        desiredOrder.reserve(m_tabs.size());
        for (auto const& tab : m_tabs) {
            if (!snapTabSet.contains(tab.id))
                desiredOrder.append(tab.id);
        }
        QVector<WorkspaceMoveUndoTab> sortedTabs = snap.tabs;
        std::sort(sortedTabs.begin(), sortedTabs.end(), [](auto const& a, auto const& b) {
            return a.row < b.row;
        });
        for (auto const& ut : sortedTabs) {
            int const pos = std::clamp(ut.row, 0, static_cast<int>(desiredOrder.size()));
            desiredOrder.insert(pos, ut.tabId);
        }
        for (int targetPos = 0; targetPos < desiredOrder.size(); ++targetPos) {
            int const curPos = findIndexById(desiredOrder.at(targetPos));
            if (curPos < 0 || curPos == targetPos)
                continue;
            int const destRow = (curPos < targetPos) ? (targetPos + 1) : targetPos;
            beginMoveRows(QModelIndex(), curPos, curPos, QModelIndex(), destRow);
            m_tabs.move(curPos, targetPos);
            endMoveRows();
        }
    }

    // Restore workspace lastActiveTabId and archived entries.
    if (auto* srcWs = mutableWorkspaceById(snap.sourceWorkspaceId))
        srcWs->lastActiveTabId = snap.sourcePrevLastActiveTabId;
    if (auto* dstWs = mutableWorkspaceById(snap.destWorkspaceId))
        dstWs->lastActiveTabId = snap.destPrevLastActiveTabId;
    if (!snap.archivedPrevWorkspace.isEmpty()) {
        bool archivedChanged = false;
        for (auto& arch : m_archivedTabs) {
            auto it = snap.archivedPrevWorkspace.constFind(arch.archiveId);
            if (it != snap.archivedPrevWorkspace.constEnd()) {
                arch.workspaceId = it.value();
                archivedChanged = true;
            }
        }
        if (archivedChanged)
            emit archiveChanged();
    }

    // RAV-4 review nit: restore pre-move collapsed-folder kept tabs on undo.
    if (!snap.groupPrevCollapsedKept.isEmpty()) {
        QSet<QString> movedGroupIds;
        for (auto const& ug : snap.groups)
            movedGroupIds.insert(ug.groupId);
        for (auto it = snap.groupPrevCollapsedKept.constBegin(); it != snap.groupPrevCollapsedKept.constEnd(); ++it) {
            auto* g = mutableGroupById(it.key());
            if (!g || g->isExpanded)
                continue;
            if (movedGroupIds.contains(g->id)) {
                g->collapsedKeptTabIds = it.value();
            } else {
                for (int keptId : it.value()) {
                    if (snapTabSet.contains(keptId) && !g->collapsedKeptTabIds.contains(keptId))
                        g->collapsedKeptTabIds.append(keptId);
                }
            }
        }
    }

    QList<int> roles {
        IsEssentialRole,
        IsPinnedRole,
        GroupIdRole,
        StackIdRole,
        SplitGroupIdRole,
        WorkspaceIdRole,
        WorkspaceProfileKeyRole,
        WorkspaceSandboxedRole,
    };
    if (anyUnloadedOnUndo) {
        roles.append({
            IsLoadedRole,
            LifecycleStateRole,
            IsLoadingRole,
            LoadProgressRole,
            IsAudibleRole,
            IsInPipRole,
            HoveredUrlRole,
            InitialUrlRole,
        });
    }
    for (auto const& ut : snap.tabs) {
        if (int const r = findIndexById(ut.tabId); r >= 0)
            emitRowDataChanged(r, roles);
    }
    for (auto const& sib : snap.stackSiblings) {
        if (int const r = findIndexById(sib.tabId); r >= 0)
            emitRowDataChanged(r, { StackIdRole });
    }

    emit workspacesChanged();
    emit structureChanged();
    emit activeTabStateChanged();
    return true;
}

void TabManager::dismissWorkspaceMoveUndo()
{
    if (!m_workspaceMoveUndo.valid)
        return;
    m_workspaceMoveUndo = {};
    emit workspaceMoveUndoChanged();
}


// ============================================================================
// Workspaces / Spaces (§4.3)
// ============================================================================

QString TabManager::createWorkspace(QString const& name, QString const& icon, QColor const& accent)
{
    QString const trimmedName = name.trimmed();
    QSet<QString> usedIds;
    for (WorkspaceEntry const& existing : m_workspaces)
        usedIds.insert(existing.id);
    if (auto* cfg = effectiveConfig()) {
        for (QString const& key : cfg->configuredAutomationSpaceKeys())
            usedIds.insert(key);
    }

    QString candidateId;
    do {
        candidateId = QStringLiteral("space-%1").arg(m_nextWorkspaceId++);
    } while (usedIds.contains(candidateId));

    WorkspaceEntry ws;
    ws.id = candidateId;
    ws.name = trimmedName.isEmpty() ? QStringLiteral("Space %1").arg(m_workspaces.size() + 1) : trimmedName;
    ws.icon = icon.trimmed();
    ws.accent = (accent.isValid() && accent.alpha() > 0) ? accent : QColor();
    ws.lastActiveTabId = -1;
    ws.profileKey = ws.id;

    m_workspaces.append(ws);
    seedWorkspacePolicySnapshot(ws);
    emit workspacesChanged();
    return ws.id;
}

void TabManager::migrateLegacySpaceAutomationKeys()
{
    // Display names can be reused. Only stable Space IDs confer permissions.
}

bool TabManager::hasAutomationSpace() const
{
    for (WorkspaceEntry const& ws : m_workspaces) {
        if (isAutomationWorkspace(ws.id))
            return true;
    }
    return false;
}

bool TabManager::isAutomationSpaceEffectivelyEnabled() const
{
    auto* cfg = effectiveConfig();
    return cfg && cfg->automationEnabled() && cfg->automationSpaceEnabled();
}

int TabManager::visibleWorkspaceCount() const
{
    bool const autoSpaceVisible = isAutomationSpaceEffectivelyEnabled();
    int count = 0;
    for (WorkspaceEntry const& ws : m_workspaces) {
        if (isAutomationWorkspace(ws.id) && !autoSpaceVisible)
            continue;
        ++count;
    }
    return count;
}

QString TabManager::ensureAutomationSpace()
{
    for (WorkspaceEntry& ws : m_workspaces) {
        if (isAutomationWorkspace(ws.id)) {
            bool iconHealed = false;
            if (ws.icon == QStringLiteral("sparkle")) {
                ws.icon.clear();
                iconHealed = true;
            }
            if (auto* cfg = effectiveConfig(); cfg && !cfg->rawSpaceAutomationPolicy(ws.id).has_value())
                cfg->configureAutomationSpaceDefaults(ws.id);
            if (!m_lastWorkspaceSandboxed.contains(ws.id))
                seedWorkspacePolicySnapshot(ws);
            if (iconHealed) {
                emit workspacesChanged();
                scheduleSessionSave();
            }
            return ws.id;
        }
    }

    WorkspaceEntry ws;
    ws.id = QStringLiteral("automation");
    ws.name = QStringLiteral("Automation");
    ws.icon = QString();
    ws.accent = QColor(QStringLiteral("#7AA2F7"));
    ws.lastActiveTabId = -1;
    ws.profileKey = ws.id;

    // Configure Automation defaults BEFORE emitting workspacesChanged() so newly-created
    // SettingsAutomation Space cards immediately render Read-only + allow_agent_auth = false
    // without overwriting an existing user's saved policy.
    if (auto* cfg = effectiveConfig(); cfg && !cfg->rawSpaceAutomationPolicy(ws.id).has_value())
        cfg->configureAutomationSpaceDefaults(ws.id);

    m_workspaces.append(ws);
    seedWorkspacePolicySnapshot(ws);
    emit workspacesChanged();
    scheduleSessionSave();
    return ws.id;
}

bool TabManager::updateWorkspace(QString const& id, QString const& name, QString const& icon, QColor const& accent)
{
    auto* ws = mutableWorkspaceById(id);
    if (!ws)
        return false;

    QString const trimmedName = name.trimmed();
    if (!trimmedName.isEmpty())
        ws->name = trimmedName;
    ws->icon = icon.trimmed();
    ws->accent = (accent.isValid() && accent.alpha() > 0) ? accent : QColor();

    emit workspacesChanged();
    if (id == m_currentWorkspaceId)
        emit activeWorkspaceChanged();
    emit structureChanged();
    return true;
}

bool TabManager::deleteWorkspace(QString const& id)
{
    if (m_workspaces.size() <= 1)
        return false;
    int const wsIdx = findWorkspaceIndexById(id);
    if (wsIdx < 0)
        return false;

    // Never allow deleting the last non-automation user Space (even while the dedicated
    // Automation Space is visible), so disabling Automation can never strand the user.
    if (!isAutomationWorkspace(id) && nonAutomationWorkspaceCount() <= 1)
        return false;

    bool const autoSpaceVisible = isAutomationSpaceEffectivelyEnabled();
    QString fallbackVisibleId;
    for (int i = 0; i < m_workspaces.size(); ++i) {
        if (i == wsIdx)
            continue;
        WorkspaceEntry const& candidate = m_workspaces.at(i);
        if (isAutomationWorkspace(candidate.id) && !autoSpaceVisible)
            continue;
        if (fallbackVisibleId.isEmpty() || !isAutomationWorkspace(candidate.id)) {
            fallbackVisibleId = candidate.id;
            if (!isAutomationWorkspace(candidate.id))
                break;
        }
    }

    revokeAutomationShares(id);
    // I-2: Invalidate any pending workspace-move undo before deleting a Space.
    dismissWorkspaceMoveUndo();

    if (id == m_currentWorkspaceId) {
        if (!fallbackVisibleId.isEmpty()) {
            switchWorkspace(fallbackVisibleId);
        } else {
            int const nextIdx = (wsIdx > 0) ? (wsIdx - 1) : 1;
            switchWorkspace(m_workspaces.at(nextIdx).id);
        }
    }

    // Reassign any surviving global Essential tabs/stacks that carried this workspaceId
    // to a live Space so they never hold a deleted workspaceId.
    QString liveFallbackWsId = m_currentWorkspaceId;
    if (liveFallbackWsId.isEmpty() || liveFallbackWsId == id) {
        for (WorkspaceEntry const& ws : m_workspaces) {
            if (ws.id != id) {
                liveFallbackWsId = ws.id;
                break;
            }
        }
    }
    if (!liveFallbackWsId.isEmpty()) {
        for (TabStackEntry& st : m_stacks) {
            if (st.isEssential && st.workspaceId == id)
                st.workspaceId = liveFallbackWsId;
        }
        for (int i = 0; i < m_tabs.size(); ++i) {
            if (m_tabs.at(i).isEssential && m_tabs.at(i).workspaceId == id) {
                changeTabWorkspace(m_tabs[i], liveFallbackWsId);
                emitRowDataChanged(i, { WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
            }
        }
    }

    // Remove Pinned stacks, split groups, and groups scoped to the deleted workspace.
    m_stacks.removeIf([&](TabStackEntry const& st) {
        return !st.isEssential && st.workspaceId == id;
    }, this);
    m_splitGroups.removeIf([&](SplitGroupEntry const& sg) {
        return sg.workspaceId == id;
    }, this);
    m_groups.removeIf([&](TabGroupEntry const& g) {
        return g.workspaceId == id;
    }, this);

    // Close non-Essential tabs belonging to the deleted workspace.
    QVector<int> tabIdsToRemove;
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (!m_tabs.at(i).isEssential && m_tabs.at(i).workspaceId == id)
            tabIdsToRemove.append(m_tabs.at(i).id);
    }
    bool anyRemoved = false;
    for (int idx = static_cast<int>(tabIdsToRemove.size()) - 1; idx >= 0; --idx) {
        int const tabId = tabIdsToRemove.at(idx);
        if (teardownAndRemoveClosingTab(tabId)) {
            anyRemoved = true;
            emit tabClosed(tabId);
        }
    }
    pruneCollapsedKeptTabs();
    if (anyRemoved)
        emit countChanged();

    // The active tab can live in a Space that is not on screen (an API move or undo): if it
    // was closed with the deleted Space, pick a new one in the Space on screen (RAV-56 bug 10).
    if (m_activeTabId >= 0 && tabById(m_activeTabId) == nullptr) {
        m_activeTabId = -1;
        emit activeTabChanged();
        emit activeTabStateChanged();
        showNextAfterLeaving();
    }

    // Remove archived entries belonging to deleted workspace.
    forgetArchivedTabsOf([&id](QString const& workspaceId) { return workspaceId == id; });

    // Tabs closed in an ordinary Space can still come back, in another one. What was closed in a Sandboxed
    // Space goes with it, also what was closed there before it became Sandboxed: no other Space may start
    // to list it (RAV-281). Essentials belong to no Space.
    bool const wasSandboxed = isWorkspaceSandboxed(id);
    forgetClosedSteps([&](ClosedTabRecord const& rec) {
        return rec.workspaceId == id && !rec.isEssential && (rec.sandboxed || wasSandboxed);
    });

    int const removeWsIdx = findWorkspaceIndexById(id);
    if (removeWsIdx >= 0)
        m_workspaces.remove(removeWsIdx, this);
    m_lastWorkspaceSandboxed.remove(id);
    m_lastWorkspaceAllowAuth.remove(id);

    if (auto* cfg = effectiveConfig())
        cfg->removeSpaceAutomationPolicy(id);

    emit workspaceDeleted(id);
    emit workspacesChanged();
    emit activeWorkspaceChanged();
    emit structureChanged();
    return true;
}

bool TabManager::requestDeleteWorkspace(QString const& id)
{
    if (m_workspaces.size() <= 1 || findWorkspaceIndexById(id) < 0)
        return false;
    if (!isAutomationWorkspace(id) && nonAutomationWorkspaceCount() <= 1)
        return false;

    QVector<int> candidateIds;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == id)
            candidateIds.append(tab.id);
    }

    QPointer<TabManager> safeThis(this);
    return requestBulkClose(candidateIds, [safeThis, id]() {
        if (safeThis)
            safeThis->deleteWorkspace(id);
    });
}

bool TabManager::switchWorkspace(QString const& id)
{
    if (id.isEmpty() || findWorkspaceIndexById(id) < 0)
        return false;
    if (isAutomationWorkspace(id) && !isAutomationSpaceEffectivelyEnabled())
        return false;
    if (m_currentWorkspaceId == id)
        return true;

    if (m_activeTabId >= 0)
        exitTabHtmlFullscreen(m_activeTabId);

    removeUntouchedDraftTabs();

    // Save outgoing workspace's last active non-Essential tab.
    if (auto const* active = tabById(m_activeTabId); active && !active->isEssential && !active->isDraftTab && active->workspaceId == m_currentWorkspaceId) {
        if (auto* prevWs = mutableWorkspaceById(m_currentWorkspaceId))
            prevWs->lastActiveTabId = active->id;
    }

    // A new viewing Space never inherits outstanding Essential requests.
    QSet<int> essentialIds;
    for (auto it = m_grants.cbegin(); it != m_grants.cend(); ++it) {
        if (it.key().startsWith("essential:"))
            essentialIds.insert(it.key().mid(10).toInt());
    }
    invalidateAutomation(essentialIds);
    m_currentWorkspaceId = id;
    m_previousVisitedTabId = -1;
    dismissWorkspaceMoveUndo();
    // A visit clears the Space badge. Only viewing a particular tab clears its own request.
    if (m_spaceAttention.remove(id))
        emit spaceAttentionChanged(id);
    emit activeWorkspaceChanged();
    emit workspacesChanged();
    emit startPageShortcutsChanged();

    // RAV-490: returning to a Space is different from closing a tab. A folded
    // folder only hides rows, and a frozen page is still loaded. activateTab()
    // thaws it without reloading. Never choose a discarded page or another window's tab.
    QSet<int> const otherWindowTabs = activeTabIdsInOtherWindows(QStringLiteral("main"));
    auto available = [&](TabEntry const& tab) {
        return tab.workspaceId == id && !tab.isEssential && !tab.isDraftTab && !tab.leftForUser
            && tab.isLoaded && !otherWindowTabs.contains(tab.id);
    };
    auto const* nextWs = workspaceById(id);
    auto const* target = nextWs ? tabById(nextWs->lastActiveTabId) : nullptr;
    if (!target || !available(*target)) {
        // Prefer the most recently used page, including pins. A background
        // page only wins if no visited page remains. Unvisited agent tabs
        // are for the Automation Space unless explicitly selected above.
        target = nullptr;
        bool const automation = isAutomationWorkspace(id);
        for (auto const& tab : m_tabs) {
            if (!available(tab) || (tab.agentOpened && !tab.userVisited && !automation))
                continue;
            if (!target || tab.lastUsedMs > target->lastUsedMs
                || (tab.lastUsedMs == target->lastUsedMs && tab.lastActivatedMs > target->lastActivatedMs))
                target = &tab;
        }
    }

    if (target) {
        activateTab(target->id);
    } else {
        deactivateActiveTabInternal();
        emit structureChanged();
        enterRestingStartPage(/*quiet=*/true);
    }
    return true;
}

QStringList TabManager::visibleWorkspaceIds() const
{
    bool const autoSpaceVisible = isAutomationSpaceEffectivelyEnabled();
    QStringList visibleIds;
    visibleIds.reserve(m_workspaces.size());
    for (WorkspaceEntry const& ws : m_workspaces) {
        if (isAutomationWorkspace(ws.id) && !autoSpaceVisible)
            continue;
        visibleIds.append(ws.id);
    }
    return visibleIds;
}

int TabManager::workspaceVisibleIndex(QString const& workspaceId) const
{
    if (workspaceId.isEmpty())
        return -1;
    QStringList const visibleIds = visibleWorkspaceIds();
    return static_cast<int>(visibleIds.indexOf(workspaceId));
}

bool TabManager::moveWorkspace(QString const& workspaceId, int targetVisibleIndex)
{
    QStringList const visibleIds = visibleWorkspaceIds();
    int const fromVis = static_cast<int>(visibleIds.indexOf(workspaceId));
    if (fromVis < 0 || targetVisibleIndex < 0 || targetVisibleIndex >= visibleIds.size() || fromVis == targetVisibleIndex)
        return false;

    QString const anchorId = visibleIds.at(targetVisibleIndex);
    int const fromRaw = findWorkspaceIndexById(workspaceId);
    if (fromRaw < 0)
        return false;

    WorkspaceEntry moved = m_workspaces.takeAt(fromRaw, this);
    int const anchorRaw = findWorkspaceIndexById(anchorId);
    if (anchorRaw < 0) {
        m_workspaces.insert(std::min(fromRaw, static_cast<int>(m_workspaces.size())), std::move(moved));
        return false;
    }

    int const insertRaw = (targetVisibleIndex < fromVis) ? anchorRaw : (anchorRaw + 1);
    m_workspaces.insert(insertRaw, std::move(moved));

    // Emit workspacesChanged() only so reordering never fakes a Space switch
    // (keeps active Space, active tab, media state, and open popovers intact)
    // while still triggering scheduleSessionSave() and model updates.
    emit workspacesChanged();
    return true;
}

bool TabManager::moveWorkspaceByDelta(QString const& workspaceId, int delta)
{
    if (delta == 0)
        return false;
    int const cur = workspaceVisibleIndex(workspaceId);
    if (cur < 0)
        return false;
    return moveWorkspace(workspaceId, cur + delta);
}

bool TabManager::switchWorkspaceByIndex(int index)
{
    QStringList const visibleIds = visibleWorkspaceIds();
    if (index < 0 || index >= visibleIds.size())
        return false;
    return switchWorkspace(visibleIds.at(index));
}

void TabManager::nextWorkspace()
{
    cycleWorkspaceBy(1);
}

void TabManager::previousWorkspace()
{
    cycleWorkspaceBy(-1);
}

void TabManager::cycleWorkspaceBy(int delta)
{
    QStringList const visibleIds = visibleWorkspaceIds();
    if (visibleIds.size() <= 1)
        return;
    int const idx = static_cast<int>(visibleIds.indexOf(m_currentWorkspaceId));
    if (idx < 0) {
        switchWorkspace(visibleIds.first());
        return;
    }
    int const n = static_cast<int>(visibleIds.size());
    switchWorkspace(visibleIds.at((idx + delta + n) % n));
}


QString TabManager::workspaceNameForId(QString const& workspaceId) const
{
    auto const* ws = workspaceById(workspaceId);
    return ws ? ws->name : QString();
}

QColor TabManager::workspaceAccentForId(QString const& workspaceId) const
{
    auto const* ws = workspaceById(workspaceId);
    if (ws && ws->accent.isValid() && ws->accent.alpha() > 0)
        return ws->accent;
    auto* cfg = effectiveConfig();
    return cfg ? cfg->accent() : QColor(QStringLiteral("#7AA2F7"));
}

int TabManager::workspaceLastActiveTabId(QString const& workspaceId) const
{
    auto const* ws = workspaceById(workspaceId);
    if (!ws || ws->lastActiveTabId < 0)
        return -1;
    auto const* tab = tabById(ws->lastActiveTabId);
    if (!tab || tab->isEssential || tab->isDraftTab || tab->workspaceId != workspaceId)
        return -1;
    return tab->id;
}

int TabManager::workspacePinnedCount(QString const& workspaceId) const
{
    int count = 0;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == workspaceId && tab.isPinned)
            ++count;
    }
    return count;
}

int TabManager::workspaceTodayCount(QString const& workspaceId) const
{
    int count = 0;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == workspaceId && !tab.isPinned && !tab.awayInMiniRavel())
            ++count;
    }
    return count;
}

int TabManager::nonAutomationWorkspaceCount() const
{
    int count = 0;
    for (auto const& ws : m_workspaces) {
        if (!isAutomationWorkspace(ws.id))
            ++count;
    }
    return count;
}


} // namespace Ravel
