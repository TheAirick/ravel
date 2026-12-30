#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/DownloadsManager.h"
#include "model/HistoryStore.h"
#include "model/SitePrefsStore.h"
#include "model/TabManager.h"
#include "palette/PaletteProvider.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"
#include "verify/VerifyHelpers.h"

#include <QApplication>
#include <QByteArray>
#include <QClipboard>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIODevice>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QString>
#include <QTemporaryDir>
#include <QStringLiteral>
#include <QThread>
#include <QTimer>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>

#include <cmath>
#include <iostream>

namespace Ravel {

// End-to-end RAV-35 offscreen verification (`--verify-essentials`):
// Find-in-Page, Per-Site Page Zoom, Real Downloads, History & Reopen Closed Tab,
// Quick Copy URL, Native File Picker (<input type="file">), and strict XDG/Downloads isolation.
bool runVerifyEssentials(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto& verifyPeekHttpServer = *ctx.verifyPeekHttpServer;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto const& verifySandboxDownloadsDir = ctx.verifySandboxDownloadsDir;
        auto* rootWindow = engine.rootObjects().first();
                int essFailures = 0;
                int essChecks = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    ++essChecks;
                    reportVerifyStep("verify-essentials", name, ok, detail, essFailures);
                };
                auto waitUntil = [](auto&& pred, int timeoutMs) -> bool {
                    return verifyWaitUntil(pred, timeoutMs, 10, 20);
                };
                auto evalJs = [](Ravel::RavelWebViewItem* view, QString const& js) -> QString {
                    return verifyEvalJsSync(view, js, 4000);
                };

                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* sitePrefs = rootWindow->findChild<Ravel::SitePrefsStore*>(QStringLiteral("sitePrefsStore"));
                auto* findBar = rootWindow->findChild<QQuickItem*>(QStringLiteral("findBar"));
                auto* bottomStrip = rootWindow->findChild<QQuickItem*>(QStringLiteral("bottomStrip"));
                auto* actionToast = rootWindow->findChild<QQuickItem*>(QStringLiteral("actionToastBanner"));
                auto* dlMgr = Ravel::DownloadsManager::instance();
                auto* historyStore = Ravel::HistoryStore::instance();
                auto* pal = Ravel::PaletteProvider::instance();

                if (!tabMgr || !sitePrefs || !findBar || !bottomStrip || !actionToast || !verifyConfigSandboxDir) {
                    std::cerr << "ravel-shell: verify-essentials FAILED: missing shell components or sandbox\n";
                    QCoreApplication::exit(1);
                    return;
                }

                // Point all persistence stores strictly inside the temp sandbox!
                QString const sandboxSitePrefsPath = verifyConfigSandboxDir->filePath(QStringLiteral("state/ravel/site-prefs.json"));
                QString const sandboxHistoryPath = verifyConfigSandboxDir->filePath(QStringLiteral("state/ravel/history.json"));
                sitePrefs->setPrefsPathForTesting(sandboxSitePrefsPath);
                sitePrefs->setPersistenceEnabled(true);
                historyStore->clearForTesting();
                historyStore->setHistoryPathForTesting(sandboxHistoryPath);
                historyStore->setPersistenceEnabled(true);
                dlMgr->clearForTesting();
                dlMgr->setDownloadsDirectoryForTesting(verifySandboxDownloadsDir);
                dlMgr->attachToWebApplication();

                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-essentials FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const essUrl = baseUrl + QStringLiteral("/essentials");
                QString const dlUrl = baseUrl + QStringLiteral("/essentials-download");

                int const essTabId = tabMgr->createTab(essUrl, true);
                Ravel::RavelWebViewItem* view = nullptr;
                bool const pageReady = waitUntil([&]() {
                    view = tabMgr->activeWebView();
                    return view != nullptr
                        && view->hasLivePageView()
                        && view->committedUrl() == essUrl
                        && !view->isLoading()
                        && view->title() == QStringLiteral("Ravel Essentials Probe");
                }, 12000);

