#pragma once

#include <AK/RefPtr.h>
#include <AK/Types.h>
#include <LibWebView/Forward.h>

#include <QMetaObject>
#include <QObject>
#include <QPointer>

namespace Ravel {

class RavelConfig;
class TabManager;

// RAV-54 Step A: keeps Sandboxed logins alive when every Sandboxed tab is unloaded.
//
// All Sandboxed Spaces share one private WebView::BrowsingSession (cookies, storage, HSTS).
// Upstream LibWebView owns it only through the views and helpers that use it and keeps a weak
// pointer itself, so once the last one goes the session and its cookies can be destroyed and the
// next `read --auth` in a Sandboxed Space is signed out. This keeper holds a strong reference,
// taken through the public `WebView::Application::session_for_new_view(IsPrivate::Yes)`, while:
//
//   - a Sandboxed Space exists and automation is on (an assistant can read with it), or
//   - a tab in a Sandboxed Space exists (loaded or unloaded; it can come back and expect its login).
//
// It lets go otherwise, which keeps the "a Sandboxed jar lives until its tabs are gone or Ravel
// quits" promise. Holding it costs the in-memory jars only; it starts no process.
// Only public LibWebView API is used; nothing in LibWeb or LibJS changes.
class PrivateSessionKeeper final : public QObject {
    Q_OBJECT

public:
    struct Inputs {
        bool anySandboxedSpace { false };
        bool automationEnabled { false };
        bool anySandboxedTab { false };
    };

    // The whole policy, kept pure so it is easy to read and test.
    static bool shouldHold(Inputs const& inputs)
    {
        return inputs.anySandboxedSpace && (inputs.automationEnabled || inputs.anySandboxedTab);
    }

    explicit PrivateSessionKeeper(QObject* parent = nullptr);
    ~PrivateSessionKeeper() override;

    void setConfig(RavelConfig* config);
    void setTabManager(TabManager* tabManager);

    // Re-evaluate now (otherwise changes are coalesced to the next event-loop turn).
    void refresh();
    // Drop the held session for good (app shutdown). Later refreshes do nothing.
    void shutdown();

    Inputs currentInputs() const;
    bool isHolding() const { return !m_session.is_null(); }
    u64 heldSessionId() const;
    // Diagnostics for the self-test: how many references the held session has, ours included.
    unsigned heldSessionRefCount() const;
    // Whether upstream currently has a private session at all (public API probe; creates nothing).
    static bool privateSessionExists();
    // True when the held session is the one new Sandboxed views and reads get.
    bool holdsCurrentPrivateSession() const;

private:
    void scheduleRefresh();
    void onPrivateSessionReset();

    QPointer<RavelConfig> m_config;
    QPointer<TabManager> m_tabManager;
    QMetaObject::Connection m_configConn;
    QList<QMetaObject::Connection> m_tabManagerConns;
    RefPtr<WebView::BrowsingSession> m_session;
    bool m_refreshQueued { false };
    bool m_shutdown { false };
};

}
