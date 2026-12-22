#include "engine/RavelWebViewItem.h"
#include "lifecycle/DiscardBlockers.h"
#include "model/TabManager.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"

#include <QApplication>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickWindow>
#include <QString>
#include <QThread>
#include <QTimer>

#include <iostream>
#include <memory>

namespace Ravel {

// RAV-59 (`--verify-screen-share`): a page never gets the screen without the person choosing it.
// Ladybird asks through the desktop's own "share your screen" dialog (the ScreenCast portal). main()
// points this gate at a D-Bus address that doesn't exist, so nothing can ask, no dialog can appear
// on a real desktop, and every request must be refused. RAVEL_TEST_SCREEN_SHARE_BUS=1 keeps the
// caller's bus instead, for a run on a private bus with a stand-in portal that answers "cancelled".
bool runVerifyScreenShare(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto& server = *ctx.verifyPeekHttpServer;
        auto* window = qobject_cast<QQuickWindow*>(ctx.engine->rootObjects().first());
        auto* tabs = window ? window->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;

        int failures = 0;
        auto step = [&](char const* name, bool ok, QString const& detail) {
            std::cout << "ravel-shell: verify-screen-share [" << name << "] " << (ok ? "PASS" : "FAIL")
                      << (detail.isEmpty() ? "" : " (" + detail.toStdString() + ")") << '\n'
                      << std::flush;
            if (!ok)
                ++failures;
        };
        auto pumpUntil = [](auto&& pred, int timeoutMs) {
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < timeoutMs) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                if (pred())
                    return true;
                QThread::msleep(5);
            }
            return static_cast<bool>(pred());
        };
        if (!tabs || !server.start()) {
            std::cerr << "ravel-shell: verify-screen-share FAILED: no tab manager or local HTTP server\n";
            QCoreApplication::exit(1);
            return;
        }

        QString const url = QStringLiteral("http://127.0.0.1:%1/screen-share").arg(server.port());
        int const tab = tabs->createTab(url, /*activate=*/true, -1, /*skipStartPage=*/true);
        auto evalJs = [&](QString const& script) {
            auto done = std::make_shared<bool>(false);
            auto out = std::make_shared<QString>();
            if (auto* view = tabs->webViewForTab(tab)) {
                view->evaluateJavaScript(script, [done, out](QString const& result) {
                    *out = result;
                    *done = true;
                });
                pumpUntil([&]() { return *done; }, 1500);
            }
            return *out;
        };
        auto result = [&](char const* which) { return evalJs(QStringLiteral("String(window.%1 || 'none')").arg(QLatin1String(which))); };
        auto isSharing = [&]() {
            auto* view = tabs->webViewForTab(tab);
            return !view || (view->discardBlockers(DiscardReason::Inactivity) & DiscardBlocker::SharingDisplay) != 0;
        };

        // 1. The page asks as it loads, without a click: refused before anything could ask.
        bool const loaded = pumpUntil([&]() {
            auto* view = tabs->webViewForTab(tab);
            return view && !view->isLoading() && result("onLoad") != QStringLiteral("none") && result("onLoad") != QStringLiteral("pending");
        }, 20000);
        QString const onLoad = result("onLoad");
        step("1.no-click-is-refused", loaded && onLoad == QStringLiteral("InvalidStateError"), onLoad);

        // 2. A real click lets the page ask, and with no desktop dialog to ask through it is refused.
        auto click = [&]() {
            auto* view = tabs->webViewForTab(tab);
            if (!view)
                return false;
            QPointF const centre = view->mapToScene(QPointF(view->width() * 0.5, view->height() * 0.5));
            QPointF const global = window->mapToGlobal(centre);
            QMouseEvent press(QEvent::MouseButtonPress, centre, centre, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, centre, centre, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(window, &press);
            QCoreApplication::sendEvent(window, &release);
            return true;
        };
        window->requestActivate();
        pumpUntil([]() { return false; }, 300);
        for (int i = 1; i <= 2; ++i) {
            bool const clicked = click();
            bool const answered = pumpUntil([&]() { return result("answers") == QString::number(i); }, 15000);
            QString const onClick = result("onClick");
            step(i == 1 ? "2.click-is-refused-when-nobody-can-be-asked" : "3.asking-again-is-refused-too",
                clicked && answered && onClick == QStringLiteral("NotAllowedError"),
                QStringLiteral("%1, clicks=%2 answers=%3").arg(onClick, result("clicks"), result("answers")));
        }

        // 3. Nothing was ever handed out.
        pumpUntil([]() { return false; }, 300);
        QString const granted = result("granted");
        step("4.no-screen-was-shared", granted == QStringLiteral("none") && !isSharing(),
            QStringLiteral("granted=%1 tab sharing=%2").arg(granted).arg(isSharing()));
        step("5.qml-warnings", qmlWarnings.isEmpty(), qmlWarnings.isEmpty() ? QString() : qmlWarnings.first().toString());

        server.stop();
        if (failures == 0)
            std::cout << "ravel-shell: verify-screen-share OK (a page can't get the screen unless the person is asked)\n";
        else
            std::cerr << "ravel-shell: verify-screen-share FAILED (" << failures << " check(s) failed)\n";
        std::cout << std::flush;
        QCoreApplication::exit(failures == 0 ? 0 : 1);
    });
    return true;
}

}
