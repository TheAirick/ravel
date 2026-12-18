#pragma once

#include "config/RavelConfig.h"

#include <QString>

namespace WebView {
class Application;
}

namespace Ravel {

// Bridges Ravel's declarative [privacy] settings to upstream Ladybird's
// WebView::Settings and per-profile ContentBlocking/Lists directory without
// requiring QCoreApplication (used by both the GUI shell and HeadlessRunner).
class ContentBlockerBridge {
public:
    static QString resolveBundledListsDir();

    static bool seedBundledLists(
        QString const& targetListsDir,
        bool updateListsDaily,
        bool* wroteAnyFileOut = nullptr);

    static void applyPolicy(
        WebView::Application& app,
        RavelConfig::PrivacySettings const& policy);
};

}
