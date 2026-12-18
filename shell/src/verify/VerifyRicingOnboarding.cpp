#include "boosts/BoostsManager.h"
#include "config/OnboardingManager.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"
#include "vim/VimHintController.h"

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLatin1Char>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVariant>
#include <QVariantMap>
#include <QWheelEvent>

#include <functional>
#include <iostream>
#include <netinet/in.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

// End-to-end RAV-12 offscreen verification (`--verify-ricing-onboarding`):
// 1. Boost CSS load + live hot-reload + domain disable removal
// 2. Boost JS opt-in (allow_js=false blocks, allow_js=true runs once on http://) & scheme safety
// 3. Vim link hints `f` + editable element guard + button click
// 4. Vim background-tab hints `F` + http:// open + javascript: refusal
// 5. Onboarding Wizard 5-step flow & read-only config.toml tolerance
// 6. Zero QML warnings & live user config/state untouched
bool runVerifyRicingOnboarding(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto const& verifySandboxThemePath = ctx.verifySandboxThemePath;
        auto const& realUserRavelConfigDir = ctx.snapshots.realUserRavelConfigDir;
        auto const& realUserRavelExistedBefore = ctx.snapshots.realUserRavelExistedBefore;
        auto const& realUserRavelMtimeBefore = ctx.snapshots.realUserRavelMtimeBefore;
        auto const& realUserRavelStateDir = ctx.snapshots.realUserRavelStateDir;
        auto const& realUserStateExistedBefore = ctx.snapshots.realUserStateExistedBefore;
        auto const& realUserStateMtimeBefore = ctx.snapshots.realUserStateMtimeBefore;
                int ricingFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-ricing-onboarding [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString()))
                              << '\n' << std::flush;
                    if (!ok)
                        ++ricingFailures;
                };

                auto waitUntil = [](std::function<bool()> const& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        if (pred())
                            return true;
                        QThread::msleep(10);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                    return pred();
                };

                auto evalJsSync = [&](Ravel::RavelWebViewItem* view, QString const& script, int timeoutMs = 4000) -> QString {
                    if (!view)
                        return {};
                    bool done = false;
                    QString out;
                    view->evaluateJavaScript(script, [&](QString const& res) {
                        out = res;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, timeoutMs);
                    return out;
                };

                auto* rootObj = engine.rootObjects().first();
                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* wizardObj = rootObj->findChild<QObject*>(QStringLiteral("onboardingWizard"));
                auto* boostsMgr = Ravel::BoostsManager::instance();
                auto* vimCtrl = Ravel::VimHintController::instance();
                auto* onboardMgr = Ravel::OnboardingManager::instance();

                if (!tabMgr || !wizardObj || !boostsMgr || !vimCtrl || !onboardMgr || !verifyConfigSandboxDir) {
                    std::cerr << "ravel-shell: verify-ricing-onboarding FAILED: missing shell components or sandbox\n";
                    QCoreApplication::exit(1);
                    return;
                }

                Ravel::LoopbackVerifyHttpServer ricingServer;
                if (!ricingServer.start(INADDR_LOOPBACK) || ricingServer.port() == 0) {
                    std::cerr << "ravel-shell: verify-ricing-onboarding FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(ricingServer.port());
                QString const boostUrl = baseUrl + QStringLiteral("/ricing-boost");
                QString const vimUrl = baseUrl + QStringLiteral("/ricing-vim");
                QString const boostsDir = verifyConfigSandboxDir->filePath(QStringLiteral("config/ravel/boosts"));
                QDir().mkpath(boostsDir);
                QString const cssPath = boostsDir + QStringLiteral("/127.0.0.1.css");
                QString const jsPath = boostsDir + QStringLiteral("/127.0.0.1.js");

                auto writeTextFile = [](QString const& path, QByteArray const& data) {
                    QDir().mkpath(QFileInfo(path).absolutePath());
                    QFile f(path);
                    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        f.write(data);
                        f.flush();
                        f.close();
                    }
                };

                // Check 1: Boost CSS load + live hot-reload + domain disable removal
                writeTextFile(cssPath, "body { background-color: rgb(12, 34, 56) !important; }\n");
                boostsMgr->setBoostsDirForTesting(boostsDir, /*watchDir=*/true);

                int const boostTabId = tabMgr->createTab(boostUrl, true, -1, true);
                Ravel::RavelWebViewItem* boostView = nullptr;
                waitUntil([&]() {
                    boostView = tabMgr->webViewForTab(boostTabId);
                    return boostView && boostView->url().contains(QStringLiteral("/ricing-boost")) && !boostView->isLoading();
                }, 8000);

                QString bgInitial;
                bool const initialCssOk = waitUntil([&]() {
                    bgInitial = evalJsSync(
                        boostView,
                        QStringLiteral("(() => { const s = document.getElementById('ravel-boost-css'); return (s ? 'HAS:' : 'NO:') + getComputedStyle(document.body).backgroundColor; })()"),
                        1500);
                    return bgInitial.startsWith(QStringLiteral("HAS:")) && bgInitial.contains(QStringLiteral("12, 34, 56"));
                }, 4000);

                // Live hot-reload: edit CSS file on disk without refreshing page
                writeTextFile(cssPath, "body { background-color: rgb(78, 90, 123) !important; }\n");
                QString bgHotReload;
                bool const hotReloadOk = waitUntil([&]() {
                    bgHotReload = evalJsSync(
                        boostView,
                        QStringLiteral("getComputedStyle(document.body).backgroundColor"),
                        1500);
                    return bgHotReload.contains(QStringLiteral("78, 90, 123"));
                }, 4000);

                // Disable domain: <style id="ravel-boost-css"> immediately removed
                boostsMgr->setDomainEnabled(QStringLiteral("127.0.0.1"), false);
                QString afterDisable;
                bool const disableRemovedOk = waitUntil([&]() {
                    afterDisable = evalJsSync(
                        boostView,
                        QStringLiteral("(() => { const s = document.getElementById('ravel-boost-css'); return (s ? 'HAS:' : 'NONE:') + getComputedStyle(document.body).backgroundColor; })()"),
                        1500);
                    return afterDisable.startsWith(QStringLiteral("NONE:")) && afterDisable.contains(QStringLiteral("200, 200, 200"));
                }, 4000);
                boostsMgr->setDomainEnabled(QStringLiteral("127.0.0.1"), true);

                // S3 regression: navigating from a boosted domain (127.0.0.1) to a non-boosted domain
                // (localhost) must leave zero stale #ravel-boost-css behind!
                QString const unboostedUrl = QStringLiteral("http://localhost:%1/ricing-boost").arg(ricingServer.port());
                quint64 const genBeforeNav = boostView ? boostView->navigationGeneration() : 0;
                if (boostView)
                    boostView->loadUrl(unboostedUrl);
                waitUntil([&]() {
                    return boostView && boostView->navigationGeneration() > genBeforeNav
                        && boostView->url().contains(QStringLiteral("localhost"))
                        && !boostView->isLoading();
                }, 6000);
                QString unboostedState;
                bool const unboostedCleanOk = waitUntil([&]() {
                    unboostedState = evalJsSync(
                        boostView,
                        QStringLiteral("(() => { const s = document.getElementById('ravel-boost-css'); return (s ? 'HAS:' : 'NONE:') + getComputedStyle(document.body).backgroundColor; })()"),
                        1500);
                    return unboostedState.startsWith(QStringLiteral("NONE:")) && unboostedState.contains(QStringLiteral("200, 200, 200"));
                }, 4000);

                // Navigate back to 127.0.0.1 for Check 2
                quint64 const genBeforeBack = boostView ? boostView->navigationGeneration() : 0;
                if (boostView)
                    boostView->loadUrl(boostUrl);
                waitUntil([&]() {
                    return boostView && boostView->navigationGeneration() > genBeforeBack
                        && boostView->url().contains(QStringLiteral("127.0.0.1"))
                        && !boostView->isLoading();
                }, 6000);

                reportStep(
                    QStringLiteral("1.boost-css-hot-reload"),
                    initialCssOk && hotReloadOk && disableRemovedOk && unboostedCleanOk,
                    QStringLiteral("init=%1 hot=%2 disabled=%3 unboosted=%4").arg(bgInitial, bgHotReload, afterDisable, unboostedState));

                // Check 2: Boost JS opt-in & scheme safety
                writeTextFile(jsPath, "window.__ravelBoostJsRuns = (window.__ravelBoostJsRuns || 0) + 1;\n");
                boostsMgr->reload();
                bool const allowJsDefaultFalse = !config->boostsAllowJs();

                // Reload with allow_js=false -> JS must NOT run
                quint64 const genBeforeOff = boostView ? boostView->navigationGeneration() : 0;
                if (boostView)
                    boostView->reload();
                waitUntil([&]() {
                    return boostView && boostView->navigationGeneration() > genBeforeOff && !boostView->isLoading();
                }, 6000);
                waitUntil([]() { return false; }, 150);
                QString const jsCountWhenOff = evalJsSync(
                    boostView,
                    QStringLiteral("String(window.__ravelBoostJsRuns || 0)"));

                // Enable allow_js=true -> reload -> JS runs once on http://
                config->setBoostsAllowJs(true);
                quint64 const genBeforeOn = boostView ? boostView->navigationGeneration() : 0;
                if (boostView)
                    boostView->reload();
                waitUntil([&]() {
                    return boostView && boostView->navigationGeneration() > genBeforeOn && !boostView->isLoading();
                }, 6000);
                QString jsCountWhenOn;
                bool const jsRanOnce = waitUntil([&]() {
                    jsCountWhenOn = evalJsSync(
                        boostView,
                        QStringLiteral("String(window.__ravelBoostJsRuns || 0)"),
                        1500);
                    return jsCountWhenOn == QStringLiteral("1");
                }, 4000);

                // Verify internal & about:blank schemes are strictly refused
                bool const schemeSafe = !Ravel::BoostsManager::isWebBoostEligibleUrl(QStringLiteral("ravel://settings"))
                    && !Ravel::BoostsManager::isWebBoostEligibleUrl(QStringLiteral("about:blank"))
                    && !Ravel::BoostsManager::isWebBoostEligibleUrl(QStringLiteral("file:///etc/passwd"))
                    && boostsMgr->combinedJsForUrl(QStringLiteral("ravel://settings")).isEmpty()
                    && boostsMgr->combinedJsForUrl(QStringLiteral("about:blank")).isEmpty();
                int const settingsTabId = tabMgr->openSettings(QStringLiteral("appearance"));
                waitUntil([&]() { return tabMgr->activeTabId() == settingsTabId; }, 1500);
                bool const settingsNoWebView = (tabMgr->webViewForTab(settingsTabId) == nullptr);
                tabMgr->closeTab(settingsTabId);
                config->setBoostsAllowJs(false);

                reportStep(
                    QStringLiteral("2.boost-js-opt-in-scheme-safety"),
                    allowJsDefaultFalse && jsCountWhenOff == QStringLiteral("0") && jsRanOnce && schemeSafe && settingsNoWebView,
                    QStringLiteral("defaultOff=%1 offRuns=%2 onRuns=%3 schemeSafe=%4")
                        .arg(allowJsDefaultFalse ? "true" : "false", jsCountWhenOff, jsCountWhenOn, schemeSafe ? "true" : "false"));

                // Check 3: Vim link hints `f` + editable guard + button activation
                int const vimTabId = tabMgr->createTab(vimUrl, true, -1, true);
                Ravel::RavelWebViewItem* vimView = nullptr;
                waitUntil([&]() {
                    vimView = tabMgr->webViewForTab(vimTabId);
                    return vimView && vimView->url().contains(QStringLiteral("/ricing-vim")) && !vimView->isLoading() && vimView->hasFrame();
                }, 8000);

                if (vimView)
                    vimView->forceActiveFocus();

                // Focus <input id="vim-search"> and send 'f' -> hints MUST NOT open, 'f' enters input
                evalJsSync(vimView, QStringLiteral("(() => { const el = document.getElementById('vim-search'); el.value = ''; el.focus(); return 'ok'; })()"));
                if (vimView) {
                    QKeyEvent pressF(QEvent::KeyPress, Qt::Key_F, Qt::NoModifier, QStringLiteral("f"));
                    QKeyEvent releaseF(QEvent::KeyRelease, Qt::Key_F, Qt::NoModifier, QStringLiteral("f"));
                    QCoreApplication::sendEvent(vimView, &pressF);
                    QCoreApplication::sendEvent(vimView, &releaseF);
                }
                QString inputValAfterF;
                bool const editableGuardOk = waitUntil([&]() {
                    inputValAfterF = evalJsSync(vimView, QStringLiteral("document.getElementById('vim-search').value"), 1000);
                    return !vimCtrl->isActive() && inputValAfterF == QStringLiteral("f");
                }, 3000) && !vimCtrl->isActive();

                // M1 regression: typing "offx" inside an <input> inside an <iframe> must NOT open hints
                // and must deliver the full "offx" text cleanly into the iframe input!
                QString iframeClickCoords;
                bool const iframeReady = waitUntil([&]() {
                    iframeClickCoords = evalJsSync(
                        vimView,
                        QStringLiteral("(() => { const fr = document.getElementById('vim-iframe'); const inp = fr && fr.contentDocument && fr.contentDocument.getElementById('iframe-input'); if (!inp) return ''; inp.value = ''; const r = fr.getBoundingClientRect(); if (r.width < 10 || r.height < 10) return ''; return Math.round(r.left + 36) + ',' + Math.round(r.top + 24); })()"),
                        1000);
                    return iframeClickCoords.contains(QLatin1Char(','));
                }, 4000);
                if (vimView && iframeReady) {
                    QStringList const xy = iframeClickCoords.split(QLatin1Char(','));
                    qreal const cx = xy.at(0).toDouble();
                    qreal const cy = xy.at(1).toDouble();
                    vimView->sendSyntheticClickForTesting(cx, cy);
                    waitUntil([&]() {
                        QString const activeTag = evalJsSync(
                            vimView,
                            QStringLiteral("(() => { const fr = document.getElementById('vim-iframe'); const inp = fr && fr.contentDocument && fr.contentDocument.getElementById('iframe-input'); return (document.activeElement ? document.activeElement.tagName : '') + ':' + (fr && fr.contentDocument && fr.contentDocument.activeElement === inp ? 'INP' : 'NO'); })()"),
                            1000);
                        return activeTag == QStringLiteral("IFRAME:INP");
                    }, 2000);
                    QString const word = QStringLiteral("offx");
                    for (QChar const ch : word) {
                        Qt::Key const k = static_cast<Qt::Key>(Qt::Key_A + (ch.toLatin1() - 'a'));
                        QKeyEvent kp(QEvent::KeyPress, k, Qt::NoModifier, QString(ch));
                        QKeyEvent kr(QEvent::KeyRelease, k, Qt::NoModifier, QString(ch));
                        QCoreApplication::sendEvent(vimView, &kp);
                        QCoreApplication::sendEvent(vimView, &kr);
                    }
                }
                QString iframeInputVal;
                bool const iframeGuardOk = iframeReady && waitUntil([&]() {
                    iframeInputVal = evalJsSync(
                        vimView,
                        QStringLiteral("(() => { const fr = document.getElementById('vim-iframe'); const inp = fr && fr.contentDocument && fr.contentDocument.getElementById('iframe-input'); return inp ? inp.value : ''; })()"),
                        1000);
                    return !vimCtrl->isActive() && iframeInputVal == QStringLiteral("offx");
                }, 3000) && !vimCtrl->isActive();

                // Blur iframe & input, press 'f' -> hints open, test S2 wheel dismiss, then re-open & click button!
                evalJsSync(vimView, QStringLiteral("(() => { const fr = document.getElementById('vim-iframe'); if (fr && fr.contentDocument && fr.contentDocument.activeElement) fr.contentDocument.activeElement.blur(); if (document.activeElement) document.activeElement.blur(); window.__vimBtnClicked = false; return 'ok'; })()"));
                if (vimView) {
                    QKeyEvent pressF(QEvent::KeyPress, Qt::Key_F, Qt::NoModifier, QStringLiteral("f"));
                    QKeyEvent releaseF(QEvent::KeyRelease, Qt::Key_F, Qt::NoModifier, QStringLiteral("f"));
                    QCoreApplication::sendEvent(vimView, &pressF);
                    QCoreApplication::sendEvent(vimView, &releaseF);
                }
                bool const hintsOpenedForWheel = waitUntil([&]() { return vimCtrl->isActive() && vimCtrl->totalHintCount() >= 3; }, 4000);
                if (vimView && hintsOpenedForWheel) {
                    QWheelEvent wheelEvt(
                        QPointF(50, 50),
                        QPointF(50, 50),
                        QPoint(0, -120),
                        QPoint(0, -120),
                        Qt::NoButton,
                        Qt::NoModifier,
                        Qt::NoScrollPhase,
                        false);
                    QCoreApplication::sendEvent(vimView, &wheelEvt);
                }
                bool const wheelDismissedOk = hintsOpenedForWheel && !vimCtrl->isActive();

                if (vimView) {
                    QKeyEvent pressF(QEvent::KeyPress, Qt::Key_F, Qt::NoModifier, QStringLiteral("f"));
                    QKeyEvent releaseF(QEvent::KeyRelease, Qt::Key_F, Qt::NoModifier, QStringLiteral("f"));
                    QCoreApplication::sendEvent(vimView, &pressF);
                    QCoreApplication::sendEvent(vimView, &releaseF);
                }
                bool const hintsOpenedF = waitUntil([&]() { return vimCtrl->isActive() && vimCtrl->totalHintCount() >= 3; }, 4000);

                QString btnLabel;
                if (hintsOpenedF) {
                    // Find non-editable target with empty href (our <button id="vim-btn">)
                    for (QVariant const& v : vimCtrl->visibleHints()) {
                        QVariantMap const m = v.toMap();
                        if (!m.value(QStringLiteral("isEditable")).toBool()
                            && m.value(QStringLiteral("href")).toString().isEmpty()) {
                            btnLabel = m.value(QStringLiteral("label")).toString();
                            break;
                        }
                    }
                    for (QChar const ch : btnLabel) {
                        Qt::Key const k = static_cast<Qt::Key>(Qt::Key_A + (ch.toLatin1() - 'a'));
                        QKeyEvent kp(QEvent::KeyPress, k, Qt::NoModifier, QString(ch));
                        QKeyEvent kr(QEvent::KeyRelease, k, Qt::NoModifier, QString(ch));
                        QCoreApplication::sendEvent(vimView, &kp);
                        QCoreApplication::sendEvent(vimView, &kr);
                    }
                }
                QString btnClickedStr;
                bool const btnClickedOk = !btnLabel.isEmpty()
                    && waitUntil([&]() {
                        btnClickedStr = evalJsSync(vimView, QStringLiteral("String(Boolean(window.__vimBtnClicked))"), 1000);
                        return !vimCtrl->isActive() && btnClickedStr == QStringLiteral("true");
                    }, 3000);

                reportStep(
                    QStringLiteral("3.vim-hints-f-and-editable-guard"),
                    editableGuardOk && iframeGuardOk && wheelDismissedOk && hintsOpenedF && btnClickedOk,
                    QStringLiteral("inputVal='%1' iframeVal='%2' wheelDismiss=%3 opened=%4 btnLabel='%5' clicked=%6")
                        .arg(inputValAfterF, iframeInputVal, wheelDismissedOk ? "true" : "false", hintsOpenedF ? "true" : "false", btnLabel, btnClickedStr));

                // Check 4: Vim background-tab hints `F` + N2 navigable-link filtering + URL safety
                int const tabCountBeforeF = tabMgr->rowCount();
                int const activeTabBeforeF = tabMgr->activeTabId();
                if (vimView) {
                    QKeyEvent pressShiftF(QEvent::KeyPress, Qt::Key_F, Qt::ShiftModifier, QStringLiteral("F"));
                    QKeyEvent releaseShiftF(QEvent::KeyRelease, Qt::Key_F, Qt::ShiftModifier, QStringLiteral("F"));
                    QCoreApplication::sendEvent(vimView, &pressShiftF);
                    QCoreApplication::sendEvent(vimView, &releaseShiftF);
                }
                bool const hintsOpenedBg = waitUntil([&]() {
                    return vimCtrl->isActive() && vimCtrl->backgroundMode() && vimCtrl->totalHintCount() >= 1;
                }, 4000);

                QString httpLinkLabel;
                bool onlyNavigableLinksHinted = hintsOpenedBg && (vimCtrl->totalHintCount() == 1);
                if (hintsOpenedBg) {
                    for (QVariant const& v : vimCtrl->visibleHints()) {
                        QVariantMap const m = v.toMap();
                        QString const href = m.value(QStringLiteral("href")).toString();
                        if (!Ravel::TabManager::isWebNavigableUrl(href))
                            onlyNavigableLinksHinted = false;
                        if (href.contains(QStringLiteral("/ricing-dest")))
                            httpLinkLabel = m.value(QStringLiteral("label")).toString();
                    }
                    for (QChar const ch : httpLinkLabel) {
                        Qt::Key const k = static_cast<Qt::Key>(Qt::Key_A + (ch.toLatin1() - 'a'));
                        QKeyEvent kp(QEvent::KeyPress, k, Qt::NoModifier, QString(ch));
                        QKeyEvent kr(QEvent::KeyRelease, k, Qt::NoModifier, QString(ch));
                        QCoreApplication::sendEvent(vimView, &kp);
                        QCoreApplication::sendEvent(vimView, &kr);
                    }
                }
                bool const bgOpenedOk = !httpLinkLabel.isEmpty()
                    && waitUntil([&]() { return !vimCtrl->isActive() && tabMgr->rowCount() == tabCountBeforeF + 1; }, 3000)
                    && tabMgr->activeTabId() == activeTabBeforeF;

                bool bgTabHasDestUrl = false;
                for (int i = 0; i < tabMgr->rowCount(); ++i) {
                    if (auto const* t = tabMgr->tabAt(i); t && (t->url.contains(QStringLiteral("/ricing-dest")) || t->initialUrl.contains(QStringLiteral("/ricing-dest")))) {
                        bgTabHasDestUrl = true;
                        break;
                    }
                }

                QString const jsLinkRan = evalJsSync(vimView, QStringLiteral("String(Boolean(window.__vimJsLinkRan))"));
                bool const jsNeverRan = (jsLinkRan == QStringLiteral("false"));

                reportStep(
                    QStringLiteral("4.vim-hints-shift-f-url-safety"),
                    hintsOpenedBg && onlyNavigableLinksHinted && bgOpenedOk && bgTabHasDestUrl && jsNeverRan,
                    QStringLiteral("bgHintCount=%1 onlyNav=%2 httpLabel='%3' bgOpened=%4 jsRan=%5")
                        .arg(QString::number(onlyNavigableLinksHinted ? 1 : 0),
                            onlyNavigableLinksHinted ? "true" : "false",
                            httpLinkLabel,
                            (bgOpenedOk && bgTabHasDestUrl) ? "true" : "false",
                            jsLinkRan));

                // Check 5: Onboarding Wizard 5-step flow & read-only config tolerance
                QString const roStoreFile = verifyConfigSandboxDir->filePath(QStringLiteral("nix-store/ro-config.toml"));
                writeTextFile(roStoreFile, "[theme]\nmode = \"dark\"\n");
                ::chmod(QFile::encodeName(roStoreFile).constData(), 0444);
                QString const roCfgLink = verifyConfigSandboxDir->filePath(QStringLiteral("ro-profile/config.toml"));
                QDir().mkpath(QFileInfo(roCfgLink).absolutePath());
                QFile::remove(roCfgLink);
                bool const roLinkCreated = QFile::link(roStoreFile, roCfgLink);

                QString const onboardStatePath = verifyConfigSandboxDir->filePath(QStringLiteral("state/ravel/onboarding.json"));
                QString const onboardSessionPath = verifyConfigSandboxDir->filePath(QStringLiteral("ro-profile/session.json"));
                QFile::remove(onboardStatePath);
                QString const fakeBinDir = verifyConfigSandboxDir->filePath(QStringLiteral("fake-bin"));
                writeTextFile(fakeBinDir + QStringLiteral("/fuzzel"), "#!/bin/sh\nexit 0\n");
                writeTextFile(fakeBinDir + QStringLiteral("/dmenu"), "#!/bin/sh\nexit 0\n");
                ::chmod(QFile::encodeName(fakeBinDir + QStringLiteral("/fuzzel")).constData(), 0755);
                ::chmod(QFile::encodeName(fakeBinDir + QStringLiteral("/dmenu")).constData(), 0755);

                config->loadFromPaths(roCfgLink, verifySandboxThemePath, false);
                config->setPersistenceEnabled(true);
                bool const configIsReadOnly = config->readOnlyConfig();

                onboardMgr->setPathsForTesting(onboardStatePath, roCfgLink, onboardSessionPath);
                onboardMgr->setPathDirsForTesting({ fakeBinDir });
                onboardMgr->openWizard();
                bool const wizardOpened = waitUntil([&]() {
                    return onboardMgr->isOpen() && wizardObj->property("visible").toBool();
                }, 2000);

                bool steppedAllFive = wizardOpened && wizardObj->property("currentStep").toInt() == 0;
                for (int expectedStep = 1; expectedStep <= 4 && steppedAllFive; ++expectedStep) {
                    QMetaObject::invokeMethod(wizardObj, "nextStep");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    if (wizardObj->property("currentStep").toInt() != expectedStep)
                        steppedAllFive = false;
                }
                if (steppedAllFive)
                    QMetaObject::invokeMethod(wizardObj, "finishWizard");
                bool const wizardClosed = waitUntil([&]() {
                    return !onboardMgr->isOpen() && !wizardObj->property("visible").toBool();
                }, 2000);

                QFile stateFile(onboardStatePath);
                bool stateJsonOk = false;
                if (stateFile.open(QIODevice::ReadOnly)) {
                    QJsonDocument const sdoc = QJsonDocument::fromJson(stateFile.readAll());
                    stateFile.close();
                    stateJsonOk = sdoc.isObject()
                        && sdoc.object().value(QStringLiteral("completed")).toBool(false)
                        && sdoc.object().value(QStringLiteral("version")).toInt(0) == 1;
                }
                // Confirm second launch does NOT re-open wizard even when config.toml is absent
                QString const freshMissingCfg = verifyConfigSandboxDir->filePath(QStringLiteral("fresh-profile/config.toml"));
                onboardMgr->setPathsForTesting(onboardStatePath, freshMissingCfg, onboardSessionPath);
                bool const secondLaunchSkips = onboardMgr->isCompleted() && !onboardMgr->shouldAutoShow();

                reportStep(
                    QStringLiteral("5.onboarding-5-step-readonly-config"),
                    roLinkCreated && configIsReadOnly && steppedAllFive && wizardClosed && stateJsonOk && secondLaunchSkips,
                    QStringLiteral("readOnly=%1 stepped5=%2 closed=%3 stateJson=%4 skip2nd=%5")
                        .arg(configIsReadOnly ? "true" : "false",
                            steppedAllFive ? "true" : "false",
                            wizardClosed ? "true" : "false",
                            stateJsonOk ? "true" : "false",
                            secondLaunchSkips ? "true" : "false"));

                // Check 6: Zero QML warnings & live user config/state untouched
                QFileInfo const realCfgAfter(realUserRavelConfigDir);
                bool const cfgUntouched = (realCfgAfter.exists() == realUserRavelExistedBefore)
                    && (!realUserRavelExistedBefore || realCfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);
                QFileInfo const realStateAfter(realUserRavelStateDir);
                bool const stateUntouched = (realStateAfter.exists() == realUserStateExistedBefore)
                    && (!realUserStateExistedBefore || realStateAfter.lastModified().toMSecsSinceEpoch() == realUserStateMtimeBefore);
                bool const zeroWarnings = qmlWarnings.isEmpty();

                reportStep(
                    QStringLiteral("6.zero-warnings-and-isolation"),
                    zeroWarnings && cfgUntouched && stateUntouched,
                    QStringLiteral("qmlWarnings=%1 cfgUntouched=%2 stateUntouched=%3")
                        .arg(qmlWarnings.size())
                        .arg(cfgUntouched ? "true" : "false", stateUntouched ? "true" : "false"));

                ricingServer.stop();
                boostsMgr->clearTestingOverrides();
                onboardMgr->clearTestingOverrides();

                if (ricingFailures > 0) {
                    std::cerr << "ravel-shell: verify-ricing-onboarding FAILED (" << ricingFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-ricing-onboarding OK (6/6 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
