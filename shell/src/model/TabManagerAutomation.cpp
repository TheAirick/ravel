#include "model/TabManager.h"

#include "automation/AuthReadPolicy.h"
#include "config/LocalTrustStore.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/SessionStore.h"

#include <QJsonDocument>
#include <QScopedValueRollback>
#include <QRandomGenerator>
#include <QUuid>
#include <ctime>
#include <utility>

namespace Ravel {

static QString shareLevel(QString const& value)
{
    if (value == "read_only" || value == "read_page" || value == "read-only")
        return "read-only";
    if (value == "full_control" || value == "full-control")
        return "full-control";
    return value == "browse_site" ? value : QString();
}

qint64 TabManager::bootTimeMs()
{
    timespec ts {};
    if (::clock_gettime(CLOCK_BOOTTIME, &ts) != 0)
        return -1;
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

QString TabManager::automationTarget(TabEntry const& tab) const
{
    if (tab.isEssential)
        return "essential:" + QString::number(tab.id);
    auto const individual = "tab:" + QString::number(tab.id);
    if (m_grants.contains(individual))
        return individual;
    return tab.groupId.isEmpty() ? QString() : "folder:" + tab.groupId;
}

bool TabManager::matchesAutomationTarget(TabEntry const& tab, QString const& target) const
{
    // A tab may have only one grant. A separately shared member keeps its
    // own deadline and access level when its folder is later shared.
    if (target.startsWith("tab:"))
        return !tab.isEssential && target == "tab:" + QString::number(tab.id);
    return automationTarget(tab) == target;
}

QString TabManager::targetWorkspace(QString const& target) const
{
    if (target.startsWith("folder:")) {
        auto const* group = groupById(target.mid(7));
        if (group && (group->isPinned || isAutomationWorkspace(group->workspaceId)))
            return group->workspaceId;
    } else if (target.startsWith("tab:")) {
        auto const* tab = tabById(target.mid(4).toInt());
        if (tab && matchesAutomationTarget(*tab, target) && !m_researchOwners.contains(tab->groupId))
            return tab->workspaceId;
    } else if (target.startsWith("essential:")) {
        auto const* tab = tabById(target.mid(10).toInt());
        if (tab && tab->isEssential && automationTarget(*tab) == target)
            return tab->workspaceId;
    }
    return {};
}

QString TabManager::sharingBlock(QString const& space, QString const& level) const
{
    auto* cfg = effectiveConfig();
    if (!cfg || !cfg->lastConfigValid() || !cfg->automationEnabled() || !workspaceById(space)
        || jarFor(space, false) == SessionJar::PrivateSandbox
        || (isAutomationWorkspace(space) && !cfg->automationSpaceEnabled())
        || cfg->spaceAutomationTrust(space) == "off")
        return tr("Access is off in this Space.");
    if (!isAutomationWorkspace(space) && !cfg->spaceSharedOnly(space))
        return tr("Agents can already see other tabs here. Choose Only what I share in Settings first.");
    if (level == "full-control" && cfg->spaceAutomationTrust(space) != level)
        return tr("Choose Full access in this Space to allow Control site.");
    if (cfg->spaceEffectiveLoginsMode(space) == "off")
        return tr("Logins are off. Allow agents to use your logins in Settings to share here.");
    return {};
}

QString TabManager::admittedOrigin(TabEntry const& tab, QString const& space, bool humanShare) const
{
    auto* cfg = effectiveConfig();
    if (!cfg || tab.workspaceId != space || tab.inMiniRavel || tab.miniRavelLink || (!humanShare && !tab.isPinned)
        || !tab.internalPage.isEmpty() || tab.leftForUser || tab.agentTakenOver
        || jarForTab(tab) == SessionJar::PrivateSandbox || (tab.isEssential && jarForTab(tab) != SessionJar::Shared))
        return {};
    QString normalized;
    QString host;
    auto const scope = humanShare ? AuthReadPolicy::LiveScope::SharedOrigin : AuthReadPolicy::LiveScope::Space;
    if (!AuthReadPolicy::validateLiveTabUrl(cfg, space, {}, tab.url, normalized, host, scope)
        || !AuthReadPolicy::spaceAllowsLiveHost(cfg, space, {}, host, AuthReadPolicy::LiveHostCheck::Syntactic, nullptr, scope))
        return {};
    if (!isTabSandboxedSession(tab) && (!cfg->spaceAutomationAllowAuth(space)
            || (!humanShare && cfg->spaceAutomationMatchingDomain(space, tab.url).isEmpty())))
        return {};
    return AuthReadPolicy::originFromUrl(normalized);
}

bool TabManager::AutomationGrant::matchesOrigin(int id, QString const& origin) const
{
    auto const approved = origins.value(id);
    if (approved.isEmpty())
        return false;
    if (level == "read-only" || freshFolderPages.contains(id))
        return approved == origin;
    return AuthReadPolicy::sameSharedSite(approved, origin);
}

bool TabManager::currentGrant(QString const& target, AutomationGrant const& grant) const
{
    auto* cfg = effectiveConfig();
    auto const& space = grant.space;
    qint64 const now = bootTimeMs();
    if (!grant.essentialMembers.isEmpty()) {
        auto const* stack = stackById(grant.stacks.value(target.mid(10).toInt()));
        if (!stack || stack->memberTabIds != grant.essentialMembers)
            return false;
    }
    return cfg && (!grant.deadline || (now >= 0 && now < grant.deadline))
        && targetWorkspace(target) == space && profileKeyForWorkspace(space) == grant.profile
        && sharingBlock(space, grant.level).isEmpty()
        && cfg->spaceEffectiveLoginsMode(space) == grant.login
        && cfg->spaceAutomationTrust(space) == grant.trust
        && cfg->spaceAutomationAllowedDomains(space) == grant.domains;
}

bool TabManager::automationRestricted(int id) const
{
    auto const* tab = tabById(id);
    auto* cfg = effectiveConfig();
    return !tab || !cfg || tab->automationUserOnly || cfg->spaceSharedOnly(tab->workspaceId)
        || m_researchOwners.contains(tab->groupId)
        || m_grants.contains(automationTarget(*tab));
}

QString TabManager::createResearchFolder(QString const& space, QString const& name, QObject* job, QString const& creator)
{
    auto* cfg = effectiveConfig();
    QString const label = sanitizeAgentName(creator);
    if (!job || label.isEmpty() || name.trimmed().isEmpty() || name.size() > 120
        || name.contains('<') || name.contains('>') || AuthReadPolicy::stripControlChars(name, false) != name
        || m_changingAuthority || m_automationSessionFinished || m_researchOwners.size() >= 40
        || !cfg || !cfg->automationEnabled() || !cfg->lastConfigValid() || !workspaceById(space)
        || cfg->spaceSharedOnly(space) || jarFor(space, false) == SessionJar::PrivateSandbox
        || (isAutomationWorkspace(space) && !cfg->automationSpaceEnabled())
        || cfg->spaceEffectiveLoginsMode(space) == "off" || cfg->spaceAutomationTrust(space) == "off"
        || (!isAutomationWorkspace(space) && cfg->spaceAutomationTrust(space) != "full-control"))
        return {};
    TabGroupEntry group;
    group.id = "group-" + QString::number(m_nextGroupId++);
    group.workspaceId = space;
    group.isPinned = true;
    group.name = name.trimmed();
    m_researchOwners.insert(group.id, { QUuid::createUuid().toString(QUuid::Id128), job, label, space, cfg->spaceEffectiveLoginsMode(space) });
    m_groups.append(group);
    connect(job, &QObject::destroyed, this, [this, id = group.id] {
        if (m_researchOwners.contains(id))
            revokeAutomationTarget("folder:" + id);
    });
    emit structureChanged();
    return group.id;
}

bool TabManager::ownsResearchFolder(QString const& groupId, QObject const* job) const
{
    auto const owner = m_researchOwners.constFind(groupId);
    auto const* group = groupById(groupId);
    auto* cfg = effectiveConfig();
    if (!job || owner == m_researchOwners.cend() || owner->job != job || !group || !group->isPinned
        || !group->parentGroupId.isEmpty() || owner->space != group->workspaceId
        || !cfg || !cfg->automationEnabled() || !cfg->lastConfigValid() || m_automationSessionFinished)
        return false;
    auto const& space = owner->space;
    return !cfg->spaceSharedOnly(space) && cfg->spaceEffectiveLoginsMode(space) == owner->login
        && jarFor(space, false) != SessionJar::PrivateSandbox && cfg->spaceAutomationTrust(space) != "off"
        && (isAutomationWorkspace(space) ? cfg->automationSpaceEnabled() : cfg->spaceAutomationTrust(space) == "full-control");
}

QString TabManager::automationFolderHandle(QString const& id, QObject const* job, QString* level) const
{
    if (m_automationSessionFinished || m_changingAuthority || id.isEmpty())
        return {};
    auto const owner = m_researchOwners.constFind(id);
    if (owner != m_researchOwners.cend()) {
        if (!ownsResearchFolder(id, job))
            return {};
        if (level)
            *level = effectiveConfig()->spaceAutomationTrust(owner->space);
        return owner->folderHandle;
    }
    auto const target = "folder:" + id;
    auto const grant = m_grants.constFind(target);
    if (grant == m_grants.cend() || grant->paused || !currentGrant(target, *grant))
        return {};
    if (level)
        *level = grant->level;
    return grant->folderHandle;
}

int TabManager::createAgentFolderTab(QString const& id, QString const& handle, QObject* job, QString const& url, std::optional<AgentMode> mode,
    AgentMode start)
{
    if (!job || handle.isEmpty() || url.isEmpty() || isInternalUrl(url))
        return -1;
    CreateTabOptions opts;
    opts.url = url;
    opts.activate = false;
    opts.skipStartPage = true;
    opts.isMuted = true;
    opts.agentOpened = true;
    opts.isPinned = true;
    opts.workspaceId = groupWorkspaceId(id);
    opts.groupId = id;
    opts.folderJob = job;
    opts.requestedMode = mode;
    opts.folderHandle = handle;
    opts.start = start;
    opts.startUnloaded = start == AgentMode::Lightweight;
    return createTabInternal(opts);
}

// Called only for a fresh background tab, before the first observable row.
bool TabManager::admitNewFolderTab(TabEntry& tab, CreateTabOptions const& opts)
{
    QString level;
    if (!opts.folderJob || automationFolderHandle(tab.groupId, opts.folderJob, &level) != opts.folderHandle
        || effectiveConfig()->spaceSharedOnly(tab.workspaceId))
        return false;
    auto const origin = admittedOrigin(tab, tab.workspaceId, false);
    if (origin.isEmpty())
        return false;
    if (ownsResearchFolder(tab.groupId, opts.folderJob)) {
        tab.researchJob = opts.folderJob;
        tab.automationUserOnly = false;
    } else {
        auto grant = m_grants.find(automationTarget(tab));
        if (level != "full-control" || grant == m_grants.end() || grant->space != tab.workspaceId)
            return false;
        grant->freshFolderPages.insert(tab.id);
        grant->origins.insert(tab.id, origin);
        grant->stacks.insert(tab.id, {});
    }
    issueAutomationHandle(tab);
    return true;
}

TabManager::AutomationAccess TabManager::effectiveTabAutomationPolicy(int id, QObject const* job, bool initialNetwork, bool* paused) const
{
    if (paused)
        *paused = false;
    auto* cfg = effectiveConfig();
    auto const* tab = tabById(id);
    if (!tab || !cfg || !cfg->lastConfigValid() || !cfg->automationEnabled() || m_automationSessionFinished
        || m_retiringAutomation.contains(id)
        || tab->miniRavelLink || tab->inMiniRavel || !workspaceById(tab->workspaceId))
        return AutomationAccess::Denied;
    auto const& space = tab->workspaceId;
    if (cfg->spaceAutomationTrust(space) == "off" || jarForTab(*tab) == SessionJar::PrivateSandbox
        || (isAutomationWorkspace(space) && !cfg->automationSpaceEnabled())
        || (!isTabSandboxedSession(*tab) && !cfg->spaceAutomationAllowAuth(space))
        || (tab->webView && tab->webView->hasLivePageView()
            && tab->webView->isPageViewPrivate() != isTabSandboxedSession(*tab)))
        return AutomationAccess::Denied;

    if (m_researchOwners.contains(tab->groupId)) {
        if (tab->researchJob != job || !ownsResearchFolder(tab->groupId, job) || tab->automationUserOnly || !tab->agentOpened
            || tab->agentPaused || tab->agentTakenOver || admittedOrigin(*tab, space, false).isEmpty())
            return AutomationAccess::Denied;
        return AutomationAccess::Space;
    }
    auto const target = automationTarget(*tab);
    auto const it = m_grants.constFind(target);
    if (it == m_grants.cend())
        return tab->isEssential || tab->automationUserOnly || cfg->spaceSharedOnly(space)
            ? AutomationAccess::Denied : AutomationAccess::Space;
    if (!tab->automationGeneration || tab->automationHandle < 1100000000
        || tab->agentTakenOver || !currentGrant(target, *it)
        || !it->origins.contains(id) || it->origins.value(id) != admittedOrigin(*tab, space, !it->freshFolderPages.contains(id))
        || it->stacks.value(id) != tab->stackId)
        return AutomationAccess::Denied;
    bool const loading = tab->automationLoad == tab->automationGeneration;
    if (initialNetwork && tab->agentOpened && !loading && !it->freshFolderPages.contains(id))
        return AutomationAccess::Denied;
    if (tab->webView && tab->webView->hasLivePageView()) {
        // A new traversable starts at about:blank. Only an admitted fresh
        // page's network check can precede its first same-origin commit.
        auto const committed = tab->webView->committedUrl();
        bool const starting = (loading || (initialNetwork && tab->agentOpened)) && (committed.isEmpty() || committed == "about:blank");
        if (!it->matchesOrigin(id, AuthReadPolicy::originFromUrl(tab->webView->url()))
            || (!starting && !it->matchesOrigin(id, AuthReadPolicy::originFromUrl(committed))))
            return AutomationAccess::Denied;
    }
    if (tab->isEssential && m_currentWorkspaceId != space) {
        if (jarFor(m_currentWorkspaceId, false) != SessionJar::Shared
            || !sharingBlock(m_currentWorkspaceId, it->level).isEmpty()
            || cfg->spaceAutomationMatchingDomain(m_currentWorkspaceId, tab->url).isEmpty())
            return AutomationAccess::Denied;
    }
    if (it->paused || tab->agentPaused) {
        if (paused)
            *paused = true;
        return AutomationAccess::Denied;
    }
    return it->level == "full-control" ? AutomationAccess::Control
        : it->level == "browse_site" ? AutomationAccess::Browse : AutomationAccess::Read;
}

// Only a human-approved member may supply an exception to Space website
// policy. Re-read the live grant after every wait, including DNS lookups.
QString TabManager::sharedAutomationOrigin(int id, quint64 admission) const
{
    auto const* tab = tabById(id);
    if (!admission || !tab || tab->automationGeneration != admission)
        return {};
    auto const grant = m_grants.constFind(automationTarget(*tab));
    if (grant == m_grants.cend() || grant->freshFolderPages.contains(id))
        return {};
    auto const access = effectiveTabAutomationPolicy(id);
    return access == AutomationAccess::Read || access == AutomationAccess::Browse || access == AutomationAccess::Control ? grant->origins.value(id) : QString();
}

// Presentation only. In-flight requests and sleep eligibility still use agentBusy.
void TabManager::noteSharedActivity(int id, QObject* job)
{
    auto const* tab = tabById(id);
    if (!tab || m_changingAuthority || tab->agentPaused || tab->agentTakenOver)
        return;
    auto const access = effectiveTabAutomationPolicy(id, job);
    if (access == AutomationAccess::Denied)
        return;

    auto& entries = m_activity[id];
    entries.removeIf([job](auto const& entry) { return entry.job == job; });
    entries.append(VisualActivity { job, bootTimeMs() + 25000 });
    publishSharingChange();
}

int TabManager::finishSharedActivity(QSet<int> const& ids, QObject const* job)
{
    int cleared = 0;
    auto const now = bootTimeMs();
    for (int id : ids) {
        auto it = m_activity.find(id);
        if (it != m_activity.end() && it->removeIf([&](auto const& entry) {
                return entry.job == job && entry.until > now;
            }))
            ++cleared;
    }
    if (cleared)
        publishSharingChange();
    return cleared;
}

void TabManager::trimSharedActivity(int id, QObject const* job, int maxRemainingMs)
{
    auto it = m_activity.find(id);
    if (it == m_activity.end())
        return;
    auto const now = bootTimeMs();
    if (now < 0)
        return;
    qint64 const cap = now + qMax(0, maxRemainingMs);
    bool changed = false;
    for (auto& entry : *it) {
        if (entry.job == job && entry.until > cap) {
            entry.until = cap;
            changed = true;
        }
    }
    if (changed)
        publishSharingChange();
}

bool TabManager::hasActiveSharedActivity(QString const& workspaceId) const
{
    if (workspaceId.isEmpty() || m_activity.isEmpty())
        return false;
    auto const now = bootTimeMs();
    for (auto it = m_activity.cbegin(); it != m_activity.cend(); ++it) {
        auto const* tab = tabById(it.key());
        if (!tab || tab->workspaceId != workspaceId || tab->agentPaused || tab->agentTakenOver)
            continue;
        bool hasLive = false;
        for (auto const& entry : it.value()) {
            if (entry.until > now) {
                hasLive = true;
                break;
            }
        }
        if (hasLive && effectiveTabAutomationPolicy(tab->id, tab->researchJob) != AutomationAccess::Denied)
            return true;
    }
    return false;
}

void TabManager::publishSharingChange()
{
    // One wakeup for the earliest expiring cue, even for indefinite shares.
    auto const now = bootTimeMs();
    qint64 next = 0;
    for (auto it = m_activity.begin(); it != m_activity.end();) {
        it->removeIf([now](auto const& entry) { return entry.until <= now; });
        for (auto const& entry : std::as_const(*it)) {
            if (!next || entry.until < next)
                next = entry.until;
        }
        if (it->isEmpty()) {
            // What a shared tab was doing ends with the cue itself.
            if (auto* tab = mutableTabById(it.key()); tab && !tab->researchJob)
                tab->agentActivityStatus.clear();
            it = m_activity.erase(it);
        } else {
            ++it;
        }
    }
    if (next)
        m_activityTimer.start(int(next - now));
    else
        m_activityTimer.stop();
    bool const timed = std::any_of(m_grants.cbegin(), m_grants.cend(), [](auto const& g) { return g.deadline != 0; });
    if (!timed)
        m_sharingTimer.stop();
    else if (!m_sharingTimer.isActive())
        m_sharingTimer.start();
    ++m_sharingRevision;
    emit automationSharingChanged();
}

void TabManager::issueAutomationHandle(TabEntry& tab)
{
    tab.automationGeneration = ++m_nextAuthorityGeneration;
    // The session reader caps internal IDs at one billion. Never expose
    // that counter, or reuse a handle from an earlier admission.
    do {
        tab.automationHandle = QRandomGenerator::system()->bounded(1100000000, 2100000000);
    } while (m_issuedAutomationHandles.contains(tab.automationHandle));
    m_issuedAutomationHandles.insert(tab.automationHandle);
}

// Retires every admission. automationUserOnly then keeps out all assistants without
// a grant. A released tab is the person's like any other: it loads, sleeps, plays
// sound and is saved by the normal rules. Any other keeps its agentOpened mark,
// because that also limits where a page an assistant may still use can go.
void TabManager::invalidateAutomation(QSet<int> const& ids, AutomationEnd end)
{
    QList<int> released;
    QList<int> resumed;
    // Retire the entire batch before the first synchronous cancellation callback.
    QScopedValueRollback barrier(m_retiringAutomation, m_retiringAutomation | ids);
    for (int id : ids) {
        if (auto* tab = mutableTabById(id)) {
            m_activity.remove(id);
            tab->automationUserOnly = true;
            // A page opened for a shared tab is the person's tab and can wake again.
            if (tab->agentPage && tab->researchJob)
                tab->agentPage->stopped = true;
            tab->researchJob.clear();
            if (end != AutomationEnd::Keep)
                tab->leavingSharedSite = false;
            auto const grant = m_grants.constFind(automationTarget(*tab));
            if (end != AutomationEnd::Keep && tab->agentOpened && !tab->leftForUser) {
                released.append(id);
                tab->releasedGeneration = tab->automationGeneration;
                tab->agentOpened = false;
                tab->agentPage.reset();
                tab->agentOpeningFullPage = false;
                tab->agentModeAppliesNextPage = false;
                tab->agentActivityStatus.clear();
                tab->agentAttention.clear();
                tab->unmuteWhenShown = tab->isMuted;
                if (tab->webView)
                    tab->webView->setInteractiveAgentPage(false);
                // Any other pause is the person's to end, even if they share the tab again.
                if (end == AutomationEnd::ReleaseFolder && !tab->agentTakenOver && std::exchange(tab->agentPaused, false)) {
                    tab->agentPausedForAttention = false;
                    resumed.append(id);
                }
            }
            tab->pausedAutomationHandle = grant != m_grants.cend() && grant->origins.contains(id) && (grant->paused || tab->agentPaused)
                ? tab->automationHandle : -1;
            issueAutomationHandle(*tab);
        }
    }
    for (int id : ids)
        emit automationAccessEnded(id);
    if (released.isEmpty())
        return;
    for (int id : resumed)
        emit tabAgentPausedChanged(id, false);
    for (int id : released) {
        setTabAgentActive(id, false);
        setTabAgentLive(id, false);
        if (int const row = findIndexById(id); row >= 0)
            emitRowDataChanged(row, { AgentOpenedRole, AgentPausedRole });
    }
    emit structureChanged();
    scheduleSessionSave();
}

int TabManager::releaseResearchFolders(QObject const* job, QString const& groupId)
{
    int released = 0;
    for (auto const& id : m_researchOwners.keys()) {
        if (!job || m_researchOwners.value(id).job != job || (!groupId.isEmpty() && id != groupId))
            continue;
        revokeAutomationTarget("folder:" + id);
        ++released;
    }
    return released;
}

bool TabManager::releaseResearchTab(int id, QObject const* job)
{
    auto const* tab = tabById(id);
    if (!job || !tab || tab->researchJob != job)
        return false;
    withdrawAutomation(id);
    return true;
}

void TabManager::revokeAutomationTarget(QString const& target, bool expired)
{
    QScopedValueRollback guard(m_changingAuthority, true);
    if (target.startsWith("folder:") && m_researchOwners.remove(target.mid(7))) {
        QSet<int> ids;
        for (auto const& tab : m_tabs) {
            if (automationTarget(tab) == target)
                ids.insert(tab.id);
        }
        invalidateAutomation(ids, AutomationEnd::ReleaseFolder);
        publishSharingChange();
    }
    if (!m_grants.contains(target))
        return;
    auto const grant = m_grants.take(target);
    QSet<int> ids(grant.origins.keyBegin(), grant.origins.keyEnd());
    for (auto const& tab : m_tabs) {
        if (tab.leavingSharedSite && automationTarget(tab) == target)
            ids.insert(tab.id);
    }
    invalidateAutomation(ids, AutomationEnd::Release);
    publishSharingChange();
    if (expired) {
        auto const* group = target.startsWith("folder:") ? groupById(target.mid(7)) : nullptr;
        auto const* member = tabById(target.section(':', 1).toInt());
        QString const name = AuthReadPolicy::stripControlChars(group ? group->name : member ? member->title : QString(), false).left(120);
        emit automationSharingEnded(target, name);
        emit internalPageErrorToast(tr("Sharing ended · %1").arg(name));
    }
}

void TabManager::revokeAutomationShares(QString const& spaceId)
{
    QScopedValueRollback guard(m_changingAuthority, true);
    for (auto const& id : m_researchOwners.keys()) {
        if (spaceId.isEmpty() || m_researchOwners.value(id).space == spaceId)
            revokeAutomationTarget("folder:" + id);
    }
    QSet<int> ids;
    for (auto const& tab : m_tabs) {
        if (tab.leavingSharedSite && (spaceId.isEmpty() || tab.workspaceId == spaceId))
            ids.insert(tab.id);
    }
    bool changed = !ids.isEmpty();
    for (auto it = m_grants.begin(); it != m_grants.end();) {
        if (spaceId.isEmpty() || it->space == spaceId) {
            ids.unite(QSet<int>(it->origins.keyBegin(), it->origins.keyEnd()));
            it = m_grants.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    if (changed) {
        invalidateAutomation(ids, AutomationEnd::Release);
        publishSharingChange();
    }
}

void TabManager::withdrawAutomation(int id, bool userOnly, AutomationEnd end)
{
    withdrawAutomationMembers({ id }, userOnly, end);
}

void TabManager::withdrawAutomationMembers(QVector<int> const& members, bool userOnly, AutomationEnd end)
{
    if (!userOnly && m_grants.isEmpty() && m_researchOwners.isEmpty())
        return;
    QScopedValueRollback guard(m_changingAuthority, true);
    QSet<int> affected;
    for (int id : members) {
        auto const* tab = tabById(id);
        if (tab && (tab->researchJob || (userOnly && !tab->automationUserOnly)
                || (end != AutomationEnd::Keep && tab->leavingSharedSite)))
            affected.insert(id);
        for (auto it = m_grants.begin(); it != m_grants.end(); ++it) {
            if (!it->origins.remove(id))
                continue;
            it->attention.remove(id);
            it->freshFolderPages.remove(id);
            it->stacks.remove(id);
            it->generation = ++m_nextAuthorityGeneration;
            if (!it.key().startsWith("folder:"))
                m_grants.erase(it);
            affected.insert(id);
            break;
        }
    }
    if (!affected.isEmpty()) {
        invalidateAutomation(affected, end);
        publishSharingChange();
    }
}

bool TabManager::beginSharedLoad(int id, quint64 admission)
{
    auto* tab = mutableTabById(id);
    if (!tab || tab->automationLoad || sharedAutomationOrigin(id, admission).isEmpty())
        return false;
    tab->automationLoad = admission;
    ++tab->automationDocument; // Retire queued replies even if the same URL is reloaded.
    return true;
}

void TabManager::endSharedLoad(int id, quint64 admission)
{
    if (auto* tab = mutableTabById(id); tab && tab->automationLoad == admission)
        tab->automationLoad = 0;
}

void TabManager::noteAutomationWake(int id)
{
    if (auto* tab = mutableTabById(id))
        tab->automationWoke = true;
}

void TabManager::automationPageChanging(int id, QString const& nextUrl)
{
    auto* tab = mutableTabById(id);
    if (!tab)
        return;
    if (tab->agentModeAppliesNextPage) {
        tab->agentModeAppliesNextPage = false;
        publishSharingChange();
    }
    auto grant = m_grants.find(automationTarget(*tab));
    if (grant == m_grants.end() || !grant->origins.contains(id)) {
        ++tab->automationDocument;
        return;
    }
    auto const nextOrigin = AuthReadPolicy::originFromUrl(nextUrl);
    if (!grant->matchesOrigin(id, nextOrigin)) {
        leaveSharedSite(id);
        return;
    }
    // Pin scripts, a later Read page downgrade and session receipts to the
    // actual origin. The old document's replies must still be retired.
    grant->origins[id] = nextOrigin;
    if (!tab->automationLoad)
        ++tab->automationDocument; // Retire old replies, not the admission to this origin.
}

// The request that leaves the site is still to be checked against the assistant's limits.
// The tab may have no share left to stop, so that request's answer is what gives it back.
void TabManager::leaveSharedSite(int id)
{
    if (auto* tab = mutableTabById(id))
        tab->leavingSharedSite = tab->agentOpened && !tab->leftForUser;
    withdrawAutomation(id, false, AutomationEnd::Keep);
}

void TabManager::releaseLeftPage(int id)
{
    auto const* tab = tabById(id);
    if (!tab || !tab->leavingSharedSite || !tab->agentOpened)
        return;
    QScopedValueRollback guard(m_changingAuthority, true);
    invalidateAutomation({ id }, AutomationEnd::Release);
    publishSharingChange();
}

void TabManager::mainFrameDecided(int id, QString const& url)
{
    auto const* tab = tabById(id);
    if (!tab || !tab->leavingSharedSite)
        return;
    // An older request of the page can be answered late. Only the one for the new
    // address counts, though HTTPS may have replaced HTTP in it.
    QUrl const asked(url);
    QUrl const next(tab->url);
    if (asked.host() == next.host() && asked.port() == next.port())
        releaseLeftPage(id);
}

// Some addresses open without asking, such as an empty page.
void TabManager::leftPageCommitted(int id, QString const& url)
{
    auto const* tab = tabById(id);
    if (!tab || !tab->leavingSharedSite)
        return;
    auto const origin = AuthReadPolicy::originFromUrl(url);
    if (url == tab->url || (!origin.isEmpty() && origin == AuthReadPolicy::originFromUrl(tab->url)))
        releaseLeftPage(id);
}

void TabManager::refreshAutomationShares()
{
    if (m_changingAuthority || (m_grants.isEmpty() && m_researchOwners.isEmpty()))
        return;
    QScopedValueRollback guard(m_changingAuthority, true);
    for (auto const& id : m_researchOwners.keys()) {
        if (!ownsResearchFolder(id, m_researchOwners.value(id).job))
            revokeAutomationTarget("folder:" + id);
    }
    for (auto const& target : m_grants.keys()) {
        auto const grant = m_grants.value(target);
        if (!currentGrant(target, grant)) {
            revokeAutomationTarget(target, grant.deadline && bootTimeMs() >= grant.deadline);
            continue;
        }
        for (int id : grant.origins.keys()) {
            auto const* tab = tabById(id);
            if (!tab || tab->agentTakenOver || automationTarget(*tab) != target || tab->stackId != grant.stacks.value(id))
                withdrawAutomation(id);
            else if (admittedOrigin(*tab, grant.space, !grant.freshFolderPages.contains(id)) != grant.origins.value(id)) {
                // Without a new address there is no request to wait for.
                if (AuthReadPolicy::originFromUrl(tab->url) == grant.origins.value(id))
                    withdrawAutomation(id);
                else
                    leaveSharedSite(id);
            }
        }
    }
}

bool TabManager::grantAutomation(QString const& target, QString const& requested, QString const& duration)
{
    auto const level = shareLevel(requested);
    if (m_changingAuthority || m_automationSessionFinished || level.isEmpty())
        return false;
    refreshAutomationShares();
    auto const space = targetWorkspace(target);
    if (!sharingBlock(space, level).isEmpty() || (target.startsWith("folder:") && m_researchOwners.contains(target.mid(7))))
        return false;
    auto* cfg = effectiveConfig();
    AutomationGrant grant;
    grant.folderHandle = QUuid::createUuid().toString(QUuid::Id128);
    grant.space = space;
    grant.profile = profileKeyForWorkspace(space);
    grant.level = level;
    grant.trust = cfg->spaceAutomationTrust(space);
    grant.login = cfg->spaceEffectiveLoginsMode(space);
    grant.domains = cfg->spaceAutomationAllowedDomains(space);
    if (duration != "indefinite") {
        int const seconds = duration == "5m" ? 300 : duration == "1h" ? 3600 : duration == "1d" ? 86400 : 0;
        auto const now = bootTimeMs();
        if (!seconds || now < 0)
            return false;
        grant.deadline = now + seconds * 1000;
    }
    QSet<int> affected;
    for (auto const& tab : m_tabs) {
        if (!matchesAutomationTarget(tab, target))
            continue;
        if (target.startsWith("tab:") && m_grants.value("folder:" + tab.groupId).origins.contains(tab.id))
            return false;
        affected.insert(tab.id);
        auto const origin = admittedOrigin(tab, space);
        if (origin.isEmpty())
            continue;
        grant.origins.insert(tab.id, origin);
        grant.stacks.insert(tab.id, tab.stackId);
        if (tab.isEssential && !tab.stackId.isEmpty()) {
            auto const* stack = stackById(tab.stackId);
            if (!stack)
                return false;
            grant.essentialMembers = stack->memberTabIds;
        }
    }
    if (grant.origins.isEmpty() && (!target.startsWith("folder:") || !affected.isEmpty()))
        return false;
    if (target.startsWith("essential:") && m_currentWorkspaceId != space) {
        auto const* tab = tabById(target.mid(10).toInt());
        if (!tab || jarFor(m_currentWorkspaceId, false) != SessionJar::Shared
            || !sharingBlock(m_currentWorkspaceId, level).isEmpty()
            || cfg->spaceAutomationMatchingDomain(m_currentWorkspaceId, tab->url).isEmpty())
            return false;
    }
    QScopedValueRollback guard(m_changingAuthority, true);
    m_grants.remove(target);
    invalidateAutomation(affected);
    grant.generation = ++m_nextAuthorityGeneration;
    if (!currentGrant(target, grant))
        return false;
    m_grants.insert(target, grant);
    for (int id : grant.origins.keys()) {
        if (auto* tab = mutableTabById(id))
            tab->leavingSharedSite = false; // Shared again, at the address it was going to.
    }
    publishSharingChange();
    return true;
}

bool TabManager::manageAutomation(QString const& target, QString const& action, quint64 generation)
{
    if (m_changingAuthority)
        return false;
    refreshAutomationShares();
    auto it = m_grants.find(target);
    if (it == m_grants.end() || it->generation != generation)
        return false;
    QScopedValueRollback guard(m_changingAuthority, true);
    if (action == "stop") {
        revokeAutomationTarget(target);
        return true;
    }
    auto const level = action == "elevate" ? QStringLiteral("full-control") : shareLevel(action);
    if (action == "extend" && it->deadline && currentGrant(target, *it)) {
        it->deadline += 900000;
    } else if (action == "pause" && !it->paused) {
        it->paused = true;
    } else if (action == "resume" && it->paused && currentGrant(target, *it)) {
        it->paused = false;
    } else if (!level.isEmpty() && currentGrant(target, *it) && sharingBlock(it->space, level).isEmpty()
        && !(action == "elevate" && (it->paused || it->level == level))) {
        if (it->level == level)
            return true;
        it->level = level;
        // Bind pending work to the old permissions, while keeping the
        // public handle, membership, pause state and exact deadline.
        auto const ids = it->origins.keys();
        for (int id : ids) {
            if (auto* member = mutableTabById(id)) {
                member->automationGeneration = ++m_nextAuthorityGeneration;
                ++member->automationDocument;
            }
        }
    } else {
        return false;
    }
    it->generation = ++m_nextAuthorityGeneration;
    it->folderHandle = QUuid::createUuid().toString(QUuid::Id128);
    if (action == "pause")
        invalidateAutomation(QSet<int>(it->origins.keyBegin(), it->origins.keyEnd()));
    else if (!level.isEmpty()) {
        auto const ids = it->origins.keys();
        QScopedValueRollback barrier(m_retiringAutomation, m_retiringAutomation | QSet<int>(ids.cbegin(), ids.cend()));
        for (int id : ids)
            emit automationAccessEnded(id);
    }
    publishSharingChange();
    return true;
}

bool TabManager::moveTabIntoSharedFolder(int id, QString const& groupId, quint64 generation)
{
    // Only the trusted, confirmed drop/menu route calls this. Import, auto-grouping,
    // split creation and ordinary model moves cannot enroll another page.
    refreshAutomationShares();
    QString const target = "folder:" + groupId;
    auto const grant = m_grants.value(target);
    auto const* tab = tabById(id);
    if (!tab || m_changingAuthority || !generation || grant.generation != generation || grant.paused
        || tab->isEssential || !tab->stackId.isEmpty() || !tab->splitGroupId.isEmpty()
        || tab->workspaceId != grant.space || tab->inMiniRavel || tab->miniRavelLink)
        return false;
    auto const origin = admittedOrigin(*tab, grant.space);
    if (origin.isEmpty())
        return false;
    if (grant.origins.contains(id))
        return true;
    auto const oldGeneration = tab->automationGeneration;
    withdrawAutomation(id, true, AutomationEnd::Keep);
    if (!moveTabIntoGroup(id, groupId))
        return false;
    // Restores, imports and copies are already user-only. In that case the
    // move may not have retired anything, but admission still needs a new ID.
    QScopedValueRollback guard(m_changingAuthority, true);
    tab = tabById(id);
    if (tab && tab->automationGeneration == oldGeneration)
        invalidateAutomation({ id });
    tab = tabById(id);
    auto it = m_grants.find(target);
    if (!tab || it == m_grants.end() || it->generation != generation || !currentGrant(target, *it)
        || automationTarget(*tab) != target || admittedOrigin(*tab, grant.space) != origin)
        return false;
    it->origins.insert(id, origin);
    it->stacks.insert(id, {});
    it->generation = ++m_nextAuthorityGeneration;
    if (auto* moved = mutableTabById(id))
        moved->leavingSharedSite = false;
    publishSharingChange();
    return true;
}

QVariantList TabManager::sharingSelection(QString const& target, int dropTab) const
{
    QVariantList result;
    auto const space = targetWorkspace(target);
    if (space.isEmpty() || !effectiveConfig() || !effectiveConfig()->automationEnabled()
        || jarFor(space, false) == SessionJar::PrivateSandbox || jarFor(m_currentWorkspaceId, false) == SessionJar::PrivateSandbox)
        return result;
    for (auto const& tab : m_tabs) {
        if (tab.id != dropTab && !matchesAutomationTarget(tab, target))
            continue;
        if (tab.isEssential && !tab.stackId.isEmpty()) {
            if (auto const* stack = stackById(tab.stackId))
                result.append(QVariant::fromValue(stack->memberTabIds));
        }
        result.append(QVariant(QVariantList { tab.id, tab.workspaceId, tab.groupId, tab.stackId, tab.splitGroupId,
            tab.url, tab.automationGeneration, tab.inMiniRavel, tab.isEssential, !admittedOrigin(tab, space).isEmpty() }));
    }
    return result;
}

void TabManager::setCommentSummaryProvider(CommentSummary provider)
{
    m_commentSummary = std::move(provider);
    publishSharingChange();
}

// Only an open card asks for samples. Include unshared members too: this
// describes the owner's folder, never the set of pages returned to an agent.
QVariantMap TabManager::folderUsage(QString const& groupId) const
{
    if (groupId.isEmpty() || !groupById(groupId))
        return {};
    int awake = 0, sleeping = 0, unloaded = 0;
    qint64 bytes = 0;
    for (auto const& tab : m_tabs) {
        if (tab.groupId != groupId)
            continue;
        if (!tab.isLoaded || tab.lifecycleState == LifecycleState::Discarded) {
            ++unloaded;
            continue;
        }
        if (tab.lifecycleState == LifecycleState::Frozen || tab.lifecycleState == LifecycleState::Dozing)
            ++sleeping;
        else
            ++awake;
        if (m_tabPrivateBytes)
            bytes += m_tabPrivateBytes(tab.id);
    }
    QStringList states;
    if (awake)
        states << tr("%1 awake").arg(awake);
    if (sleeping)
        states << tr("%1 sleeping").arg(sleeping);
    if (unloaded)
        states << tr("%1 unloaded").arg(unloaded);
    return { { "count", awake + sleeping + unloaded }, { "bytes", bytes },
        { "states", states.join(", ") }, { "awake", awake }, { "sleeping", sleeping }, { "unloaded", unloaded } };
}

QVariantMap TabManager::automationSummary(QString const& target) const
{
    auto const space = targetWorkspace(target);
    auto* cfg = effectiveConfig();
    if (space.isEmpty() || !cfg || !cfg->automationEnabled() || jarFor(space, false) == SessionJar::PrivateSandbox
        || (target.startsWith("essential:") && jarFor(m_currentWorkspaceId, false) == SessionJar::PrivateSandbox))
        return {};
    auto const it = m_grants.constFind(target);
    bool const shared = it != m_grants.cend() && currentGrant(target, *it);
    int eligible = 0;
    int count = 0;
    bool working = false;
    int waiting = -1;
    auto const* workspace = workspaceById(space);
    QString name;
    QString site;
    QString const folder = target.startsWith("folder:") ? target.mid(7) : QString();
    QVariant tint;
    if (auto const* group = groupById(folder)) {
        name = group->name;
        if (group->color.isValid() && group->color.alpha() && group->color != Qt::black)
            tint = group->color;
    }
    QString attention;
    for (auto const& tab : m_tabs) {
        if (!matchesAutomationTarget(tab, target))
            continue;
        ++count;
        if (folder.isEmpty()) {
            site = AuthReadPolicy::originFromUrl(tab.url);
            name = tab.title.isEmpty() ? site : tab.title.left(300);
        }
        if (shared ? it->origins.contains(tab.id) : !admittedOrigin(tab, space).isEmpty())
            ++eligible;
        if (m_activity.contains(tab.id) && effectiveTabAutomationPolicy(tab.id, tab.researchJob) != AutomationAccess::Denied)
            working = true;
        auto const reason = shared ? it->attention.value(tab.id) : tab.agentAttention;
        bool const userPaused = tab.agentPaused && !(tab.agentPausedForAttention && !reason.isEmpty());
        if (!reason.isEmpty() && !userPaused && (waiting < 0 || (workspace && tab.id == workspace->lastActiveTabId))) {
            waiting = tab.id;
            attention = reason;
        }
    }
    auto reason = sharingBlock(space, "read-only");
    if (reason.isEmpty() && count && !eligible)
        reason = tr("This website isn’t allowed.");
    return { { "target", target }, { "name", name }, { "site", site }, { "spaceId", space }, { "blocked", reason },
        { "fullControlBlocked", sharingBlock(space, "full-control") }, { "logins", cfg->spaceEffectiveLoginsMode(space) },
        { "eligible", eligible }, { "excluded", count - eligible }, { "shared", shared }, { "working", working },
        { "paused", shared && it->paused }, { "generation", shared ? it->generation : 0 },
        { "level", shared ? it->level : QString() }, { "agentCreated", m_researchOwners.contains(folder) },
        { "creator", m_researchOwners.value(folder).creator },
        { "waitingTabId", waiting }, { "attention", attention }, { "folderTint", tint },
        { "remainingMs", shared && it->deadline ? qMax<qint64>(0, it->deadline - bootTimeMs()) : -1 },
        { "isAutomationSpace", isAutomationWorkspace(space) },
        { "agentMode", !folder.isEmpty() ? QVariant(folderAgentModeInfo(folder))
              : (target.startsWith("tab:") ? QVariant(tabAgentModeInfo(target.section(':', 1).toInt())) : QVariant()) },
        { "comments", m_commentSummary ? QVariant(m_commentSummary(profileKeyForWorkspace(space), space, folder,
              folder.isEmpty() ? target.section(':', 1).toInt() : -1)) : QVariant() } };
}

QVariantList TabManager::automationShares(QString const& space) const
{
    QVariantList result;
    if (jarFor(m_currentWorkspaceId, false) == SessionJar::PrivateSandbox)
        return result;
    auto targets = m_grants.keys();
    targets.sort();
    for (auto const& target : targets) {
        if (m_grants.value(target).space != space)
            continue;
        auto const summary = automationSummary(target);
        if (summary.value("shared").toBool())
            result.append(summary);
    }
    return result;
}

QVariantMap TabManager::tabAutomationSummary(int id) const
{
    auto const* tab = tabById(id);
    if (!tab || !effectiveConfig() || !effectiveConfig()->automationEnabled() || jarForTab(*tab) == SessionJar::PrivateSandbox
        || (tab->isEssential && jarFor(m_currentWorkspaceId, false) == SessionJar::PrivateSandbox))
        return {};
    auto const access = effectiveTabAutomationPolicy(id, tab->researchJob);
    auto const target = automationTarget(*tab);
    auto const space = tab->workspaceId;
    auto const folder = tab->groupId;
    bool const shared = access == AutomationAccess::Read || access == AutomationAccess::Browse || access == AutomationAccess::Control;
    auto const grant = m_grants.constFind(target);
    bool const working = access != AutomationAccess::Denied && m_activity.contains(id);
    bool const admitted = grant != m_grants.cend() && grant->origins.contains(id);
    auto summary = automationSummary(target);
    bool const excluded = !folder.isEmpty() && summary.value("shared").toBool() && !admitted;
    summary.insert("excluded", excluded);
    summary.insert("shared", shared);
    summary.insert("working", working);
    summary.insert("folderCollapsed", target.startsWith("folder:") && isTabInCollapsedFolder(*tab));
    auto const attention = admitted ? grant->attention.value(id) : tab->agentAttention;
    bool const pausedForAttention = tab->agentPaused && tab->agentPausedForAttention && !attention.isEmpty();
    bool const userPaused = tab->agentPaused && !pausedForAttention;
    if (!shared) {
        summary.insert("level", QString());
        summary.insert("remainingMs", -1);
        summary.insert("generation", 0);
        summary.insert("paused", (admitted && summary.value("paused").toBool()) || userPaused);
    } else if (userPaused) {
        summary.insert("paused", true);
    }
    summary.insert("waitingTabId", attention.isEmpty() ? -1 : id);
    summary.insert("attention", attention);
    summary.insert("isAutomationSpace", isAutomationWorkspace(space));
    summary.insert("takenOver", tab->agentTakenOver);
    summary.insert("agentMode", tabAgentModeInfo(id));
    summary.insert("comments", m_commentSummary ? QVariant(m_commentSummary(profileKeyForWorkspace(space), space, folder, id)) : QVariant());
    return summary;
}

// Session backups contain placement only. A receipt is issued only at clean
// shutdown, after the final primary has reached disk. There is no valid
// affirmative file to rewrite while the browser is running.
void TabManager::finishAutomationSession()
{
    refreshAutomationShares();
    m_automationSessionFinished = true;
    auto const grants = m_grants;
    // Saved as the person's. A share that outlives Ravel leaves these out, and a
    // restart never gives an assistant back a page it opened.
    QSet<int> opened;
    for (auto const& tab : m_tabs) {
        if (tab.agentOpened)
            opened.insert(tab.id);
    }
    revokeAutomationShares();
    if (!saveSessionNow() || m_sessionWriteProtected || m_untouchedSession
        || (m_sessionPathOverride.isEmpty() && SessionStore::isSessionDisabledByEnvironment()))
        return;
    QJsonArray items;
    for (auto it = grants.cbegin(); it != grants.cend(); ++it) {
        if (it->deadline || !currentGrant(it.key(), *it) || (it->origins.isEmpty() && !it.key().startsWith("folder:")))
            continue;
        QJsonObject members;
        for (auto id = it->origins.cbegin(); id != it->origins.cend(); ++id) {
            auto const* tab = tabById(id.key());
            if (!tab || tab->agentTakenOver || opened.contains(id.key()))
                continue;
            members.insert(QString::number(id.key()), id.value());
        }
        if (members.isEmpty() && !it.key().startsWith("folder:"))
            continue;
        items.append(QJsonObject { { "target", it.key() }, { "space", it->space }, { "profile", it->profile },
            { "level", it->level }, { "paused", it->paused }, { "login", it->login }, { "trust", it->trust },
            { "domains", QJsonArray::fromStringList(it->domains) }, { "members", members } });
    }
    if (items.isEmpty())
        return;
    auto const primary = SessionStore::inspectJsonFile(sessionPath(), SessionStore::kSchemaVersion);
    if (primary.status != SessionStore::LoadStatus::Ok)
        return;
    auto const receipt = QJsonDocument(QJsonObject {
        { "nonce", QUuid::createUuid().toString(QUuid::Id128) },
        { "primary", QString::fromLatin1(LocalTrustStore::digest(primary.rawBytes)) }, { "items", items }
    }).toJson(QJsonDocument::Compact);
    auto const file = sessionPath() + ".shares";
    if (receipt.size() > SafeStateFile::smallLimit || !SafeStateFile::write(file, receipt, true)
        || !LocalTrustStore::approve("automation_shares", {}, file, LocalTrustStore::digest(receipt))) {
        SafeStateFile::remove(file);
        LocalTrustStore::approve("automation_shares", {}, file, LocalTrustStore::digest("consumed"));
    }
}

void TabManager::restoreAutomationShares(QByteArray const& bytes, QByteArray const& session)
{
    if (session.isEmpty())
        return;
    auto const root = QJsonDocument::fromJson(bytes).object();
    if (root.value("primary").toString() != QString::fromLatin1(LocalTrustStore::digest(session)))
        return;
    for (auto const& value : root.value("items").toArray()) {
        auto const item = value.toObject();
        auto const target = item.value("target").toString();
        AutomationGrant grant;
        grant.folderHandle = QUuid::createUuid().toString(QUuid::Id128);
        grant.space = item.value("space").toString();
        grant.profile = item.value("profile").toString();
        grant.level = shareLevel(item.value("level").toString());
        grant.paused = item.value("paused").toBool(true);
        grant.login = item.value("login").toString();
        grant.trust = item.value("trust").toString();
        grant.domains = item.value("domains").toVariant().toStringList();
        if (grant.level.isEmpty() || !currentGrant(target, grant))
            continue;
        auto const members = item.value("members").toObject();
        for (auto it = members.begin(); it != members.end(); ++it) {
            auto const* tab = tabById(it.key().toInt());
            if (!tab || !matchesAutomationTarget(*tab, target) || it.value().toString().isEmpty()
                || admittedOrigin(*tab, grant.space) != it.value().toString())
                break;
            grant.origins.insert(tab->id, it.value().toString());
            grant.stacks.insert(tab->id, tab->stackId);
            if (tab->isEssential && !tab->stackId.isEmpty()) {
                if (auto const* stack = stackById(tab->stackId))
                    grant.essentialMembers = stack->memberTabIds;
            }
        }
        if ((!members.isEmpty() || target.startsWith("folder:")) && members.size() == grant.origins.size()) {
            grant.generation = ++m_nextAuthorityGeneration;
            m_grants.insert(target, grant);
            invalidateAutomation(QSet<int>(grant.origins.keyBegin(), grant.origins.keyEnd()));
        }
    }
    if (!m_grants.isEmpty())
        publishSharingChange();
}

}
