#pragma once

#include "config/RavelConfig.h"

#include <QList>
#include <QString>

namespace WebView {
class Application;
struct ContentBlockingSnapshot;
}

namespace Ravel {

// Bridges Ravel's declarative [privacy] settings to upstream Ladybird's
// WebView::Settings and per-profile ContentBlocking/Lists directory without
// requiring QCoreApplication (used by both the GUI shell and HeadlessRunner).
class ContentBlockerBridge {
public:
    struct BlockedSummary {
        int distinctSiteCount { 0 };
        int pairCount { 0 };
        bool capped { false };
    };
    static constexpr int kUpstreamBlockedListCap = 100;

    static QString resolveBundledListsDir();

    static bool seedBundledListsFromDir(
        QString const& bundledDir,
        QString const& targetListsDir,
        bool updateListsDaily,
        bool* wroteAnyFileOut = nullptr);

    static bool seedBundledLists(
        QString const& targetListsDir,
        bool updateListsDaily,
        bool* wroteAnyFileOut = nullptr);

    static BlockedSummary summarizeBlockedHosts(QList<QString> const& hosts);
    static BlockedSummary summarizeBlockedSnapshot(WebView::ContentBlockingSnapshot const& snapshot);

    static void applyPolicy(
        WebView::Application& app,
        RavelConfig::PrivacySettings const& policy);
};

}
