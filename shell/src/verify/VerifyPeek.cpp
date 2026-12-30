#include "verify/VerifyGates.h"

#include "engine/DmaBufTextureImporter.h"
#include "engine/RavelWebViewItem.h"
#include <LibWebView/ViewImplementation.h>
#include "model/DownloadGuard.h"
#include "ipc/ShellHandoff.h"
#include "model/PeekGeometryStore.h"
#include "model/TabManager.h"
#include "verify/VerifyContext.h"

#include <QElapsedTimer>
#include <QApplication>
#include <QCoreApplication>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QImage>
#include <QMetaObject>
#include <QObject>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRgb>
#include <QString>
#include <QPointer>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QTimer>
#include <QVariant>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <memory>
#include <sys/stat.h>
#include <thread>

namespace Ravel {

namespace {

struct VerifyPeekState final : std::enable_shared_from_this<VerifyPeekState> {
    explicit VerifyPeekState(VerifyContext& ctx)
        : app(*ctx.app)
        , engine(*ctx.engine)
        , qmlWarnings(*ctx.qmlWarnings)
        , shellHandoff(*ctx.shellHandoff)
        , verifyPeekTempDir(ctx.verifyPeekTempDir)
        , activeHandoffSocketPath(ctx.activeHandoffSocketPath)
        , peekPage1Url(ctx.peekPage1Url)
        , peekPage2Url(ctx.peekPage2Url)
    {
    }

    QApplication& app;
    QQmlApplicationEngine& engine;
    QList<QQmlError>& qmlWarnings;
    ShellHandoff& shellHandoff;
    QTemporaryDir* verifyPeekTempDir { nullptr };
    QString activeHandoffSocketPath;
    QString peekPage1Url;
    QString peekPage2Url;

    bool qtDmaBufEnabled { is_qt_dmabuf_enabled_for_platform() };
    QTimer renderTimeout;
    QTimer verifyPeekPollTimer;
    std::thread verifyPeekClientThread;
    bool completed { false };
    int peekVerifyStage { 0 };
    bool peekIpcDone { false };
    bool peekIpcAllOk { false };
    QString peekIpcError;
    QString peekPresentationMode;
    uint64_t peekDmaBufImports { 0 };
    int peekPromotedTabId { -1 };
    std::atomic<bool> peekWindowRendered { false };
    std::atomic<bool> mainWindowRenderedAfterPromote { false };

    QObject* rootObj { nullptr };
    QQuickWindow* rootWindow { nullptr };
    QPointer<QQuickWindow> peekWin; // the Mini Ravel this is about now
    TabManager* tabMgr { nullptr };

    // The window of the link that came last (RAV-305).
    QQuickWindow* newestLinkWindow() const
    {
        auto const windows = rootObj->findChildren<QQuickWindow*>(QStringLiteral("miniRavelWindow"));
        return windows.isEmpty() ? nullptr : windows.last();
    }
    RavelWebViewItem* page() const
    {
        return peekWin ? qobject_cast<RavelWebViewItem*>(peekWin->property("activeWebView").value<QObject*>()) : nullptr;
    }

    void cleanup()
    {
        renderTimeout.stop();
        verifyPeekPollTimer.stop();
        if (verifyPeekClientThread.joinable())
            verifyPeekClientThread.join();
    }