                // Step 1: Find in Page (Ctrl+F, exact match count == 3, Next/Prev, Esc close)
                bool step1Ok = false;
                QString step1Detail;
                if (pageReady && view) {
                    QMetaObject::invokeMethod(rootWindow, "openFindBar");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QMetaObject::invokeMethod(findBar, "setQueryText", Q_ARG(QVariant, QStringLiteral("ravelfindneedle")));
                    bool const foundAll = waitUntil([&]() {
                        return view->findMatchCount() == 3 && view->findMatchIndex() == 0;
                    }, 4000);
                    int const initialCount = view->findMatchCount();
                    int const initialIdx = view->findMatchIndex();

                    QMetaObject::invokeMethod(rootWindow, "findNextInPage");
                    bool const nextMoved = waitUntil([&]() {
                        return view->findMatchIndex() == 1;
                    }, 3000);
                    int const afterNextIdx = view->findMatchIndex();

                    QMetaObject::invokeMethod(rootWindow, "findPreviousInPage");
                    bool const prevMoved = waitUntil([&]() {
                        return view->findMatchIndex() == 0;
                    }, 3000);
                    int const afterPrevIdx = view->findMatchIndex();

                    QMetaObject::invokeMethod(rootWindow, "handleEscapeAction");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    bool const closedCleanly = !findBar->property("open").toBool() && view->findMatchCount() == 0;

                    step1Ok = foundAll && nextMoved && prevMoved && closedCleanly;
                    step1Detail = QStringLiteral("count=%1 idx0=%2 next=%3 prev=%4 closed=%5")
                        .arg(initialCount)
                        .arg(initialIdx)
                        .arg(afterNextIdx)
                        .arg(afterPrevIdx)
                        .arg(closedCleanly ? "true" : "false");
                } else {
                    step1Detail = QStringLiteral("page did not finish loading");
                }
                reportStep(QStringLiteral("1.find-in-page"), step1Ok, step1Detail);

