#include "engine/PrivateSessionKeeper.h"

#include "config/RavelConfig.h"
#include "model/TabManager.h"

#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>

#include <QAbstractItemModel>
#include <QTimer>

namespace Ravel {

PrivateSessionKeeper::PrivateSessionKeeper(QObject* parent)
    : QObject(parent)
{
}

PrivateSessionKeeper::~PrivateSessionKeeper()
{
    shutdown();
}

void PrivateSessionKeeper::setConfig(RavelConfig* config)
{
    if (m_configConn)
        QObject::disconnect(m_configConn);
    m_configConn = {};
    m_config = config;
    if (config)
        m_configConn = connect(config, &RavelConfig::configChanged, this, &PrivateSessionKeeper::scheduleRefresh);
    scheduleRefresh();
}

void PrivateSessionKeeper::setTabManager(TabManager* tabManager)
{
    for (auto const& conn : m_tabManagerConns)
        QObject::disconnect(conn);
    m_tabManagerConns.clear();
    m_tabManager = tabManager;
    if (tabManager) {
        // Spaces added, removed or renamed (TabManager re-emits this after every config change too).
        m_tabManagerConns << connect(tabManager, &TabManager::workspacesChanged, this, &PrivateSessionKeeper::scheduleRefresh);
        // Tabs opened, closed, restored or moved to another Space.
        m_tabManagerConns << connect(tabManager, &QAbstractItemModel::rowsInserted, this, &PrivateSessionKeeper::scheduleRefresh);
        m_tabManagerConns << connect(tabManager, &QAbstractItemModel::rowsRemoved, this, &PrivateSessionKeeper::scheduleRefresh);
        m_tabManagerConns << connect(tabManager, &QAbstractItemModel::modelReset, this, &PrivateSessionKeeper::scheduleRefresh);
        m_tabManagerConns << connect(tabManager, &TabManager::tabsMovedToWorkspace, this, &PrivateSessionKeeper::scheduleRefresh);
        // "Clear Sandbox" replaced the private session: let go of the wiped one before views are recreated.
        m_tabManagerConns << connect(tabManager, &TabManager::privateSessionReset, this, &PrivateSessionKeeper::onPrivateSessionReset);
    }
    scheduleRefresh();
}

PrivateSessionKeeper::Inputs PrivateSessionKeeper::currentInputs() const
{
    Inputs inputs;
    inputs.automationEnabled = m_config && m_config->automationEnabled();
    auto* tabs = m_tabManager.data();
    if (!tabs)
        return inputs;

    // Same rule as the Space list: the Automation Space counts only while it is shown.
    inputs.anySandboxedSpace = tabs->hasAnySandboxedSpace();
    if (!inputs.anySandboxedSpace || inputs.automationEnabled)
        return inputs; // The answer no longer depends on tabs.

    bool const automationSpaceShown = tabs->isAutomationSpaceEffectivelyEnabled();
    int const rows = tabs->rowCount();
    for (int row = 0; row < rows; ++row) {
        QModelIndex const index = tabs->index(row, 0);
        if (tabs->data(index, TabManager::IsEssentialRole).toBool())
            continue; // Essentials belong to no Space and always use the shared jar.
        QString const workspaceId = tabs->data(index, TabManager::WorkspaceIdRole).toString();
        if (!automationSpaceShown && tabs->isAutomationWorkspace(workspaceId))
            continue;
        if (tabs->isWorkspaceSandboxed(workspaceId)) {
            inputs.anySandboxedTab = true;
            break;
        }
    }
    return inputs;
}

void PrivateSessionKeeper::scheduleRefresh()
{
    if (m_refreshQueued || m_shutdown)
        return;
    m_refreshQueued = true;
    QTimer::singleShot(0, this, [this]() {
        if (m_refreshQueued)
            refresh();
    });
}

void PrivateSessionKeeper::refresh()
{
    m_refreshQueued = false;
    if (m_shutdown || !WebView::Application::is_initialized()) {
        m_session = nullptr;
        return;
    }

    if (!shouldHold(currentInputs())) {
        // Upstream destroys the session once nothing else uses it.
        m_session = nullptr;
        return;
    }

    // Returns the current private session, or starts one if there is none (no process is launched).
    // If a reset replaced the one we held, this moves us to the new one.
    auto current = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
    if (current.ptr() != m_session.ptr())
        m_session = current;
}

void PrivateSessionKeeper::onPrivateSessionReset()
{
    // The old jar was just cleared on purpose; never keep it alive. Pick up a fresh one right away
    // (when still wanted) so views recreated next share it.
    m_session = nullptr;
    refresh();
}

void PrivateSessionKeeper::shutdown()
{
    m_shutdown = true;
    m_refreshQueued = false;
    m_session = nullptr;
}

u64 PrivateSessionKeeper::heldSessionId() const
{
    return m_session ? m_session->id() : 0;
}

unsigned PrivateSessionKeeper::heldSessionRefCount() const
{
    return m_session ? static_cast<unsigned>(m_session->ref_count()) : 0;
}

bool PrivateSessionKeeper::privateSessionExists()
{
    if (!WebView::Application::is_initialized())
        return false;
    // The default session is never private, so this is true exactly when upstream has a current
    // private session.
    return WebView::Application::the().another_private_session_is_current(WebView::Application::default_session());
}

bool PrivateSessionKeeper::holdsCurrentPrivateSession() const
{
    return m_session && privateSessionExists()
        && !WebView::Application::the().another_private_session_is_current(*m_session);
}

}
