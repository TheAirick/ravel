#include "model/TabManager.h"

#include "automation/AuthReadPolicy.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"

#include <QTimer>

#include <utility>

namespace Ravel {

namespace {

bool tabHasUnsentWork(RavelWebViewItem const* view)
{
    return view && (view->needsBeforeUnloadCheck()
        || (view->discardBlockers(DiscardReason::UserRequest) & DiscardBlocker::UserEdits) != 0
        || (view->discardBlockers(DiscardReason::Inactivity) & DiscardBlocker::UserEdits) != 0);
}

} // namespace

int TabManager::agentModeMaxBackingRank(AgentMode mode)
{
    switch (mode) {
    case AgentMode::Lightweight: return 0;
    case AgentMode::Smart: return 1;
    case AgentMode::Interactive: return 1;
    case AgentMode::Visual: return 2;
    }
    return 2;
}

AgentMode TabManager::resolvedFolderAgentMode(QString const& spaceId, QString const& groupId) const
{
    auto* cfg = effectiveConfig();
    if (!cfg || !cfg->automationEnabled())
        return AgentMode::Visual;
    if (!groupId.isEmpty()) {
        if (auto const* group = groupById(groupId); group && group->workspaceId == spaceId && group->agentMode)
            return *group->agentMode;
    }
    if (auto policy = cfg->rawSpaceAutomationPolicy(spaceId); policy && policy->agentMode)
        return *policy->agentMode;
    return AgentMode::Smart;
}

AgentMode TabManager::resolvedAgentMode(int id) const
{
    auto const* tab = tabById(id);
    auto* cfg = effectiveConfig();
    if (!tab || !cfg || !cfg->automationEnabled())
        return AgentMode::Visual;
    if (tab->agentModeOverride)
        return *tab->agentModeOverride;
    return resolvedFolderAgentMode(tab->workspaceId, tab->groupId);
}

bool TabManager::setTabAgentMode(int id, std::optional<AgentMode> choice)
{
    auto* tab = mutableTabById(id);
    if (!tab || (choice && agentModeName(*choice).isEmpty()))
        return false;
    tab->agentModeOverride = choice;
    return true;
}

bool TabManager::setFolderAgentMode(QString const& id, std::optional<AgentMode> choice)
{
    auto* group = mutableGroupById(id);
    if (!group || (choice && agentModeName(*choice).isEmpty()))
        return false;
    group->agentMode = choice;
    scheduleSessionSave();
    return true;
}

QVariantMap TabManager::folderAgentModeInfo(QString const& groupId) const
{
    auto* cfg = effectiveConfig();
    auto const* group = groupById(groupId);
    if (!cfg || !cfg->automationEnabled() || !group || jarFor(group->workspaceId, false) == SessionJar::PrivateSandbox)
        return {};
    bool const inAuto = isAutomationWorkspace(group->workspaceId);
    auto const spacePolicy = cfg->rawSpaceAutomationPolicy(group->workspaceId);
    AgentMode const inherited = spacePolicy && spacePolicy->agentMode ? *spacePolicy->agentMode : AgentMode::Smart;
    AgentMode const resolved = group->agentMode.value_or(inherited);
    QString const target = QStringLiteral("folder:") + groupId;
    bool const agentCreated = m_researchOwners.contains(groupId);
    // A choice matters where an assistant can open a sleeping tab.
    auto const grant = m_grants.constFind(target);
    bool const canChoose = inAuto || (grant != m_grants.cend() && currentGrant(target, *grant));
    return {
        { QStringLiteral("resolved"), agentModeName(resolved) },
        { QStringLiteral("override"), group->agentMode ? agentModeName(*group->agentMode) : QString() },
        { QStringLiteral("inherited"), agentModeName(inherited) },
        { QStringLiteral("isAutomationSpace"), inAuto },
        { QStringLiteral("canChooseMode"), canChoose },
        { QStringLiteral("agentCreated"), agentCreated },
        { QStringLiteral("creator"), m_researchOwners.value(groupId).creator },
    };
}

QVariantMap TabManager::tabAgentModeInfo(int tabId) const
{
    auto* cfg = effectiveConfig();
    auto const* tab = tabById(tabId);
    if (!cfg || !cfg->automationEnabled() || !tab || !tab->internalPage.isEmpty()
        || jarForTab(*tab) == SessionJar::PrivateSandbox
        || (tab->isEssential && jarFor(m_currentWorkspaceId, false) == SessionJar::PrivateSandbox))
        return {};

    bool const inAuto = isAutomationWorkspace(tab->workspaceId);
    auto const* group = groupById(tab->groupId);
    bool const inSameSpaceFolder = group && group->workspaceId == tab->workspaceId;
    auto const spacePolicy = cfg->rawSpaceAutomationPolicy(tab->workspaceId);
    AgentMode const spaceResolved = spacePolicy && spacePolicy->agentMode ? *spacePolicy->agentMode : AgentMode::Smart;
    AgentMode const inherited = (inSameSpaceFolder && group->agentMode)
        ? *group->agentMode
        : spaceResolved;
    AgentMode const resolved = tab->agentModeOverride.value_or(inherited);

    QString backing;
    if (tab->agentPage)
        backing = agentModeName(tab->agentPage->backing);
    else if (tab->isLoaded)
        backing = QStringLiteral("visual");

    auto const access = effectiveTabAutomationPolicy(tabId, tab->researchJob);
    bool const shared = access == AutomationAccess::Read || access == AutomationAccess::Browse || access == AutomationAccess::Control;
    auto const target = automationTarget(*tab);
    auto const grant = m_grants.constFind(target);
    bool const admitted = grant != m_grants.cend() && grant->origins.contains(tabId);
    QString const attention = admitted ? grant->attention.value(tabId) : tab->agentAttention;
    bool const pausedForAttention = tab->agentPaused && tab->agentPausedForAttention && !attention.isEmpty();
    bool const effectiveUiPaused = tab->agentPaused && !pausedForAttention;
    bool const needsAttention = !attention.isEmpty() && !effectiveUiPaused;
    bool const working = !tab->agentPaused && !tab->agentTakenOver
        && ((access != AutomationAccess::Denied && m_activity.contains(tabId)) || tab->agentActive);

    bool const agentManaged = inAuto && !tab->agentTakenOver && !tab->leftForUser
        && (tab->agentPage.has_value()
            || (tab->agentOpened && (tab->agentActive || tab->researchJob || !attention.isEmpty() || tab->agentPaused)));

    QString creator;
    if (m_researchOwners.contains(tab->groupId))
        creator = m_researchOwners.value(tab->groupId).creator;
    else if (!tab->leftByAgent.isEmpty())
        creator = tab->leftByAgent;

    QString statusText;
    if (tab->agentTakenOver) {
        statusText = tr("You're in control");
    } else if (needsAttention) {
        if (attention == QStringLiteral("login") || attention == QStringLiteral("login_required"))
            statusText = tr("Needs you · Sign in");
        else if (attention == QStringLiteral("captcha"))
            statusText = tr("Needs you · Security check");
        else if (attention == QStringLiteral("switch"))
            statusText = tr("Needs you · Open this tab");
        else
            statusText = tr("Needs you · Check this page");
    } else if (tab->agentOpeningFullPage) {
        statusText = tr("Opening full page...");
    } else if (effectiveUiPaused && (agentManaged || tab->agentOpened || shared)) {
        statusText = tr("Paused");
    } else if (tab->agentModeAppliesNextPage) {
        statusText = tr("Applies on the next page.");
    } else if (!tab->agentActivityStatus.isEmpty() && (working || tab->researchJob || agentManaged)) {
        statusText = tab->agentActivityStatus;
    } else if (agentManaged && (working || tab->researchJob || tab->agentPage.has_value())) {
        QString const actor = creator.isEmpty() ? tr("Agent") : creator;
        if (backing == QStringLiteral("lightweight"))
            statusText = tr("%1 is reading").arg(actor);
        else if (backing == QStringLiteral("interactive"))
            statusText = tr("%1 is checking this page").arg(actor);
        else if (working)
            statusText = tr("%1 is working").arg(actor);
    }

    bool const limited = !tab->isLoaded || (tab->agentPage && tab->agentPage->backing != AgentMode::Visual);
    bool const canShowFullPage = (agentManaged && (!tab->isActive || limited)) || (admitted && !tab->agentTakenOver && limited);
    bool const canChooseMode = inAuto || (admitted && !tab->agentTakenOver);

    return {
        { QStringLiteral("resolved"), agentModeName(resolved) },
        { QStringLiteral("override"), tab->agentModeOverride ? agentModeName(*tab->agentModeOverride) : QString() },
        { QStringLiteral("inherited"), agentModeName(inherited) },
        { QStringLiteral("inheritedFrom"), inSameSpaceFolder ? QStringLiteral("folder") : QStringLiteral("space") },
        { QStringLiteral("backing"), backing },
        { QStringLiteral("isLoaded"), tab->isLoaded },
        { QStringLiteral("isAutomationSpace"), inAuto },
        { QStringLiteral("agentManaged"), agentManaged },
        { QStringLiteral("takenOver"), tab->agentTakenOver },
        { QStringLiteral("paused"), effectiveUiPaused },
        { QStringLiteral("working"), working },
        { QStringLiteral("openingFullPage"), tab->agentOpeningFullPage },
        { QStringLiteral("appliesNextPage"), tab->agentModeAppliesNextPage },
        { QStringLiteral("needsAttention"), needsAttention },
        { QStringLiteral("attention"), attention },
        { QStringLiteral("creator"), creator },
        { QStringLiteral("statusText"), statusText },
        { QStringLiteral("canChooseMode"), canChooseMode },
        { QStringLiteral("canShowFullPage"), canShowFullPage },
    };
}

// Cancels work that began under the old choice. Only the Automation Space holds
// a page back until the next one: anywhere else an open page is the person's,
// stays as it is, and the choice counts from the next time the tab is asleep.
bool TabManager::applyAgentModeChange(TabEntry& tab, QList<int>& ended)
{
    AgentMode const next = resolvedAgentMode(tab.id);
    bool const managed = isAutomationWorkspace(tab.workspaceId);
    bool const hasLivePage = tab.isLoaded || (tab.agentPage && tab.agentPage->backing != AgentMode::Lightweight);
    int const currentRank = tab.agentPage ? agentModeMaxBackingRank(tab.agentPage->backing) : (tab.isLoaded ? 2 : 0);
    bool const incompatible = managed && hasLivePage && agentModeMaxBackingRank(next) < currentRank;
    if (tab.agentPage || incompatible) {
        ++tab.automationDocument;
        ended.append(tab.id);
    }
    tab.agentModeAppliesNextPage = incompatible
        || (managed && next == AgentMode::Visual && tab.agentPage && tab.agentPage->backing == AgentMode::Interactive
            && (tabHasUnsentWork(tab.webView) || (tab.webView && tab.webView->isLoading())));
    return tab.agentModeAppliesNextPage;
}

QVariantMap TabManager::setTabAgentModeChoice(int tabId, QString const& modeName)
{
    auto* cfg = effectiveConfig();
    auto* tab = mutableTabById(tabId);
    if (!cfg || !cfg->automationEnabled() || !tab || !tab->internalPage.isEmpty()
        || jarForTab(*tab) == SessionJar::PrivateSandbox)
        return { { QStringLiteral("ok"), false } };

    QString const trimmed = modeName.trimmed().toLower();
    std::optional<AgentMode> parsed;
    if (!trimmed.isEmpty()) {
        parsed = parseAgentMode(trimmed);
        if (!parsed.has_value())
            return { { QStringLiteral("ok"), false } };
    }

    tab->agentModeOverride = parsed;
    AgentMode const nextResolved = resolvedAgentMode(tabId);

    QList<int> ended;
    bool const appliesNextPage = applyAgentModeChange(*tab, ended);
    for (int id : ended)
        emit automationAccessEnded(id);
    publishSharingChange();
    emit structureChanged();

    return {
        { QStringLiteral("ok"), true },
        { QStringLiteral("resolved"), agentModeName(nextResolved) },
        { QStringLiteral("appliesNextPage"), appliesNextPage },
        { QStringLiteral("message"), appliesNextPage ? tr("Applies on the next page.") : QString() },
    };
}

QVariantMap TabManager::setFolderAgentModeChoice(QString const& groupId, QString const& modeName)
{
    auto* cfg = effectiveConfig();
    auto* group = mutableGroupById(groupId);
    if (!cfg || !cfg->automationEnabled() || !group || jarFor(group->workspaceId, false) == SessionJar::PrivateSandbox)
        return { { QStringLiteral("ok"), false } };

    QString const trimmed = modeName.trimmed().toLower();
    std::optional<AgentMode> parsed;
    if (!trimmed.isEmpty()) {
        parsed = parseAgentMode(trimmed);
        if (!parsed.has_value())
            return { { QStringLiteral("ok"), false } };
    }

    if (m_sessionWriteProtected) {
        QList<int> notifyIds;
        for (auto& tab : m_tabs) {
            if (tab.groupId == groupId && !tab.agentModeOverride) {
                ++tab.automationDocument;
                notifyIds.append(tab.id);
            }
        }
        for (int id : notifyIds)
            emit automationAccessEnded(id);
        return { { QStringLiteral("ok"), false }, { QStringLiteral("message"), tr("Couldn't save this choice.") } };
    }

    group->agentMode = parsed;
    scheduleSessionSave();

    bool anyAppliesNextPage = false;
    QList<int> notifyIds;
    QString const groupWorkspace = group->workspaceId;
    for (int i = 0; i < m_tabs.size(); ++i) {
        auto& tab = m_tabs[i];
        if (tab.groupId != groupId || tab.workspaceId != groupWorkspace || tab.agentModeOverride)
            continue;
        anyAppliesNextPage |= applyAgentModeChange(tab, notifyIds);
    }
    for (int id : notifyIds)
        emit automationAccessEnded(id);

    publishSharingChange();
    emit structureChanged();
    auto const info = folderAgentModeInfo(groupId);
    return {
        { QStringLiteral("ok"), true },
        { QStringLiteral("resolved"), info.value(QStringLiteral("resolved")) },
        { QStringLiteral("appliesNextPage"), anyAppliesNextPage },
        { QStringLiteral("message"), anyAppliesNextPage ? tr("Applies on the next page.") : QString() },
    };
}

QVariantMap TabManager::setSpaceAgentModeChoice(QString const& spaceKey, QString const& modeName)
{
    auto* cfg = effectiveConfig();
    if (!cfg || !cfg->automationEnabled())
        return { { QStringLiteral("ok"), false } };
    if (!cfg->setSpaceAgentModeName(spaceKey, modeName)) {
        // Cancel any pending automation work under the failed change while keeping prior preference.
        QList<int> notifyIds;
        for (auto& tab : m_tabs) {
            if (tab.workspaceId == spaceKey) {
                ++tab.automationDocument;
                notifyIds.append(tab.id);
            }
        }
        for (int id : notifyIds)
            emit automationAccessEnded(id);
        return { { QStringLiteral("ok"), false }, { QStringLiteral("message"), tr("Couldn't save this choice.") } };
    }

    bool anyAppliesNextPage = false;
    QList<int> notifyIds;
    for (int i = 0; i < m_tabs.size(); ++i) {
        auto& tab = m_tabs[i];
        if (tab.workspaceId != spaceKey || tab.agentModeOverride)
            continue;
        if (auto const* grp = groupById(tab.groupId); grp && grp->workspaceId == spaceKey && grp->agentMode)
            continue;
        anyAppliesNextPage |= applyAgentModeChange(tab, notifyIds);
    }
    for (int id : notifyIds)
        emit automationAccessEnded(id);

    publishSharingChange();
    return {
        { QStringLiteral("ok"), true },
        { QStringLiteral("resolved"), cfg->spaceAgentMode(spaceKey) },
        { QStringLiteral("appliesNextPage"), anyAppliesNextPage },
        { QStringLiteral("message"), anyAppliesNextPage ? tr("Applies on the next page.") : QString() },
    };
}

bool TabManager::showFullPageForTab(int tabId)
{
    auto* cfg = effectiveConfig();
    auto* tab = mutableTabById(tabId);
    if (!cfg || !cfg->automationEnabled() || !tab)
        return false;
    // Never steal focus from another Space.
    if (tab->workspaceId != m_currentWorkspaceId)
        return false;
    if (tab->agentPage)
        tab->agentModeAppliesNextPage = false;
    bool const ok = activateTab(tabId); // Lifts the limits first.
    publishSharingChange();
    return ok;
}

bool TabManager::prepareAgentWake(int tabId, AgentMode mode)
{
    auto* tab = mutableTabById(tabId);
    if (!tab)
        return false;
    if (tab->researchJob)
        return true;
    if (mode == AgentMode::Lightweight)
        return false;
    bool const interactive = mode != AgentMode::Visual && !tab->isActive && !isTabInActiveSplit(tabId) && !tab->miniRavelInSight;
    tab->agentPage.reset();
    if (interactive)
        tab->agentPage.emplace().backing = AgentMode::Interactive;
    if (tab->webView)
        tab->webView->setInteractiveAgentPage(interactive);
    return true;
}

void TabManager::forgetAgentPage(TabEntry& tab)
{
    // The next start is the person's or asks for a mode of its own. A research
    // folder's tab is parked again, as it was before its page first opened.
    if (!tab.agentPage || tab.agentPage->stopped)
        return;
    tab.agentPage.reset();
    if (tab.researchJob)
        tab.agentPage.emplace();
    tab.agentOpeningFullPage = false;
    tab.agentPageRefresh = PageRefresh::None;
    if (tab.webView)
        tab.webView->setInteractiveAgentPage(false);
}

void TabManager::showAgentPageInFull(int tabId)
{
    auto* tab = mutableTabById(tabId);
    if (!tab)
        return;
    auto* view = tab->webView.data();
    bool const limited = tab->agentPage && tab->agentPage->backing != AgentMode::Visual;
    if (view)
        view->setInteractiveAgentPage(false);
    if (tab->agentPage) {
        // The Automation Space keeps its Pause and mode controls while watched.
        if (tab->researchJob || tab->agentPage->stopped || isAutomationWorkspace(tab->workspaceId))
            tab->agentPage->backing = AgentMode::Visual;
        else
            tab->agentPage.reset();
    }
    bool const refresh = view && tab->isLoaded && view->lacksPageAssets() && tab->agentPageRefresh == PageRefresh::None;
    if (refresh)
        tab->agentPageRefresh = PageRefresh::Wanted;
    if (limited || refresh) {
        tab->agentOpeningFullPage = refresh || !tab->isLoaded || tab->isLoading || !view || !view->hasLivePageView();
        publishSharingChange();
    }
    if (!refresh && !tab->agentOpeningFullPage)
        return;
    // The caller is still changing what is on show. Never leave the cue behind
    // when a page neither paints nor finishes.
    QTimer::singleShot(0, this, [this, tabId] { refreshAgentPage(tabId); });
    QTimer::singleShot(m_fullPageCueMs, this, [this, tabId] {
        if (auto* current = mutableTabById(tabId)) {
            // A reload still waiting for the page or an assistant stays due. One
            // that ended without saying so must not hold up later commands.
            if (current->agentPageRefresh == PageRefresh::Started && (!current->webView || !current->webView->isLoading()))
                current->agentPageRefresh = PageRefresh::None;
            if (std::exchange(current->agentOpeningFullPage, false))
                publishSharingChange();
        }
    });
}

void TabManager::refreshAgentPage(int tabId)
{
    auto* tab = mutableTabById(tabId);
    if (!tab || tab->agentPageRefresh != PageRefresh::Wanted)
        return;
    auto* view = tab->webView.data();
    // Text typed by anyone and the answer to a sent form would be lost. They matter more
    // than the pictures, which the next load brings. A page already on its way
    // elsewhere is that next load.
    if (!view || !tab->isLoaded || !view->hasLivePageView() || view->crashed() || !view->lacksPageAssets()
        || view->url() != view->committedUrl()
        || tabHasUnsentWork(view) || view->hasOnlyAgentEdits() || view->hasSelectedFiles() || view->showsPostResult()) {
        tab->agentPageRefresh = PageRefresh::None;
        if (std::exchange(tab->agentOpeningFullPage, false))
            publishSharingChange();
        return;
    }
    if (tab->agentBusy || view->isLoading())
        return; // setTabAgentBusy() and loadFinished come back here.
    tab->agentPageRefresh = PageRefresh::Started;
    view->reload();
}

void TabManager::setTabAgentActivityStatus(int tabId, QString const& status)
{
    auto* tab = mutableTabById(tabId);
    if (!tab)
        return;
    QString const cleaned = AuthReadPolicy::stripControlChars(status, false).trimmed().left(80);
    if (tab->agentActivityStatus == cleaned)
        return;
    tab->agentActivityStatus = cleaned;
    publishSharingChange();
}

bool TabManager::prepareAgentMode(int id, QObject* job, std::optional<AgentMode> mode)
{
    auto* tab = mutableTabById(id);
    if (!job || !tab || tab->researchJob != job || !tab->agentOpened || tab->agentBusy
        || !isAutomationWorkspace(tab->workspaceId) || !ownsResearchFolder(tab->groupId, job)
        || effectiveTabAutomationPolicy(id, job) != AutomationAccess::Space)
        return false;
    if (!tab->agentPage) {
        tab->agentPage.emplace();
        if (tab->isLoaded)
            tab->agentPage->backing = AgentMode::Visual;
    }
    if (mode) {
        if (agentModeMaxBackingRank(*mode) > agentModeMaxBackingRank(resolvedAgentMode(id)))
            return false;
    }
    return !tab->agentPage->stopped;
}

bool TabManager::updateLightweightTabMetadata(int id, QObject* job, QString const& title, QString const& finalUrl)
{
    int const row = findIndexById(id);
    if (row < 0 || !job)
        return false;
    auto& tab = m_tabs[row];
    if (tab.researchJob != job || !tab.agentOpened || tab.isLoaded || !tab.agentPage
        || tab.agentPage->backing != AgentMode::Lightweight || tab.agentPaused || tab.agentTakenOver
        || !isAutomationWorkspace(tab.workspaceId) || !ownsResearchFolder(tab.groupId, job)
        || effectiveTabAutomationPolicy(id, job) != AutomationAccess::Space)
        return false;

    QList<int> changedRoles;
    QString const cleanTitle = AuthReadPolicy::truncateChars(AuthReadPolicy::stripControlChars(title, false), 300);
    if (!cleanTitle.isEmpty() && tab.title != cleanTitle) {
        tab.title = cleanTitle;
        changedRoles.append(TitleRole);
    }
    QString const cleanUrl = finalUrl.trimmed();
    if (!cleanUrl.isEmpty() && !isInternalUrl(cleanUrl) && tab.url != cleanUrl) {
        tab.url = cleanUrl;
        tab.initialUrl = cleanUrl;
        changedRoles.append(UrlRole);
    }
    if (!changedRoles.isEmpty()) {
        emitRowDataChanged(row, changedRoles);
        emit structureChanged();
    }
    return true;
}

// Where a sleeping tab goes next. What it kept belongs to the address it leaves.
void TabManager::setParkedAddress(int row, QString const& url)
{
    auto& tab = m_tabs[row];
    tab.url = url;
    tab.initialUrl = url;
    tab.discardSnapshot.reset();
    if (tab.webView) {
        tab.webView->setPendingDiscardRestore(nullptr, {}, {});
        tab.webView->setInitialUrl(url);
    }
}

bool TabManager::canParkAgentNavigation(int id) const
{
    auto const* tab = tabById(id);
    return tab && !tab->isLoaded && (tab->researchJob || !tab->discardSnapshot);
}

bool TabManager::navigateParkedAgentTab(int id, QObject* job, QString const& url)
{
    int const row = findIndexById(id);
    QString const cleanUrl = url.trimmed();
    if (row < 0 || !job || cleanUrl.isEmpty() || isInternalUrl(cleanUrl))
        return false;
    auto& tab = m_tabs[row];
    if (tab.isLoaded || tab.agentPaused || tab.agentTakenOver || tab.agentBusy)
        return false;
    auto const access = effectiveTabAutomationPolicy(id, job);
    if (tab.researchJob) {
        if (tab.researchJob != job || !tab.agentOpened || !tab.agentPage || tab.agentPage->backing != AgentMode::Lightweight
            || !isAutomationWorkspace(tab.workspaceId) || !ownsResearchFolder(tab.groupId, job)
            || access != AutomationAccess::Space)
            return false;
    } else {
        // A kept history belongs to the page that went to sleep. Only a real
        // page can move on and leave the person a working Back button.
        bool const shared = access == AutomationAccess::Browse || access == AutomationAccess::Control;
        if (!canParkAgentNavigation(id) || (!shared && access != AutomationAccess::Space))
            return false;
        if (shared) {
            automationPageChanging(id, cleanUrl);
            if (findIndexById(id) != row || effectiveTabAutomationPolicy(id, job) != access) {
                releaseLeftPage(id); // It stays asleep at its own address, so no request will follow.
                return false;
            }
        }
        tab.faviconSource.clear();
        scheduleSessionSave();
    }

    setParkedAddress(row, cleanUrl);
    QString const hostTitle = displayHostForUrl(cleanUrl);
    tab.title = hostTitle.isEmpty() ? QStringLiteral("New Tab") : hostTitle;
    tab.agentModeAppliesNextPage = false;
    ++tab.automationDocument;
    emitRowDataChanged(row, { UrlRole, InitialUrlRole, TitleRole });
    publishSharingChange();
    emit structureChanged();
    return true;
}

bool TabManager::handOffResearchTab(int id, QObject* job, quint64 grant, quint64 document, QString* reason)
{
    auto* tab = mutableTabById(id);
    auto const refuse = [reason](char const* why) {
        if (reason)
            *reason = QString::fromLatin1(why);
        return false;
    };
    if (!tab || !job || tab->researchJob != job || !tab->agentOpened || tab->automationGeneration != grant
        || effectiveTabAutomationPolicy(id, job) != AutomationAccess::Space)
        return refuse("unavailable");
    if (tab->isActive)
        return refuse("user_active_tab");
    if (tab->agentBusy)
        return refuse("tab_busy");
    if (!tab->agentAttention.isEmpty())
        return refuse("needs_attention");
    if (tab->automationDocument != document)
        return refuse("page_changed");
    if (!tab->agentPage || tab->agentPage->backing != AgentMode::Visual || !tab->webView
        || !tab->webView->hasLivePageView())
        return refuse("page_not_ready");
    // Retire one admission without activation or changes to other grants.
    tab->automationUserOnly = true;
    tab->agentTakenOver = true;
    tab->researchJob.clear();
    tab->agentPage.reset();
    tab->automationHandle = -1;
    tab->releasedGeneration = tab->automationGeneration;
    ++tab->automationGeneration;
    tab->agentOpened = false;
    tab->unmuteWhenShown = tab->isMuted;
    tab->agentOpeningFullPage = false;
    tab->agentModeAppliesNextPage = false;
    tab->agentActivityStatus.clear();
    m_activity.remove(id);
    setTabAgentActive(id, false);
    setTabAgentLive(id, false);
    int const row = findIndexById(id);
    if (row >= 0)
        emitRowDataChanged(row, { AgentOpenedRole });
    emit tabAgentTakenOver(id);
    emit structureChanged();
    scheduleSessionSave();
    return true;
}

AgentPage::Decision TabManager::advanceAgentPage(int id, QObject* job, AgentPage::Signal signal, std::optional<AgentMode> callMode)
{
    using Signal = AgentPage::Signal;
    using Decision = AgentPage::Decision;
    auto* tab = mutableTabById(id);
    if (!job || !tab || !tab->agentPage || tab->researchJob != job
        || !tab->agentOpened || tab->agentPaused || tab->agentTakenOver || tab->agentBusy
        || effectiveTabAutomationPolicy(id, job) != AutomationAccess::Space)
        return Decision::Stop;
    bool const input = signal == Signal::Click || signal == Signal::Fill || signal == Signal::Key || signal == Signal::Type;
    if (isTabSandboxedSession(*tab) && hasSandboxedSpaceBesidesAutomation())
        return Decision::Stop;
    if (input && effectiveConfig()->spaceAutomationTrust(tab->workspaceId) != "full-control")
        return Decision::Stop;
    AgentMode const ceiling = resolvedAgentMode(id);
    if (signal == AgentPage::Signal::Present) {
        AgentMode const folderCeiling = resolvedFolderAgentMode(tab->workspaceId, tab->groupId);
        if (folderCeiling != AgentMode::Smart && folderCeiling != AgentMode::Visual
            && ceiling != AgentMode::Visual)
            return Decision::Stop;
    }
    if (callMode && agentModeMaxBackingRank(*callMode) > agentModeMaxBackingRank(ceiling))
        return Decision::Stop;
    auto& page = *tab->agentPage;
    auto const decision = page.decide(callMode.value_or(ceiling), signal, true, tab->isActive);
    if (decision == Decision::LoadInteractive || decision == Decision::ShowVisual) {
        QPointer<QObject> owner(job);
        auto const generation = tab->automationGeneration;
        auto const valid = [&] {
            auto const* current = tabById(id);
            return owner && current && current->researchJob == owner && current->automationGeneration == generation
                && current->agentPage && !current->agentPage->stopped && !current->agentPaused && !current->agentTakenOver
                && effectiveTabAutomationPolicy(id, owner) == AutomationAccess::Space
                && (!input || effectiveConfig()->spaceAutomationTrust(current->workspaceId) == "full-control")
                && (!isTabSandboxedSession(*current) || !hasSandboxedSpaceBesidesAutomation());
        };
        page.backing = decision == Decision::LoadInteractive ? AgentMode::Interactive : AgentMode::Visual;
        if (tab->webView)
            tab->webView->setInteractiveAgentPage(page.backing == AgentMode::Interactive);
        bool const wake = !tab->isLoaded;
        setTabAgentLive(id, true);
        // A signal handler may have closed the tab or revoked its owner.
        if (!valid() || (wake && !wakeTabInBackground(id)) || !valid()) {
            // A failed promotion must not authorize a later implicit wake.
            auto* current = mutableTabById(id);
            if (current && current->agentPage && !current->isLoaded && !current->isActive) {
                current->agentPage->backing = AgentMode::Lightweight;
                current->agentPage->stopped = true;
                if (current->webView)
                    current->webView->setInteractiveAgentPage(false);
                setTabAgentLive(id, false);
            }
            return Decision::Stop;
        }
        // A person is about to see the pick. A read needs no pictures.
        if (signal == Signal::Present)
            showAgentPageInFull(id);
    }
    return decision;
}

QString TabManager::sanitizeAgentName(QString const& raw)
{
    QString cleaned;
    cleaned.reserve(std::min<qsizetype>(raw.size(), 24));
    bool prevSpace = true;
    for (QChar ch : raw) {
        ushort const u = ch.unicode();
        if (u > 127 || (!ch.isLetterOrNumber() && !QStringLiteral(" ._+-").contains(ch)))
            continue;
        if (ch.isSpace()) {
            if (!prevSpace) {
                cleaned.append(QLatin1Char(' '));
                prevSpace = true;
            }
            continue;
        }
        cleaned.append(ch);
        prevSpace = false;
        if (cleaned.size() >= 24)
            break;
    }
    return cleaned.left(24).trimmed();
}

int TabManager::createAgentTab(QString const& workspaceId, QString const& url, bool leftForUser, QString const& leftByAgent, AgentMode start)
{
    QString const targetWorkspaceId = workspaceId.trimmed();
    if (targetWorkspaceId.isEmpty() || findWorkspaceIndexById(targetWorkspaceId) < 0)
        return -1;
    if (isInternalUrl(url))
        return -1;

    CreateTabOptions opts;
    opts.url = url;
    opts.activate = false;
    opts.skipStartPage = true;
    opts.recentlySpawned = false;
    opts.agentOpened = true;
    opts.leftForUser = leftForUser;
    opts.leftByAgent = leftForUser ? sanitizeAgentName(leftByAgent) : QString();
    opts.start = start;
    opts.startUnloaded = leftForUser || start == AgentMode::Lightweight;
    // RAV-42 §1.2: Agent-opened tabs start muted so background tasks never produce surprise audio.
    opts.isMuted = true;
    opts.workspaceId = targetWorkspaceId;
    int const tabId = createTabInternal(opts);
    if (leftForUser && tabId >= 0)
        scheduleSessionSave();
    return tabId;
}

bool TabManager::leaveTabForUser(int tabId, QString const& agentName)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;
    TabEntry& tab = m_tabs[row];
    if (!tab.agentOpened || tab.isEssential
        || tab.isPinned || !tab.groupId.isEmpty() || !tab.stackId.isEmpty()
        || !tab.splitGroupId.isEmpty() || !tab.internalPage.isEmpty()) {
        return false;
    }

