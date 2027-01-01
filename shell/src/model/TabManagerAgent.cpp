#include "model/TabManager.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"

#include <utility>

namespace Ravel {

AgentMode TabManager::resolvedAgentMode(int id) const
{
    auto const* tab = tabById(id);
    auto* cfg = effectiveConfig();
    if (!tab || (!m_agentModesEnabled && !tab->agentPage) || !cfg || !cfg->automationEnabled())
        return AgentMode::Visual;
    if (tab->agentModeOverride)
        return *tab->agentModeOverride;
    if (auto const* group = groupById(tab->groupId); group && group->workspaceId == tab->workspaceId && group->agentMode)
        return *group->agentMode;
    if (auto policy = cfg->rawSpaceAutomationPolicy(tab->workspaceId); policy && policy->agentMode)
        return *policy->agentMode;
    return isAutomationWorkspace(tab->workspaceId) ? AgentMode::Smart : AgentMode::Visual;
}

bool TabManager::setTabAgentMode(int id, std::optional<AgentMode> choice)
{
    auto* tab = mutableTabById(id);
    if (!tab || (!m_agentModesEnabled && !tab->agentPage) || (choice && agentModeName(*choice).isEmpty()))
        return false;
    tab->agentModeOverride = choice;
    return true;
}

bool TabManager::setFolderAgentMode(QString const& id, std::optional<AgentMode> choice)
{
    auto* group = mutableGroupById(id);
    if (!group || !m_agentModesEnabled || (choice && agentModeName(*choice).isEmpty()))
        return false;
    group->agentMode = choice;
    scheduleSessionSave();
    return true;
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
        if (resolvedAgentMode(id) == AgentMode::Lightweight && *mode != AgentMode::Lightweight)
            return false;
        tab->agentModeOverride = mode;
    }
    return !tab->agentPage->stopped;
}

bool TabManager::handOffResearchTab(int id, QObject* job, quint64 grant, quint64 document)
{
    auto* tab = mutableTabById(id);
    if (!tab || !job || tab->researchJob != job || !tab->agentOpened || tab->isActive || tab->agentBusy
        || tab->automationGeneration != grant || tab->automationDocument != document
        || !tab->agentPage || tab->agentPage->backing != AgentMode::Visual || !tab->webView
        || !tab->webView->hasLivePageView() || !tab->agentAttention.isEmpty()
        || effectiveTabAutomationPolicy(id, job) != AutomationAccess::Space)
        return false;
    // Retire one admission without activation or changes to other grants.
    tab->automationUserOnly = true;
    tab->agentTakenOver = true;
    tab->researchJob.clear();
    tab->agentPage.reset();
    tab->automationHandle = -1;
    ++tab->automationGeneration;
    tab->agentOpened = false;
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

AgentPage::Decision TabManager::advanceAgentPage(int id, QObject* job, AgentPage::Signal signal)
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
    auto& page = *tab->agentPage;
    auto const decision = page.decide(resolvedAgentMode(id), signal, true, tab->isActive);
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

int TabManager::createAgentTab(QString const& workspaceId, QString const& url, bool leftForUser, QString const& leftByAgent)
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
    opts.startUnloaded = leftForUser;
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
    tab.agentLive = false;
    tab.agentBusy = false;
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
    bool const wasLive = std::exchange(tab.agentLive, false);
    tab.agentBusy = false;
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
    // Keep the registration notification synchronous so another window
    // can still pause before dispatch. Completion must never relight a cue.
    if (!m_changingAuthority && m_grants.contains(automationTarget(m_tabs.at(row))))
        publishSharingChange();
}

void TabManager::pauseAgentOnTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].agentPaused)
        return;
    ++m_tabs[row].automationDocument;
    m_tabs[row].agentPaused = true;
    if (m_activity.remove(tabId))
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
    emitRowDataChanged(row, { AgentPausedRole });
    emit tabAgentPausedChanged(tabId, false);
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

void TabManager::takeOverAgentTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    if (m_tabs[row].automationUserOnly)
        invalidateAutomation({ tabId });
    resetAgentState(row, AgentReset::TakeOver);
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
    m_tabs[row].agentTakenOver = false;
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
        if (!wasActive && !wasPaused && !m_tabs[i].agentTakenOver && !(wasOpened && !isLeft) && !wasLive && !wasBusy)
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
