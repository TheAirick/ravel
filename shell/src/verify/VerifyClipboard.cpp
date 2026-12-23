#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"

#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QGuiApplication>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QList>
#include <QMetaObject>
#include <QMimeData>
#include <QMouseEvent>
#include <QPointF>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRgb>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVariant>
#include <QVariantMap>

#include <algorithm>
#include <iostream>

namespace Ravel {

// End-to-end RAV-35 / RAV-39 offscreen clipboard verification (`--verify-clipboard`):
// Proves real round-trip copy & paste across Ladybird tabs (Gmail -> Netflix OTP input & onpaste),
// external-to-web paste (Ctrl+V & context menu), Ctrl+X cut, Ctrl+Shift+V plain-text paste,
// and editable web context menu actions.
bool runVerifyClipboard(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& verifyPeekHttpServer = *ctx.verifyPeekHttpServer;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto* rootWindow = engine.rootObjects().first();
                int clipFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-clipboard [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                              << std::flush;
                    if (!ok)
                        ++clipFailures;
                };
                auto waitUntil = [&](auto&& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        if (pred())
                            return true;
                        QThread::msleep(10);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    return pred();
                };
                auto evalJs = [&](Ravel::RavelWebViewItem* view, QString const& js) -> QString {
                    if (!view)
                        return {};
                    bool done = false;
                    QString out;
                    view->evaluateJavaScript(js, [&](QString const& res) {
                        out = res;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, 4000);
                    return out;
                };
                auto sendShortcut = [&](Ravel::RavelWebViewItem* view, Qt::Key key, Qt::KeyboardModifiers mods, QString const& ctrlText) {
                    if (!view)
                        return;
                    view->forceActiveFocus();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    QKeyEvent press(QEvent::KeyPress, key, mods, ctrlText);
                    QKeyEvent release(QEvent::KeyRelease, key, mods, ctrlText);
                    QCoreApplication::sendEvent(view, &press);
                    QCoreApplication::sendEvent(view, &release);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                };

                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* webCanvas = rootWindow->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                auto* clipboard = QGuiApplication::clipboard();
                if (!tabMgr || !webCanvas || !clipboard || !verifyConfigSandboxDir) {
                    std::cerr << "ravel-shell: verify-clipboard FAILED: missing shell components or clipboard\n";
                    QCoreApplication::exit(1);
                    return;
                }

                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-clipboard FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const gmailUrl = baseUrl + QStringLiteral("/clipboard-gmail");
                QString const netflixUrl = baseUrl + QStringLiteral("/clipboard-netflix");

                // Step 1: Tab 1 Gmail-like verification code -> select & Ctrl+C (with Linux Qt "\x03" control char)
                clipboard->setText(QStringLiteral("STALE-CLIPBOARD"), QClipboard::Clipboard);
                int const gmailTabId = tabMgr->createTab(gmailUrl, true);
                Ravel::RavelWebViewItem* gmailView = nullptr;
                bool const gmailReady = waitUntil([&]() {
                    gmailView = tabMgr->activeWebView();
                    return gmailView != nullptr && gmailView->hasLivePageView()
                        && gmailView->committedUrl() == gmailUrl && !gmailView->isLoading()
                        && gmailView->title() == QStringLiteral("Gmail Verification Code");
                }, 12000);

                bool step1Ok = false;
                QString step1Detail;
                if (gmailReady && gmailView) {
                    evalJs(gmailView, QStringLiteral(
                        "(function(){ var el = document.getElementById('code-input'); el.focus(); el.select(); return el.value; })()"));
                    sendShortcut(gmailView, Qt::Key_C, Qt::ControlModifier, QStringLiteral("\x03"));
                    bool const copied = waitUntil([&]() {
                        return clipboard->text(QClipboard::Clipboard) == QStringLiteral("482913");
                    }, 4000);
                    step1Ok = copied;
                    step1Detail = QStringLiteral("clipboard='%1'").arg(clipboard->text(QClipboard::Clipboard));
                } else {
                    step1Detail = QStringLiteral("gmail tab failed to load");
                }
                reportStep(QStringLiteral("1.gmail-ctrl-c"), step1Ok, step1Detail);

                // Step 2: Tab 2 Netflix-like OTP input + multi-box onpaste listener -> Ctrl+V (with Linux Qt "\x16")
                int const netflixTabId = tabMgr->createTab(netflixUrl, true);
                Ravel::RavelWebViewItem* netflixView = nullptr;
                bool const netflixReady = waitUntil([&]() {
                    netflixView = tabMgr->activeWebView();
                    return netflixView != nullptr && netflixView->hasLivePageView()
                        && netflixView->committedUrl() == netflixUrl && !netflixView->isLoading()
                        && netflixView->title() == QStringLiteral("Netflix Sign-In Code");
                }, 12000);

                bool step2Ok = false;
                QString step2Detail;
                if (step1Ok && netflixReady && netflixView) {
                    evalJs(netflixView, QStringLiteral(
                        "(function(){ var el = document.getElementById('otp'); el.value = ''; el.focus(); return 'ok'; })()"));
                    sendShortcut(netflixView, Qt::Key_V, Qt::ControlModifier, QStringLiteral("\x16"));
                    QString otpVal;
                    bool const inputPasted = waitUntil([&]() {
                        otpVal = evalJs(netflixView, QStringLiteral("document.getElementById('otp').value"));
                        return otpVal == QStringLiteral("482913");
                    }, 4000);

                    // Wait a short beat to prove zero double-paste!
                    QThread::msleep(120);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    otpVal = evalJs(netflixView, QStringLiteral("document.getElementById('otp').value"));

                    // Also test JS onpaste listener (Netflix multi-box OTP pattern)
                    evalJs(netflixView, QStringLiteral(
                        "(function(){ var el = document.getElementById('otp-box'); el.value = ''; el.focus(); return 'ok'; })()"));
                    sendShortcut(netflixView, Qt::Key_V, Qt::ControlModifier, QStringLiteral("\x16"));
                    QString pasteSummary;
                    bool const onPasteFired = waitUntil([&]() {
                        pasteSummary = evalJs(netflixView, QStringLiteral("window.__pasteEvents + ':' + window.__pastedText"));
                        return pasteSummary == QStringLiteral("1:482913");
                    }, 4000);
                    QThread::msleep(120);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    pasteSummary = evalJs(netflixView, QStringLiteral("window.__pasteEvents + ':' + window.__pastedText"));

                    step2Ok = inputPasted && otpVal == QStringLiteral("482913")
                        && onPasteFired && pasteSummary == QStringLiteral("1:482913");
                    step2Detail = QStringLiteral("otp='%1' onpaste='%2'").arg(otpVal, pasteSummary);
                } else {
                    step2Detail = QStringLiteral("netflix tab failed to load or step1 failed");
                }
                reportStep(QStringLiteral("2.netflix-ctrl-v-input-and-onpaste"), step2Ok, step2Detail);

                // Step 3: External-to-web paste (direct QGuiApplication::clipboard()->setText -> Ctrl+V & context Paste)
                bool step3Ok = false;
                QString step3Detail;
                if (netflixReady && netflixView) {
                    clipboard->setText(QStringLiteral("991122"), QClipboard::Clipboard);
                    evalJs(netflixView, QStringLiteral(
                        "(function(){ var el = document.getElementById('otp'); el.value = ''; el.focus(); return 'ok'; })()"));
                    sendShortcut(netflixView, Qt::Key_V, Qt::ControlModifier, QStringLiteral("\x16"));
                    QString extCtrlV;
                    bool const extCtrlVOk = waitUntil([&]() {
                        extCtrlV = evalJs(netflixView, QStringLiteral("document.getElementById('otp').value"));
                        return extCtrlV == QStringLiteral("991122");
                    }, 4000);

                    clipboard->setText(QStringLiteral("774455"), QClipboard::Clipboard);
                    evalJs(netflixView, QStringLiteral(
                        "(function(){ var el = document.getElementById('otp'); el.value = ''; el.focus(); return 'ok'; })()"));
                    netflixView->pasteFromClipboard(false);
                    QString ctxPasteVal;
                    bool const ctxPasteOk = waitUntil([&]() {
                        ctxPasteVal = evalJs(netflixView, QStringLiteral("document.getElementById('otp').value"));
                        return ctxPasteVal == QStringLiteral("774455");
                    }, 4000);

                    step3Ok = extCtrlVOk && ctxPasteOk;
                    step3Detail = QStringLiteral("ctrlV='%1' ctxPaste='%2'").arg(extCtrlV, ctxPasteVal);
                } else {
                    step3Detail = QStringLiteral("netflix tab unavailable");
                }
                reportStep(QStringLiteral("3.external-to-web-paste"), step3Ok, step3Detail);

                // Step 4: Ctrl+A + Ctrl+X cut removes text & writes clipboard; Ctrl+Shift+V pastes plain text only
                bool step4Ok = false;
                QString step4Detail;
                if (netflixReady && netflixView) {
                    evalJs(netflixView, QStringLiteral(
                        "(function(){ var el = document.getElementById('cut-input'); el.focus(); return el.value; })()"));
                    sendShortcut(netflixView, Qt::Key_A, Qt::ControlModifier, QStringLiteral("\x01"));
                    sendShortcut(netflixView, Qt::Key_X, Qt::ControlModifier, QStringLiteral("\x18"));
                    QString cutRemaining;
                    bool const cutOk = waitUntil([&]() {
                        cutRemaining = evalJs(netflixView, QStringLiteral("document.getElementById('cut-input').value"));
                        return cutRemaining.isEmpty() && clipboard->text(QClipboard::Clipboard) == QStringLiteral("HELLO-WORLD");
                    }, 4000);
                    QString const cutClipText = clipboard->text(QClipboard::Clipboard);

                    // Put BOTH rich HTML and plain text on the system clipboard, then paste with Ctrl+Shift+V
                    auto* richMime = new QMimeData();
                    richMime->setHtml(QStringLiteral("<b>RICH-BOLD-77</b>"));
                    richMime->setText(QStringLiteral("PLAIN-TEXT-77"));
                    clipboard->setMimeData(richMime, QClipboard::Clipboard);

                    evalJs(netflixView, QStringLiteral(
                        "(function(){ var el = document.getElementById('rich-editor'); el.innerHTML = ''; el.focus(); return 'ok'; })()"));
                    sendShortcut(netflixView, Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier, QStringLiteral("\x16"));
                    QString richResult;
                    bool const plainOk = waitUntil([&]() {
                        richResult = evalJs(netflixView, QStringLiteral(
                            "(function(){ var el = document.getElementById('rich-editor'); "
                            "return (el.textContent || '') + '|bold=' + (el.querySelector('b') ? '1' : '0'); })()"));
                        return richResult == QStringLiteral("PLAIN-TEXT-77|bold=0");
                    }, 4000);

                    step4Ok = cutOk && plainOk;
                    step4Detail = QStringLiteral("cutRemaining='%1' cutClip='%2' plain='%3'")
                        .arg(cutRemaining, cutClipText, richResult);
                } else {
                    step4Detail = QStringLiteral("netflix tab unavailable");
                }
                reportStep(QStringLiteral("4.ctrl-x-cut-and-ctrl-shift-v-plain"), step4Ok, step4Detail);

                // Step 5: Editable context menu exposes Cut / Copy / Paste / Paste as Plain Text / Select All
                bool step5Ok = false;
                QString step5Detail;
                {
                    QVariantMap fakeCtx;
                    fakeCtx.insert(QStringLiteral("pageUrl"), netflixUrl);
                    fakeCtx.insert(QStringLiteral("isEditable"), true);
                    fakeCtx.insert(QStringLiteral("hasSelection"), true);
                    fakeCtx.insert(QStringLiteral("selectedText"), QStringLiteral("482913"));
                    QVariant itemsVar;
                    QMetaObject::invokeMethod(
                        webCanvas,
                        "buildWebContextMenuItems",
                        Q_RETURN_ARG(QVariant, itemsVar),
                        Q_ARG(QVariant, fakeCtx));
                    QStringList ids;
                    for (QVariant const& v : itemsVar.toList()) {
                        QString const id = v.toMap().value(QStringLiteral("id")).toString();
                        if (!id.isEmpty())
                            ids.append(id);
                    }
                    step5Ok = ids.contains(QStringLiteral("web:cut-selection"))
                        && ids.contains(QStringLiteral("web:copy-selection"))
                        && ids.contains(QStringLiteral("web:paste"))
                        && ids.contains(QStringLiteral("web:paste-plain-text"))
                        && ids.contains(QStringLiteral("web:select-all"));
                    step5Detail = QStringLiteral("ids=[%1]").arg(ids.join(QStringLiteral(",")));
                }
                reportStep(QStringLiteral("5.editable-context-menu"), step5Ok, step5Detail);

                // Step 6: Mouse-drag & double-click text selection with visible dark/light highlight + Ctrl+C (RAV-39)
                bool step6Ok = false;
                QString step6Detail;
                {
                    QString const selUrl = baseUrl + QStringLiteral("/selection-test");
                    tabMgr->createTab(selUrl, true);
                    Ravel::RavelWebViewItem* selView = nullptr;
                    bool const selReady = waitUntil([&]() {
                        selView = tabMgr->activeWebView();
                        return selView != nullptr && selView->hasLivePageView()
                            && selView->committedUrl() == selUrl && !selView->isLoading()
                            && selView->title() == QStringLiteral("Selection Probe")
                            && selView->hasFrame();
                    }, 12000);
                    auto* qWin = qobject_cast<QQuickWindow*>(rootWindow);
                    struct SelectionCaseResult {
                        QString label;
                        bool ok { false };
                        QString sel;
                        QString clip;
                        int diffPx { 0 };
                        int maxDiff { 0 };
                    };
                    auto runSelectionCase = [&](QString const& label, QString const& rectJs, QString const& expectedSubstr, bool dblClick) -> SelectionCaseResult {
                        SelectionCaseResult out;
                        out.label = label;
                        if (!selReady || !selView || !qWin)
                            return out;
                        evalJs(selView, QStringLiteral("(function(){ window.getSelection().removeAllRanges(); return 'ok'; })()"));
                        waitUntil([&]() { return false; }, 120);
                        QString const rectJson = evalJs(selView, rectJs);
                        QJsonObject const r = QJsonDocument::fromJson(rectJson.toUtf8()).object();
                        double const rx = r.value(QStringLiteral("x")).toDouble();
                        double const ry = r.value(QStringLiteral("y")).toDouble();
                        double const rw = r.value(QStringLiteral("w")).toDouble();
                        double const rh = r.value(QStringLiteral("h")).toDouble();
                        if (rw <= 10.0 || rh <= 5.0)
                            return out;

                        QImage const beforeImg = selView->captureDisplayedFrameImage();
                        double const dpr = qWin->effectiveDevicePixelRatio();
                        QPointF const localStart(rx + 8.0, ry + rh * 0.5);
                        QPointF const localEnd(rx + std::min(rw - 8.0, 220.0), ry + rh * 0.5);
                        QPointF const sceneStart = selView->mapToScene(localStart);
                        QPointF const sceneEnd = selView->mapToScene(localEnd);
                        QPointF const globStart = qWin->mapToGlobal(sceneStart);
                        QPointF const globEnd = qWin->mapToGlobal(sceneEnd);

                        if (dblClick) {
                            QPointF const midLocal(rx + 36.0, ry + rh * 0.5);
                            QPointF const midScene = selView->mapToScene(midLocal);
                            QPointF const midGlob = qWin->mapToGlobal(midScene);
                            QMouseEvent p1(QEvent::MouseButtonPress, midScene, midGlob, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            p1.setTimestamp(1000);
                            QMouseEvent r1(QEvent::MouseButtonRelease, midScene, midGlob, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                            r1.setTimestamp(1020);
                            QMouseEvent p2(QEvent::MouseButtonPress, midScene, midGlob, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            p2.setTimestamp(1080);
                            QMouseEvent d2(QEvent::MouseButtonDblClick, midScene, midGlob, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            d2.setTimestamp(1080);
                            QMouseEvent r2(QEvent::MouseButtonRelease, midScene, midGlob, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                            r2.setTimestamp(1100);
                            QCoreApplication::sendEvent(qWin, &p1);
                            QCoreApplication::sendEvent(qWin, &r1);
                            QCoreApplication::sendEvent(qWin, &p2);
                            QCoreApplication::sendEvent(qWin, &d2);
                            QCoreApplication::sendEvent(qWin, &r2);
                        } else {
                            QMouseEvent press(QEvent::MouseButtonPress, sceneStart, globStart, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            press.setTimestamp(2000);
                            QCoreApplication::sendEvent(qWin, &press);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            for (int i = 1; i <= 6; ++i) {
                                double const t = static_cast<double>(i) / 6.0;
                                QPointF const sPt = sceneStart + (sceneEnd - sceneStart) * t;
                                QPointF const gPt = globStart + (globEnd - globStart) * t;
                                QMouseEvent mv(QEvent::MouseMove, sPt, gPt, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                                mv.setTimestamp(2000 + static_cast<quint64>(i * 15));
                                QCoreApplication::sendEvent(qWin, &mv);
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                            }
                            QMouseEvent rel(QEvent::MouseButtonRelease, sceneEnd, globEnd, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                            rel.setTimestamp(2120);
                            QCoreApplication::sendEvent(qWin, &rel);
                        }

                        waitUntil([&]() {
                            out.sel = evalJs(selView, QStringLiteral("(window.getSelection() ? window.getSelection().toString() : '')"));
                            return out.sel.contains(expectedSubstr);
                        }, 1500);
                        // Allow the final MouseMove/MouseUp selection update & repaint to settle before capturing.
                        waitUntil([&]() { return false; }, 160);
                        out.sel = evalJs(selView, QStringLiteral("(window.getSelection() ? window.getSelection().toString() : '')"));

                        QImage const afterImg = selView->captureDisplayedFrameImage();
                        if (!beforeImg.isNull() && !afterImg.isNull() && beforeImg.size() == afterImg.size()) {
                            int const x0 = std::clamp(static_cast<int>(rx * dpr), 0, afterImg.width() - 1);
                            int const y0 = std::clamp(static_cast<int>(ry * dpr), 0, afterImg.height() - 1);
                            int const x1 = std::clamp(static_cast<int>((rx + rw) * dpr), x0 + 1, afterImg.width());
                            int const y1 = std::clamp(static_cast<int>((ry + rh) * dpr), y0 + 1, afterImg.height());
                            for (int y = y0; y < y1; ++y) {
                                for (int x = x0; x < x1; ++x) {
                                    QRgb const a = beforeImg.pixel(x, y);
                                    QRgb const b = afterImg.pixel(x, y);
                                    int const d = std::max({ std::abs(qRed(a) - qRed(b)),
                                        std::abs(qGreen(a) - qGreen(b)),
                                        std::abs(qBlue(a) - qBlue(b)) });
                                    if (d > out.maxDiff)
                                        out.maxDiff = d;
                                    if (d >= 12)
                                        ++out.diffPx;
                                }
                            }
                        }

                        clipboard->setText(QStringLiteral("STALE-SEL"), QClipboard::Clipboard);
                        sendShortcut(selView, Qt::Key_C, Qt::ControlModifier, QStringLiteral("\x03"));
                        waitUntil([&]() {
                            return clipboard->text(QClipboard::Clipboard) == out.sel && !out.sel.isEmpty();
                        }, 2000);
                        out.clip = clipboard->text(QClipboard::Clipboard);
                        out.ok = !out.sel.isEmpty()
                            && out.sel.contains(expectedSubstr)
                            && out.clip == out.sel
                            && out.diffPx >= 200
                            && out.maxDiff >= 25;
                        return out;
                    };

                    auto const rLight = runSelectionCase(
                        QStringLiteral("light-drag"),
                        QStringLiteral("JSON.stringify((()=>{const r=document.getElementById('plain-p').getBoundingClientRect();return {x:r.x,y:r.y,w:r.width,h:r.height};})())"),
                        QStringLiteral("Beta"),
                        false);
                    auto const rDark = runSelectionCase(
                        QStringLiteral("dark-drag"),
                        QStringLiteral("JSON.stringify((()=>{const r=document.getElementById('dark-p').getBoundingClientRect();return {x:r.x,y:r.y,w:r.width,h:r.height};})())"),
                        QStringLiteral("Dark"),
                        false);
                    auto const rSlot = runSelectionCase(
                        QStringLiteral("slot-drag"),
                        QStringLiteral("JSON.stringify((()=>{const r=document.getElementById('slot-p').getBoundingClientRect();return {x:r.x,y:r.y,w:r.width,h:r.height};})())"),
                        QStringLiteral("Reddit"),
                        false);
                    auto const rShadow = runSelectionCase(
                        QStringLiteral("shadow-drag"),
                        QStringLiteral("JSON.stringify((()=>{const r=document.getElementById('sc-host').shadowRoot.getElementById('shadow-p').getBoundingClientRect();return {x:r.x,y:r.y,w:r.width,h:r.height};})())"),
                        QStringLiteral("Shadow"),
                        false);
                    auto const rDbl = runSelectionCase(
                        QStringLiteral("dark-dblclick"),
                        QStringLiteral("JSON.stringify((()=>{const r=document.getElementById('dark-p').getBoundingClientRect();return {x:r.x,y:r.y,w:r.width,h:r.height};})())"),
                        QStringLiteral("Reddit"),
                        true);

                    step6Ok = selReady && rLight.ok && rDark.ok && rSlot.ok && rShadow.ok && rDbl.ok;
                    step6Detail = QStringLiteral("light=(%1,px=%2,max=%3) dark=(%4,px=%5,max=%6) slot=(%7,px=%8,max=%9) shadow=(%10,px=%11,max=%12) dbl=(%13,px=%14,max=%15)")
                        .arg(rLight.ok ? "ok" : "FAIL").arg(rLight.diffPx).arg(rLight.maxDiff)
                        .arg(rDark.ok ? "ok" : "FAIL").arg(rDark.diffPx).arg(rDark.maxDiff)
                        .arg(rSlot.ok ? "ok" : "FAIL").arg(rSlot.diffPx).arg(rSlot.maxDiff)
                        .arg(rShadow.ok ? "ok" : "FAIL").arg(rShadow.diffPx).arg(rShadow.maxDiff)
                        .arg(rDbl.ok ? "ok" : "FAIL").arg(rDbl.diffPx).arg(rDbl.maxDiff);
                }
                reportStep(QStringLiteral("6.mouse-drag-and-dblclick-selection"), step6Ok, step6Detail);

                (void)gmailTabId;
                (void)netflixTabId;
                if (clipFailures > 0) {
                    std::cerr << "ravel-shell: verify-clipboard FAILED (" << clipFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-clipboard OK (6/6 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