    bool const wasLeft = tab.leftForUser;
    bool const wasActive = tab.agentActive;
    bool const wasPaused = tab.agentPaused;
    bool const wasLive = tab.agentLive;
    QString const cleanedName = sanitizeAgentName(agentName);
    QString const prevAgent = tab.leftByAgent;

    tab.agentActive = false;
    tab.agentPaused = false;
    tab.agentPausedForAttention = false;
    tab.agentLive = false;
    tab.agentBusy = false;
    tab.agentOpeningFullPage = false;
    tab.agentModeAppliesNextPage = false;
    tab.agentActivityStatus.clear();
    m_activity.remove(tabId);
    tab.agentAttention.clear();
    tab.leftForUser = true;
    if (!cleanedName.isEmpty())
        tab.leftByAgent = cleanedName;

    if (auto* ws = mutableWorkspaceById(tab.workspaceId); ws && ws->lastActiveTabId == tabId)
        ws->lastActiveTabId = -1;

    QList<int> changedRoles;
    if (!wasLeft)
        changedRoles.append(LeftForUserRole);
    if (tab.leftByAgent != prevAgent)
        changedRoles.append(LeftByAgentRole);
    if (wasActive)
        changedRoles.append(AgentActiveRole);
    if (wasPaused)
        changedRoles.append(AgentPausedRole);
    if (wasLive)
        changedRoles.append(AgentLiveRole);
    if (!changedRoles.isEmpty())
        emitRowDataChanged(row, changedRoles);
    if (wasActive)
        emit tabAgentActiveChanged(tabId, false);
    if (wasPaused)
        emit tabAgentPausedChanged(tabId, false);
    if (!wasLeft)
        emit tabLeftForUserChanged(tabId, true);
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
    scheduleSessionSave();
    return true;
}

