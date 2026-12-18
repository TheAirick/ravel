#include "verify/VerifyGates.h"

#include "config/RavelConfig.h"
#include "verify/VerifyContext.h"

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QImage>
#include <QLatin1String>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPointF>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRect>
#include <QRgb>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>

namespace Ravel {

bool runVerifyIcons(VerifyContext& ctx)
{
    QTimer::singleShot(0, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto const& realUserRavelConfigDir = ctx.snapshots.realUserRavelConfigDir;
        auto const& realUserRavelExistedBefore = ctx.snapshots.realUserRavelExistedBefore;
        auto const& realUserRavelMtimeBefore = ctx.snapshots.realUserRavelMtimeBefore;
        auto const& realUserRavelRuntimeDir = ctx.snapshots.realUserRavelRuntimeDir;
        auto const& realRuntimeExistedBefore = ctx.snapshots.realRuntimeExistedBefore;
        auto const& realRuntimeMtimeBefore = ctx.snapshots.realRuntimeMtimeBefore;
                static QStringList* capturedQtWarnings = nullptr;
                static QtMessageHandler prevHandler = nullptr;
                QStringList qtMsgWarnings;
                capturedQtWarnings = &qtMsgWarnings;
                prevHandler = qInstallMessageHandler([](QtMsgType type, QMessageLogContext const& ctx, QString const& msg) {
                    if (type == QtWarningMsg || type == QtCriticalMsg) {
                        QString const cat = ctx.category ? QString::fromLatin1(ctx.category) : QStringLiteral("default");
                        bool const trackedCat = cat == QLatin1String("default")
                            || cat.startsWith(QLatin1String("qt.qml"))
                            || cat.startsWith(QLatin1String("qt.quick.shapes"));
                        if (trackedCat
                            && !msg.contains(QLatin1String("This plugin does not support raise()"))
                            && !msg.contains(QLatin1String("This plugin does not support propagateSizeHints()"))
                            && capturedQtWarnings) {
                            capturedQtWarnings->append(cat + QStringLiteral(": ") + msg);
                        }
                    }
                    if (prevHandler)
                        prevHandler(type, ctx, msg);
                });

                int iconFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail = QString()) {
                    if (ok) {
                        std::cout << "PASS " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cout << " (" << detail.toStdString() << ")";
                        std::cout << "\n" << std::flush;
                    } else {
                        ++iconFailures;
                        std::cerr << "FAIL " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cerr << " (" << detail.toStdString() << ")";
                        std::cerr << "\n" << std::flush;
                    }
                };

                auto waitUntil = [](auto&& pred, int timeoutMs) -> bool {
                    QElapsedTimer timer;
                    timer.start();
                    while (timer.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                        if (pred())
                            return true;
                        QThread::msleep(8);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                    return pred();
                };

                static char const* const kHarnessQml = R"QML(
import QtQuick
import QtQuick.Shapes
import Ravel.Shell
import "qrc:/qt/qml/Ravel/Shell/icons/wonder/WonderPaths.js" as WonderPaths

Window {
    id: sheetWin
    width: 960
    height: 760
    visible: true
    color: Theme.dark ? "#161922" : "#F4F6FA"

    readonly property var glyphNames: WonderPaths.names
    readonly property int glyphCount: WonderPaths.names.length

    function inspectCatalog() {
        var total = 0
        var invalid = []
        var unready = []
        var emptyRect = []
        var renderer = -1
        for (var i = 0; i < grid16Rep.count; ++i) {
            var c16 = grid16Rep.itemAt(i)
            var ic16 = c16 ? c16.iconItem : null
            ++total
            if (!ic16 || !ic16.valid) invalid.push(glyphNames[i] + "@16")
            if (ic16 && ic16.shapeStatus !== Shape.Ready) unready.push(glyphNames[i] + "@16")
            if (ic16 && (ic16.shapeBoundingRect.width <= 0 || ic16.shapeBoundingRect.height <= 0))
                emptyRect.push(glyphNames[i] + "@16")
            if (ic16 && renderer < 0) renderer = ic16.rendererType
        }
        for (var j = 0; j < grid20Rep.count; ++j) {
            var c20 = grid20Rep.itemAt(j)
            var ic20 = c20 ? c20.iconItem : null
            ++total
            if (!ic20 || !ic20.valid) invalid.push(glyphNames[j] + "@20")
            if (ic20 && ic20.shapeStatus !== Shape.Ready) unready.push(glyphNames[j] + "@20")
            if (ic20 && (ic20.shapeBoundingRect.width <= 0 || ic20.shapeBoundingRect.height <= 0))
                emptyRect.push(glyphNames[j] + "@20")
        }
        return {
            total: total,
            invalid: invalid.join(","),
            unready: unready.join(","),
            emptyRect: emptyRect.join(","),
            renderer: renderer
        }
    }

    Column {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 12

        Text {
            text: "Ravel Lucide Icons (" + (Theme.dark ? "Dark" : "Light") + " — " + sheetWin.glyphCount + " glyphs @ 16px, 18px & 20px)"
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: 13
            font.weight: Theme.fontWeightSemiBold
        }

        // 16px catalog grid (primary + secondary contrast pair)
        Grid {
            columns: 9
            columnSpacing: 8
            rowSpacing: 8

            Repeater {
                id: grid16Rep
                model: sheetWin.glyphNames
                delegate: Rectangle {
                    required property string modelData
                    readonly property alias iconItem: ic16
                    width: 94
                    height: 44
                    radius: 6
                    color: Theme.fillMuted
                    border.width: 1
                    border.color: Theme.stroke

                    Row {
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 6
                        spacing: 10
                        WonderIcon { id: ic16; name: modelData; opticalSize: 16; color: Theme.iconPrimary }
                        WonderIcon { name: modelData; opticalSize: 16; color: Theme.iconSecondary }
                    }

                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 3
                        width: parent.width - 6
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                        text: modelData
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: 9
                    }
                }
            }
        }

        // 20px catalog row (first 24 + remaining wrapped)
        Grid {
            columns: 15
            columnSpacing: 6
            rowSpacing: 6

            Repeater {
                id: grid20Rep
                model: sheetWin.glyphNames
                delegate: Rectangle {
                    required property string modelData
                    readonly property alias iconItem: ic20
                    width: 30
                    height: 30
                    radius: 6
                    color: Theme.fillMuted
                    WonderIcon { id: ic20; anchors.centerIn: parent; name: modelData; opticalSize: 20; color: Theme.iconPrimary }
                }
            }
        }

        // Animated components showcase row
        Row {
            spacing: 12
            AnimatedFolderIcon { id: animFolder; objectName: "vFolder" }
            AnimatedSidebarIcon { id: animSidebar; objectName: "vSidebar"; side: "left"; collapsed: false }
            AnimatedReloadIcon { id: animReload; objectName: "vReload" }
            AnimatedNavArrow { id: animNavBack; objectName: "vNavBack"; direction: "back" }
            AnimatedNavArrow { id: animNavFwd; objectName: "vNavFwd"; direction: "forward"; variant: "arrow" }
            AnimatedGearIcon { id: animGear; objectName: "vGear" }
            AnimatedDownloadIcon { id: animDownload; objectName: "vDownload" }
            AnimatedThemeIcon { id: animTheme; objectName: "vTheme"; mode: "dark" }
            AnimatedMediaPlayIcon { id: animPlay; objectName: "vPlay"; opticalSize: 16 }
            AnimatedMediaPlayIcon { id: animPlay20; objectName: "vPlay20"; opticalSize: 20 }
            AnimatedCopyIcon { id: animCopy; objectName: "vCopy" }
            AnimatedCloseIcon { id: animClose; objectName: "vClose" }
            AnimatedPlusIcon { id: animPlus; objectName: "vPlus" }
            AnimatedSparkleIcon { id: animSparkle; objectName: "vSparkle" }
            AnimatedDropArrow { id: animDrop; objectName: "vDrop" }
            AnimatedSoundIcon { id: animSound; objectName: "vSound" }
            MicroFolderGlyph { objectName: "vMicroFolder" }
            Rectangle {
                id: plusProbe
                objectName: "vPlusProbe"
                width: 20
                height: 20
                color: "#161922"
                WonderIcon {
                    anchors.centerIn: parent
                    name: "plus"
                    opticalSize: 20
                    color: "#FFFFFF"
                    animateColor: false
                }
            }
            Rectangle {
                objectName: "vFolderStaticClosedBox"
                width: 18
                height: 18
                color: "#161922"
                WonderIcon {
                    anchors.centerIn: parent
                    name: "folder"
                    opticalSize: 18
                    color: "#FFFFFF"
                    animateColor: false
                }
            }
            Rectangle {
                objectName: "vFolderProxyClosedBox"
                width: 18
                height: 18
                color: "#161922"
                AnimatedFolderIcon {
                    objectName: "vFolderProxyClosedIcon"
                    anchors.centerIn: parent
                    opticalSize: 18
                    open: false
                    color: "#FFFFFF"
                }
            }
            Rectangle {
                objectName: "vFolderStaticOpenBox"
                width: 18
                height: 18
                color: "#161922"
                WonderIcon {
                    anchors.centerIn: parent
                    name: "folder-open"
                    opticalSize: 18
                    color: "#FFFFFF"
                    animateColor: false
                }
            }
            Rectangle {
                objectName: "vFolderProxyOpenBox"
                width: 18
                height: 18
                color: "#161922"
                AnimatedFolderIcon {
                    objectName: "vFolderProxyOpenIcon"
                    anchors.centerIn: parent
                    opticalSize: 18
                    open: true
                    color: "#FFFFFF"
                }
            }
        }
    }
}
)QML";

