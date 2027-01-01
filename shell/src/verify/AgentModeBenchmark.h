#pragma once

#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"
#include "verify/VerifyHelpers.h"

#include <iostream>

namespace Ravel {

// Test harness only. The local driver owns stdin and a loopback fixture.
// Keep all twelve real pages open at both measurement barriers.
inline bool benchmarkAgentPages(TabManager& tabs, int port)
{
    if (port < 1 || port > 65535 || qgetenv("QT_QPA_PLATFORM") != "offscreen"
        || qgetenv("DBUS_SESSION_BUS_ADDRESS") != "disabled:")
        return false;
    std::string command;
    QVector<int> ids;
    std::cout << "BENCH ready" << std::endl;
    for (int round = 0; round < 2; ++round) {
        if (!std::getline(std::cin, command))
            return false;
        for (int i = 0; i < 12; ++i) {
            auto const url = QString("http://127.0.0.1:%1/%2?round=%3").arg(port).arg(i).arg(round);
            if (!round) {
                int const id = tabs.createAgentTab(tabs.activeWorkspaceId(), url);
                ids.append(id);
                tabs.setTabAgentLive(id, true);
            } else {
                auto* view = tabs.webViewForTab(ids.at(i));
                if (!view)
                    return false;
                view->loadUrl(url);
            }
            if (!verifyWaitUntil([&] {
                    auto* v = tabs.webViewForTab(ids.at(i));
                    return v && v->hasLivePageView() && !v->isLoading() && v->committedUrl() == url;
                }, 8000, 5, 10)) {
                std::cerr << "Benchmark load failed on page " << i << std::endl;
                return false;
            }
            auto extracted = std::make_shared<QString>();
            tabs.webViewForTab(ids.at(i))->extractReadabilityPayload([extracted](QVariantMap const& value) {
                *extracted = value.value("page_markdown").toString();
            }, -1, -1, 2000);
            if (!verifyWaitUntil([&] { return !extracted->isEmpty(); }, 3000, 5, 10)
                || !extracted->contains(QString("# Route %1").arg(i)) || !extracted->contains("Departure 09:24")
                || !extracted->contains("[Lake](") || !extracted->contains("[Mountain](")) {
                std::cerr << "Benchmark extraction failed on page " << i << std::endl;
                return false;
            }
        }
        std::cout << "BENCH done " << round << std::endl;
    }
    std::getline(std::cin, command);
    for (auto id : ids)
        tabs.closeTab(id);
    return true;
}

}