void TabManager::resetAgentState(int row, AgentReset mode, QList<int> roles)
{
    TabEntry& tab = m_tabs[row];
    int const tabId = tab.id;
    bool const wasSandboxed = isTabSandboxedSession(tab);
    bool const wasTakenOver = tab.agentTakenOver;
    bool const wasActive = std::exchange(tab.agentActive, false);
    bool const wasPaused = std::exchange(tab.agentPaused, false);
    tab.agentPausedForAttention = false;
    bool const wasLive = std::exchange(tab.agentLive, false);
    tab.agentBusy = false;
    tab.agentOpeningFullPage = false;
    tab.agentModeAppliesNextPage = false;
    tab.agentActivityStatus.clear();
    m_activity.remove(tabId);
    tab.agentAttention.clear();
    tab.agentTakenOver = mode != AgentReset::Clear;
    if (tab.agentPage && tab.webView)
        tab.webView->setInteractiveAgentPage(false);
    tab.agentPage.reset();

    // RAV-146: disabling automation preserves tabs left for the user, including their mute state.
    bool const releaseOpened = tab.agentOpened && (mode != AgentReset::Clear || !tab.leftForUser);
    if (releaseOpened)
        tab.agentOpened = false;
    bool const wasLeft = mode != AgentReset::Clear && tab.leftForUser;
    if (wasActive)
        roles.append(AgentActiveRole);
    if (wasPaused)
        roles.append(AgentPausedRole);
    if (releaseOpened)
        roles.append(AgentOpenedRole);
    if (wasLive)
        roles.append(AgentLiveRole);
    if (wasLeft) {
        tab.leftForUser = false;
        roles.append(LeftForUserRole);
    }
    if (mode != AgentReset::Clear && !tab.leftByAgent.isEmpty()) {
        tab.leftByAgent.clear();
        roles.append(LeftByAgentRole);
    }
    if (mode != AgentReset::TakeOver && releaseOpened && tab.isMuted) {
        tab.isMuted = false;
        if (tab.webView)
            tab.webView->setMuted(false);
        roles.append(IsMutedRole);
    }
    bool const nowSandboxed = isTabSandboxedSession(tab);
    if (mode == AgentReset::Claim || wasSandboxed != nowSandboxed) {
        if (tab.webView && tab.webView->privateSession() != nowSandboxed) {
            unloadForSessionBoundary(tabId);
            if (auto const* current = tabById(tabId); current && current->webView)
                current->webView->setPrivateSession(nowSandboxed);
        }
        if (mode != AgentReset::Claim)
            roles.append(WorkspaceSandboxedRole);
    }
    if (!roles.isEmpty())
        emitRowDataChanged(row, roles);
    if (mode == AgentReset::TakeOver && releaseOpened)
        setTabMuted(tabId, false);
    if (wasActive)
        emit tabAgentActiveChanged(tabId, false);
    if (wasPaused)
        emit tabAgentPausedChanged(tabId, false);
    if (wasLeft)
        emit tabLeftForUserChanged(tabId, false);
    if (mode == AgentReset::Claim && !wasTakenOver)
        emit tabAgentTakenOver(tabId);
    if (wasLeft)
        scheduleSessionSave();
}

