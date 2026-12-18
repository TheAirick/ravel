#include "config/RavelConfig.h"
#include "model/SidebarListModel.h"
#include "model/TabManager.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"

#include <QApplication>
#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QMessageLogContext>
#include <QMetaObject>
#include <QObject>
#include <QPointF>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVariant>

#include <algorithm>
#include <iostream>

namespace Ravel {

// End-to-end RAV-43 offscreen Tile-Grid Folders verification (`--verify-tile-folders`):
bool runVerifyTileFolders(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto& verifyPeekHttpServer = *ctx.verifyPeekHttpServer;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto const& verifySandboxSessionPath = ctx.verifySandboxSessionPath;
        auto const& realUserRavelConfigDir = ctx.snapshots.realUserRavelConfigDir;
        auto const& realUserRavelExistedBefore = ctx.snapshots.realUserRavelExistedBefore;
        auto const& realUserRavelMtimeBefore = ctx.snapshots.realUserRavelMtimeBefore;
        auto const& realUserRavelStateDir = ctx.snapshots.realUserRavelStateDir;
        auto const& realUserStateExistedBefore = ctx.snapshots.realUserStateExistedBefore;
        auto const& realUserStateMtimeBefore = ctx.snapshots.realUserStateMtimeBefore;
        auto* rootWindow = engine.rootObjects().first();
                int tileFailures = 0;
                static int tileBindingLoops = 0;
                tileBindingLoops = 0;
                static QtMessageHandler prevTileHandler = nullptr;
                prevTileHandler = qInstallMessageHandler([](QtMsgType type, QMessageLogContext const& ctx, QString const& msg) {
                    if (msg.contains(QStringLiteral("Binding loop detected"))
                        || msg.contains(QStringLiteral("TypeError"))) {
                        ++tileBindingLoops;
                    }
                    if (prevTileHandler)
                        prevTileHandler(type, ctx, msg);
                });

                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-tile-folders [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                              << std::flush;
                    if (!ok)
                        ++tileFailures;
                };
                auto waitMs = [](int ms) {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < ms) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                        QThread::msleep(8);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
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

                auto* quickWin = qobject_cast<QQuickWindow*>(rootWindow);
                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* sidebar = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebar"));
                auto* sidebarList = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
                auto* tabList = sidebarList ? sidebarList->findChild<QQuickItem*>(QStringLiteral("tabList")) : nullptr;
                auto* tabHoverCard = rootWindow->findChild<QObject*>(QStringLiteral("tabHoverPopover"));
                auto* dragGhost = rootWindow->findChild<QQuickItem*>(QStringLiteral("dragGhost"));

                // Check 1: Shell components present
                bool const step1Ok = quickWin && tabMgr && sidebar && sidebarList && tabList && tabHoverCard && dragGhost && verifyConfigSandboxDir != nullptr;
                reportStep(QStringLiteral("1.shell-components"), step1Ok,
                    QStringLiteral("sidebarList=%1 tabHoverPopover=%2 dragGhost=%3")
                        .arg(sidebarList != nullptr)
                        .arg(tabHoverCard != nullptr)
                        .arg(dragGhost != nullptr));
                if (!step1Ok) {
                    qInstallMessageHandler(prevTileHandler);
                    std::cerr << "ravel-shell: verify-tile-folders FAILED (" << tileFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                    return;
                }

                if (!verifyPeekHttpServer.start()) {
                    qInstallMessageHandler(prevTileHandler);
                    std::cerr << "ravel-shell: verify-tile-folders FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const iconUrl = baseUrl + QStringLiteral("/tile-with-icon");
                QString const noIconUrl = baseUrl + QStringLiteral("/tile-no-icon");

                auto getGridItem = [&](QString const& gid) -> QQuickItem* {
                    QVariant v;
                    QMetaObject::invokeMethod(sidebarList, "rowItemForTileGrid",
                        Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, gid));
                    return qobject_cast<QQuickItem*>(v.value<QObject*>());
                };
                auto getTabItem = [&](int tid) -> QQuickItem* {
                    QVariant v;
                    QMetaObject::invokeMethod(sidebarList, "rowItemForTab",
                        Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, tid));
                    return qobject_cast<QQuickItem*>(v.value<QObject*>());
                };

