#include "config/RavelConfig.h"
#include "credentials/CredentialBackends.h"
#include "credentials/CredentialManager.h"
#include "credentials/CredentialMatcher.h"
#include "engine/LoginFrameVerify.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"
#include "verify/VerifyHelpers.h"

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QList>
#include <QMessageLogContext>
#include <QMetaObject>
#include <QMouseEvent>
#include <QMutex>
#include <QMutexLocker>
#include <QObject>
#include <QPointF>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QString>
#include <QTemporaryDir>
#include <QStringList>
#include <QStringLiteral>
#include <QThread>
#include <QTimer>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <algorithm>
#include <atomic>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <memory>

namespace Ravel {

bool runVerifyAutofill(VerifyContext& ctx)
{
    QTimer::singleShot(120, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto& verifyPeekHttpServer = *ctx.verifyPeekHttpServer;
        auto& verifyLifecycleServerB = *ctx.verifyLifecycleServerB;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto const& verifySandboxSessionPath = ctx.verifySandboxSessionPath;
        auto* rootObj = engine.rootObjects().first();
                int afFailures = 0;
                int afChecks = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-autofill [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL") << " (" << detail.toStdString() << ")\n"
                              << std::flush;
                    ++afChecks;
                    if (!ok)
                        ++afFailures;
                };

                auto waitUntil = [](std::function<bool()> const& pred, int timeoutMs) -> bool {
                    return verifyWaitUntil(pred, timeoutMs, 5, 15);
                };

                // Capture Qt log messages during --verify-autofill to prove zero secret logging.
                static QMutex s_logMutex;
                static QStringList s_capturedLogs;
                {
                    QMutexLocker lock(&s_logMutex);
                    s_capturedLogs.clear();
                }
                QtMessageHandler prevHandler = qInstallMessageHandler([](QtMsgType, QMessageLogContext const&, QString const& msg) {
                    QMutexLocker lock(&s_logMutex);
                    s_capturedLogs.append(msg);
                });
                auto restoreMsgHandler = [&]() {
                    if (prevHandler)
                        qInstallMessageHandler(prevHandler);
                    else
                        qInstallMessageHandler(nullptr);
                };

                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* webCanvas = rootObj->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                auto* autofillPopup = rootObj->findChild<QObject*>(QStringLiteral("autofillPopup"));
                auto* actionToast = rootObj->findChild<QObject*>(QStringLiteral("actionToastBanner"));
                auto* credMgr = Ravel::CredentialManager::instance();

                if (!tabMgr || !webCanvas || !autofillPopup || !actionToast || !verifyConfigSandboxDir || !verifyConfigSandboxDir->isValid()) {
                    restoreMsgHandler();
                    std::cerr << "ravel-shell: verify-autofill FAILED: missing shell components or sandbox\n";
                    QCoreApplication::exit(1);
                    return;
                }

                // Isolated mock credential provider (never touches real 1Password or Linux keyrings)
                QString const testUser = QStringLiteral("alice+verify@example.com");
                QString const testPass = QStringLiteral("S3cr3t\"'\\$;");
                QString const testTotp = QStringLiteral("482916");
                QString const testUser2 = QStringLiteral("bob+verify@example.com");
                QString const testPass2 = QStringLiteral("S3cr3tTwo!99");

                struct VerifyAutofillBackend final : Ravel::CredentialBackendInterface {
                    QString user;
                    QString pass;
                    QString totp;
                    QString user2;
                    QString pass2;
                    std::atomic<bool> failList { false };
                    std::atomic<int> listCalls { 0 };
                    std::atomic<bool> includeSecond { false };
                    std::atomic<bool> includeSecondMatching { false };
                    std::atomic<bool> entryHasTotp { true };
                    QString origin;
                    QString listErr { QStringLiteral("Unlock 1Password to continue") };
                    QString providerId() const override { return QStringLiteral("1password"); }
                    QString providerName() const override { return QStringLiteral("1Password"); }
                    bool listEntries(QVector<Ravel::CredentialEntry>& out, QString& err) override
                    {
                        ++listCalls;
                        if (failList.load()) {
                            err = listErr;
                            out.clear();
                            return false;
                        }
                        Ravel::CredentialEntry e;
                        e.providerId = QStringLiteral("1password");
                        e.providerName = QStringLiteral("1Password");
                        e.itemId = QStringLiteral("verify-login-1");
                        e.title = QStringLiteral("Local Dev Account");
                        e.username = user;
                        e.hosts = { origin };
                        e.hasTotp = entryHasTotp.load();
                        out = { e };
                        if (includeSecondMatching.load()) {
                            Ravel::CredentialEntry em;
                            em.providerId = QStringLiteral("1password");
                            em.providerName = QStringLiteral("1Password");
                            em.itemId = QStringLiteral("verify-login-2");
                            em.title = QStringLiteral("Local Dev Secondary");
                            em.username = user2;
                            em.hosts = { origin };
                            em.hasTotp = false;
                            out.append(em);
                        }
                        if (includeSecond.load()) {
                            Ravel::CredentialEntry e2;
                            e2.providerId = QStringLiteral("1password");
                            e2.providerName = QStringLiteral("1Password");
                            e2.itemId = QStringLiteral("5yjea5vqq5h6tp0rgkm3wzr74a");
                            e2.title = QStringLiteral("Secondary Account");
                            e2.username = QStringLiteral("bob@example.com");
                            e2.hosts = { QStringLiteral("obsidian.md") };
                            out.append(e2);
                        }
                        return true;
                    }
                    bool fetchSecret(QString const& itemId, bool totpOnly, Ravel::CredentialSecret& out, QString& err) override
                    {
                        if (itemId == QStringLiteral("verify-login-2")) {
                            if (totpOnly) {
                                err = QStringLiteral("No TOTP");
                                return false;
                            }
                            out.username = user2;
                            out.password = pass2;
                            return true;
                        }
                        if (itemId != QStringLiteral("verify-login-1")) {
                            err = QStringLiteral("Not found");
                            return false;
                        }
                        if (totpOnly) {
                            if (!entryHasTotp.load()) {
                                err = QStringLiteral("No TOTP");
                                return false;
                            }
                            out.totp = totp;
                            return true;
                        }
                        out.username = user;
                        out.password = pass;
                        if (entryHasTotp.load())
                            out.totp = totp;
                        return true;
                    }
                };

                auto mockBackend = std::make_shared<VerifyAutofillBackend>();
                mockBackend->user = testUser;
                mockBackend->pass = testPass;
                mockBackend->totp = testTotp;
                mockBackend->user2 = testUser2;
                mockBackend->pass2 = testPass2;
                credMgr->setTestProviderForTesting(mockBackend);
                config->setCredentialsEnabled(true);
                config->setCredentialsInlinePopup(true);
                config->setCredentialsFillTotp(true);
                config->setCredentialsProvider(QStringLiteral("auto"));
                config->flushPendingWrites();

                QByteArray const loginHtml = QByteArrayLiteral(
                    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Ravel Autofill Login</title>"
                    "<style>html,body{margin:0;padding:24px;background:#0f172a;color:#f8fafc;font:500 15px sans-serif}"
                    "input{display:block;width:280px;height:34px;margin:10px 0;padding:6px 10px}</style>"
                    "</head><body><p id=\"non-input\" style=\"margin:0 0 12px 0;padding:8px 10px;width:280px;height:28px\">Static page text</p>"
                    "<form id=\"login-form\">"
                    "<input id=\"user\" name=\"username\" type=\"email\" autocomplete=\"username\" value=\"\">"
                    "<input id=\"pass\" name=\"password\" type=\"password\" autocomplete=\"current-password\" value=\"\">"
                    "<input id=\"otp\" name=\"totp\" type=\"text\" autocomplete=\"one-time-code\" inputmode=\"numeric\" maxlength=\"6\" value=\"\">"
                    "</form><script>"
                    "window.__ev = { uIn: 0, uCh: 0, pIn: 0, pCh: 0, oIn: 0, oCh: 0 };"
                    "window.__slowMouseDownMs = 0;"
                    "window.__slowKeyDownMs = 0;"
                    "const busyWait = (ms) => { if (!ms || ms <= 0) return; const end = performance.now() + ms; while (performance.now() < end) {} };"
                    "document.addEventListener('mousedown', () => busyWait(window.__slowMouseDownMs), true);"
                    "document.addEventListener('keydown', (e) => { if (e.key === 'Tab') busyWait(window.__slowKeyDownMs); }, true);"
                    "const hook = (id, inK, chK) => {"
                    "  const el = document.getElementById(id);"
                    "  el.addEventListener('input', () => { window.__ev[inK] += 1; });"
                    "  el.addEventListener('change', () => { window.__ev[chK] += 1; });"
                    "};"
                    "hook('user', 'uIn', 'uCh'); hook('pass', 'pIn', 'pCh'); hook('otp', 'oIn', 'oCh');"
                    "</script></body></html>");

                QByteArray const spaHtml = QByteArrayLiteral(
                    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Ravel SPA Login</title>"
                    "<style>html,body{margin:0;padding:24px;background:#0f172a;color:#f8fafc;font:500 15px sans-serif}"
                    "input{display:block;width:280px;height:34px;margin:10px 0;padding:6px 10px}</style>"
                    "</head><body>"
                    "<header><input id=\"nav-search\" type=\"text\" placeholder=\"Search docs...\"></header>"
                    "<div id=\"step1\"><input id=\"spa-email\" type=\"email\" placeholder=\"Email\" value=\"\"></div>"
                    "<div id=\"step2\" style=\"display:none\">"
                    "<label for=\"spa-u\">Email</label><input id=\"spa-u\" type=\"text\" value=\"\">"
                    "<label for=\"spa-p\">Password</label><input id=\"spa-p\" type=\"password\" value=\"\">"
                    "</div>"
                    "<div id=\"shadow-host\" style=\"display:none\"></div>"
                    "<script>"
                    "window.showStep2 = () => {"
                    "  document.getElementById('step1').style.display = 'none';"
                    "  document.getElementById('step2').style.display = 'block';"
                    "};"
                    "window.showShadowStep = () => {"
                    "  document.getElementById('step1').style.display = 'none';"
                    "  document.getElementById('step2').style.display = 'none';"
                    "  const host = document.getElementById('shadow-host');"
                    "  host.style.display = 'block';"
                    "  if (!host.shadowRoot) {"
                    "    const sr = host.attachShadow({ mode: 'open' });"
                    "    sr.innerHTML = '<style>input{display:block;width:280px;height:34px;margin:10px 0}</style>"
                    "<input id=\"sh-u\" type=\"email\" placeholder=\"Email\">"
                    "<input id=\"sh-p\" type=\"password\" placeholder=\"Password\">';"
                    "  }"
                    "  host.shadowRoot.getElementById('sh-u').focus();"
                    "};"
                    "</script></body></html>");

                QByteArray const otherHtml = QByteArrayLiteral(
                    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Other Origin Page</title>"
                    "<style>html,body{margin:0;padding:24px;background:#1e1b4b;color:#f8fafc}"
                    "input{display:block;width:280px;height:34px;margin:10px 0}</style>"
                    "</head><body><form>"
                    "<input id=\"other-user\" name=\"username\" type=\"email\" autocomplete=\"username\" value=\"\">"
                    "<input id=\"other-pass\" name=\"password\" type=\"password\" autocomplete=\"current-password\" value=\"\">"
                    "</form></body></html>");

                verifyPeekHttpServer.setAutofillLoginHtml(loginHtml);
                verifyPeekHttpServer.setAutofillSpaHtml(spaHtml);
                verifyLifecycleServerB.setAutofillOtherHtml(otherHtml);
                if (!verifyPeekHttpServer.start() || !verifyLifecycleServerB.start()) {
                    restoreMsgHandler();
                    std::cerr << "ravel-shell: verify-autofill FAILED: could not start local HTTP servers\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const loginUrl = QStringLiteral("http://127.0.0.1:%1/autofill-login").arg(verifyPeekHttpServer.port());
                QString const spaUrl = QStringLiteral("http://127.0.0.1:%1/autofill-spa").arg(verifyPeekHttpServer.port());
                QString const loginOrigin = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                mockBackend->origin = loginOrigin;
                QString const otherUrl = QStringLiteral("http://127.0.0.1:%1/autofill-other").arg(verifyLifecycleServerB.port());

                int const tabId = tabMgr->createTab(loginUrl, true, -1, true);
                waitUntil([&]() { return tabMgr->activeWebView() != nullptr && tabMgr->activeTabId() == tabId; }, 3000);
                auto* webView = tabMgr->activeWebView();

                QObject connGuard;
                bool loadedLogin = false;
                if (webView) {
                    QObject::connect(webView, &Ravel::RavelWebViewItem::loadFinished, &connGuard, [&](QString const& u) {
                        if (u.contains(QStringLiteral("/autofill-login")))
                            loadedLogin = true;
                    });
                    waitUntil([&]() { return loadedLogin && webView->title().contains(QStringLiteral("Ravel Autofill Login")); }, 8000);
                }

                auto evalJson = [&](QString const& js) -> QJsonObject {
                    if (!webView)
                        return {};
                    bool done = false;
                    QString raw;
                    webView->evaluateJavaScript(js, [&](QString const& r) {
                        raw = r;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, 2000);
                    return QJsonDocument::fromJson(raw.toUtf8()).object();
                };

                // Exercise the real isolated-world fill against the same form after
                // each change. A script that simply cannot run fails the positive
                // control below as well.
                if (webView && loadedLogin) {
                    auto attempt = [&](QString const& label, QString const& setup) {
                        auto const ready = evalJson(QStringLiteral(R"JS((() => {
                            const f = document.getElementById('login-form'), p = document.getElementById('pass');
                            f.removeAttribute('style'); f.removeAttribute('action'); p.value = '';
                            for (const n of document.querySelectorAll('.extra')) n.remove();
                            %1
                            return JSON.stringify({ready:true});
                        })())JS").arg(setup));
                        auto secret = std::make_shared<Ravel::CredentialSecret>();
                        secret->password = testPass;
                        auto completed = std::make_shared<bool>(false);
                        webView->fillCredentials(loginOrigin, secret, false, {}, {},
                            [completed](auto outcome, auto const&) { *completed = outcome == Ravel::CredentialFillOutcome::Failed; });
                        waitUntil([&] { return *completed; }, 1500);
                        auto const after = evalJson(QStringLiteral("JSON.stringify({empty:document.getElementById('pass').value.length===0})"));
                        reportStep(label, ready.value("ready").toBool() && *completed && after.value("empty").toBool()
                                && secret->password.isEmpty(), QStringLiteral("password withheld and secret cleared"));
                    };
                    attempt("1a.hidden-clobbered", QStringLiteral(R"JS(
                        f.style.opacity='0';
                        f.insertAdjacentHTML('beforeend','<input class=extra type=hidden name=nodeType><input class=extra type=hidden name=parentNode><input class=extra type=hidden name=getAttribute>');
                    )JS"));
                    attempt("1b.clip", "f.style.clipPath='inset(100%)';");
                    attempt("1c.overlay", QStringLiteral(R"JS(
                        const r = p.getBoundingClientRect(), n = document.createElement('div');
                        n.className='extra'; n.style.cssText='position:fixed;z-index:99;left:'+r.left+'px;top:'+r.top+'px;width:'+r.width+'px;height:'+r.height+'px';
                        document.body.append(n);
                    )JS"));
                    attempt("1d.action", "f.setAttribute('action','https://other.invalid/');");
                    attempt("1e.formaction", "f.insertAdjacentHTML('beforeend','<button class=extra formaction=https://other.invalid/>Send</button>');");
                    evalJson(QStringLiteral(R"JS((() => {
                        document.querySelector('.extra').remove();
                        const group = document.createElement('div');
                        group.id = 'snapshot';
                        group.innerHTML = '<input id="entry42" type="password" value="withhold"><textarea name="recovery">withhold</textarea><textarea id="draft">remember</textarea>';
                        document.body.append(group);
                        document.getElementById('entry42').type = 'text';
                        return JSON.stringify({});
                    })())JS"));
                    auto captured = std::make_shared<Ravel::DiscardSnapshot>();
                    webView->captureDiscardSnapshot([captured](auto snapshot) { *captured = std::move(snapshot); }, 1000);
                    waitUntil([&] { return captured->valid || captured->captureTimedOut; }, 1200);
                    reportStep("1f.resume-privacy", captured->valid && captured->fields.size() == 1
                            && captured->fields.first().value == QStringLiteral("remember"),
                        QStringLiteral("only the ordinary draft survives a revealed password and recovery field"));
                    evalJson(QStringLiteral("(() => { document.getElementById('snapshot').remove(); return JSON.stringify({}); })()"));
                }

                // Step 1: Focus login field -> probe detects eligible field, opens AutofillPopup with overlayCovered=true
                bool popupOpened = false;
                bool overlayCoveredOnOpen = false;
                int popupEntryCount = 0;
                if (webView && loadedLogin) {
                    webView->setUsesWaylandSubsurfaceForTesting(true);
                    webView->runJavaScript(QStringLiteral("document.getElementById('user').focus();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    webView->probeAutofillField(true);
                    popupOpened = waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("entryCount").toInt() == 1;
                    }, 3000);
                    overlayCoveredOnOpen = webView->overlayCovered();
                    popupEntryCount = autofillPopup->property("entryCount").toInt();
                }
                reportStep(
                    QStringLiteral("1.field-detection-and-popup"),
                    loadedLogin && popupOpened && overlayCoveredOnOpen && popupEntryCount == 1,
                    QStringLiteral("loaded=%1 popupOpen=%2 overlayCovered=%3 entries=%4")
                        .arg(loadedLogin ? "true" : "false")
                        .arg(popupOpened ? "true" : "false")
                        .arg(overlayCoveredOnOpen ? "true" : "false")
                        .arg(popupEntryCount));

                // Step 2: Explicit selection fills username + password (with special chars "'\$;) & fires input+change events
                bool loginFilledSignal = false;
                QObject::connect(credMgr, &Ravel::CredentialManager::autofillSucceeded, &connGuard,
                    [&](int tid, QString const&, bool totpOnly) {
                        if (tid == tabId && !totpOnly)
                            loginFilledSignal = true;
                    });
                if (popupOpened) {
                    QVariant early;
                    bool const invoked = QMetaObject::invokeMethod(autofillPopup, "activateEntry", Q_RETURN_ARG(QVariant, early),
                        Q_ARG(QVariant, 0), Q_ARG(QVariant, false));
                    reportStep("2a.activation-delay", invoked && !early.toBool() && autofillPopup->property("visible").toBool(),
                        QStringLiteral("early activation ignored"));
                    waitUntil([] { return false; }, 550);
                    QVariant res;
                    QMetaObject::invokeMethod(autofillPopup, "activateEntry", Q_RETURN_ARG(QVariant, res),
                        Q_ARG(QVariant, 0), Q_ARG(QVariant, false));
                    waitUntil([&]() { return loginFilledSignal; }, 3000);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                }
                QJsonObject const afterLogin = evalJson(QStringLiteral(
                    "JSON.stringify({"
                    "u: document.getElementById('user').value,"
                    "p: document.getElementById('pass').value,"
                    "ev: window.__ev"
                    "})"));
                QJsonObject const evObj = afterLogin.value(QStringLiteral("ev")).toObject();
                QString const toastAfterLogin = actionToast->property("message").toString();
                bool const loginValuesExact = afterLogin.value(QStringLiteral("u")).toString() == testUser
                    && afterLogin.value(QStringLiteral("p")).toString() == testPass;
                bool const loginEventsFired = evObj.value(QStringLiteral("uIn")).toInt() >= 1
                    && evObj.value(QStringLiteral("uCh")).toInt() >= 1
                    && evObj.value(QStringLiteral("pIn")).toInt() >= 1
                    && evObj.value(QStringLiteral("pCh")).toInt() >= 1;
                bool const toastClean = toastAfterLogin == QStringLiteral("Filled login for 127.0.0.1")
                    && !toastAfterLogin.contains(testUser)
                    && !toastAfterLogin.contains(testPass);
                reportStep(
                    QStringLiteral("2.explicit-login-fill-and-events"),
                    loginFilledSignal && loginValuesExact && loginEventsFired && toastClean,
                    QStringLiteral("signal=%1 exact=%2 events=%3 toast=%4")
                        .arg(loginFilledSignal ? "true" : "false")
                        .arg(loginValuesExact ? "true" : "false")
                        .arg(loginEventsFired ? "true" : "false")
                        .arg(toastAfterLogin));

                // Step 3: Explicit TOTP fill populates OTP input and fires input+change events
                bool totpFilledSignal = false;
                QObject::connect(credMgr, &Ravel::CredentialManager::autofillSucceeded, &connGuard,
                    [&](int tid, QString const&, bool totpOnly) {
                        if (tid == tabId && totpOnly)
                            totpFilledSignal = true;
                    });
                credMgr->fillCredential(tabId, loginOrigin, QStringLiteral("1password"), QStringLiteral("verify-login-1"), true);
                waitUntil([&]() { return totpFilledSignal; }, 3000);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                QJsonObject const afterTotp = evalJson(QStringLiteral(
                    "JSON.stringify({ o: document.getElementById('otp').value, oIn: window.__ev.oIn, oCh: window.__ev.oCh })"));
                QString const toastAfterTotp = actionToast->property("message").toString();
                bool const totpOk = totpFilledSignal
                    && afterTotp.value(QStringLiteral("o")).toString() == testTotp
                    && afterTotp.value(QStringLiteral("oIn")).toInt() >= 1
                    && afterTotp.value(QStringLiteral("oCh")).toInt() >= 1
                    && toastAfterTotp == QStringLiteral("Filled one-time code for 127.0.0.1")
                    && !toastAfterTotp.contains(testTotp);
                reportStep(
                    QStringLiteral("3.totp-fill"),
                    totpOk,
                    QStringLiteral("signal=%1 otpMatch=%2 toast=%3")
                        .arg(totpFilledSignal ? "true" : "false")
                        .arg(afterTotp.value(QStringLiteral("o")).toString() == testTotp ? "true" : "false")
                        .arg(toastAfterTotp));

                // Step 4: Ctrl+Shift+\ / Ctrl+Shift+| shortcut delivery while WebView focused + Right-click "Fill Password…"
                bool directBarIgnored = false;
                bool directBackslashIgnored = false;
                bool directCtrlBarIgnored = false;
                bool keyBarOpenedPopup = false;
                bool keyBackslashOpenedPopup = false;
                bool ctxMenuVisibleOnEligible = false;
                bool ctxMenuHiddenWhenDisabledOrIneligible = false;
                bool ctxMenuTriggeredPopup = false;
                auto* quickWin = qobject_cast<QQuickWindow*>(rootObj);
                if (webView && loadedLogin && quickWin) {
                    QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    quickWin->requestActivate();
                    webView->forceActiveFocus();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    // Direct QKeyEvent checks: RavelWebViewItem must ignore all autofill shortcut variants
                    QKeyEvent directBar(QEvent::KeyPress, Qt::Key_Bar, Qt::ControlModifier | Qt::ShiftModifier, QStringLiteral("|"));
                    QCoreApplication::sendEvent(webView, &directBar);
                    directBarIgnored = !directBar.isAccepted();

                    QKeyEvent directBackslash(QEvent::KeyPress, Qt::Key_Backslash, Qt::ControlModifier | Qt::ShiftModifier, QStringLiteral("\\"));
                    QCoreApplication::sendEvent(webView, &directBackslash);
                    directBackslashIgnored = !directBackslash.isAccepted();

                    QKeyEvent directCtrlBar(QEvent::KeyPress, Qt::Key_Bar, Qt::ControlModifier, QStringLiteral("|"));
                    QCoreApplication::sendEvent(webView, &directCtrlBar);
                    directCtrlBarIgnored = !directCtrlBar.isAccepted();

                    // Real Shortcut activation via QQuickWindow while RavelWebViewItem has active focus
                    auto sendWindowShortcut = [&](Qt::Key key, Qt::KeyboardModifiers mods, QString const& text) {
                        QKeyEvent kp(QEvent::KeyPress, key, mods, text);
                        QKeyEvent kr(QEvent::KeyRelease, key, mods, text);
                        QCoreApplication::sendEvent(quickWin, &kp);
                        QCoreApplication::sendEvent(quickWin, &kr);
                    };

                    webView->forceActiveFocus();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    sendWindowShortcut(Qt::Key_Bar, Qt::ControlModifier | Qt::ShiftModifier, QStringLiteral("|"));
                    keyBarOpenedPopup = waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("entryCount").toInt() == 1;
                    }, 2000);

                    QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    webView->forceActiveFocus();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    sendWindowShortcut(Qt::Key_Backslash, Qt::ControlModifier | Qt::ShiftModifier, QStringLiteral("\\"));
                    keyBackslashOpenedPopup = waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("entryCount").toInt() == 1;
                    }, 2000);

                    QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    // Right-click "Fill Password…" menu item presence, gating, ordering, and action
                    QVariantMap editableCtx;
                    editableCtx.insert(QStringLiteral("tabId"), tabId);
                    editableCtx.insert(QStringLiteral("pageUrl"), loginUrl);
                    editableCtx.insert(QStringLiteral("isEditable"), true);
                    editableCtx.insert(QStringLiteral("hasSelection"), true);
                    editableCtx.insert(QStringLiteral("x"), 40.0);
                    editableCtx.insert(QStringLiteral("y"), 40.0);
                    QVariant itemsVar;
                    QMetaObject::invokeMethod(webCanvas, "buildWebContextMenuItems", Q_RETURN_ARG(QVariant, itemsVar), Q_ARG(QVariant, editableCtx));
                    int pasteIdx = -1;
                    int fillIdx = -1;
                    bool fillIconOk = false;
                    QVariantList const itemsList = itemsVar.toList();
                    for (int i = 0; i < itemsList.size(); ++i) {
                        QVariantMap const m = itemsList.at(i).toMap();
                        QString const id = m.value(QStringLiteral("id")).toString();
                        if (id == QStringLiteral("web:paste"))
                            pasteIdx = i;
                        if (id == QStringLiteral("web:fill-password")) {
                            fillIdx = i;
                            fillIconOk = !m.value(QStringLiteral("icon")).toString().isEmpty()
                                && m.value(QStringLiteral("label")).toString().contains(QStringLiteral("Fill Password"));
                        }
                    }
                    ctxMenuVisibleOnEligible = (pasteIdx >= 0 && fillIdx > pasteIdx && fillIconOk);

                    // Must be hidden when non-editable, ineligible HTTP, or credentialsEnabled == false
                    auto hasFillItem = [&](QVariantMap const& c) -> bool {
                        QVariant iv;
                        QMetaObject::invokeMethod(webCanvas, "buildWebContextMenuItems", Q_RETURN_ARG(QVariant, iv), Q_ARG(QVariant, c));
                        for (QVariant const& v : iv.toList()) {
                            if (v.toMap().value(QStringLiteral("id")).toString() == QStringLiteral("web:fill-password"))
                                return true;
                        }
                        return false;
                    };
                    QVariantMap nonEditableCtx = editableCtx;
                    nonEditableCtx.insert(QStringLiteral("isEditable"), false);
                    QVariantMap httpCtx = editableCtx;
                    httpCtx.insert(QStringLiteral("pageUrl"), QStringLiteral("http://example.com/login"));
                    bool const hiddenNonEditable = !hasFillItem(nonEditableCtx);
                    bool const hiddenHttp = !hasFillItem(httpCtx);
                    config->setCredentialsEnabled(false);
                    bool const hiddenDisabled = !hasFillItem(editableCtx);
                    config->setCredentialsEnabled(true);
                    ctxMenuHiddenWhenDisabledOrIneligible = hiddenNonEditable && hiddenHttp && hiddenDisabled;

                    // Triggering "web:fill-password" opens AutofillPopup
                    QMetaObject::invokeMethod(webCanvas, "openWebContextMenu", Q_ARG(QVariant, QVariant::fromValue<QObject*>(webView)), Q_ARG(QVariant, editableCtx));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QMetaObject::invokeMethod(webCanvas, "handleWebContextMenuAction", Q_ARG(QVariant, QStringLiteral("web:fill-password")));
                    ctxMenuTriggeredPopup = waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("entryCount").toInt() == 1;
                    }, 2000);
                    QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                    if (auto* webCtxMenu = webCanvas->findChild<QObject*>(QStringLiteral("webContextMenu")))
                        QMetaObject::invokeMethod(webCtxMenu, "closeInternally");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                }
                reportStep(
                    QStringLiteral("4.shortcut-and-context-menu-autofill"),
                    directBarIgnored && directBackslashIgnored && directCtrlBarIgnored
                        && keyBarOpenedPopup && keyBackslashOpenedPopup
                        && ctxMenuVisibleOnEligible && ctxMenuHiddenWhenDisabledOrIneligible && ctxMenuTriggeredPopup,
                    QStringLiteral("ignored=(%1,%2,%3) keyBar=%4 keyBackslash=%5 menuEligible=%6 menuGated=%7 menuTrigger=%8")
                        .arg(directBarIgnored ? "1" : "0")
                        .arg(directBackslashIgnored ? "1" : "0")
                        .arg(directCtrlBarIgnored ? "1" : "0")
                        .arg(keyBarOpenedPopup ? "true" : "false")
                        .arg(keyBackslashOpenedPopup ? "true" : "false")
                        .arg(ctxMenuVisibleOnEligible ? "true" : "false")
                        .arg(ctxMenuHiddenWhenDisabledOrIneligible ? "true" : "false")
                        .arg(ctxMenuTriggeredPopup ? "true" : "false"));

                // The earlier success toast also covers a Wayland page until its fade finishes.
                QMetaObject::invokeMethod(actionToast, "dismiss");
                waitUntil([&] { return !actionToast->property("visible").toBool(); }, 1000);

                // Step 5: RAV-9 (#bug-01a27583-5617-7776-b54d-0ed30b3a4b8f):
                //   (a) Inline auto-open does NOT steal focus from RavelWebViewItem; typing "123456" auto-dismisses popup with zero lost chars.
                //   (b) OTP click with hasTotp=false (or credentialsFillTotp=false) does NOT auto-open popup; typing "654321" enters verbatim.
                //   (c) OTP click with hasTotp=true & credentialsFillTotp=true opens non-focused inline popup; clicking "Fill Code" fills TOTP.
                //   (d) Manual Ctrl+Shift+\ opens WITH keyboard focus so Down + Enter navigates and fills cleanly.
                bool inlineOpenedNoSteal = false;
                bool inlineTypedDismissedVerbatim = false;
                bool otpNoTotpSkippedAndTyped = false;
                bool otpFillTotpDisabledSkipped = false;
                bool otpWithTotpOpenedAndFilled = false;
                bool manualFocusedDownEnterOk = false;
                QString typedLoginVal;
                QString typedOtpVal;
                QString filledOtpByClickVal;
                QString manualFilledUserVal;
                auto clickElementById = [&](QString const& elId) -> bool {
                    QJsonObject const r = evalJson(QStringLiteral(
                        "(() => { const el = document.getElementById('%1'); if (!el) return JSON.stringify({ok:false}); "
                        "const b = el.getBoundingClientRect(); "
                        "return JSON.stringify({ok:true, x: b.left + b.width * 0.5, y: b.top + b.height * 0.5}); })()")
                            .arg(elId));
                    if (!r.value(QStringLiteral("ok")).toBool(false))
                        return false;
                    QPointF const localPt(r.value(QStringLiteral("x")).toDouble(), r.value(QStringLiteral("y")).toDouble());
                    QPointF const scenePt = webView->mapToScene(localPt);
                    QPointF const globPt = quickWin->mapToGlobal(scenePt);
                    QMouseEvent press(QEvent::MouseButtonPress, scenePt, globPt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent release(QEvent::MouseButtonRelease, scenePt, globPt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &press);
                    QCoreApplication::sendEvent(quickWin, &release);
                    return true;
                };

                if (webView && loadedLogin && quickWin) {
                    auto sendKeyToWin = [&](int key, Qt::KeyboardModifiers mods, QString const& text) {
                        QKeyEvent kp(QEvent::KeyPress, key, mods, text);
                        QKeyEvent kr(QEvent::KeyRelease, key, mods, text);
                        QCoreApplication::sendEvent(quickWin, &kp);
                        QCoreApplication::sendEvent(quickWin, &kr);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                    };

                    auto typeDigitsToWin = [&](QString const& digits) {
                        for (QChar ch : digits) {
                            int const key = Qt::Key_0 + (ch.unicode() - u'0');
                            sendKeyToWin(key, Qt::NoModifier, QString(ch));
                        }
                    };

                    auto waitIndexIdle = [&]() {
                        credMgr->refreshIndex();
                        waitUntil([&]() { return !credMgr->indexing(); }, 2000);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    };

                    // (a) Click login input -> inline AutofillPopup opens without stealing focus -> typing "123456" auto-dismisses & enters verbatim
                    QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                    webView->setUsesWaylandSubsurfaceForTesting(true);
                    webView->runJavaScript(QStringLiteral(
                        "document.getElementById('user').value='';"
                        "document.getElementById('pass').value='';"
                        "document.getElementById('otp').value='';"
                        "if (document.activeElement && document.activeElement.blur) document.activeElement.blur();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    quickWin->requestActivate();
                    webView->forceActiveFocus();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    bool const clickedUser = clickElementById(QStringLiteral("user"));
                    bool const inlinePopupShown = clickedUser && waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("entryCount").toInt() == 1;
                    }, 3000);
                    inlineOpenedNoSteal = inlinePopupShown
                        && !autofillPopup->property("manualFocus").toBool()
                        && !autofillPopup->property("focus").toBool()
                        && webView->hasActiveFocus()
                        && quickWin->activeFocusItem() == webView
                        && webView->overlayCovered();

                    if (inlineOpenedNoSteal) {
                        typeDigitsToWin(QStringLiteral("123456"));
                        bool const dismissed = waitUntil([&]() {
                            return !autofillPopup->property("visible").toBool();
                        }, 1500);
                        bool const valueMatched = waitUntil([&]() {
                            typedLoginVal = evalJson(QStringLiteral("JSON.stringify({v: document.getElementById('user').value})"))
                                                .value(QStringLiteral("v"))
                                                .toString();
                            return typedLoginVal == QStringLiteral("123456");
                        }, 2000);
                        inlineTypedDismissedVerbatim = dismissed
                            && !webView->overlayCovered()
                            && webView->hasActiveFocus()
                            && valueMatched;
                    }

                    // (b) Click OTP input when matching entry has hasTotp=false -> popup MUST NOT auto-open; typing "654321" enters verbatim
                    mockBackend->entryHasTotp.store(false);
                    waitIndexIdle();
                    webView->runJavaScript(QStringLiteral(
                        "document.getElementById('otp').value='';"
                        "if (document.activeElement && document.activeElement.blur) document.activeElement.blur();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    bool const clickedOtpNoTotp = clickElementById(QStringLiteral("otp"));
                    bool otpFocused = clickedOtpNoTotp && waitUntil([&]() {
                        return evalJson(QStringLiteral("JSON.stringify({id: document.activeElement ? document.activeElement.id : ''})"))
                                   .value(QStringLiteral("id"))
                                   .toString()
                            == QStringLiteral("otp");
                    }, 1500);
                    bool sawUnexpectedPopup = false;
                    QElapsedTimer noOpenWait;
                    noOpenWait.start();
                    while (noOpenWait.elapsed() < 260) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        if (autofillPopup->property("visible").toBool())
                            sawUnexpectedPopup = true;
                        QThread::msleep(5);
                    }
                    if (otpFocused && !sawUnexpectedPopup && webView->hasActiveFocus()) {
                        typeDigitsToWin(QStringLiteral("654321"));
                        bool const otpMatched = waitUntil([&]() {
                            typedOtpVal = evalJson(QStringLiteral("JSON.stringify({v: document.getElementById('otp').value})"))
                                              .value(QStringLiteral("v"))
                                              .toString();
                            return typedOtpVal == QStringLiteral("654321");
                        }, 2000);
                        otpNoTotpSkippedAndTyped = otpMatched && !autofillPopup->property("visible").toBool();
                    }

                    // Also verify credentialsFillTotp=false skips OTP auto-open even when hasTotp=true
                    mockBackend->entryHasTotp.store(true);
                    waitIndexIdle();
                    config->setCredentialsFillTotp(false);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    webView->runJavaScript(QStringLiteral(
                        "document.getElementById('otp').value='';"
                        "if (document.activeElement && document.activeElement.blur) document.activeElement.blur();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    bool const clickedOtpDisabled = clickElementById(QStringLiteral("otp"));
                    bool sawDisabledPopup = false;
                    QElapsedTimer disabledWait;
                    disabledWait.start();
                    while (disabledWait.elapsed() < 240) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        if (autofillPopup->property("visible").toBool())
                            sawDisabledPopup = true;
                        QThread::msleep(5);
                    }
                    otpFillTotpDisabledSkipped = clickedOtpDisabled && !sawDisabledPopup;
                    config->setCredentialsFillTotp(true);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    // (c) Click OTP input when hasTotp=true & credentialsFillTotp=true -> inline popup opens without stealing focus; clicking Fill Code fills TOTP
                    webView->runJavaScript(QStringLiteral(
                        "document.getElementById('otp').value='';"
                        "if (document.activeElement && document.activeElement.blur) document.activeElement.blur();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    bool const clickedOtpWithTotp = clickElementById(QStringLiteral("otp"));
                    bool const otpPopupShown = clickedOtpWithTotp && waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("fieldKind").toString() == QStringLiteral("otp");
                    }, 3000);
                    bool const otpPopupNonFocused = otpPopupShown
                        && !autofillPopup->property("manualFocus").toBool()
                        && webView->hasActiveFocus();
                    if (otpPopupNonFocused) {
                        QQuickItem* totpBtn = nullptr;
                        waitUntil([&]() {
                            totpBtn = findVisualItem(quickWin->contentItem(), QStringLiteral("autofillTotpButton_0"));
                            return totpBtn != nullptr && totpBtn->isVisible() && totpBtn->width() > 4.0 && totpBtn->height() > 4.0;
                        }, 1500);
                        if (totpBtn) {
                            bool clickTotpSignal = false;
                            QObject totpConnGuard;
                            QObject::connect(credMgr, &Ravel::CredentialManager::autofillSucceeded, &totpConnGuard,
                                [&](int tid, QString const&, bool totpOnly) {
                                    if (tid == tabId && totpOnly)
                                        clickTotpSignal = true;
                                });
                            QPointF const btnScene = totpBtn->mapToScene(QPointF(totpBtn->width() * 0.5, totpBtn->height() * 0.5));
                            QPointF const btnGlob = quickWin->mapToGlobal(btnScene);
                            QMouseEvent bp(QEvent::MouseButtonPress, btnScene, btnGlob, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            QMouseEvent br(QEvent::MouseButtonRelease, btnScene, btnGlob, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                            QCoreApplication::sendEvent(quickWin, &bp);
                            QCoreApplication::sendEvent(quickWin, &br);
                            reportStep("5a.early-code-click", autofillPopup->property("visible").toBool()
                                    && autofillPopup->property("activationDwellMs").toInt() == 500 && !clickTotpSignal,
                                QStringLiteral("a quick click cannot fill a code"));
                            waitUntil([] { return false; }, 550);
                            QCoreApplication::sendEvent(quickWin, &bp);
                            QCoreApplication::sendEvent(quickWin, &br);
                            waitUntil([&]() { return clickTotpSignal && !autofillPopup->property("visible").toBool(); }, 3000);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                            filledOtpByClickVal = evalJson(QStringLiteral("JSON.stringify({v: document.getElementById('otp').value})"))
                                                      .value(QStringLiteral("v"))
                                                      .toString();
                            otpWithTotpOpenedAndFilled = clickTotpSignal
                                && !autofillPopup->property("visible").toBool()
                                && filledOtpByClickVal == testTotp;
                        }
                    }

                    // (d) Manual trigger (Ctrl+Shift+\) STILL opens WITH keyboard focus so Down + Enter works
                    mockBackend->includeSecondMatching.store(true);
                    waitIndexIdle();
                    QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                    webView->runJavaScript(QStringLiteral(
                        "document.getElementById('user').value='';"
                        "document.getElementById('pass').value='';"
                        "document.getElementById('user').focus();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    quickWin->requestActivate();
                    webView->forceActiveFocus();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    sendKeyToWin(Qt::Key_Backslash, Qt::ControlModifier | Qt::ShiftModifier, QStringLiteral("\\"));
                    bool const manualOpened = waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("entryCount").toInt() == 2;
                    }, 2500);
                    bool const manualHasFocus = manualOpened
                        && autofillPopup->property("manualFocus").toBool()
                        && autofillPopup->property("focus").toBool()
                        && !webView->hasActiveFocus()
                        && autofillPopup->property("selectedIndex").toInt() == 0;
                    if (manualHasFocus) {
                        sendKeyToWin(Qt::Key_Down, Qt::NoModifier, QString());
                        bool const movedDown = (autofillPopup->property("selectedIndex").toInt() == 1);
                        bool manualFillSignal = false;
                        QObject manualConnGuard;
                        QObject::connect(credMgr, &Ravel::CredentialManager::autofillSucceeded, &manualConnGuard,
                            [&](int tid, QString const&, bool totpOnly) {
                                if (tid == tabId && !totpOnly)
                                    manualFillSignal = true;
                            });
                        sendKeyToWin(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
                        bool const earlyIgnored = autofillPopup->property("visible").toBool() && !manualFillSignal;
                        waitUntil([] { return false; }, 550);
                        QKeyEvent repeat(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, QString(), true);
                        QCoreApplication::sendEvent(quickWin, &repeat);
                        reportStep("5a.held-return", earlyIgnored && !manualFillSignal && autofillPopup->property("visible").toBool(),
                            QStringLiteral("early and held Return do not select a login"));
                        sendKeyToWin(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
                        waitUntil([&]() { return manualFillSignal && !autofillPopup->property("visible").toBool(); }, 3000);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                        manualFilledUserVal = evalJson(QStringLiteral("JSON.stringify({u: document.getElementById('user').value})"))
                                                  .value(QStringLiteral("u"))
                                                  .toString();
                        manualFocusedDownEnterOk = movedDown
                            && manualFillSignal
                            && !autofillPopup->property("visible").toBool()
                            && webView->hasActiveFocus()
                            && manualFilledUserVal == testUser2;
                    }

                    mockBackend->includeSecondMatching.store(false);
                    mockBackend->entryHasTotp.store(true);
                    waitIndexIdle();
                    webView->setUsesWaylandSubsurfaceForTesting(false);
                }
                reportStep(
                    QStringLiteral("5.inline-focus-typing-and-otp-gating"),
                    inlineOpenedNoSteal && inlineTypedDismissedVerbatim
                        && otpNoTotpSkippedAndTyped && otpFillTotpDisabledSkipped
                        && otpWithTotpOpenedAndFilled && manualFocusedDownEnterOk,
                    QStringLiteral("inlineNoSteal=%1 typed='%2' otpSkip=(%3,%4) otpTyped='%5' otpClick='%6' manualDownEnter=%7 manualUser='%8'")
                        .arg(inlineOpenedNoSteal ? "true" : "false")
                        .arg(typedLoginVal)
                        .arg(otpNoTotpSkippedAndTyped ? "true" : "false")
                        .arg(otpFillTotpDisabledSkipped ? "true" : "false")
                        .arg(typedOtpVal)
                        .arg(filledOtpByClickVal)
                        .arg(manualFocusedDownEnterOk ? "true" : "false")
                        .arg(manualFilledUserVal));

                // Step 5b (RAV-160): Non-input clicks skip JS autofill probes, while slow mousedown
                // handlers within the gesture window and slow Tab keydown (150 ms) still open the inline popup
                // once focus lands in the login input.
                bool nonInputSkippedProbe = false;
                bool slowMouse120Opened = false;
                bool lateMouseRejected = false;
                bool slowTab150Opened = false;
                bool vimEditableShortCircuit = false;
                int nonInputProbesDelta = -1;
                if (webView && loadedLogin && quickWin) {
                    auto blurAndClosePopup = [&]() {
                        QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                        webView->runJavaScript(QStringLiteral(
                            "window.__slowMouseDownMs = 0; window.__slowKeyDownMs = 0;"
                            "if (document.activeElement && document.activeElement.blur) document.activeElement.blur();"));
                        waitUntil([&]() {
                            return !webView->editableFieldFocused() && !autofillPopup->property("visible").toBool();
                        }, 1500);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        quickWin->requestActivate();
                        webView->forceActiveFocus();
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    };

                    // (i) Non-input click triggers zero JS autofill probes and keeps popup closed
                    blurAndClosePopup();
                    int const probesBeforeNonInput = webView->autofillProbeCountForTesting();
                    bool const clickedNonInput = clickElementById(QStringLiteral("non-input"));
                    QElapsedTimer quietWait;
                    quietWait.start();
                    while (quietWait.elapsed() < 220) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        QThread::msleep(5);
                    }
                    nonInputProbesDelta = webView->autofillProbeCountForTesting() - probesBeforeNonInput;
                    nonInputSkippedProbe = clickedNonInput
                        && nonInputProbesDelta == 0
                        && !autofillPopup->property("visible").toBool();

                    // (ii) Slow capturing mousedown (120 ms) still opens inline autofill popup
                    blurAndClosePopup();
                    webView->runJavaScript(QStringLiteral("window.__slowMouseDownMs = 120;"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const clicked120 = clickElementById(QStringLiteral("user"));
                    slowMouse120Opened = clicked120 && waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("entryCount").toInt() == 1
                            && !autofillPopup->property("manualFocus").toBool()
                            && webView->hasActiveFocus();
                    }, 3000);

                    // (iii) A 300 ms delay outlives the gesture window
                    blurAndClosePopup();
                    webView->runJavaScript(QStringLiteral("window.__slowMouseDownMs = 300;"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const clicked300 = clickElementById(QStringLiteral("user"));
                    lateMouseRejected = clicked300 && waitUntil([&] { return webView->editableFieldFocused(); }, 3000)
                        && !waitUntil([&] { return autofillPopup->property("visible").toBool(); }, 500);

                    // (iv) Slow capturing Tab keydown (150 ms) from blurred document into #user still opens inline popup
                    blurAndClosePopup();
                    webView->runJavaScript(QStringLiteral("window.__slowKeyDownMs = 150;"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QKeyEvent tabDown(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
                    QKeyEvent tabUp(QEvent::KeyRelease, Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
                    QCoreApplication::sendEvent(quickWin, &tabDown);
                    QCoreApplication::sendEvent(quickWin, &tabUp);
                    slowTab150Opened = waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("entryCount").toInt() == 1
                            && !autofillPopup->property("manualFocus").toBool()
                            && webView->hasActiveFocus();
                    }, 3000);

                    // (v) Typing 'f' inside the focused login input with Vim hints enabled skips the Vim JS probe
                    bool const prevVimEnabled = config->vimEnabled();
                    config->setVimEnabled(true);
                    webView->runJavaScript(QStringLiteral("document.getElementById('user').value='';"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    int const vimProbesBefore = webView->vimProbeCountForTesting();
                    QKeyEvent fDown(QEvent::KeyPress, Qt::Key_F, Qt::NoModifier, QStringLiteral("f"));
                    QKeyEvent fUp(QEvent::KeyRelease, Qt::Key_F, Qt::NoModifier, QStringLiteral("f"));
                    QCoreApplication::sendEvent(quickWin, &fDown);
                    QCoreApplication::sendEvent(quickWin, &fUp);
                    bool const fTypedVerbatim = waitUntil([&]() {
                        return evalJson(QStringLiteral("JSON.stringify({v: document.getElementById('user').value})"))
                                   .value(QStringLiteral("v"))
                                   .toString()
                            == QStringLiteral("f");
                    }, 1500);
                    vimEditableShortCircuit = fTypedVerbatim
                        && (webView->vimProbeCountForTesting() == vimProbesBefore);
                    config->setVimEnabled(prevVimEnabled);

                    blurAndClosePopup();
                }
                reportStep(
                    QStringLiteral("5b.slow-page-inline-autofill-and-non-input-skip"),
                    nonInputSkippedProbe && slowMouse120Opened && lateMouseRejected
                        && slowTab150Opened && vimEditableShortCircuit,
                    QStringLiteral("nonInputDelta=%1 slow120=%2 lateRejected=%3 slowTab150=%4 vimSkip=%5")
                        .arg(nonInputProbesDelta)
                        .arg(slowMouse120Opened ? "true" : "false")
                        .arg(lateMouseRejected ? "true" : "false")
                        .arg(slowTab150Opened ? "true" : "false")
                        .arg(vimEditableShortCircuit ? "true" : "false"));

                // Step 5c (RAV-270): when 1Password says no, the pop-out shows the whole message, and "Try again"
                // asks 1Password again at once and keeps the answer on screen, whatever it is.
                {
                    QString const normalErr = mockBackend->listErr;
                    QString const message = Ravel::CredentialBackends::messageForProblem(
                        QStringLiteral("1password"), Ravel::CredentialBackends::ToolProblem::Refused);
                    auto const child = [&](char const* name) { return autofillPopup->findChild<QQuickItem*>(QLatin1String(name)); };
                    auto const shows = [&](QString const& text) {
                        return autofillPopup->property("visible").toBool() && !credMgr->indexing()
                            && autofillPopup->property("statusMessage").toString() == text;
                    };
                    auto const clickItem = [&](QQuickItem* item) {
                        QPointF const at = item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
                        QMouseEvent press(QEvent::MouseButtonPress, at, quickWin->mapToGlobal(at), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                        QMouseEvent release(QEvent::MouseButtonRelease, at, quickWin->mapToGlobal(at), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(quickWin, &press);
                        QCoreApplication::sendEvent(quickWin, &release);
                    };

                    bool shown = false;
                    bool whole = false;
                    QString size;
                    bool askedAgain = false;
                    bool stayedOpen = false;
                    bool recovered = false;
                    auto* text = child("autofillStatusText");
                    auto* button = child("autofillTryAgainButton");
                    auto* content = qvariant_cast<QQuickItem*>(autofillPopup->property("contentItem"));
                    if (webView && quickWin && text && button && content) {
                        mockBackend->listErr = message;
                        mockBackend->failList.store(true);
                        credMgr->refreshIndex();
                        waitUntil([&]() { return !credMgr->indexing(); }, 2000);

                        webView->forceActiveFocus();
                        QMetaObject::invokeMethod(webCanvas, "triggerManualAutofill");
                        shown = waitUntil([&]() {
                            return shows(message) && button->isVisible() && autofillPopup->property("opened").toBool();
                        }, 3000);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        double const buttonBottom = button->mapToItem(content, QPointF(0, button->height())).y();
                        whole = shown && !text->property("truncated").toBool() && text->height() >= text->implicitHeight()
                            && text->property("lineCount").toInt() > 1 && buttonBottom <= content->height();
                        size = QStringLiteral("%1 lines, %2 of %3 px, button ends at %4 of %5")
                                   .arg(text->property("lineCount").toInt()).arg(text->height()).arg(text->implicitHeight())
                                   .arg(buttonBottom).arg(content->height());
                        // RAVEL_AUTOFILL_SHOT_DIR=<dir> also saves a picture of it.
                        if (QString const shots = qEnvironmentVariable("RAVEL_AUTOFILL_SHOT_DIR"); shown && !shots.isEmpty())
                            quickWin->grabWindow().save(shots + QStringLiteral("/autofill-refused.png"));

                        int const before = mockBackend->listCalls.load();
                        clickItem(button);
                        askedAgain = waitUntil([&]() { return mockBackend->listCalls.load() == before + 1; }, 2000);
                        stayedOpen = waitUntil([&]() { return shows(message) && button->isVisible(); }, 2000);

                        mockBackend->failList.store(false);
                        waitUntil([&] { return autofillPopup->property("ready").toBool(); }, 1500);
                        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier); // the keyboard works too
                        QCoreApplication::sendEvent(quickWin, &enter);
                        recovered = waitUntil([&]() {
                            return autofillPopup->property("visible").toBool() && autofillPopup->property("entryCount").toInt() == 1;
                        }, 2000) && mockBackend->listCalls.load() == before + 2;
                    }
                    mockBackend->failList.store(false);
                    mockBackend->listErr = normalErr;
                    QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    reportStep(
                        QStringLiteral("5c.plain-message-and-try-again"),
                        shown && whole && askedAgain && stayedOpen && recovered,
                        QStringLiteral("shown=%1 whole=%2 (%6) askedAgain=%3 stayedOpen=%4 recovered=%5")
                            .arg(shown).arg(whole).arg(askedAgain).arg(stayedOpen).arg(recovered).arg(size));
                }

                // Step 6: Modern SPA form-less email-only, email+password, and open Shadow DOM login detection
                bool loadedSpa = false;
                bool spaStep1Detected = false;
                bool spaStep1FilledClean = false;
                bool spaStep2Detected = false;
                bool spaStep2FilledClean = false;
                bool spaShadowDetected = false;
                bool spaShadowFilledClean = false;
                if (webView) {
                    webView->setUsesWaylandSubsurfaceForTesting(false);
                    QObject::connect(webView, &Ravel::RavelWebViewItem::loadFinished, &connGuard, [&](QString const& u) {
                        if (u.contains(QStringLiteral("/autofill-spa")))
                            loadedSpa = true;
                    });
                    webView->loadUrl(spaUrl);
                    waitUntil([&]() { return loadedSpa && webView->title().contains(QStringLiteral("Ravel SPA Login")); }, 8000);
                }
                if (webView && loadedSpa) {
                    bool p1Done = false;
                    webView->probeAutofillField(true, [&](QVariantMap const& pctx) {
                        spaStep1Detected = pctx.value(QStringLiteral("eligible")).toBool()
                            && pctx.value(QStringLiteral("fieldKind")).toString() == QStringLiteral("username")
                            && pctx.value(QStringLiteral("hasUsernameField")).toBool();
                        p1Done = true;
                    });
                    waitUntil([&]() { return p1Done; }, 1500);

                    bool spaFill1Done = false;
                    QObject::connect(credMgr, &Ravel::CredentialManager::autofillSucceeded, &connGuard,
                        [&](int tid, QString const&, bool totpOnly) {
                            if (tid == tabId && !totpOnly)
                                spaFill1Done = true;
                        });
                    credMgr->fillCredential(tabId, loginOrigin, QStringLiteral("1password"), QStringLiteral("verify-login-1"), false, QStringLiteral("username"));
                    waitUntil([&]() { return spaFill1Done; }, 2000);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                    QJsonObject const s1 = evalJson(QStringLiteral(
                        "JSON.stringify({ email: document.getElementById('spa-email').value, search: document.getElementById('nav-search').value })"));
                    spaStep1FilledClean = s1.value(QStringLiteral("email")).toString() == testUser
                        && s1.value(QStringLiteral("search")).toString().isEmpty();

                    // Switch to form-less <label>Email</label><input type="text"> + <input type="password"> view
                    webView->runJavaScript(QStringLiteral("window.showStep2();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                    bool p2Done = false;
                    webView->probeAutofillField(true, [&](QVariantMap const& pctx) {
                        spaStep2Detected = pctx.value(QStringLiteral("eligible")).toBool()
                            && pctx.value(QStringLiteral("fieldKind")).toString() == QStringLiteral("username")
                            && pctx.value(QStringLiteral("hasUsernameField")).toBool()
                            && pctx.value(QStringLiteral("hasPasswordField")).toBool();
                        p2Done = true;
                    });
                    waitUntil([&]() { return p2Done; }, 1500);

                    spaFill1Done = false;
                    credMgr->fillCredential(tabId, loginOrigin, QStringLiteral("1password"), QStringLiteral("verify-login-1"), false, QStringLiteral("username"));
                    waitUntil([&]() { return spaFill1Done; }, 2000);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                    QJsonObject const s2 = evalJson(QStringLiteral(
                        "JSON.stringify({ u: document.getElementById('spa-u').value, p: document.getElementById('spa-p').value, search: document.getElementById('nav-search').value })"));
                    spaStep2FilledClean = s2.value(QStringLiteral("u")).toString() == testUser
                        && s2.value(QStringLiteral("p")).toString() == testPass
                        && s2.value(QStringLiteral("search")).toString().isEmpty();

                    // Switch to open Shadow DOM Web Component login view with focused shadow input
                    webView->runJavaScript(QStringLiteral("window.showShadowStep();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                    bool p3Done = false;
                    webView->probeAutofillField(false, [&](QVariantMap const& pctx) {
                        spaShadowDetected = pctx.value(QStringLiteral("eligible")).toBool()
                            && pctx.value(QStringLiteral("fieldKind")).toString() == QStringLiteral("username")
                            && pctx.value(QStringLiteral("hasUsernameField")).toBool()
                            && pctx.value(QStringLiteral("hasPasswordField")).toBool();
                        p3Done = true;
                    });
                    waitUntil([&]() { return p3Done; }, 1500);

                    spaFill1Done = false;
                    credMgr->fillCredential(tabId, loginOrigin, QStringLiteral("1password"), QStringLiteral("verify-login-1"), false, QStringLiteral("username"));
                    waitUntil([&]() { return spaFill1Done; }, 2000);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                    QJsonObject const s3 = evalJson(QStringLiteral(
                        "JSON.stringify({ u: document.getElementById('shadow-host').shadowRoot.getElementById('sh-u').value, p: document.getElementById('shadow-host').shadowRoot.getElementById('sh-p').value })"));
                    spaShadowFilledClean = s3.value(QStringLiteral("u")).toString() == testUser
                        && s3.value(QStringLiteral("p")).toString() == testPass;
                }
                reportStep(
                    QStringLiteral("6.spa-formless-and-shadow-login-detection"),
                    loadedSpa && spaStep1Detected && spaStep1FilledClean
                        && spaStep2Detected && spaStep2FilledClean
                        && spaShadowDetected && spaShadowFilledClean,
                    QStringLiteral("loaded=%1 step1=(%2,%3) step2=(%4,%5) shadow=(%6,%7)")
                        .arg(loadedSpa ? "true" : "false")
                        .arg(spaStep1Detected ? "det" : "FAIL")
                        .arg(spaStep1FilledClean ? "fill" : "FAIL")
                        .arg(spaStep2Detected ? "det" : "FAIL")
                        .arg(spaStep2FilledClean ? "fill" : "FAIL")
                        .arg(spaShadowDetected ? "det" : "FAIL")
                        .arg(spaShadowFilledClean ? "fill" : "FAIL"));

                // Step 7: SettingsPasswords.qml live index count (singular/plural) & lastIndexError reactivity
                bool settingsStatusSingularOk = false;
                bool settingsStatusErrorOk = false;
                bool settingsStatusPluralOk = false;
                QString stSingular, stError, stPlural;
                if (quickWin && quickWin->contentItem()) {
                    int const settingsTabId = tabMgr->openSettings(QStringLiteral("passwords"));
                    QQuickItem* statusLabel = nullptr;
                    waitUntil([&]() {
                        statusLabel = findVisualItem(quickWin->contentItem(), QStringLiteral("settingsText_credentialsStatus"));
                        return statusLabel != nullptr;
                    }, 3000);
                    if (statusLabel) {
                        waitUntil([&]() {
                            stSingular = statusLabel->property("text").toString();
                            return stSingular.contains(QStringLiteral("1 saved login indexed"));
                        }, 2000);
                        settingsStatusSingularOk = stSingular.contains(QStringLiteral("1Password ready"))
                            && stSingular.contains(QStringLiteral("1 saved login indexed"));

                        mockBackend->failList.store(true);
                        credMgr->refreshIndex();
                        waitUntil([&]() {
                            stError = statusLabel->property("text").toString();
                            return !credMgr->indexing() && stError.contains(QStringLiteral("Unlock 1Password to continue"));
                        }, 2000);
                        settingsStatusErrorOk = !stError.contains(QStringLiteral("1Password ready"))
                            && stError.contains(QStringLiteral("Unlock 1Password to continue"));

                        mockBackend->failList.store(false);
                        mockBackend->includeSecond.store(true);
                        credMgr->refreshIndex();
                        waitUntil([&]() {
                            stPlural = statusLabel->property("text").toString();
                            return !credMgr->indexing() && stPlural.contains(QStringLiteral("2 saved logins indexed"));
                        }, 2000);
                        settingsStatusPluralOk = stPlural.contains(QStringLiteral("1Password ready"))
                            && stPlural.contains(QStringLiteral("2 saved logins indexed"));
                    }
                    mockBackend->includeSecond.store(false);
                    if (settingsTabId >= 0)
                        tabMgr->closeTab(settingsTabId);
                    tabMgr->activateTab(tabId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                }
                reportStep(
                    QStringLiteral("7.settings-passwords-live-status"),
                    settingsStatusSingularOk && settingsStatusErrorOk && settingsStatusPluralOk,
                    QStringLiteral("singular='%1' error='%2' plural='%3'").arg(stSingular, stError, stPlural));

                // Step 8: Navigation-race abort (post-commit AND M1 pre-commit pending-navigation race) + plain HTTP refusal
                bool loadedOther = false;
                if (webView) {
                    webView->setUsesWaylandSubsurfaceForTesting(false);
                    QObject::connect(webView, &Ravel::RavelWebViewItem::loadFinished, &connGuard, [&](QString const& u) {
                        if (u.contains(QStringLiteral("/autofill-other")))
                            loadedOther = true;
                    });
                    webView->loadUrl(otherUrl);
                    waitUntil([&]() { return loadedOther && webView->title().contains(QStringLiteral("Other Origin Page")); }, 8000);
                }
                bool raceAborted = false;
                QObject::connect(credMgr, &Ravel::CredentialManager::autofillAborted, &connGuard,
                    [&](int tid, QString const&) {
                        if (tid == tabId)
                            raceAborted = true;
                    });
                credMgr->fillCredential(tabId, loginOrigin, QStringLiteral("1password"), QStringLiteral("verify-login-1"), false, QStringLiteral("username"));
                waitUntil([&]() { return raceAborted; }, 3000);

                // M1 pre-commit pending-navigation race: simulate loadUrl(loginUrl) updating m_url
                // BEFORE the old otherOrigin document is replaced in WebContent!
                bool pendingRaceBlockedInDom = false;
                bool pendingProbeRefused = false;
                if (webView && loadedOther) {
                    webView->setPendingUrlForNavigationRaceTesting(loginUrl);
                    bool probeDone = false;
                    webView->probeAutofillField(true, [&](QVariantMap const& pctx) {
                        pendingProbeRefused = !pctx.value(QStringLiteral("eligible")).toBool();
                        probeDone = true;
                    }, 200);
                    waitUntil([&]() { return probeDone; }, 1000);

                    // Even if fillCredential reaches WebContent while m_url == loginUrl, atomic
                    // location.origin !== p.origin inside buildSafeFillScript MUST refuse DOM writes!
                    credMgr->fillCredential(tabId, loginOrigin, QStringLiteral("1password"), QStringLiteral("verify-login-1"), false, QStringLiteral("username"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 120);
                    QThread::msleep(60);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                    QJsonObject const afterPendingRace = evalJson(QStringLiteral(
                        "JSON.stringify({ u: document.getElementById('other-user').value, p: document.getElementById('other-pass').value })"));
                    pendingRaceBlockedInDom = afterPendingRace.value(QStringLiteral("u")).toString().isEmpty()
                        && afterPendingRace.value(QStringLiteral("p")).toString().isEmpty();
                    webView->setPendingUrlForNavigationRaceTesting(otherUrl);
                }

                QJsonObject const otherFields = evalJson(QStringLiteral(
                    "JSON.stringify({ u: document.getElementById('other-user').value, p: document.getElementById('other-pass').value })"));
                bool const otherStillEmpty = otherFields.value(QStringLiteral("u")).toString().isEmpty()
                    && otherFields.value(QStringLiteral("p")).toString().isEmpty();

                bool const plainHttpRefused = !Ravel::CredentialMatcher::isOriginEligible(QStringLiteral("http://example.com/login"))
                    && !Ravel::CredentialMatcher::isOriginEligible(QStringLiteral("file:///tmp/login.html"));
                bool httpQueryEmpty = false;
                QObject::connect(credMgr, &Ravel::CredentialManager::originQueryReady, &connGuard,
                    [&](int tid, QString const& orig, QVariantList const& entries, QString const&) {
                        if (tid == 9999)
                            httpQueryEmpty = orig.isEmpty() && entries.isEmpty();
                    });
                credMgr->queryForOrigin(QStringLiteral("http://example.com/login"), 9999);
                waitUntil([&]() { return httpQueryEmpty; }, 1000);

                reportStep(
                    QStringLiteral("8.navigation-race-and-http-refusal"),
                    loadedOther && raceAborted && pendingProbeRefused && pendingRaceBlockedInDom && otherStillEmpty && plainHttpRefused && httpQueryEmpty,
                    QStringLiteral("loadedOther=%1 aborted=%2 pendingProbeRefused=%3 pendingDomBlocked=%4 httpRefused=%5")
                        .arg(loadedOther ? "true" : "false")
                        .arg(raceAborted ? "true" : "false")
                        .arg(pendingProbeRefused ? "true" : "false")
                        .arg(pendingRaceBlockedInDom ? "true" : "false")
                        .arg((plainHttpRefused && httpQueryEmpty) ? "true" : "false"));

                // Steps 10 to 18 (RAV-316): login boxes in frames, made late, behind redirects, in a slept tab.
                if (auto* window = qobject_cast<QQuickWindow*>(rootObj)) {
                    LoginFrameVerify { *tabMgr, *credMgr, *config, *window, *autofillPopup, *actionToast, reportStep }.run();
                } else {
                    reportStep(QStringLiteral("10.login-sites"), false, QStringLiteral("no window"));
                }

                // Step 9: ZERO secret strings on disk (session.json, config.toml, site-prefs.json) or logs,
                //         ZERO QML warnings, ZERO touches to real ~/.config/ravel or $XDG_RUNTIME_DIR/ravel
                tabMgr->setSessionPathForTesting(verifySandboxSessionPath);
                tabMgr->saveSessionNow();
                config->flushPendingWrites();
                credMgr->clearTestingOverrides();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                QStringList const secrets = QStringList { testPass, testPass2, testTotp } + LoginFrameVerify::secrets();
                auto holdsSecret = [&secrets](auto const& text, auto const& as) {
                    return std::any_of(secrets.begin(), secrets.end(), [&](QString const& secret) { return text.contains(as(secret)); });
                };
                bool secretOnDisk = false;
                QDirIterator dirIt(verifyConfigSandboxDir->path(), QDir::Files, QDirIterator::Subdirectories);
                while (dirIt.hasNext()) {
                    QFile f(dirIt.next());
                    if (f.open(QIODevice::ReadOnly)) {
                        QByteArray const data = f.readAll();
                        if (holdsSecret(data, [](QString const& secret) { return secret.toUtf8(); }))
                            secretOnDisk = true;
                    }
                }
                bool secretInLogs = false;
                {
                    QMutexLocker lock(&s_logMutex);
                    for (QString const& line : s_capturedLogs) {
                        if (holdsSecret(line, [](QString const& secret) { return secret; }))
                            secretInLogs = true;
                    }
                }
                restoreMsgHandler();

                bool const cfgUntouched = ctx.snapshots.ravelConfigDir.isUntouched();
                bool const runtimeUntouched = ctx.snapshots.ravelRuntimeDir.isUntouched();
                bool const step9Ok = !secretOnDisk && !secretInLogs && qmlWarnings.isEmpty() && cfgUntouched && runtimeUntouched;
                reportStep(
                    QStringLiteral("9.zero-secrets-logs-warnings-isolation"),
                    step9Ok,
                    QStringLiteral("diskClean=%1 logsClean=%2 qmlWarnings=%3 cfgUntouched=%4 rtUntouched=%5")
                        .arg(!secretOnDisk ? "true" : "false")
                        .arg(!secretInLogs ? "true" : "false")
                        .arg(qmlWarnings.size())
                        .arg(cfgUntouched ? "true" : "false")
                        .arg(runtimeUntouched ? "true" : "false"));

                if (afFailures > 0) {
                    std::cerr << "ravel-shell: verify-autofill FAILED (" << afFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-autofill OK (" << afChecks << "/" << afChecks << " checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