    bool start()
    {
        auto self = shared_from_this();
            rootObj = engine.rootObjects().first();
            rootWindow = qobject_cast<QQuickWindow*>(rootObj);
            peekWin = newestLinkWindow();
            tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
            if (!rootWindow || !peekWin || !tabMgr || !shellHandoff.isListening()
                || !verifyPeekTempDir || !verifyPeekTempDir->isValid()) {
                std::cerr << "ravel-shell: verify-peek FAILED (missing rootWindow, the link's Mini Ravel, tabManager, or active ShellHandoff listener)\n";
                return false;
            }

            auto failPeek = [&, self](QString const& reason) {
                if (completed)
                    return;
                completed = true;
                renderTimeout.stop();
                verifyPeekPollTimer.stop();
                std::cerr << "ravel-shell: verify-peek FAILED (" << reason.toStdString()
                          << ", stage=" << peekVerifyStage << ")\n";
                QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
            };

            // 1. Verify isolated PeekGeometryStore 0700/0600 persistence & clamping in temp dir.
            {
                QString const peekGeomPath = verifyPeekTempDir->filePath(QStringLiteral("ravel/peek-geometry.json"));
                Ravel::PeekGeometryStore writer;
                writer.setGeometryPathForTesting(peekGeomPath);
                writer.setPersistenceEnabled(true);
                writer.recordSize(1080, 740, 1920, 1080);
                bool const savedGeom = writer.saveNow();
                QFileInfo const geomInfo(peekGeomPath);
                QFile::Permissions const fPerms = geomInfo.permissions();
                QFile::Permissions const dPerms = QFileInfo(geomInfo.absolutePath()).permissions();
                bool const permsOk = (fPerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther | QFileDevice::WriteOther)) == 0
                    && (dPerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
                                   | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther)) == 0;
                Ravel::PeekGeometryStore reader;
                reader.setGeometryPathForTesting(peekGeomPath);
                reader.setPersistenceEnabled(true);
                bool const loadedGeom = reader.load() && reader.width() == 1080 && reader.height() == 740;
                if (!savedGeom || !permsOk || !loadedGeom) {
                    std::cerr << "ravel-shell: verify-peek FAILED (peek-geometry.json 0700/0600 round-trip failed)\n";
                    return false;
                }
            }

            // 2. Verify ShellHandoff socket 0700 dir & 0600 socket file permissions.
            {
                struct stat dirSt {};
                struct stat sockSt {};
                QByteArray const sockPathUtf8 = QFile::encodeName(activeHandoffSocketPath);
                QByteArray const dirPathUtf8 = QFile::encodeName(QFileInfo(activeHandoffSocketPath).absolutePath());
                bool const sockPermsOk = ::lstat(dirPathUtf8.constData(), &dirSt) == 0
                    && (dirSt.st_mode & 0777) == 0700
                    && ::lstat(sockPathUtf8.constData(), &sockSt) == 0
                    && S_ISSOCK(sockSt.st_mode)
                    && (sockSt.st_mode & 0777) == 0600;
                if (!sockPermsOk) {
                    std::cerr << "ravel-shell: verify-peek FAILED (handoff socket 0700/0600 permissions check failed)\n";
                    return false;
                }
            }

            // 3. Verify cold-start standalone Peek state: Main.qml starts hidden, PeekWindow is visible
            //    with transientParent == nullptr so Qt 6.12 / Wayland maps it visibly!
            if (rootWindow->isVisible()
                || !peekWin->isVisible()
                || !peekWin->property("standaloneMode").toBool()
                || !peekWin->property("peekActive").toBool()
                || peekWin->transientParent() != nullptr) {
                std::cerr << "ravel-shell: verify-peek FAILED (cold-start standalone state invalid: mainVis="
                          << rootWindow->isVisible() << ", peekVis=" << peekWin->isVisible()
                          << ", standalone=" << peekWin->property("standaloneMode").toBool()
                          << ", transientParentNull=" << (peekWin->transientParent() == nullptr) << ")\n";
                return false;
            }

            QObject::connect(
                peekWin,
                &QQuickWindow::afterRendering,
                &app,
                [this, self]() {
                    peekWindowRendered.store(true, std::memory_order_release);
                },
                Qt::DirectConnection);
            QObject::connect(
                rootWindow,
                &QQuickWindow::afterRendering,
                &app,
                [this, self]() {
                    mainWindowRenderedAfterPromote.store(true, std::memory_order_release);
                },
                Qt::DirectConnection);