bool TabManager::claimLeftForUserTabIfNeeded(int tabId, QList<int> roles)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].leftForUser)
        return false;
    resetAgentState(row, AgentReset::Claim, std::move(roles));
    return true;
}

bool TabManager::isTabLeftForUser(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->leftForUser : false;
}

QString TabManager::tabLeftByAgent(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->leftByAgent : QString();
}

int TabManager::leftForUserTabCount() const
{
    int count = 0;
    for (auto const& tab : m_tabs) {
        if (tab.leftForUser)
            ++count;
    }
    return count;
}


void TabManager::setTabAgentActive(int tabId, bool active)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    if (active) {
        if (m_tabs[row].agentTakenOver)
            return;
        notifyBeforeTabWake(tabId);
    }
    bool const prevActive = m_tabs[row].agentActive;
    if (prevActive == active)
        return;
    m_tabs[row].agentActive = active;
    if (active && effectiveConfig() && effectiveConfig()->automationEnabled()
        && m_tabs[row].readerState != QStringLiteral("off")) {
        exitReaderMode(tabId, QStringLiteral("agent"));
    }
    QList<int> changedRoles { AgentActiveRole };
    emitRowDataChanged(row, changedRoles);
    if (prevActive != active)
        emit tabAgentActiveChanged(tabId, active);
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