                // Step 2: Per-Site Page Zoom (zoomIn -> persisted in sandboxed SitePrefsStore -> auto-applied -> resetZoom)
                bool step2Ok = false;
                QString step2Detail;
                if (pageReady && view) {
                    QVariant zoomedInVar;
                    QMetaObject::invokeMethod(rootWindow, "zoomInActiveTab", Q_RETURN_ARG(QVariant, zoomedInVar));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    double const zoomedIn = view->zoomLevel();
                    double const storedZoom = sitePrefs->zoomForUrl(essUrl);
                    bool const savedPrefs = sitePrefs->saveNow() && QFileInfo::exists(sandboxSitePrefsPath);

                    // Reload in a fresh tab on the same host and verify saved host zoom auto-applies!
                    int const tab2 = tabMgr->createTab(essUrl, true);
                    Ravel::RavelWebViewItem* view2 = nullptr;
                    waitUntil([&]() {
                        view2 = tabMgr->activeWebView();
                        return view2 != nullptr && view2->hasLivePageView()
                            && view2->committedUrl() == essUrl && !view2->isLoading()
                            && std::abs(view2->zoomLevel() - storedZoom) < 0.01;
                    }, 10000);
                    double const autoAppliedZoom = view2 ? view2->zoomLevel() : 0.0;
                    tabMgr->closeTab(tab2);
                    tabMgr->activateTab(essTabId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    QVariant resetVar;
                    QMetaObject::invokeMethod(rootWindow, "resetZoomActiveTab", Q_RETURN_ARG(QVariant, resetVar));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    double const afterReset = view->zoomLevel();
                    double const storedAfterReset = sitePrefs->zoomForUrl(essUrl);

                    step2Ok = (zoomedIn > 1.05)
                        && (std::abs(storedZoom - zoomedIn) < 0.01)
                        && savedPrefs
                        && (std::abs(autoAppliedZoom - storedZoom) < 0.01)
                        && (std::abs(afterReset - 1.0) < 0.01)
                        && (std::abs(storedAfterReset - 1.0) < 0.01);
                    step2Detail = QStringLiteral("zoomIn=%1 stored=%2 autoApplied=%3 reset=%4")
                        .arg(zoomedIn, 0, 'f', 2)
                        .arg(storedZoom, 0, 'f', 2)
                        .arg(autoAppliedZoom, 0, 'f', 2)
                        .arg(afterReset, 0, 'f', 2);
                }
                reportStep(QStringLiteral("2.per-site-zoom"), step2Ok, step2Detail);

                // Step 3: Real Downloads wired to Ladybird FileDownloader + BottomStrip untouched indicator
                bool step3Ok = false;
                QString step3Detail;
                if (pageReady && view) {
                    bool const triggered = view->downloadContextUrl(dlUrl);
                    bool const dlDone = triggered && waitUntil([&]() {
                        QVariantList const items = dlMgr->items();
                        for (QVariant const& itemVar : items) {
                            QVariantMap const m = itemVar.toMap();
                            if (m.value(QStringLiteral("state")).toString() == QStringLiteral("completed"))
                                return true;
                        }
                        return false;
                    }, 10000);

                    QString destPath;
                    if (dlDone && !dlMgr->items().isEmpty())
                        destPath = dlMgr->items().first().toMap().value(QStringLiteral("destinationPath")).toString();

                    QByteArray downloadedBytes;
                    if (!destPath.isEmpty()) {
                        QFile f(destPath);
                        if (f.open(QIODevice::ReadOnly))
                            downloadedBytes = f.readAll();
                    }
                    bool const insideSandbox = Ravel::DownloadsManager::isPathInsideDirectory(destPath, verifySandboxDownloadsDir);
                    bool const untouchedBeforeOpen = dlMgr->hasUntouched() && bottomStrip->property("downloadsRevealed").toBool();
                    QMetaObject::invokeMethod(bottomStrip, "openDownloadsPopover");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    bool const untouchedAfterOpen = dlMgr->hasUntouched();
                    if (auto* dlPopup = rootWindow->findChild<QObject*>(QStringLiteral("downloadsPopover")))
                        QMetaObject::invokeMethod(dlPopup, "close");

                    step3Ok = dlDone
                        && insideSandbox
                        && (downloadedBytes == QByteArrayLiteral("RAVEL-DOWNLOAD-PAYLOAD-35\n"))
                        && untouchedBeforeOpen
                        && !untouchedAfterOpen;
                    step3Detail = QStringLiteral("done=%1 insideSandbox=%2 bytes=%3 untouchedBefore=%4 untouchedAfter=%5")
                        .arg(dlDone ? "true" : "false")
                        .arg(insideSandbox ? "true" : "false")
                        .arg(downloadedBytes.size())
                        .arg(untouchedBeforeOpen ? "true" : "false")
                        .arg(untouchedAfterOpen ? "true" : "false");
                }
                reportStep(QStringLiteral("3.real-downloads"), step3Ok, step3Detail);

                // Step 4: History recording + Palette search + Quick Copy URL + Reopen Closed Tab
                bool step4Ok = false;
                QString step4Detail;
                if (pageReady) {
                    bool const histRecorded = waitUntil([&]() {
                        return !historyStore->search(QStringLiteral("Essentials Probe"), 10).isEmpty();
                    }, 3000);
                    bool const histSaved = historyStore->saveNow() && QFileInfo::exists(sandboxHistoryPath);
                    auto const palHist = pal->searchItems(QStringLiteral("Essentials Probe"), QStringLiteral("history"), 10);
                    QString const expectedHistId = QStringLiteral("history:%1").arg(Ravel::HistoryStore::stableIdForUrl(essUrl));
                    bool const palFoundHist = !palHist.isEmpty()
                        && palHist.first().kind == QStringLiteral("history")
                        && palHist.first().id == expectedHistId;

                    // Quick Copy URL (Ctrl+Shift+C)
                    QVariant copyOk;
                    QMetaObject::invokeMethod(rootWindow, "copyActiveUrlWithToast", Q_RETURN_ARG(QVariant, copyOk));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    auto* clipboard = QGuiApplication::clipboard();
                    bool const copiedOk = copyOk.toBool()
                        && clipboard != nullptr
                        && clipboard->text(QClipboard::Clipboard) == essUrl
                        && actionToast->property("message").toString() == QStringLiteral("Copied URL");

                    // Reopen Closed Tab (Ctrl+Shift+T)
                    int const extraTab = tabMgr->createTab(baseUrl + QStringLiteral("/video-1"), true);
                    waitUntil([&]() {
                        auto* v = tabMgr->activeWebView();
                        return v != nullptr && v->committedUrl() == (baseUrl + QStringLiteral("/video-1")) && !v->isLoading();
                    }, 8000);
                    tabMgr->closeTab(extraTab);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    int const reopenedId = tabMgr->reopenLastClosedTab();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    bool const reopenedOk = (reopenedId >= 0)
                        && (tabMgr->activeTabId() == reopenedId)
                        && (tabMgr->activeUrl() == (baseUrl + QStringLiteral("/video-1")));
                    if (reopenedId >= 0)
                        tabMgr->closeTab(reopenedId);
                    tabMgr->activateTab(essTabId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    step4Ok = histRecorded && histSaved && palFoundHist && copiedOk && reopenedOk;
                    step4Detail = QStringLiteral("hist=%1 saved=%2 paletteHist=%3 copied=%4 reopened=%5")
                        .arg(histRecorded ? "true" : "false")
                        .arg(histSaved ? "true" : "false")
                        .arg(palFoundHist ? "true" : "false")
                        .arg(copiedOk ? "true" : "false")
                        .arg(reopenedOk ? "true" : "false");
                }
                reportStep(QStringLiteral("4.history-reopen-copy"), step4Ok, step4Detail);

                // Step 5: Native Linux File Picker (<input type="file">) end-to-end with test override
                bool step5Ok = false;
                QString step5Detail;
                if (pageReady && view) {
                    QString const uploadPath = verifyConfigSandboxDir->filePath(QStringLiteral("ravel-upload-probe.txt"));
                    {
                        QFile uf(uploadPath);
                        if (uf.open(QIODevice::WriteOnly)) {
                            uf.write("upload-probe-content\n");
                            uf.close();
                        }
                    }
                    view->setFilePickerOverrideForTesting({ uploadPath });
                    // Trigger real user click on the <input id="upload-input" type="file"> element at (40, 30)
                    view->sendSyntheticClickForTesting(40.0, 30.0, Qt::LeftButton, Qt::NoModifier);
                    QString pickedName;
                    bool const filePicked = waitUntil([&]() {
                        pickedName = evalJs(
                            view,
                            QStringLiteral("(function(){ var i=document.getElementById('upload-input'); return (i && i.files && i.files.length > 0) ? i.files[0].name : ''; })()"));
                        return pickedName == QStringLiteral("ravel-upload-probe.txt");
                    }, 6000);
                    view->clearFilePickerOverrideForTesting();
                    step5Ok = filePicked;
                    step5Detail = QStringLiteral("pickedName='%1'").arg(pickedName);
                }
                reportStep(QStringLiteral("5.native-file-picker"), step5Ok, step5Detail);

                if (view && pageReady) {
                    auto seed = [&] {
                        return evalJs(view, QStringLiteral("(() => { sessionStorage.setItem('keep','yes'); localStorage.setItem('keep','yes'); document.cookie='keep=yes; path=/'; return sessionStorage.getItem('keep'); })()")) == "yes";
                    };
                    auto cleared = [&] {
                        return evalJs(view, QStringLiteral("String(!sessionStorage.getItem('keep') && !localStorage.getItem('keep') && !document.cookie.includes('keep=yes'))")) == "true";
                    };
                    sitePrefs->setZoomForUrl(essUrl, 1.5);
                    bool const forgot = seed() && tabMgr->forgetOrigin(essUrl) && cleared()
                        && sitePrefs->zoomForUrl(essUrl) == 1.0 && !tabMgr->forgetOrigin(QStringLiteral("file:///tmp"));
                    reportStep(QStringLiteral("5a.forget-site-live-storage"), forgot, {});
                    bool finished = false;
                    auto connection = QObject::connect(tabMgr, &TabManager::browsingDataClearFinished, tabMgr,
                        [&](bool success) { finished = success; });
                    bool const wiped = seed() && tabMgr->clearBrowsingData() && waitUntil([&] { return finished; }, 6000)
                        && cleared() && historyStore->count() == 0 && tabMgr->closedTabCount() == 0;
                    QObject::disconnect(connection);
                    reportStep(QStringLiteral("5b.clear-all-live-storage"), wiped, {});
                    auto const shared = tabMgr->activeWorkspaceId();
                    auto const sandbox = tabMgr->createWorkspace(QStringLiteral("Private"));
                    ctx.config->setSpaceLoginsMode(sandbox, QStringLiteral("sandboxed"));
                    tabMgr->switchWorkspace(sandbox);
                    auto const tab = tabMgr->createTabInWorkspace(sandbox, essUrl, true);
                    bool const hidden = waitUntil([&] {
                        return tabMgr->privateContext() && rootWindow->property("title").toString() == "Ravel"
                            && !tabMgr->suggestionAllowed(QStringLiteral("tab:%1").arg(essTabId));
                    }, 2000);
                    auto* card = rootWindow->findChild<QObject*>(QStringLiteral("boundaryCard"));
                    if (card) {
                        card->setProperty("isFolder", true);
                        card->setProperty("destOwnLogins", true);
                        card->setProperty("tabCount", 3);
                        card->setProperty("folderTitle", QStringLiteral("Old folder"));
                        card->setProperty("unstackBeforeMove", true);
                        card->setProperty("unsplitBeforeMove", true);
                        card->setProperty("pendingOptions", QVariantMap { { "old", true } });
                    }
                    tabMgr->setTabEssential(tab, true);
                    bool const fresh = card && waitUntil([&] {
                        auto* focus = QGuiApplication::focusObject();
                        return card->property("visible").toBool() && focus && focus->objectName() == "spaceMoveCancelButton";
                    }, 2000) && card->property("pendingKind").toString() == "promote"
                        && !card->property("isFolder").toBool() && !card->property("destOwnLogins").toBool()
                        && card->property("tabCount").toInt() == 1 && card->property("folderTitle").toString().isEmpty()
                        && !card->property("unstackBeforeMove").toBool() && !card->property("unsplitBeforeMove").toBool()
                        && card->property("pendingOptions").toMap().isEmpty();
                    if (card)
                        QMetaObject::invokeMethod(card, "cancelMove");
                    reportStep(QStringLiteral("5d.boundary-card-resets-and-focuses-cancel"),
                        fresh && tabMgr->tabById(tab) && !tabMgr->tabById(tab)->isEssential, {});
                    findBar->setProperty("query", QStringLiteral("personal"));
                    tabMgr->switchWorkspace(shared);
                    reportStep(QStringLiteral("5c.private-title-find-and-suggestions"), hidden && findBar->property("query").toString().isEmpty()
                        && !tabMgr->suggestionAllowed(QStringLiteral("tab:%1").arg(tab)), {});
                    tabMgr->closeTab(tab);
                    tabMgr->deleteWorkspace(sandbox);
                } else {
                    reportStep(QStringLiteral("5a.live-storage-fixture"), false, {});
                }

                // Step 6: Zero QML warnings & zero touches to real ~/.config/ravel, ~/.local/state/ravel, or ~/Downloads
                bool const cfgUntouched = ctx.snapshots.ravelConfigDir.isUntouched();
                bool const stateUntouched = ctx.snapshots.ravelStateDir.isUntouched();
                bool const downloadsUntouched = ctx.snapshots.downloadsDir.isUntouched();
                bool const step6Ok = qmlWarnings.isEmpty() && cfgUntouched && stateUntouched && downloadsUntouched;
                reportStep(
                    QStringLiteral("6.warnings-and-sandboxing"),
                    step6Ok,
                    QStringLiteral("qmlWarnings=%1 configUntouched=%2 stateUntouched=%3 downloadsUntouched=%4")
                        .arg(qmlWarnings.size())
                        .arg(cfgUntouched ? "true" : "false")
                        .arg(stateUntouched ? "true" : "false")
                        .arg(downloadsUntouched ? "true" : "false"));

                if (essFailures > 0) {
                    std::cerr << "ravel-shell: verify-essentials FAILED (" << essFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-essentials OK (" << essChecks << "/" << essChecks << " checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
