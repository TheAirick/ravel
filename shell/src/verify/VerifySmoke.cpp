#include "verify/VerifyGates.h"

#include "engine/RavelWebViewItem.h"
#include "verify/VerifyContext.h"

#include <QApplication>
#include <QCoreApplication>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QTimer>

#include <iostream>

namespace Ravel {

bool runVerifySmoke(VerifyContext& ctx)
{
    auto& app = *ctx.app;
    auto& engine = *ctx.engine;
    auto& qmlWarnings = *ctx.qmlWarnings;

    if (auto* webView = locateActiveWebView(engine.rootObjects().first())) {
        webView->setOverlayCovered(true);
        webView->setOverlayCovered(false);
    }
    if (!qmlWarnings.isEmpty()) {
        std::cerr << "ravel-shell: smoke test failed with "
                  << qmlWarnings.size() << " QML warning(s)\n";
        return false;
    }
    QTimer::singleShot(0, &app, &QCoreApplication::quit);
    return true;
}

} // namespace Ravel