bool TabManager::isTabAgentActive(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->agentActive : false;
}

bool TabManager::isTabAgentPaused(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->agentPaused : false;
}

bool TabManager::isTabAgentTakenOver(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->agentTakenOver : false;
}

void TabManager::setTabAgentOpened(int tabId, bool opened)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].agentOpened == opened)
        return;
    m_tabs[row].agentOpened = opened;
    emitRowDataChanged(row, { AgentOpenedRole });
    emit structureChanged();
}

bool TabManager::isTabAgentOpened(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->agentOpened : false;
}

void TabManager::setTabAgentLive(int tabId, bool live)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].agentLive == live)
        return;
    m_tabs[row].agentLive = live;
    emitRowDataChanged(row, { AgentLiveRole });
}

bool TabManager::isTabAgentLive(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->agentLive : false;
}

void TabManager::setTabAgentBusy(int tabId, bool busy)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].agentBusy == busy)
        return;
    if (busy)
        notifyBeforeTabWake(tabId);
    m_tabs[row].agentBusy = busy;
    if (!busy && m_tabs[row].agentPageRefresh == PageRefresh::Wanted)
        QTimer::singleShot(0, this, [this, tabId] { refreshAgentPage(tabId); });
    // Keep the registration notification synchronous so another window
    // can still pause before dispatch. Completion must never relight a cue.
    if (!m_changingAuthority && m_grants.contains(automationTarget(m_tabs.at(row))))
        publishSharingChange();
}