                QQmlComponent comp(&engine);
                comp.setData(QByteArray(kHarnessQml), QUrl(QStringLiteral("qrc:/qt/qml/Ravel/Shell/VerifyIconsHarness.qml")));
                if (comp.isError()) {
                    reportStep(QStringLiteral("bootstrap"), false, comp.errorString());
                    qInstallMessageHandler(prevHandler);
                    capturedQtWarnings = nullptr;
                    QCoreApplication::exit(1);
                    return;
                }

                std::unique_ptr<QObject> harnessObj(comp.create());
                auto* sheetWin = qobject_cast<QQuickWindow*>(harnessObj.get());
                if (!sheetWin) {
                    reportStep(QStringLiteral("bootstrap"), false, QStringLiteral("harness did not create QQuickWindow"));
                    qInstallMessageHandler(prevHandler);
                    capturedQtWarnings = nullptr;
                    QCoreApplication::exit(1);
                    return;
                }

                sheetWin->show();
                QString const sheetDir = qEnvironmentVariable("RAVEL_ICON_SHEET_DIR").trimmed();
                QString const dprSuffix = sheetWin->devicePixelRatio() >= 1.5
                    ? QStringLiteral("@2x.png")
                    : QStringLiteral("@1x.png");

                // ---- Step 1: Catalog validity in Dark & Light + optional contact-sheet export ----
                {
                    config->setThemeMode(QStringLiteral("dark"));
                    config->setMotionMode(QStringLiteral("full"));
                    waitUntil([&]() {
                        QVariant res;
                        QMetaObject::invokeMethod(sheetWin, "inspectCatalog", Q_RETURN_ARG(QVariant, res));
                        QVariantMap m = res.toMap();
                        return m.value(QStringLiteral("unready")).toString().isEmpty();
                    }, 1500);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QVariant darkRes;
                    QMetaObject::invokeMethod(sheetWin, "inspectCatalog", Q_RETURN_ARG(QVariant, darkRes));
                    QVariantMap const darkMap = darkRes.toMap();

                    // Force AnimatedFolderIcon proxies into live proxy poses (0.002 & 0.998) before grabbing
                    if (auto* fClosedIcon = sheetWin->findChild<QQuickItem*>(QStringLiteral("vFolderProxyClosedIcon")))
                        fClosedIcon->setProperty("progress", 0.002);
                    if (auto* fOpenIcon = sheetWin->findChild<QQuickItem*>(QStringLiteral("vFolderProxyOpenIcon")))
                        fOpenIcon->setProperty("progress", 0.998);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QThread::msleep(20);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QImage const darkGrab = sheetWin->grabWindow();
                    if (!sheetDir.isEmpty()) {
                        QDir().mkpath(sheetDir);
                        darkGrab.save(QDir(sheetDir).filePath(QStringLiteral("icons-dark") + dprSuffix));
                    }

                    // ---- Step 1b: 1x pixel uniformity verification on Lucide `plus` (M5 12H19 M12 5V19) ----
                    {
                        auto* probeItem = sheetWin->findChild<QQuickItem*>(QStringLiteral("vPlusProbe"));
                        bool pixelOk = false;
                        QString pixelDetail = QStringLiteral("probe missing or grab failed");
                        if (probeItem && !darkGrab.isNull()) {
                            qreal const dpr = (sheetWin->width() > 0)
                                ? (static_cast<qreal>(darkGrab.width()) / static_cast<qreal>(sheetWin->width()))
                                : 1.0;
                            QPointF const topLeft = probeItem->mapToScene(QPointF(0, 0));
                            QRect const cropRect(
                                qRound(topLeft.x() * dpr),
                                qRound(topLeft.y() * dpr),
                                qRound(probeItem->width() * dpr),
                                qRound(probeItem->height() * dpr));
                            QImage const probeImg = darkGrab.copy(cropRect).convertToFormat(QImage::Format_ARGB32);
                            if (!sheetDir.isEmpty() && !probeImg.isNull())
                                probeImg.save(QDir(sheetDir).filePath(QStringLiteral("plus-probe") + dprSuffix));

                            auto lumAt = [&](int lx, int ly) -> int {
                                int const px = std::clamp(qRound(lx * dpr), 0, probeImg.width() - 1);
                                int const py = std::clamp(qRound(ly * dpr), 0, probeImg.height() - 1);
                                QRgb const c = probeImg.pixel(px, py);
                                return (qRed(c) * 299 + qGreen(c) * 587 + qBlue(c) * 114) / 1000;
                            };
                            auto maxLumInBox = [&](int x0, int y0, int x1, int y1) -> int {
                                int best = 0;
                                for (int y = y0; y <= y1; ++y) {
                                    for (int x = x0; x <= x1; ++x)
                                        best = std::max(best, lumAt(x, y));
                                }
                                return best;
                            };

                            if (probeImg.width() >= 20 && probeImg.height() >= 20) {
                                // At 20x20 logical px, Lucide plus M5 12H19 M12 5V19 maps to:
                                // center (10, 10), shafts x/y in [4.17..15.83].
                                int const bgLum = lumAt(1, 1);
                                int const centerLum = maxLumInBox(9, 9, 10, 10);
                                int const hLeftLum = maxLumInBox(6, 9, 7, 10);
                                int const hRightLum = maxLumInBox(12, 9, 13, 10);
                                int const vTopLum = maxLumInBox(9, 6, 10, 7);
                                int const vBotLum = maxLumInBox(9, 12, 10, 13);
                                int const minShaft = std::min({ hLeftLum, hRightLum, vTopLum, vBotLum });
                                int const tipsMax = std::max({
                                    maxLumInBox(4, 9, 5, 10),
                                    maxLumInBox(14, 9, 15, 10),
                                    maxLumInBox(9, 4, 10, 5),
                                    maxLumInBox(9, 14, 10, 15),
                                });

                                // Center & mid-shafts must be solid bright white and never dimmer than tips
                                pixelOk = (bgLum < 45)
                                    && (centerLum >= 200)
                                    && (minShaft >= 200)
                                    && (centerLum >= tipsMax - 12)
                                    && (minShaft >= tipsMax - 12);
                                pixelDetail = QStringLiteral("bg=%1 center=%2 shafts=[%3,%4,%5,%6] tipsMax=%7 dpr=%8")
                                                  .arg(bgLum)
                                                  .arg(centerLum)
                                                  .arg(hLeftLum)
                                                  .arg(hRightLum)
                                                  .arg(vTopLum)
                                                  .arg(vBotLum)
                                                  .arg(tipsMax)
                                                  .arg(dpr, 0, 'f', 1);
                            }
                        }
                        reportStep(QStringLiteral("1b.plus-pixel-uniformity"), pixelOk, pixelDetail);
                    }

                    // ---- Step 1c: AnimatedFolderIcon static-vs-proxy zero-snap pixel diff check ----
                    {
                        auto* scBox = sheetWin->findChild<QQuickItem*>(QStringLiteral("vFolderStaticClosedBox"));
                        auto* pcBox = sheetWin->findChild<QQuickItem*>(QStringLiteral("vFolderProxyClosedBox"));
                        auto* soBox = sheetWin->findChild<QQuickItem*>(QStringLiteral("vFolderStaticOpenBox"));
                        auto* poBox = sheetWin->findChild<QQuickItem*>(QStringLiteral("vFolderProxyOpenBox"));
                        bool folderDiffOk = false;
                        QString folderDetail = QStringLiteral("probe missing or grab failed");
                        if (scBox && pcBox && soBox && poBox && !darkGrab.isNull()) {
                            qreal const dpr = (sheetWin->width() > 0)
                                ? (static_cast<qreal>(darkGrab.width()) / static_cast<qreal>(sheetWin->width()))
                                : 1.0;
                            auto cropBox = [&](QQuickItem* item) -> QImage {
                                QPointF const tl = item->mapToScene(QPointF(0, 0));
                                QRect const r(
                                    qRound(tl.x() * dpr),
                                    qRound(tl.y() * dpr),
                                    qRound(item->width() * dpr),
                                    qRound(item->height() * dpr));
                                return darkGrab.copy(r).convertToFormat(QImage::Format_ARGB32);
                            };
                            QImage const scImg = cropBox(scBox);
                            QImage const pcImg = cropBox(pcBox);
                            QImage const soImg = cropBox(soBox);
                            QImage const poImg = cropBox(poBox);

                            auto comparePair = [](QImage const& a, QImage const& b, int& outMaxDiff, double& outMeanDiff, int& outNonBgPixels) {
                                outMaxDiff = 255;
                                outMeanDiff = 255.0;
                                outNonBgPixels = 0;
                                if (a.isNull() || b.isNull() || a.size() != b.size() || a.width() <= 0 || a.height() <= 0)
                                    return;
                                int maxD = 0;
                                qint64 sumD = 0;
                                int nonBg = 0;
                                int const w = a.width();
                                int const h = a.height();
                                for (int y = 0; y < h; ++y) {
                                    for (int x = 0; x < w; ++x) {
                                        QRgb const ca = a.pixel(x, y);
                                        QRgb const cb = b.pixel(x, y);
                                        int const la = (qRed(ca) * 299 + qGreen(ca) * 587 + qBlue(ca) * 114) / 1000;
                                        int const lb = (qRed(cb) * 299 + qGreen(cb) * 587 + qBlue(cb) * 114) / 1000;
                                        if (la > 60)
                                            ++nonBg;
                                        int const d = std::abs(la - lb);
                                        maxD = std::max(maxD, d);
                                        sumD += d;
                                    }
                                }
                                outMaxDiff = maxD;
                                outMeanDiff = static_cast<double>(sumD) / static_cast<double>(w * h);
                                outNonBgPixels = nonBg;
                            };

                            int closedMax = 255, openMax = 255;
                            int closedInk = 0, openInk = 0;
                            double closedMean = 255.0, openMean = 255.0;
                            comparePair(scImg, pcImg, closedMax, closedMean, closedInk);
                            comparePair(soImg, poImg, openMax, openMean, openInk);

                            // Both static icons must have real rendered ink, and proxy must match with
                            // near-zero luminance difference (no extra line, doubled edge, or notch).
                            folderDiffOk = (closedInk >= 20) && (openInk >= 20)
                                && (closedMax <= 12) && (closedMean <= 1.0)
                                && (openMax <= 12) && (openMean <= 1.0);
                            folderDetail = QStringLiteral("closed[max=%1 mean=%2 ink=%3] open[max=%4 mean=%5 ink=%6] dpr=%7")
                                               .arg(closedMax)
                                               .arg(closedMean, 0, 'f', 2)
                                               .arg(closedInk)
                                               .arg(openMax)
                                               .arg(openMean, 0, 'f', 2)
                                               .arg(openInk)
                                               .arg(dpr, 0, 'f', 1);
                        }
                        reportStep(QStringLiteral("1c.folder-proxy-zero-snap"), folderDiffOk, folderDetail);
                    }

                    config->setThemeMode(QStringLiteral("light"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QThread::msleep(30);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QVariant lightRes;
                    QMetaObject::invokeMethod(sheetWin, "inspectCatalog", Q_RETURN_ARG(QVariant, lightRes));
                    QVariantMap const lightMap = lightRes.toMap();

                    if (!sheetDir.isEmpty()) {
                        QImage const lightImg = sheetWin->grabWindow();
                        lightImg.save(QDir(sheetDir).filePath(QStringLiteral("icons-light") + dprSuffix));
                    }

                    config->setThemeMode(QStringLiteral("dark"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                    int const rendererType = darkMap.value(QStringLiteral("renderer")).toInt();
                    QString const rendererName = (rendererType == 3)
                        ? QStringLiteral("CurveRenderer")
                        : (rendererType == 2
                            ? QStringLiteral("SoftwareRenderer")
                            : (rendererType == 1 ? QStringLiteral("GeometryRenderer") : QStringLiteral("UnknownRenderer")));

                    bool const darkOk = darkMap.value(QStringLiteral("invalid")).toString().isEmpty()
                        && darkMap.value(QStringLiteral("unready")).toString().isEmpty()
                        && darkMap.value(QStringLiteral("emptyRect")).toString().isEmpty()
                        && darkMap.value(QStringLiteral("total")).toInt() > 0;
                    bool const lightOk = lightMap.value(QStringLiteral("invalid")).toString().isEmpty()
                        && lightMap.value(QStringLiteral("unready")).toString().isEmpty()
                        && lightMap.value(QStringLiteral("emptyRect")).toString().isEmpty();

                    reportStep(
                        QStringLiteral("1.catalog-validity"),
                        darkOk && lightOk,
                        QStringLiteral("instances=%1 rendererType=%2(%3) darkInvalid=[%4] darkUnready=[%5] darkEmpty=[%6]")
                            .arg(darkMap.value(QStringLiteral("total")).toInt())
                            .arg(rendererName)
                            .arg(rendererType)
                            .arg(darkMap.value(QStringLiteral("invalid")).toString())
                            .arg(darkMap.value(QStringLiteral("unready")).toString())
                            .arg(darkMap.value(QStringLiteral("emptyRect")).toString()));
                }

                auto* vFolder = sheetWin->findChild<QQuickItem*>(QStringLiteral("vFolder"));
                auto* vSidebar = sheetWin->findChild<QQuickItem*>(QStringLiteral("vSidebar"));
                auto* vReload = sheetWin->findChild<QQuickItem*>(QStringLiteral("vReload"));
                auto* vNavBack = sheetWin->findChild<QQuickItem*>(QStringLiteral("vNavBack"));
                auto* vGear = sheetWin->findChild<QQuickItem*>(QStringLiteral("vGear"));
                auto* vDownload = sheetWin->findChild<QQuickItem*>(QStringLiteral("vDownload"));
                auto* vTheme = sheetWin->findChild<QQuickItem*>(QStringLiteral("vTheme"));
                auto* vPlay = sheetWin->findChild<QQuickItem*>(QStringLiteral("vPlay"));
                auto* vCopy = sheetWin->findChild<QQuickItem*>(QStringLiteral("vCopy"));
                auto* vClose = sheetWin->findChild<QQuickItem*>(QStringLiteral("vClose"));
                auto* vPlus = sheetWin->findChild<QQuickItem*>(QStringLiteral("vPlus"));
                auto* vSparkle = sheetWin->findChild<QQuickItem*>(QStringLiteral("vSparkle"));
                auto* vDrop = sheetWin->findChild<QQuickItem*>(QStringLiteral("vDrop"));
                auto* vSound = sheetWin->findChild<QQuickItem*>(QStringLiteral("vSound"));

                bool const allAnimatedFound = vFolder && vSidebar && vReload && vNavBack && vGear
                    && vDownload && vTheme && vPlay && vCopy && vClose && vPlus && vSparkle && vDrop && vSound;

                // ---- Step 2: Full motion completes to pixel-exact rest poses ----
                {
                    config->setMotionMode(QStringLiteral("full"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    bool fullOk = allAnimatedFound;
                    if (allAnimatedFound) {
                        vFolder->setProperty("open", true);
                        vSidebar->setProperty("collapsed", true);
                        vTheme->setProperty("mode", QStringLiteral("light"));
                        vPlay->setProperty("playing", true);
                        vCopy->setProperty("copied", true);
                        vClose->setProperty("mode", QStringLiteral("minus"));
                        vSound->setProperty("muted", true);
                        QMetaObject::invokeMethod(vNavBack, "impulse");
                        QMetaObject::invokeMethod(vGear, "impulse");
                        QMetaObject::invokeMethod(vDownload, "pulse");
                        QMetaObject::invokeMethod(vPlus, "impulse");
                        QMetaObject::invokeMethod(vSparkle, "impulse");
                        QMetaObject::invokeMethod(vDrop, "impulse");
                        QMetaObject::invokeMethod(vReload, "impulse");

                        bool const settled = waitUntil([&]() {
                            return !vFolder->property("animating").toBool()
                                && !vSidebar->property("animating").toBool()
                                && !vReload->property("animating").toBool()
                                && !vNavBack->property("animating").toBool()
                                && !vGear->property("animating").toBool()
                                && !vDownload->property("animating").toBool()
                                && !vTheme->property("animating").toBool()
                                && !vPlay->property("animating").toBool()
                                && !vCopy->property("animating").toBool()
                                && !vClose->property("animating").toBool()
                                && !vPlus->property("animating").toBool()
                                && !vSparkle->property("animating").toBool()
                                && !vDrop->property("animating").toBool()
                                && !vSound->property("animating").toBool();
                        }, 2500);

                        fullOk = settled
                            && vSidebar->property("opticalSize").toInt() == 18
                            && qFuzzyCompare(vFolder->property("progress").toReal() + 1.0, 2.0)
                            && qFuzzyCompare(vSidebar->property("barX").toReal(), 5.5)
                            && qFuzzyIsNull(vReload->property("angle").toReal())
                            && qFuzzyIsNull(vNavBack->property("offsetX").toReal())
                            && qFuzzyIsNull(vGear->property("angle").toReal())
                            && qFuzzyIsNull(vDownload->property("arrowOffsetY").toReal())
                            && vTheme->property("displayedMode").toString() == QLatin1String("light")
                            && qFuzzyCompare(vPlay->property("progress").toReal() + 1.0, 2.0)
                            && vCopy->property("visualState").toString() == QLatin1String("check")
                            && qFuzzyCompare(vClose->property("progress").toReal() + 1.0, 2.0)
                            && qFuzzyIsNull(vPlus->property("angle").toReal())
                            && qFuzzyIsNull(vSparkle->property("angle").toReal())
                            && qFuzzyIsNull(vDrop->property("offsetY").toReal())
                            && vSound->property("visualState").toString() == QLatin1String("muted");
                    }
                    reportStep(
                        QStringLiteral("2.animated-full-motion"),
                        fullOk,
                        allAnimatedFound
                            ? QStringLiteral("folder=%1 barX=%2 reloadAngle=%3 gearAngle=%4 play=%5 copy=%6")
                                  .arg(vFolder->property("progress").toReal())
                                  .arg(vSidebar->property("barX").toReal())
                                  .arg(vReload->property("angle").toReal())
                                  .arg(vGear->property("angle").toReal())
                                  .arg(vPlay->property("progress").toReal())
                                  .arg(vCopy->property("visualState").toString())
                            : QStringLiteral("missing animated components"));
                }

                // ---- Step 3: Reduced/off motion snaps in 0ms and suppresses transients ----
                {
                    config->setMotionMode(QStringLiteral("off"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    bool offOk = allAnimatedFound;
                    if (allAnimatedFound) {
                        vFolder->setProperty("open", false);
                        vSidebar->setProperty("collapsed", false);
                        vSidebar->setProperty("side", QStringLiteral("right"));
                        vTheme->setProperty("mode", QStringLiteral("system"));
                        vPlay->setProperty("playing", false);
                        vCopy->setProperty("copied", false);
                        vClose->setProperty("mode", QStringLiteral("close"));
                        vSound->setProperty("muted", false);
                        vReload->setProperty("loading", true);
                        QMetaObject::invokeMethod(vNavBack, "impulse");
                        QMetaObject::invokeMethod(vGear, "impulse");
                        QMetaObject::invokeMethod(vDownload, "pulse");
                        QMetaObject::invokeMethod(vPlus, "impulse");
                        QMetaObject::invokeMethod(vSparkle, "impulse");
                        QMetaObject::invokeMethod(vDrop, "impulse");
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                        offOk = !vFolder->property("animating").toBool()
                            && !vSidebar->property("animating").toBool()
                            && !vReload->property("animating").toBool()
                            && !vNavBack->property("animating").toBool()
                            && !vGear->property("animating").toBool()
                            && !vDownload->property("animating").toBool()
                            && !vTheme->property("animating").toBool()
                            && !vPlay->property("animating").toBool()
                            && !vCopy->property("animating").toBool()
                            && !vClose->property("animating").toBool()
                            && !vPlus->property("animating").toBool()
                            && !vSparkle->property("animating").toBool()
                            && !vDrop->property("animating").toBool()
                            && !vSound->property("animating").toBool()
                            && qFuzzyIsNull(vFolder->property("progress").toReal())
                            && qFuzzyCompare(vSidebar->property("barX").toReal(), 15.0)
                            && !vReload->property("spinning").toBool()
                            && vReload->property("showingStop").toBool()
                            && qFuzzyIsNull(vReload->property("angle").toReal())
                            && vTheme->property("displayedMode").toString() == QLatin1String("system")
                            && qFuzzyIsNull(vPlay->property("progress").toReal())
                            && vCopy->property("visualState").toString() == QLatin1String("copy")
                            && qFuzzyIsNull(vClose->property("progress").toReal())
                            && vSound->property("visualState").toString() == QLatin1String("unmuted");
                    }
                    reportStep(
                        QStringLiteral("3.animated-reduced-motion"),
                        offOk,
                        allAnimatedFound
                            ? QStringLiteral("folder=%1 barX=%2 reloadSpin=%3 stop=%4 theme=%5")
                                  .arg(vFolder->property("progress").toReal())
                                  .arg(vSidebar->property("barX").toReal())
                                  .arg(vReload->property("spinning").toBool() ? "true" : "false")
                                  .arg(vReload->property("showingStop").toBool() ? "true" : "false")
                                  .arg(vTheme->property("displayedMode").toString())
                            : QStringLiteral("missing animated components"));
                }

                // ---- Step 4: Reload loop gating under live motion mode switch ----
                {
                    bool loopOk = false;
                    if (vReload) {
                        vReload->setProperty("loading", false);
                        vReload->setProperty("hovered", false);
                        config->setMotionMode(QStringLiteral("full"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                        vReload->setProperty("loading", true);
                        bool const startedSpin = waitUntil([&]() {
                            return vReload->property("spinning").toBool() && !vReload->property("showingStop").toBool();
                        }, 1000);

                        config->setMotionMode(QStringLiteral("off"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        bool const stoppedInOff = !vReload->property("spinning").toBool()
                            && qFuzzyIsNull(vReload->property("angle").toReal())
                            && vReload->property("showingStop").toBool();

                        config->setMotionMode(QStringLiteral("full"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        vReload->setProperty("loading", false);
                        bool const settledBack = waitUntil([&]() {
                            return !vReload->property("animating").toBool() && qFuzzyIsNull(vReload->property("angle").toReal());
                        }, 1500);

                        loopOk = startedSpin && stoppedInOff && settledBack;
                    }
                    reportStep(QStringLiteral("4.reload-loop-gating"), loopOk);
                }

                sheetWin->close();
                harnessObj.reset();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                qInstallMessageHandler(prevHandler);
                capturedQtWarnings = nullptr;

                // ---- Step 5: Zero QML/Shape warnings & zero live user-config/runtime touches ----
                {
                    QFileInfo const cfgAfter(realUserRavelConfigDir);
                    bool const cfgUntouched = (cfgAfter.exists() == realUserRavelExistedBefore)
                        && ((!cfgAfter.exists()) || cfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);
                    bool runtimeUntouched = true;
                    if (!realUserRavelRuntimeDir.isEmpty()) {
                        QFileInfo const rtAfter(realUserRavelRuntimeDir);
                        runtimeUntouched = (rtAfter.exists() == realRuntimeExistedBefore)
                            && ((!rtAfter.exists()) || rtAfter.lastModified().toMSecsSinceEpoch() == realRuntimeMtimeBefore);
                    }
                    bool const step5Ok = qmlWarnings.isEmpty() && qtMsgWarnings.isEmpty() && cfgUntouched && runtimeUntouched;
                    if (!qtMsgWarnings.isEmpty()) {
                        for (QString const& w : qtMsgWarnings)
                            std::cerr << "  captured Qt warning: " << w.toStdString() << "\n";
                    }
                    reportStep(
                        QStringLiteral("5.warnings-and-isolation"),
                        step5Ok,
                        QStringLiteral("qmlWarnings=%1 qtWarnings=%2 configUntouched=%3 runtimeUntouched=%4")
                            .arg(qmlWarnings.size())
                            .arg(qtMsgWarnings.size())
                            .arg(cfgUntouched ? "true" : "false")
                            .arg(runtimeUntouched ? "true" : "false"));
                }

                if (iconFailures > 0) {
                    std::cerr << "ravel-shell: verify-icons FAILED (" << iconFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-icons OK (7/7 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
