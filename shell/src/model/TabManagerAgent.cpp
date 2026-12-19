#include "model/TabManager.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"

#include <QDateTime>
#include <QSet>

namespace Ravel {

int TabManager::createAgentTab(QString const& workspaceId, QString const& url)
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
    // RAV-42 §1.2: Agent-opened tabs start muted so background tasks never produce surprise audio.
    opts.isMuted = true;
    opts.workspaceId = targetWorkspaceId;
    int const tabId = createTabInternal(opts);
    return tabId;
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
    bool const prevPaused = m_tabs[row].agentPaused;
    if (prevActive == active && (active || !prevPaused))
        return;
    m_tabs[row].agentActive = active;
    if (active && effectiveConfig() && effectiveConfig()->automationEnabled()
        && m_tabs[row].readerState != QStringLiteral("off")) {
        exitReaderMode(tabId, QStringLiteral("agent"));
    }
    QList<int> changedRoles { AgentActiveRole };
    if (!active && m_tabs[row].agentPaused) {
        m_tabs[row].agentPaused = false;
        changedRoles.append(AgentPausedRole);
    }
    emitRowDataChanged(row, changedRoles);
    if (prevActive != active)
        emit tabAgentActiveChanged(tabId, active);
    if (prevPaused && !m_tabs[row].agentPaused)
        emit tabAgentPausedChanged(tabId, false);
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
    bool const wasSandboxed = isTabSandboxedSession(m_tabs[row]);
    m_tabs[row].agentOpened = opened;
    bool const nowSandboxed = isTabSandboxedSession(m_tabs[row]);
    QList<int> roles { AgentOpenedRole };
    if (wasSandboxed != nowSandboxed) {
        if (m_tabs[row].webView && m_tabs[row].webView->privateSession() != nowSandboxed)
            m_tabs[row].webView->setPrivateSession(nowSandboxed);
        roles.append(WorkspaceSandboxedRole);
    }
    emitRowDataChanged(row, roles);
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
}

void TabManager::pauseAgentOnTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].agentPaused)
        return;
    m_tabs[row].agentPaused = true;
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
    bool const wasActive = m_tabs[row].agentActive;
    bool const wasPaused = m_tabs[row].agentPaused;
    bool const wasOpened = m_tabs[row].agentOpened;
    bool const wasLive = m_tabs[row].agentLive;
    bool const wasSandboxed = isTabSandboxedSession(m_tabs[row]);
    m_tabs[row].agentActive = false;
    m_tabs[row].agentPaused = false;
    m_tabs[row].agentTakenOver = true;
    m_tabs[row].agentOpened = false;
    m_tabs[row].agentLive = false;
    m_tabs[row].agentBusy = false;
    bool const nowSandboxed = isTabSandboxedSession(m_tabs[row]);
    QList<int> changedRoles;
    if (wasActive)
        changedRoles.append(AgentActiveRole);
    if (wasPaused)
        changedRoles.append(AgentPausedRole);
    if (wasOpened)
        changedRoles.append(AgentOpenedRole);
    if (wasLive)
        changedRoles.append(AgentLiveRole);
    if (wasSandboxed != nowSandboxed) {
        if (m_tabs[row].webView && m_tabs[row].webView->privateSession() != nowSandboxed)
            m_tabs[row].webView->setPrivateSession(nowSandboxed);
        changedRoles.append(WorkspaceSandboxedRole);
    }
    if (!changedRoles.isEmpty())
        emitRowDataChanged(row, changedRoles);
    if (wasOpened)
        setTabMuted(tabId, false);
    if (wasActive)
        emit tabAgentActiveChanged(tabId, false);
    if (wasPaused)
        emit tabAgentPausedChanged(tabId, false);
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
        if (!wasActive && !wasPaused && !m_tabs[i].agentTakenOver && !wasOpened && !wasLive && !wasBusy)
            continue;
        int const tid = m_tabs[i].id;
        bool const wasSandboxed = isTabSandboxedSession(m_tabs[i]);
        m_tabs[i].agentActive = false;
        m_tabs[i].agentPaused = false;
        m_tabs[i].agentTakenOver = false;
        m_tabs[i].agentOpened = false;
        m_tabs[i].agentLive = false;
        m_tabs[i].agentBusy = false;
        bool const nowSandboxed = isTabSandboxedSession(m_tabs[i]);
        QList<int> roles;
        if (wasActive)
            roles.append(AgentActiveRole);
        if (wasPaused)
            roles.append(AgentPausedRole);
        if (wasOpened) {
            roles.append(AgentOpenedRole);
            if (m_tabs[i].isMuted) {
                m_tabs[i].isMuted = false;
                if (m_tabs[i].webView)
                    m_tabs[i].webView->setMuted(false);
                roles.append(IsMutedRole);
            }
        }
        if (wasLive)
            roles.append(AgentLiveRole);
        if (wasSandboxed != nowSandboxed) {
            if (m_tabs[i].webView && m_tabs[i].webView->privateSession() != nowSandboxed)
                m_tabs[i].webView->setPrivateSession(nowSandboxed);
            roles.append(WorkspaceSandboxedRole);
        }
        if (!roles.isEmpty())
            emitRowDataChanged(i, roles);
        if (wasActive)
            emit tabAgentActiveChanged(tid, false);
        if (wasPaused)
            emit tabAgentPausedChanged(tid, false);
        anyChanged = true;
    }
    if (!m_spaceAttention.isEmpty()) {
        QStringList const attentionSpaces = m_spaceAttention.keys();
        m_spaceAttention.clear();
        for (QString const& wsId : attentionSpaces)
            emit spaceAttentionChanged(wsId);
        anyChanged = true;
    }
    if (anyChanged) {
        emit activeTabStateChanged();
        emit structureChanged();
    }
}


} // namespace Ravel