void TabManager::pauseAgentOnTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    bool const wasPaused = m_tabs[row].agentPaused;
    if (wasPaused && !m_tabs[row].agentPausedForAttention)
        return;
    ++m_tabs[row].automationDocument;
    m_tabs[row].agentPaused = true;
    m_tabs[row].agentPausedForAttention = false;
    m_tabs[row].agentOpeningFullPage = false;
    m_tabs[row].agentActivityStatus.clear();
    m_activity.remove(tabId);
    publishSharingChange();
    if (m_tabs[row].automationUserOnly)
        invalidateAutomation({ tabId });
    emitRowDataChanged(row, { AgentPausedRole });
    if (!wasPaused)
        emit tabAgentPausedChanged(tabId, true);
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

void TabManager::pauseAgentForAttention(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    // Never downgrade an explicit user pause into an attention-only pause.
    if (m_tabs[row].agentPaused)
        return;
    ++m_tabs[row].automationDocument;
    m_tabs[row].agentPaused = true;
    m_tabs[row].agentPausedForAttention = true;
    m_tabs[row].agentOpeningFullPage = false;
    m_tabs[row].agentActivityStatus.clear();
    m_activity.remove(tabId);
    publishSharingChange();
    if (m_tabs[row].automationUserOnly)
        invalidateAutomation({ tabId });
    emitRowDataChanged(row, { AgentPausedRole });
    emit tabAgentPausedChanged(tabId, true);
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

void TabManager::resumeAgentOnTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].agentPaused)
        return;
    m_tabs[row].agentPaused = false;
    m_tabs[row].agentPausedForAttention = false;
    emitRowDataChanged(row, { AgentPausedRole });
    emit tabAgentPausedChanged(tabId, false);
    publishSharingChange();
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