            auto frameHasVariance = [](QImage const& img) -> bool {
                if (img.isNull() || img.width() <= 0 || img.height() <= 0)
                    return false;
                QRgb const c0 = img.pixel(0, 0);
                int const sx = std::max(1, img.width() / 32);
                int const sy = std::max(1, img.height() / 32);
                for (int y = 0; y < img.height(); y += sy) {
                    for (int x = 0; x < img.width(); x += sx) {
                        if (img.pixel(x, y) != c0)
                            return true;
                    }
                }
                return false;
            };

            peekVerifyStage = 1;
            auto advancePeekVerify = [&, self, failPeek, frameHasVariance]() {
                if (completed)
                    return;

                // Stage 1: Standalone Peek loads & renders /peek-1 in zero-copy qt-dmabuf (on Wayland).
                if (peekVerifyStage == 1) {
                    auto* peekView = page();
                    if (!peekWin->isVisible() || !peekView || !peekView->hasFrame() || peekView->isLoading())
                        return;
                    if (peekView->title() != QStringLiteral("Peek Page One"))
                        return;
                    if (qtDmaBufEnabled && peekView->presentationMode() == QStringLiteral("qt-dmabuf") && peekView->qtDmaBufImportCount() == 0) {
                        peekView->update();
                        peekWin->update();
                        return;
                    }
                    if (!peekWindowRendered.load(std::memory_order_acquire)) {
                        peekView->update();
                        peekWin->update();
                        return;
                    }
                    if (!frameHasVariance(peekView->captureDisplayedFrameImage())) {
                        peekView->update();
                        peekWin->update();
                        return;
                    }
                    if (qtDmaBufEnabled && peekView->presentationMode() != QStringLiteral("qt-dmabuf")) {
                        failPeek(QStringLiteral("expected qt-dmabuf on live Wayland, got ") + peekView->presentationMode());
                        return;
                    }
                    if (!qmlWarnings.isEmpty()) {
                        failPeek(QStringLiteral("QML warnings emitted during standalone Peek open"));
                        return;
                    }

                    bool denied = false;
                    peekView->pageViewPtr()->on_request_paste_confirmation([&](bool allowed) { denied = !allowed; });
                    bool const covered = peekWin->property("pageCovered").toBool() && peekWin->property("pageInputBlocked").toBool();
                    QMetaObject::invokeMethod(peekWin, "handleEscapeAction");
                    if (!covered || !denied || !peekWin->isVisible() || peekView->pasteConfirmationPending()) {
                        failPeek(QStringLiteral("Escape must deny paste and keep Mini Ravel open"));
                        return;
                    }
                    auto* downloads = DownloadGuard::instance();
                    for (int i = 0; i < 9; ++i)
                        downloads->decideDownload(QStringLiteral("https://files.example/%1.zip").arg(i),
                            QStringLiteral("%1.zip").arg(i), false, peekView->engineViewId(), true);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    bool const asked = peekWin->property("downloadPromptVisible").toBool()
                        && peekWin->property("pageCovered").toBool();
                    QMetaObject::invokeMethod(peekWin, "handleEscapeAction");
                    if (!asked || downloads->promptCount(peekView) || !peekWin->isVisible()) {
                        failPeek(QStringLiteral("Escape must block downloads and keep Mini Ravel open"));
                        return;
                    }
                    peekPresentationMode = peekView->presentationMode();
                    peekDmaBufImports = peekView->qtDmaBufImportCount();
                    peekVerifyStage = 2;

                    // Stage 2: Live Unix IPC handoff on a worker thread (reject javascript: & file:, accept /peek-2).
                    QString const sockPathCopy = activeHandoffSocketPath;
                    QString const page2Copy = peekPage2Url;
                    verifyPeekClientThread = std::thread([this, self, sockPathCopy, page2Copy]() {
                        QString errJs;
                        auto const jsStatus = Ravel::ShellHandoff::sendRequest(
                            sockPathCopy, QStringLiteral("peek"), QStringLiteral("javascript:alert(1)"), &errJs);
                        QString errFile;
                        auto const fileStatus = Ravel::ShellHandoff::sendRequest(
                            sockPathCopy, QStringLiteral("peek"), QStringLiteral("file:///etc/passwd"), &errFile);
                        QString errGood;
                        auto const goodStatus = Ravel::ShellHandoff::sendRequest(
                            sockPathCopy, QStringLiteral("peek"), page2Copy, &errGood);

                        bool const ok = (jsStatus == Ravel::ShellHandoff::SendStatus::Rejected)
                            && (fileStatus == Ravel::ShellHandoff::SendStatus::Rejected)
                            && (goodStatus == Ravel::ShellHandoff::SendStatus::Accepted);
                        QString errMsg;
                        if (!ok) {
                            errMsg = QStringLiteral("IPC statuses unexpected (js=%1, file=%2, good=%3, err=%4)")
                                         .arg(static_cast<int>(jsStatus))
                                         .arg(static_cast<int>(fileStatus))
                                         .arg(static_cast<int>(goodStatus))
                                         .arg(errGood);
                        }
                        QMetaObject::invokeMethod(&app, [this, self, ok, errMsg]() {
                            peekIpcAllOk = ok;
                            peekIpcError = errMsg;
                            peekIpcDone = true;
                        }, Qt::QueuedConnection);
                    });
                    return;
                }

                // Stage 2: Verify IPC delivered /peek-2 into Peek, then Promote to Space from standalone mode!
                if (peekVerifyStage == 2) {
                    if (!peekIpcDone)
                        return;
                    if (!peekIpcAllOk) {
                        failPeek(peekIpcError);
                        return;
                    }
                    peekWin = newestLinkWindow(); // the second link has a window of its own
                    auto* peekView = page();
                    if (!peekView || peekView->isLoading() || peekView->title() != QStringLiteral("Peek Page Two") || !peekView->hasFrame())
                        return;
                    if (!frameHasVariance(peekView->captureDisplayedFrameImage())) {
                        peekView->update();
                        peekWin->update();
                        return;
                    }

                    // Promote from standalone Peek -> reveals Main.qml with the promoted /peek-2 tab and tears down Peek!
                    QVariant createdTabVar;
                    QMetaObject::invokeMethod(
                        peekWin,
                        "promoteToSpace",
                        Q_RETURN_ARG(QVariant, createdTabVar),
                        Q_ARG(QVariant, tabMgr->activeWorkspaceId()));
                    // Mini Ravel eases out once the page has moved (RAV-192).
                    QElapsedTimer easeOut;
                    easeOut.start();
                    do {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                    } while (peekWin && easeOut.elapsed() < 3000);
                    QCoreApplication::processEvents();
                    peekPromotedTabId = createdTabVar.toInt();
                    auto const* promotedTab = tabMgr->tabById(peekPromotedTabId);
                    bool const windowLeft = peekWin; // it goes for good; the first link's stays
                    auto* const firstLink = newestLinkWindow();
                    if (peekPromotedTabId < 0
                        || !promotedTab
                        || !rootWindow->isVisible()
                        || tabMgr->activeTabId() != peekPromotedTabId
                        || promotedTab->workspaceId != tabMgr->activeWorkspaceId()
                        || !promotedTab->url.contains(QStringLiteral("/peek-2"))
                        || windowLeft
                        || !firstLink || !firstLink->isVisible()
                        || firstLink->property("standaloneMode").toBool()) {
                        failPeek(QStringLiteral("Standalone Promote failed (tabId=%1, mainVis=%2, windowLeft=%3, firstLinkStays=%4)")
                                     .arg(peekPromotedTabId)
                                     .arg(rootWindow->isVisible())
                                     .arg(windowLeft)
                                     .arg(firstLink && firstLink->isVisible()));
                        return;
                    }
                    peekWin = rootObj->findChild<QQuickWindow*>(QStringLiteral("peekWindow"));
                    peekVerifyStage = 3;
                    rootWindow->update();
                    return;
                }

                // Stage 3: Wait for revealed Main.qml + promoted tab to render cleanly, then verify normal-mode Peek
                //          (transientParent == rootWindow) and closing Main.qml while Peek is open exits cleanly!
                if (peekVerifyStage == 3) {
                    auto* promotedView = tabMgr->webViewForTab(peekPromotedTabId);
                    if (!rootWindow->isVisible() || !promotedView || !promotedView->hasFrame() || promotedView->isLoading())
                        return;
                    if (promotedView->title() != QStringLiteral("Peek Page Two"))
                        return;
                    if (!mainWindowRenderedAfterPromote.load(std::memory_order_acquire)
                        || !frameHasVariance(promotedView->captureDisplayedFrameImage())) {
                        promotedView->update();
                        rootWindow->update();
                        return;
                    }

                    // Re-open PeekWindow in normal mode (with Main.qml visible) -> transientParent must be rootWindow!
                    QMetaObject::invokeMethod(
                        rootObj,
                        "openPeekWindow",
                        Q_ARG(QVariant, peekPage1Url + QStringLiteral("#new-link")),
                        Q_ARG(QVariant, false));
                    QCoreApplication::processEvents();
                    if (!peekWin->isVisible()
                        || !peekWin->property("peekActive").toBool()
                        || peekWin->property("standaloneMode").toBool()
                        || peekWin->transientParent() != rootWindow) {
                        failPeek(QStringLiteral("Normal-mode Peek reopen failed (vis=%1, active=%2, standalone=%3, transientParentIsMain=%4)")
                                     .arg(peekWin->isVisible())
                                     .arg(peekWin->property("peekActive").toBool())
                                     .arg(peekWin->property("standaloneMode").toBool())
                                     .arg(peekWin->transientParent() == rootWindow));
                        return;
                    }

                    peekVerifyStage = 4;
                    completed = true;
                    renderTimeout.stop();
                    verifyPeekPollTimer.stop();
                    std::cout << "ravel-shell: verify-peek OK (standaloneOpened=true"
                              << ", standaloneTransientParentNull=true"
                              << ", peekRendered=true"
                              << ", presentationMode=" << peekPresentationMode.toStdString()
                              << ", qtDmaBufImports=" << peekDmaBufImports
                              << ", ipcHandoffAccepted=true, unsafeSchemesRejected=true"
                              << ", promotedRevealedMain=true, mainRenderedPromotedTab=true"
                              << ", peekTornDownOnPromote=true"
                              << ", normalTransientParentMain=true"
                              << ", peekGeom0700_0600=true, sock0700_0600=true"
                              << ", warnings=" << qmlWarnings.size() << ")\n"
                              << std::flush;

                    // Prove live Qt 6 main-window close lifecycle while PeekWindow is open: closing
                    // Main.qml must tear down PeekWindow cleanly and terminate app.exec() with exit 0.
                    QTimer::singleShot(3000, &app, []() {
                        std::cerr << "ravel-shell: verify-peek FAILED (closing main window with Peek open did not quit app cleanly)\n";
                        QCoreApplication::exit(1);
                    });
                    QTimer::singleShot(0, rootWindow, [this, self]() {
                        rootWindow->close();
                    });
                }
            };

            verifyPeekPollTimer.setInterval(50);
            QObject::connect(&verifyPeekPollTimer, &QTimer::timeout, &app, advancePeekVerify);
            verifyPeekPollTimer.start();

            renderTimeout.setSingleShot(true);
            QObject::connect(&renderTimeout, &QTimer::timeout, &app, [&, self, failPeek]() {
                failPeek(QStringLiteral("timed out waiting for Peek verification stage"));
            });
            renderTimeout.start(15000);
        return true;
    }
};

} // namespace

bool runVerifyPeek(VerifyContext& ctx)
{
    auto state = std::make_shared<VerifyPeekState>(ctx);
    ctx.afterExecCleanups.push_back([state]() { state->cleanup(); });
    return state->start();
}

} // namespace Ravel
