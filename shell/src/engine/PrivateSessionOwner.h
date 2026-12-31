#pragma once

#include "config/RavelConfig.h"

#include <LibWebView/Application.h>

namespace Ravel {

// UI thread only. A private jar outlives its last tab (keeper, downloads,
// pending reads). Its owner may change only when Ladybird replaces the jar.
// Keep the returned reference through view construction.
class PrivateSessionOwner {
public:
    static void reserveForPerson(bool reserved) { s_reserved = reserved; }

    static RefPtr<WebView::BrowsingSession> claim(QString const& space)
    {
        bool const agent = RavelConfig::isAutomationSpaceKey(space);
        if (space.isEmpty() || (agent && s_reserved))
            return {};
        auto session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
        if (s_id == session->id() && s_agent != agent)
            return {};
        s_id = session->id();
        s_agent = agent;
        return session;
    }

private:
    static inline std::optional<u64> s_id;
    static inline bool s_agent { false };
    static inline bool s_reserved { false };
};

}