                config->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n[tabs]\ncollapsed_group_shows = \"active\"\n"));
                tabMgr->setSessionPathForTesting(verifySandboxSessionPath);
                tabMgr->setAutoSaveEnabled(false);

                QString const gid = tabMgr->createGroup(QStringLiteral("Banking"), /*isPinned=*/true, QColor(QStringLiteral("#9ECE6A")));
                int const tIcon = tabMgr->createTabInGroup(gid, iconUrl, true);
                int const tNoIcon = tabMgr->createTabInGroup(gid, noIconUrl, false);
                int const t3 = tabMgr->createTabInGroup(gid, QStringLiteral("https://invest.example/c"), false);
                int const t4 = tabMgr->createTabInGroup(gid, QStringLiteral("https://cards.example/d"), false);
                tabMgr->setTabLoaded(t3, false);
                tabMgr->setTabLoaded(t4, false);

                // Wait for the local HTTP page with real PNG favicon to finish loading
                waitUntil([&]() {
                    auto const* entry = tabMgr->tabById(tIcon);
                    return entry && !entry->isLoading && !entry->faviconSource.isEmpty();
                }, 10000);
                // Ensure noIcon tab also settles with empty favicon
                tabMgr->activateTab(tNoIcon);
                waitUntil([&]() {
                    auto const* entry = tabMgr->tabById(tNoIcon);
                    return entry && !entry->isLoading && entry->title == QStringLiteral("Tile No Icon");
                }, 8000);
                tabMgr->activateTab(tIcon);
                QCoreApplication::processEvents();
                QMetaObject::invokeMethod(tabList, "forceLayout");
                QCoreApplication::processEvents();

                // Check 2: Toggle to grid builds 3-column folderTileGrid_<gid> with exact count & geometry
                QMetaObject::invokeMethod(sidebarList, "toggleGroupViewMode", Q_ARG(QVariant, gid));
                waitMs(260);
                QMetaObject::invokeMethod(tabList, "forceLayout");
                QCoreApplication::processEvents();

                auto* gridItem = getGridItem(gid);
                auto* tile0 = getTabItem(tIcon);
                auto* tile1 = getTabItem(tNoIcon);
                auto* tile2 = getTabItem(t3);
                auto* tile3 = getTabItem(t4);
                bool step2Ok = false;
                QString step2Detail;
                if (gridItem && tile0 && tile1 && tile2 && tile3) {
                    int const cols = gridItem->property("cols").toInt();
                    int const tileW = gridItem->property("tileW").toInt();
                    int const tileH = gridItem->property("tileH").toInt();
                    int const gap = gridItem->property("gap").toInt();
                    int const expectedH = 2 * 2 + 2 * tileH + gap;
                    step2Ok = (gridItem->objectName() == QStringLiteral("folderTileGrid_") + gid)
                        && cols == 3
                        && gridItem->property("count").toInt() == 4
                        && std::abs((tile1->x() - tile0->x()) - (tileW + gap)) < 0.5
                        && std::abs((tile2->x() - tile1->x()) - (tileW + gap)) < 0.5
                        && std::abs(tile3->x() - tile0->x()) < 0.5
                        && std::abs((tile3->y() - tile0->y()) - (tileH + gap)) < 0.5
                        && std::abs(gridItem->height() - expectedH) < 0.5;
                    step2Detail = QStringLiteral("cols=%1 count=%2 tileW=%3 tileH=%4 h=%5/%6")
                        .arg(cols).arg(gridItem->property("count").toInt())
                        .arg(tileW).arg(tileH).arg(gridItem->height()).arg(expectedH);
                } else {
                    step2Detail = QStringLiteral("missing grid or tiles");
                }
                reportStep(QStringLiteral("2.grid-geometry"), step2Ok, step2Detail);

                // Check 3: Monogram fallback for /tile-no-icon; real favicon for /tile-with-icon
                bool step3Ok = false;
                QString step3Detail;
                if (tile0 && tile1) {
                    bool const favReady = waitUntil([&]() {
                        auto const* fav = tile0->findChild<QQuickItem*>(QStringLiteral("folderTileFaviconBlock"));
                        if (!fav)
                            return false;
                        for (auto* child : fav->childItems()) {
                            if (child->property("imageReady").isValid() && child->property("imageReady").toBool())
                                return true;
                        }
                        return false;
                    }, 3000);
                    auto* mono1 = tile1->findChild<QQuickItem*>(QStringLiteral("tileMonogramText"));
                    bool const noIconHasMonogram = mono1 != nullptr
                        && !mono1->property("text").toString().isEmpty()
                        && tabMgr->tabById(tNoIcon)->faviconSource.isEmpty();
                    step3Ok = favReady && noIconHasMonogram;
                    step3Detail = QStringLiteral("iconReady=%1 noIconMonogram='%2'")
                        .arg(favReady ? "true" : "false")
                        .arg(mono1 ? mono1->property("text").toString() : QStringLiteral("null"));
                }
                reportStep(QStringLiteral("3.favicon-and-monogram"), step3Ok, step3Detail);

                // Check 4: saveSessionNow writes "viewMode": "grid"; fresh restore keeps it; v1 without key restores as "list"
                bool const savedOk = tabMgr->saveSessionNow() && QFileInfo::exists(verifySandboxSessionPath);
                QByteArray sessionBytes;
                if (QFile sf(verifySandboxSessionPath); sf.open(QIODevice::ReadOnly))
                    sessionBytes = sf.readAll();
                bool const hasGridKey = sessionBytes.contains("\"viewMode\": \"grid\"") || sessionBytes.contains("\"viewMode\":\"grid\"");
                QJsonObject const savedJson = QJsonDocument::fromJson(sessionBytes).object();
                Ravel::TabManager restoredMgr;
                restoredMgr.setConfigForTesting(config);
                bool const restoredGridOk = restoredMgr.restoreSessionFromJson(savedJson, false)
                    && restoredMgr.groupViewMode(gid) == QStringLiteral("grid");
                QJsonObject legacyJson = savedJson;
                QJsonArray legacyGroups;
                for (auto const& gv : savedJson.value(QStringLiteral("groups")).toArray()) {
                    QJsonObject go = gv.toObject();
                    go.remove(QStringLiteral("viewMode"));
                    legacyGroups.append(go);
                }
                legacyJson.insert(QStringLiteral("groups"), legacyGroups);
                Ravel::TabManager legacyMgr;
                legacyMgr.setConfigForTesting(config);
                bool const legacyListOk = legacyMgr.restoreSessionFromJson(legacyJson, false)
                    && legacyMgr.groupViewMode(gid) == QStringLiteral("list");
                bool const step4Ok = savedOk && hasGridKey && restoredGridOk && legacyListOk;
                reportStep(QStringLiteral("4.session-persistence"), step4Ok,
                    QStringLiteral("saved=%1 hasKey=%2 restoredGrid=%3 legacyList=%4")
                        .arg(savedOk).arg(hasGridKey).arg(restoredGridOk).arg(legacyListOk));

                // Check 5: Collapsed "active" peek strip shows only the active tile
                tabMgr->setGroupExpanded(gid, false);
                QCoreApplication::processEvents();
                auto* peekGrid = getGridItem(gid);
                bool const step5Ok = peekGrid != nullptr
                    && peekGrid->property("isPeek").toBool()
                    && peekGrid->property("count").toInt() == 1;
                reportStep(QStringLiteral("5.collapsed-active-peek"), step5Ok,
                    QStringLiteral("isPeek=%1 count=%2")
                        .arg(peekGrid ? peekGrid->property("isPeek").toBool() : false)
                        .arg(peekGrid ? peekGrid->property("count").toInt() : -1));
                tabMgr->setGroupExpanded(gid, true);
                waitMs(180);
                QMetaObject::invokeMethod(tabList, "forceLayout");
                QCoreApplication::processEvents();

                // Check 6: Hover card on a tile is lined up to <= 1.0 px
                tile0 = getTabItem(tIcon);
                auto* lm = qobject_cast<Ravel::SidebarListModel*>(
                    sidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")));
                int const gridRowIdx = lm ? lm->rowIndexForTab(tIcon) : -1;
                bool step6Ok = false;
                QString step6Detail;
                if (tile0 && gridRowIdx >= 0) {
                    tile0->setProperty("forceHoverForTesting", true);
                    QMetaObject::invokeMethod(sidebarList, "setTileHovered",
                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                        Q_ARG(QVariant, gridRowIdx),
                        Q_ARG(QVariant, true));
                    waitMs(490);
                    qreal const tileCenterY = tile0->mapToScene(QPointF(0, tile0->height() / 2.0)).y();
                    qreal const cardCenterY = tabHoverCard->property("titleCenterYInOverlay").toDouble();
                    qreal const dY = qAbs(cardCenterY - tileCenterY);
                    step6Ok = tabHoverCard->property("visible").toBool()
                        && tabHoverCard->property("tabId").toInt() == tIcon
                        && dY <= 1.0;
                    step6Detail = QStringLiteral("visible=%1 tabId=%2/%3 dY=%4")
                        .arg(tabHoverCard->property("visible").toBool())
                        .arg(tabHoverCard->property("tabId").toInt()).arg(tIcon)
                        .arg(dY, 0, 'f', 2);
                    tile0->setProperty("forceHoverForTesting", false);
                    QMetaObject::invokeMethod(sidebarList, "setTileHovered",
                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                        Q_ARG(QVariant, gridRowIdx),
                        Q_ARG(QVariant, false));
                    QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
                    QCoreApplication::processEvents();
                }
                reportStep(QStringLiteral("6.hover-card-alignment"), step6Ok, step6Detail);

                // Check 7: Tile reorder via drag coordinator updates order and preserves tile delegate objects (move diff)
                bool step7Ok = false;
                QString step7Detail;
                tile0 = getTabItem(tIcon);
                tile1 = getTabItem(tNoIcon);
                tile2 = getTabItem(t3);
                if (tile0 && tile1 && tile2) {
                    QPointer<QQuickItem> keepTile1(tile1);
                    QPointer<QQuickItem> keepTile2(tile2);
                    QPointF const startG = tile0->mapToGlobal(QPointF(tile0->width() * 0.5, tile0->height() * 0.5));
                    QPointF const targetG = tile2->mapToGlobal(QPointF(tile2->width() * 0.88, tile2->height() * 0.5));
                    QMetaObject::invokeMethod(sidebar, "beginTileDrag",
                        Q_ARG(QVariant, tIcon), Q_ARG(QVariant, true), Q_ARG(QVariant, false),
                        Q_ARG(QVariant, QString()), Q_ARG(QVariant, QStringLiteral("Tile With Icon")),
                        Q_ARG(QVariant, QString()), Q_ARG(QVariant, startG.x()), Q_ARG(QVariant, startG.y()));
                    QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                        Q_ARG(QVariant, targetG.x()), Q_ARG(QVariant, targetG.y()));
                    QCoreApplication::processEvents();
                    bool const ghostTileMode = dragGhost->property("tileMode").toBool();
                    QString const reorderKey = sidebarList->property("gridReorderRowKey").toString();
                    QString const reorderEdge = sidebarList->property("gridReorderEdge").toString();
                    QMetaObject::invokeMethod(sidebar, "finishDrag",
                        Q_ARG(QVariant, targetG.x()), Q_ARG(QVariant, targetG.y()));
                    waitMs(180);
                    auto* afterTile1 = getTabItem(tNoIcon);
                    auto* afterTile2 = getTabItem(t3);
                    step7Ok = ghostTileMode
                        && reorderKey == QStringLiteral("tab:%1").arg(t3)
                        && reorderEdge == QStringLiteral("right")
                        && tabMgr->indexOfTab(tIcon) > tabMgr->indexOfTab(t3)
                        && !keepTile1.isNull() && afterTile1 == keepTile1.data()
                        && !keepTile2.isNull() && afterTile2 == keepTile2.data();
                    step7Detail = QStringLiteral("ghostTile=%1 key='%2' edge='%3' sameObj=%4")
                        .arg(ghostTileMode).arg(reorderKey, reorderEdge)
                        .arg((!keepTile1.isNull() && afterTile1 == keepTile1.data() && !keepTile2.isNull() && afterTile2 == keepTile2.data()));
                }
                reportStep(QStringLiteral("7.drag-reorder-move-diff"), step7Ok, step7Detail);

                // Check 8: Toggle back to list; zero QML warnings, zero binding loops, sandbox untouched
                QMetaObject::invokeMethod(sidebarList, "toggleGroupViewMode", Q_ARG(QVariant, gid));
                waitMs(120);
                QMetaObject::invokeMethod(tabList, "forceLayout");
                QCoreApplication::processEvents();
                QFileInfo const cfgAfter(realUserRavelConfigDir);
                bool const cfgUntouched = (cfgAfter.exists() == realUserRavelExistedBefore)
                    && ((!cfgAfter.exists()) || cfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);
                QFileInfo const stateAfter(realUserRavelStateDir);
                bool const stateUntouched = (stateAfter.exists() == realUserStateExistedBefore)
                    && ((!stateAfter.exists()) || stateAfter.lastModified().toMSecsSinceEpoch() == realUserStateMtimeBefore);
                bool const backToList = (tabMgr->groupViewMode(gid) == QStringLiteral("list"))
                    && (getGridItem(gid) == nullptr);
                bool const step8Ok = backToList && qmlWarnings.isEmpty() && tileBindingLoops == 0
                    && cfgUntouched && stateUntouched;
                reportStep(QStringLiteral("8.list-restore-and-hygiene"), step8Ok,
                    QStringLiteral("backToList=%1 qmlWarnings=%2 bindingLoops=%3 cfgUntouched=%4 stateUntouched=%5")
                        .arg(backToList).arg(qmlWarnings.size()).arg(tileBindingLoops)
                        .arg(cfgUntouched).arg(stateUntouched));

                qInstallMessageHandler(prevTileHandler);
                if (tileFailures > 0) {
                    std::cerr << "ravel-shell: verify-tile-folders FAILED (" << tileFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-tile-folders OK (8/8 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