void TabManager::takeOverAgentTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    quint64 const oldGeneration = m_tabs[row].automationGeneration;
    ++m_tabs[row].automationDocument;
    withdrawAutomation(tabId, /*userOnly=*/true);
    int const afterWithdraw = findIndexById(tabId);
    if (afterWithdraw < 0)
        return;
    if (m_tabs[afterWithdraw].automationGeneration == oldGeneration)
        invalidateAutomation({ tabId });
    int const afterInvalidate = findIndexById(tabId);
    if (afterInvalidate < 0)
        return;
    resetAgentState(afterInvalidate, AgentReset::TakeOver);
    publishSharingChange();
    emit tabAgentTakenOver(tabId);
    activateTab(tabId);
    focusActiveWebView();
    emit structureChanged();
}

void TabManager::clearAgentTakeOver(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].agentTakenOver)
        return;
    bool const wasPaused = std::exchange(m_tabs[row].agentPaused, false);
    m_tabs[row].agentPausedForAttention = false;
    m_tabs[row].agentTakenOver = false;
    auto* cfg = effectiveConfig();
    if (cfg && !cfg->spaceSharedOnly(m_tabs[row].workspaceId)
        && !m_researchOwners.contains(m_tabs[row].groupId)
        && !m_grants.contains(automationTarget(m_tabs[row]))) {
        m_tabs[row].automationUserOnly = false;
    }
    if (wasPaused) {
        emitRowDataChanged(row, { AgentPausedRole });
        emit tabAgentPausedChanged(tabId, false);
        if (m_activeTabId == tabId)
            emit activeTabStateChanged();
    }
    publishSharingChange();
    emit structureChanged();
}

void TabManager::clearAllAgentStates()
{
    bool anyChanged = false;
    for (int i = 0; i < m_tabs.size(); ++i) {
        bool const wasActive = m_tabs[i].agentActive;
        bool const wasPaused = m_tabs[i].agentPaused;
        bool const wasOpened = m_tabs[i].agentOpened;
        bool const wasLive = m_tabs[i].agentLive;
        bool const wasBusy = m_tabs[i].agentBusy;
        bool const isLeft = m_tabs[i].leftForUser;
        if (!wasActive && !wasPaused && !m_tabs[i].agentTakenOver && !(wasOpened && !isLeft) && !wasLive && !wasBusy
            && !m_tabs[i].agentPage)
            continue;
        resetAgentState(i, AgentReset::Clear);
        anyChanged = true;
    }
    if (!m_spaceAttention.isEmpty()) {
        QStringList const attentionSpaces = m_spaceAttention.keys();
        for (QString const& wsId : attentionSpaces)
            clearSpaceAttention(wsId);
        anyChanged = true;
    }
    if (anyChanged) {
        emit activeTabStateChanged();
        emit structureChanged();
    }
}


} // namespace Ravel
