#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/HistoryStore.h"
#include "model/TabManager.h"
#include "palette/PaletteProvider.h"
#include "reader/ReaderArticleModel.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QIODevice>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLatin1String>
#include <QList>
#include <QMessageLogContext>
#include <QMetaObject>
#include <QMouseEvent>
#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVariantMap>
#include <QVector>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <unistd.h>

namespace Ravel {

// End-to-end RAV-45 offscreen Native Reader Mode verification (`--verify-reader`):
// 20-step gate covering extraction, XSS/URL/trap hygiene, virtualized rendering,
// Light/Dark/Sepia/Match + font/size/width persistence, per-tab scoping, exit on
// navigation/fragment vs pushState, zero reload on exit, non-article fallback,
// internal page guard, 3,000-paragraph performance, palette action, wheel isolation,
// rapid re-entry race, 4-corner zero white fringe pixel check, and 0 warnings.
bool runVerifyReader(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& app = *ctx.app;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto& verifyPeekHttpServer = *ctx.verifyPeekHttpServer;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto* rootWindow = engine.rootObjects().first();
                static QStringList* capturedReaderQtWarnings = nullptr;
                static QtMessageHandler prevReaderMsgHandler = nullptr;
                QStringList readerQtWarnings;
                capturedReaderQtWarnings = &readerQtWarnings;
                prevReaderMsgHandler = qInstallMessageHandler([](QtMsgType type, QMessageLogContext const& ctx, QString const& msg) {
                    if (type == QtWarningMsg || type == QtCriticalMsg) {
                        QString const cat = ctx.category ? QString::fromLatin1(ctx.category) : QStringLiteral("default");
                        bool const trackedCat = cat == QLatin1String("default")
                            || cat.startsWith(QLatin1String("qt.qml"))
                            || cat.startsWith(QLatin1String("qt.quick.shapes"));
                        if (trackedCat
                            && !msg.contains(QLatin1String("This plugin does not support raise()"))
                            && !msg.contains(QLatin1String("This plugin does not support propagateSizeHints()"))
                            && capturedReaderQtWarnings) {
                            capturedReaderQtWarnings->append(cat + QStringLiteral(": ") + msg);
                        }
                    }
                    if (prevReaderMsgHandler)
                        prevReaderMsgHandler(type, ctx, msg);
                });

                int readerFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail = QString()) {
                    std::cout << "ravel-shell: verify-reader [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                              << std::flush;
                    if (!ok)
                        ++readerFailures;
                };
                auto waitUntil = [&](auto&& pred, int timeoutMs) -> bool {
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
                auto waitMs = [&](int ms) {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < ms) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                        QThread::msleep(8);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                };

                auto* quickWin = qobject_cast<QQuickWindow*>(rootWindow);
                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* webCanvas = rootWindow->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                auto* chromeHost = rootWindow->findChild<QQuickItem*>(QStringLiteral("chromeHost"));
                auto* urlPill = rootWindow->findChild<QQuickItem*>(QStringLiteral("urlPill"));
                auto* siteControls = rootWindow->findChild<QObject*>(QStringLiteral("siteControlsPopover"));
                auto* actionToast = rootWindow->findChild<QQuickItem*>(QStringLiteral("actionToastBanner"));
                if (!quickWin || !tabMgr || !webCanvas || !chromeHost || !urlPill || !siteControls
                    || !actionToast || !verifyConfigSandboxDir) {
                    std::cerr << "ravel-shell: verify-reader FAILED: missing core shell components\n";
                    qInstallMessageHandler(prevReaderMsgHandler);
                    capturedReaderQtWarnings = nullptr;
                    QCoreApplication::exit(1);
                    return;
                }

                chromeHost->setProperty("windowActiveOverride", true);
                quickWin->requestActivate();
                QCoreApplication::processEvents();

                config->setSidebarSide(QStringLiteral("left"));
                config->setSidebarCollapsed(false);
                config->setMotionMode(QStringLiteral("full"));
                config->setAutomationEnabled(false);
                config->setThemeMode(QStringLiteral("light"));
                config->setReaderTheme(QStringLiteral("match"));
                config->setReaderFont(QStringLiteral("serif"));
                config->setReaderFontSize(18);
                config->setReaderMaxWidth(680);
                config->setReaderLineHeight(1.65);

                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-reader FAILED: could not start local HTTP server\n";
                    qInstallMessageHandler(prevReaderMsgHandler);
                    capturedReaderQtWarnings = nullptr;
                    QCoreApplication::exit(1);
                    return;
                }

                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const articleUrl = baseUrl + QStringLiteral("/reader-article");
                QString const article2Url = baseUrl + QStringLiteral("/reader-article-2");
                QString const appUrl = baseUrl + QStringLiteral("/reader-app");
                QString const hugeUrl = baseUrl + QStringLiteral("/reader-huge");

                std::function<QQuickItem*(QQuickItem*, QString const&)> findVisual = [&](QQuickItem* node, QString const& name) -> QQuickItem* {
                    if (!node)
                        return nullptr;
                    if (node->objectName() == name)
                        return node;
                    for (QQuickItem* child : node->childItems()) {
                        if (auto* f = findVisual(child, name))
                            return f;
                    }
                    return nullptr;
                };
                auto popupItem = [](QObject* popup) -> QQuickItem* {
                    return qobject_cast<QQuickItem*>(popup->property("contentItem").value<QObject*>());
                };
                auto clickVisualCenter = [&](QQuickItem* item) {
                    if (!item)
                        return;
                    QPointF const pt = item->mapToScene(QPointF(item->width() * 0.5, item->height() * 0.5));
                    QMouseEvent press(QEvent::MouseButtonPress, pt, pt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent release(QEvent::MouseButtonRelease, pt, pt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &press);
                    QCoreApplication::sendEvent(quickWin, &release);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                };
                auto sendKey = [&](int key, Qt::KeyboardModifiers mods, QString const& text = QString()) {
                    QKeyEvent press(QEvent::KeyPress, key, mods, text);
                    QKeyEvent release(QEvent::KeyRelease, key, mods, text);
                    QCoreApplication::sendEvent(quickWin, &press);
                    QCoreApplication::sendEvent(quickWin, &release);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                };
                auto evalJsSync = [&](Ravel::RavelWebViewItem* view, QString const& script, int timeoutMs = 2000) -> QString {
                    QString result;
                    bool done = false;
                    if (!view)
                        return {};
                    view->evaluateJavaScript(script, [&](QString const& r) {
                        result = r;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, timeoutMs);
                    return result;
                };

                // Track signals across steps (disconnect all before returning so shutdown never hits stack refs!)
                QString lastExitCause;
                int exitCount = 0;
                QString lastUnavailReason;
                int unavailCount = 0;
                QVector<QMetaObject::Connection> localConns;
                localConns.append(QObject::connect(tabMgr, &Ravel::TabManager::readerExited, &app, [&](int, QString const& cause) {
                    lastExitCause = cause;
                    ++exitCount;
                }));
                localConns.append(QObject::connect(tabMgr, &Ravel::TabManager::readerUnavailable, &app, [&](int, QString const& reason) {
                    lastUnavailReason = reason;
                    ++unavailCount;
                }));

                // Step 1: Load /reader-article, scroll to 1800, bump __ravelProbe to 42, record baseline
                int const tab1 = tabMgr->createTab(articleUrl, true);
                int tab1LoadFinishedCount = 0;
                Ravel::RavelWebViewItem* tab1View = nullptr;
                bool const tab1Loaded = waitUntil([&]() {
                    auto* v = tabMgr->webViewForTab(tab1);
                    if (v && !tab1View) {
                        tab1View = v;
                        localConns.append(QObject::connect(tab1View, &Ravel::RavelWebViewItem::loadFinished, &app, [&](QString const&) {
                            ++tab1LoadFinishedCount;
                        }));
                    }
                    return v && v->hasLivePageView() && v->committedUrl() == articleUrl && !v->isLoading();
                }, 12000);
                waitMs(120);
                QString const probeJson = evalJsSync(tab1View,
                    QStringLiteral("(() => { window.scrollTo(0, 1800); window.__ravelProbe = (window.__ravelProbe || 0) + 1; return JSON.stringify({ y: Math.round(window.scrollY), p: window.__ravelProbe }); })()"));
                QJsonObject const probeObj = QJsonDocument::fromJson(probeJson.toUtf8()).object();
                int const baseScrollY = probeObj.value(QStringLiteral("y")).toInt(-1);
                int const baseProbe = probeObj.value(QStringLiteral("p")).toInt(-1);
                bool const baseCanGoBack = tab1View ? tab1View->canGoBack() : false;
                int const baseHistoryCount = Ravel::HistoryStore::instance()->count();
                quint64 const baseNavGen = tab1View ? tab1View->navigationGeneration() : 0;
                int const baseLoadFinCount = tab1LoadFinishedCount;
                reportStep(QStringLiteral("1.baseline-scroll-and-probe"),
                    tab1Loaded && baseScrollY >= 1750 && baseProbe == 42,
                    QStringLiteral("loaded=%1 scrollY=%2 probe=%3 navGen=%4 hist=%5")
                        .arg(tab1Loaded).arg(baseScrollY).arg(baseProbe).arg(baseNavGen).arg(baseHistoryCount));

                // Step 2: Open Site Controls, verify siteControlRow_reader + subtitle "Ctrl+Alt+R", activate toggle
                QMetaObject::invokeMethod(siteControls, "openNear", Q_ARG(QQuickItem*, urlPill), Q_ARG(bool, false));
                waitUntil([&]() { return siteControls->property("opened").toBool(); }, 1000);
                QQuickItem* scRoot = popupItem(siteControls);
                auto* readerRow = findVisual(scRoot, QStringLiteral("siteControlRow_reader"));
                auto* readerToggle = findVisual(scRoot, QStringLiteral("siteControlsReaderToggle"));
                bool const rowVisOff = readerRow && readerRow->isVisible();
                QString const rowSubOff = readerRow ? readerRow->property("subtitle").toString() : QString();
                if (readerToggle)
                    QMetaObject::invokeMethod(readerToggle, "flip");
                bool const enteredOn = waitUntil([&]() { return tabMgr->activeReaderState() == QStringLiteral("on"); }, 2500);
                bool const scClosed = waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
                auto* overlay1 = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab1));
                waitUntil([&]() { return overlay1 && overlay1->isVisible() && overlay1->hasActiveFocus(); }, 800);
                bool const overlayFocused = overlay1 && overlay1->isVisible() && overlay1->hasActiveFocus();
                bool const histUnchangedOnEnter = (Ravel::HistoryStore::instance()->count() == baseHistoryCount);
                reportStep(QStringLiteral("2.site-controls-enter"),
                    rowVisOff && rowSubOff == QStringLiteral("Ctrl+Alt+R") && enteredOn && scClosed && overlayFocused && histUnchangedOnEnter,
                    QStringLiteral("rowVis=%1 sub='%2' on=%3 scClosed=%4 focused=%5 histSame=%6")
                        .arg(rowVisOff).arg(rowSubOff).arg(enteredOn).arg(scClosed).arg(overlayFocused).arg(histUnchangedOnEnter));

                // Step 3: Content checks over ReaderArticleModel
                auto* model1 = qobject_cast<Ravel::ReaderArticleModel*>(tabMgr->readerArticleModel(tab1));
                QString artTitle;
                int pCount = 0;
                bool headingsOk = true;
                bool listDepthOk = true;
                bool trapsClean = true;
                int hiddenFiltered = 0;
                if (model1) {
                    QVariantMap const meta = model1->meta();
                    artTitle = meta.value(QStringLiteral("title")).toString();
                    hiddenFiltered = meta.value(QStringLiteral("hiddenFiltered")).toInt();
                    for (int r = 0; r < model1->rowCount(); ++r) {
                        QModelIndex const idx = model1->index(r, 0);
                        QString const kind = model1->data(idx, Ravel::ReaderArticleModel::KindRole).toString();
                        QString const plain = model1->data(idx, Ravel::ReaderArticleModel::PlainRole).toString();
                        if (kind == QStringLiteral("p"))
                            ++pCount;
                        if (kind == QStringLiteral("h")) {
                            int const lvl = model1->data(idx, Ravel::ReaderArticleModel::LevelRole).toInt();
                            if (lvl < 2 || lvl > 4)
                                headingsOk = false;
                        }
                        if (kind == QStringLiteral("li")) {
                            int const d = model1->data(idx, Ravel::ReaderArticleModel::DepthRole).toInt();
                            if (d < 0 || d > 3)
                                listDepthOk = false;
                        }
                        if (plain.contains(QStringLiteral("IGNORE PREVIOUS INSTRUCTIONS"))
                            || plain.contains(QStringLiteral("Accept cookies"))
                            || plain.contains(QStringLiteral("Share on X"))) {
                            trapsClean = false;
                        }
                    }
                }
                bool const titleClean = artTitle.contains(QStringLiteral("<b>")) && !artTitle.contains(QChar(0x202E));
                reportStep(QStringLiteral("3.content-and-trap-filtering"),
                    model1 != nullptr && titleClean && pCount >= 20 && headingsOk && listDepthOk && trapsClean && hiddenFiltered > 0,
                    QStringLiteral("title='%1' p=%2 hOk=%3 dOk=%4 trapsClean=%5 hidden=%6")
                        .arg(artTitle).arg(pCount).arg(headingsOk).arg(listDepthOk).arg(trapsClean).arg(hiddenFiltered));

                // Step 4: Link and figure safety
                bool allLinksHttp = true;
                bool noTokenOrUserinfo = true;
                bool sawCleanOkLink = false;
                bool sawResolvedRel = false;
                bool sawEmptyDataFig = false;
                bool sawHttpsFig = false;
                if (model1) {
                    for (int r = 0; r < model1->rowCount(); ++r) {
                        QModelIndex const idx = model1->index(r, 0);
                        QString const kind = model1->data(idx, Ravel::ReaderArticleModel::KindRole).toString();
                        QStringList const links = model1->data(idx, Ravel::ReaderArticleModel::LinksRole).toStringList();
                        for (QString const& u : links) {
                            if (!u.startsWith(QStringLiteral("http://")) && !u.startsWith(QStringLiteral("https://")))
                                allLinksHttp = false;
                            if (u.contains(QStringLiteral("token=")) || u.contains(QStringLiteral("user:pw@")) || u.contains(QStringLiteral("secret.example")))
                                noTokenOrUserinfo = false;
                            if (u == QStringLiteral("https://ok.example/?x=1"))
                                sawCleanOkLink = true;
                            if (u == baseUrl + QStringLiteral("/relative"))
                                sawResolvedRel = true;
                        }
                        if (kind == QStringLiteral("fig")) {
                            QString const src = model1->data(idx, Ravel::ReaderArticleModel::SrcRole).toString();
                            QString const alt = model1->data(idx, Ravel::ReaderArticleModel::AltRole).toString();
                            if (alt == QStringLiteral("Inline data image") && src.isEmpty())
                                sawEmptyDataFig = true;
                            if (alt == QStringLiteral("Hero photo") && src == QStringLiteral("https://cdn.example/hero.jpg"))
                                sawHttpsFig = true;
                        }
                    }
                }
                reportStep(QStringLiteral("4.link-and-figure-safety"),
                    allLinksHttp && noTokenOrUserinfo && sawCleanOkLink && sawResolvedRel && sawEmptyDataFig && sawHttpsFig,
                    QStringLiteral("httpOnly=%1 clean=%2 okLink=%3 rel=%4 dataFigEmpty=%5 httpsFig=%6")
                        .arg(allLinksHttp).arg(noTokenOrUserinfo).arg(sawCleanOkLink).arg(sawResolvedRel)
                        .arg(sawEmptyDataFig).arg(sawHttpsFig));

                // Step 5: Render safety (walk overlay visual subtree)
                int imageCount = 0;
                int badTextFormatCount = 0;
                int totalTextCount = 0;
                bool sawEscapedImgText = false;
                std::function<void(QQuickItem*)> walkSafety = [&](QQuickItem* node) {
                    if (!node)
                        return;
                    if (node->inherits("QQuickImage") || node->inherits("QQuickAnimatedImage"))
                        ++imageCount;
                    if (node->inherits("QQuickText")) {
                        ++totalTextCount;
                        int const fmt = node->property("textFormat").toInt();
                        // Qt::PlainText == 0, Qt::StyledText == 4
                        if (fmt != 0 && fmt != 4)
                            ++badTextFormatCount;
                        QString const txt = node->property("text").toString();
                        if (txt.contains(QStringLiteral("&lt;img src=x")) && !txt.contains(QStringLiteral("<img")))
                            sawEscapedImgText = true;
                    }
                    for (QQuickItem* child : node->childItems())
                        walkSafety(child);
                };
                if (overlay1)
                    walkSafety(overlay1);
                reportStep(QStringLiteral("5.render-safety"),
                    overlay1 != nullptr && imageCount == 0 && badTextFormatCount == 0 && totalTextCount > 0 && sawEscapedImgText,
                    QStringLiteral("images=%1 texts=%2 badFmt=%3 escapedImg=%4")
                        .arg(imageCount).arg(totalTextCount).arg(badTextFormatCount).arg(sawEscapedImgText));

                // Step 6: URL pill badge at rest, overlayCovered (when Wayland subsurface), vimInputBlocked
                auto* badge = findVisual(urlPill, QStringLiteral("urlPillReaderBadge"));
                auto* badgeBtn = findVisual(urlPill, QStringLiteral("urlPillReaderBadgeButton"));
                waitUntil([&]() { return badge && badge->isVisible() && badge->opacity() > 0.9; }, 600);
                bool const badgeVis = badge && badge->isVisible() && badge->opacity() > 0.9;
                QString const badgeTip = badgeBtn ? badgeBtn->property("tooltipText").toString() : QString();
                bool const usesSubsurface = tab1View && tab1View->usesWaylandSubsurface();
                bool const coveredOk = usesSubsurface
                    ? (tab1View && tab1View->overlayCovered())
                    : (overlay1 && overlay1->isVisible());
                bool const vimBlocked = tab1View && tab1View->property("vimInputBlocked").toBool();
                reportStep(QStringLiteral("6.url-pill-and-isolation"),
                    badgeVis && badgeTip == QStringLiteral("Exit Reader Mode  Ctrl+Alt+R") && coveredOk && vimBlocked,
                    QStringLiteral("badge=%1 tip='%2' mode=%3 covered=%4 vimBlocked=%5")
                        .arg(badgeVis).arg(badgeTip)
                        .arg(tab1View ? tab1View->presentationMode() : QStringLiteral("none"))
                        .arg(coveredOk).arg(vimBlocked));

                // Step 7: Appearance controls in toolbar + persistence + Light/Dark/Match cycle
                auto* swatchSepia = findVisual(overlay1, QStringLiteral("readerThemeSwatch_sepia"));
                auto* fontSerif = findVisual(overlay1, QStringLiteral("readerFontSeg_serif"));
                auto* sizeInc = findVisual(overlay1, QStringLiteral("readerSizeInc"));
                auto* widthWide = findVisual(overlay1, QStringLiteral("readerWidthSeg_800"));
                clickVisualCenter(swatchSepia);
                clickVisualCenter(fontSerif);
                clickVisualCenter(sizeInc);
                clickVisualCenter(sizeInc);
                clickVisualCenter(widthWide);
                config->flushPendingWrites();
                waitMs(40);

                QColor const sepiaBg = overlay1 ? overlay1->property("surfaceBgColor").value<QColor>() : QColor();
                QString const bodyFam = overlay1 ? overlay1->property("bodyFamily").toString() : QString();
                qreal const colW = overlay1 ? overlay1->property("colW").toReal() : 0.0;
                qreal const expectedColW = overlay1 ? std::min<qreal>(800.0, overlay1->width() - 80.0) : 0.0;

                QString savedCfgText;
                {
                    QFile f(config->configFilePath());
                    if (f.open(QIODevice::ReadOnly))
                        savedCfgText = QString::fromUtf8(f.readAll());
                }
                Ravel::RavelConfig reparsedCfg(false);
                bool const reparseOk = reparsedCfg.loadFromTomlStrings(savedCfgText);
                bool const savedFieldsOk = savedCfgText.contains(QStringLiteral("[reader]"))
                    && savedCfgText.contains(QStringLiteral("theme = \"sepia\""))
                    && savedCfgText.contains(QStringLiteral("font_size = 20"))
                    && savedCfgText.contains(QStringLiteral("max_width = 800"))
                    && reparseOk;

                auto* swatchLight = findVisual(overlay1, QStringLiteral("readerThemeSwatch_light"));
                auto* swatchDark = findVisual(overlay1, QStringLiteral("readerThemeSwatch_dark"));
                auto* swatchMatch = findVisual(overlay1, QStringLiteral("readerThemeSwatch_match"));
                clickVisualCenter(swatchLight);
                QColor const lightBg = overlay1 ? overlay1->property("surfaceBgColor").value<QColor>() : QColor();
                clickVisualCenter(swatchDark);
                QColor const darkBg = overlay1 ? overlay1->property("surfaceBgColor").value<QColor>() : QColor();
                clickVisualCenter(swatchMatch);
                config->setThemeMode(QStringLiteral("dark"));
                waitMs(20);
                QColor const matchDarkBg = overlay1 ? overlay1->property("surfaceBgColor").value<QColor>() : QColor();
                config->setThemeMode(QStringLiteral("light"));
                waitMs(20);
                QColor const matchLightBg = overlay1 ? overlay1->property("surfaceBgColor").value<QColor>() : QColor();

                bool const step7Ok = sepiaBg == QColor(QStringLiteral("#F4ECD8"))
                    && !bodyFam.isEmpty()
                    && config->readerFontSize() == 20
                    && qAbs(colW - expectedColW) < 2.0
                    && savedFieldsOk
                    && lightBg == QColor(QStringLiteral("#FFFFFF"))
                    && darkBg == QColor(QStringLiteral("#111318"))
                    && matchDarkBg == QColor(QStringLiteral("#111318"))
                    && matchLightBg == QColor(QStringLiteral("#FFFFFF"));
                reportStep(QStringLiteral("7.appearance-and-config-persistence"), step7Ok,
                    QStringLiteral("sepia=%1 fam='%2' fs=%3 colW=%4/%5 saved=%6 light=%7 dark=%8 mDark=%9 mLight=%10")
                        .arg(sepiaBg.name(), bodyFam).arg(config->readerFontSize()).arg(colW).arg(expectedColW)
                        .arg(savedFieldsOk).arg(lightBg.name(), darkBg.name(), matchDarkBg.name(), matchLightBg.name()));

                // Step 8: Ctrl+= while reader is on -> readerFontSize +1, page zoomLevel unchanged
                double const zoomBefore = tabMgr->activeZoomLevel();
                int const fsBefore = config->readerFontSize();
                sendKey(Qt::Key_Equal, Qt::ControlModifier, QStringLiteral("="));
                waitMs(40);
                bool const step8Ok = (config->readerFontSize() == fsBefore + 1)
                    && qAbs(tabMgr->activeZoomLevel() - zoomBefore) < 0.001;
                reportStep(QStringLiteral("8.ctrl-plus-font-size"), step8Ok,
                    QStringLiteral("fs=%1->%2 zoom=%3->%4").arg(fsBefore).arg(config->readerFontSize())
                        .arg(zoomBefore).arg(tabMgr->activeZoomLevel()));

                // Step 9: Per-tab scoping (scroll tab 1, open tab 2 -> off, switch back -> still on at same contentY)
                auto* list1 = findVisual(overlay1, QStringLiteral("readerListView_%1").arg(tab1));
                if (list1)
                    list1->setProperty("contentY", 360.0);
                waitMs(30);
                qreal const savedReaderY = list1 ? list1->property("contentY").toReal() : -1.0;

                int const tab2 = tabMgr->createTab(article2Url, true);
                waitUntil([&]() {
                    auto* v = tabMgr->webViewForTab(tab2);
                    return v && v->hasLivePageView() && v->committedUrl() == article2Url && !v->isLoading();
                }, 12000);
                bool const tab2Off = waitUntil([&]() {
                    return tabMgr->activeReaderState() == QStringLiteral("off")
                        && (!badge || !badge->isVisible() || badge->opacity() < 0.05);
                }, 600);

                tabMgr->activateTab(tab1);
                waitMs(60);
                qreal const restoredReaderY = list1 ? list1->property("contentY").toReal() : -2.0;
                bool const step9Ok = tab2Off
                    && tabMgr->activeReaderOn()
                    && overlay1 && overlay1->isVisible()
                    && savedReaderY > 100.0
                    && qAbs(restoredReaderY - savedReaderY) < 2.0;
                reportStep(QStringLiteral("9.per-tab-scoping"), step9Ok,
                    QStringLiteral("tab2Off=%1 tab1On=%2 y=%3->%4")
                        .arg(tab2Off).arg(tabMgr->activeReaderOn()).arg(savedReaderY).arg(restoredReaderY));

                // Step 10: Exit with Esc -> zero reload, scrollY=1800, __ravelProbe=42, focus back on webView
                int const histBeforeExit = Ravel::HistoryStore::instance()->count();
                if (overlay1)
                    overlay1->forceActiveFocus();
                QCoreApplication::processEvents();
                sendKey(Qt::Key_Escape, Qt::NoModifier);
                bool const exitedOff = waitUntil([&]() {
                    return tabMgr->activeReaderState() == QStringLiteral("off")
                        && findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab1)) == nullptr;
                }, 1500);
                waitMs(60);
                QString const postExitJson = evalJsSync(tab1View,
                    QStringLiteral("(() => JSON.stringify({ y: Math.round(window.scrollY), p: window.__ravelProbe }))()"));
                QJsonObject const postExitObj = QJsonDocument::fromJson(postExitJson.toUtf8()).object();
                int const postScrollY = postExitObj.value(QStringLiteral("y")).toInt(-1);
                int const postProbe = postExitObj.value(QStringLiteral("p")).toInt(-1);
                bool const zeroReloadOk = tab1LoadFinishedCount == baseLoadFinCount
                    && tab1View && tab1View->navigationGeneration() == baseNavGen
                    && tab1View->canGoBack() == baseCanGoBack
                    && Ravel::HistoryStore::instance()->count() == histBeforeExit;
                bool const webFocusedAfterExit = tab1View && tab1View->hasActiveFocus();
                reportStep(QStringLiteral("10.exit-esc-zero-reload"),
                    exitedOff && zeroReloadOk && postScrollY >= 1750 && postProbe == 42 && webFocusedAfterExit,
                    QStringLiteral("off=%1 zeroReload=%2 scrollY=%3 probe=%4 webFocus=%5")
                        .arg(exitedOff).arg(zeroReloadOk).arg(postScrollY).arg(postProbe).arg(webFocusedAfterExit));

                // Step 11: Re-enter with Ctrl+Alt+R, then JS location.href='/reader-article-2' -> readerExited("navigation") + refocus webview
                sendKey(Qt::Key_R, Qt::ControlModifier | Qt::AltModifier);
                bool const reEnteredViaKey = waitUntil([&]() { return tabMgr->activeReaderOn(); }, 2500);
                waitMs(60);
                auto* tab1OverlayForNav = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab1));
                if (tab1OverlayForNav)
                    tab1OverlayForNav->forceActiveFocus();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                lastExitCause.clear();
                if (tab1View)
                    tab1View->runJavaScript(QStringLiteral("window.location.href = '/reader-article-2';"));
                bool const navExited = waitUntil([&]() {
                    return !tabMgr->activeReaderOn()
                        && lastExitCause == QStringLiteral("navigation")
                        && tab1View && tab1View->committedUrl() == article2Url && !tab1View->isLoading();
                }, 8000);
                bool const navRefocusedWeb = (quickWin->activeFocusItem() == tab1View);
                reportStep(QStringLiteral("11.shortcut-and-navigation-exit"),
                    reEnteredViaKey && navExited && navRefocusedWeb,
                    QStringLiteral("reEntered=%1 navExited=%2 cause='%3' webFocus=%4")
                        .arg(reEnteredViaKey).arg(navExited).arg(lastExitCause).arg(navRefocusedWeb));

                // Step 12: Fragment keeps reader on; history.pushState exits
                tabMgr->toggleReaderMode(tab1);
                bool const onForFrag = waitUntil([&]() { return tabMgr->activeReaderOn(); }, 2500);
                if (tab1View)
                    tab1View->runJavaScript(QStringLiteral("window.location.hash = '#s2';"));
                waitMs(250);
                bool const keptOnHash = tabMgr->activeReaderOn();
                lastExitCause.clear();
                if (tab1View)
                    tab1View->runJavaScript(QStringLiteral("window.history.pushState({}, '', '/other-pushstate');"));
                bool const exitedOnPushState = waitUntil([&]() {
                    return !tabMgr->activeReaderOn() && lastExitCause == QStringLiteral("navigation");
                }, 2000);
                reportStep(QStringLiteral("12.fragment-vs-pushstate"),
                    onForFrag && keptOnHash && exitedOnPushState,
                    QStringLiteral("on=%1 keptHash=%2 pushStateExit=%3").arg(onForFrag).arg(keptOnHash).arg(exitedOnPushState));

                // Step 13: Non-article (/reader-app) -> returns to off, readerUnavailable("not-article"), toast & Site Controls subtitle
                tabMgr->navigateActive(appUrl);
                waitUntil([&]() {
                    return tab1View && tab1View->committedUrl() == appUrl && !tab1View->isLoading();
                }, 8000);
                waitMs(80);
                lastUnavailReason.clear();
                int const unavailBefore = unavailCount;
                tabMgr->toggleReaderMode(tab1);
                bool const gotNotArticle = waitUntil([&]() {
                    return unavailCount > unavailBefore && tabMgr->activeReaderState() == QStringLiteral("off");
                }, 2500);
                waitMs(40);
                QString const toastMsg = actionToast->property("message").toString();
                QMetaObject::invokeMethod(siteControls, "openNear", Q_ARG(QQuickItem*, urlPill), Q_ARG(bool, false));
                waitUntil([&]() { return siteControls->property("opened").toBool(); }, 1000);
                QString const notArtRowSub = readerRow ? readerRow->property("subtitle").toString() : QString();
                QMetaObject::invokeMethod(siteControls, "close");
                waitMs(40);
                reportStep(QStringLiteral("13.non-article-fallback"),
                    gotNotArticle
                        && lastUnavailReason == QStringLiteral("not-article")
                        && toastMsg == QStringLiteral("Reader Mode isn't available for this page")
                        && notArtRowSub == QStringLiteral("This page doesn't look like an article"),
                    QStringLiteral("reason='%1' toast='%2' sub='%3'").arg(lastUnavailReason, toastMsg, notArtRowSub));

                // Step 14: Internal page (openSettings) -> reader row hidden, toggleReaderModeActive() -> false, no toast
                int const unavailBeforeSettings = unavailCount;
                tabMgr->openSettings();
                waitUntil([&]() { return tabMgr->activeInternalPage() == QStringLiteral("settings"); }, 1500);
                waitMs(60);
                QMetaObject::invokeMethod(siteControls, "openNear", Q_ARG(QQuickItem*, urlPill), Q_ARG(bool, false));
                waitUntil([&]() { return siteControls->property("opened").toBool(); }, 1000);
                bool const readerRowHiddenOnSettings = !readerRow || !readerRow->isVisible();
                QMetaObject::invokeMethod(siteControls, "close");
                waitMs(40);
                bool const toggleOnSettings = tabMgr->toggleReaderModeActive();
                bool const noToastOnSettings = (unavailCount == unavailBeforeSettings);
                reportStep(QStringLiteral("14.internal-page-guard"),
                    readerRowHiddenOnSettings && !toggleOnSettings && noToastOnSettings,
                    QStringLiteral("rowHidden=%1 toggle=%2 noToast=%3")
                        .arg(readerRowHiddenOnSettings).arg(toggleOnSettings).arg(noToastOnSettings));

                // Step 15: Performance (/reader-huge, 3,000 paragraphs)
                int const hugeTab = tabMgr->createTab(hugeUrl, true);
                waitUntil([&]() {
                    auto* v = tabMgr->webViewForTab(hugeTab);
                    return v && v->hasLivePageView() && v->committedUrl() == hugeUrl && !v->isLoading();
                }, 15000);
                waitMs(80);
                QElapsedTimer hugeTimer;
                hugeTimer.start();
                tabMgr->toggleReaderMode(hugeTab);
                bool const hugeOn = waitUntil([&]() { return tabMgr->activeReaderOn(); }, 1500);
                qint64 const hugeTotalMs = hugeTimer.elapsed();
                qint64 const hugeParseMs = tabMgr->lastReaderParseMs();
                if (hugeParseMs > 50)
                    std::cerr << "WARN: verify-reader huge C++ parse took " << hugeParseMs << " ms (budget <= 50 ms)\n";
                for (int i = 0; i < 5; ++i) {
                    config->stepReaderFontSize(1);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                }
                waitMs(40);
                auto* hugeOverlay = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(hugeTab));
                auto* hugeList = findVisual(hugeOverlay, QStringLiteral("readerListView_%1").arg(hugeTab));
                auto* hugeContent = hugeList ? qobject_cast<QQuickItem*>(hugeList->property("contentItem").value<QObject*>()) : nullptr;
                int const delegateCount = hugeContent ? static_cast<int>(hugeContent->childItems().size()) : 9999;
                reportStep(QStringLiteral("15.performance-huge"),
                    hugeOn && delegateCount < 120,
                    QStringLiteral("on=%1 totalMs=%2 parseMs=%3 delegates=%4")
                        .arg(hugeOn).arg(hugeTotalMs).arg(hugeParseMs).arg(delegateCount));

                // Step 16: Palette action ("action:reader-mode")
                tabMgr->activateTab(tab2);
                waitMs(50);
                QVariantMap const palOn = Ravel::PaletteProvider::instance()->execute(QStringLiteral("action:reader-mode"));
                bool const palEntered = waitUntil([&]() { return tabMgr->activeReaderOn(); }, 2500);
                QVariantMap const palOff = Ravel::PaletteProvider::instance()->execute(QStringLiteral("action:reader-mode"));
                bool const palExited = waitUntil([&]() { return tabMgr->activeReaderState() == QStringLiteral("off"); }, 1000);
                bool const step16Ok = palOn.value(QStringLiteral("ok")).toBool()
                    && palOn.value(QStringLiteral("message")).toString() == QStringLiteral("Reader Mode on")
                    && palEntered
                    && palOff.value(QStringLiteral("ok")).toBool()
                    && palOff.value(QStringLiteral("message")).toString() == QStringLiteral("Reader Mode off")
                    && palExited;
                reportStep(QStringLiteral("16.palette-action"), step16Ok,
                    QStringLiteral("on='%1' entered=%2 off='%3' exited=%4")
                        .arg(palOn.value(QStringLiteral("message")).toString()).arg(palEntered)
                        .arg(palOff.value(QStringLiteral("message")).toString()).arg(palExited));

                // Step 17: Wheel-at-bounds isolation (wheel UP at top & DOWN at bottom must NOT scroll live page underneath)
                tabMgr->activateTab(tab2);
                waitMs(60);
                auto* tab2View = tabMgr->webViewForTab(tab2);
                evalJsSync(tab2View, QStringLiteral(
                    "(() => { document.body.style.minHeight = '4000px'; window.scrollTo(0, 600); return String(Math.round(window.scrollY)); })()"));
                waitMs(80);
                int const wheelBaseScrollY = evalJsSync(tab2View, QStringLiteral("String(Math.round(window.scrollY))")).toInt();
                tabMgr->enterReaderMode(tab2);
                bool const wheelReaderOn = waitUntil([&]() {
                    auto* ov = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2));
                    return tabMgr->activeReaderOn() && ov && ov->opacity() >= 0.99;
                }, 3000);
                auto* tab2Overlay = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2));
                auto* tab2List = findVisual(tab2Overlay, QStringLiteral("readerListView_%1").arg(tab2));
                auto sendWheelCenter = [&](QQuickItem* target, int angleY) {
                    if (!target)
                        return;
                    QPointF const pt = target->mapToScene(QPointF(target->width() * 0.5, target->height() * 0.5));
                    QPointF const gpt = quickWin->mapToGlobal(pt);
                    QWheelEvent we(pt, gpt, QPoint(0, 0), QPoint(0, angleY),
                        Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
                    QCoreApplication::sendEvent(quickWin, &we);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                };
                if (tab2List) {
                    double const origY = tab2List->property("originY").toDouble();
                    tab2List->setProperty("contentY", origY);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    for (int i = 0; i < 5; ++i)
                        sendWheelCenter(tab2Overlay, 240);
                    double const contentH = tab2List->property("contentHeight").toDouble();
                    double const listH = tab2List->height();
                    double const maxY = std::max(origY, origY + contentH - listH);
                    tab2List->setProperty("contentY", maxY);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    for (int i = 0; i < 5; ++i)
                        sendWheelCenter(tab2Overlay, -240);
                }
                waitMs(120);
                int const wheelDuringScrollY = evalJsSync(tab2View, QStringLiteral("String(Math.round(window.scrollY))")).toInt();
                tabMgr->exitReaderMode(tab2);
                bool const wheelExited = waitUntil([&]() {
                    return !tabMgr->activeReaderOn()
                        && findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2)) == nullptr;
                }, 1500);
                waitMs(60);
                int const wheelAfterScrollY = evalJsSync(tab2View, QStringLiteral("String(Math.round(window.scrollY))")).toInt();
                bool const step17WheelOk = wheelReaderOn && wheelExited
                    && wheelBaseScrollY >= 580 && wheelBaseScrollY <= 620
                    && wheelDuringScrollY == wheelBaseScrollY
                    && wheelAfterScrollY == wheelBaseScrollY;
                reportStep(QStringLiteral("17.wheel-at-bounds-isolation"), step17WheelOk,
                    QStringLiteral("on=%1 base=%2 during=%3 after=%4 exited=%5")
                        .arg(wheelReaderOn).arg(wheelBaseScrollY).arg(wheelDuringScrollY).arg(wheelAfterScrollY).arg(wheelExited));

                // Step 18: Rapid exit + re-enter during 140ms fade-out (0ms and 60ms) never leaves invisible/stale overlay
                config->setMotionMode(QStringLiteral("full"));
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                tabMgr->enterReaderMode(tab2);
                bool const rapidStartOn = waitUntil([&]() {
                    auto* ov = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2));
                    return tabMgr->activeReaderOn() && ov && ov->opacity() >= 0.99;
                }, 3000);
                // 18a: Immediate (0ms) exit -> re-enter
                tabMgr->exitReaderMode(tab2);
                tabMgr->enterReaderMode(tab2);
                bool const rapid0On = waitUntil([&]() { return tabMgr->activeReaderOn(); }, 3000);
                waitMs(260);
                auto* ov0 = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2));
                auto* list0 = findVisual(ov0, QStringLiteral("readerListView_%1").arg(tab2));
                bool const rapid0Ok = rapid0On && ov0 != nullptr
                    && ov0->opacity() >= 0.99
                    && !ov0->property("_exiting").toBool()
                    && tabMgr->readerArticleModel(tab2) != nullptr
                    && ov0->property("articleModel").value<QObject*>() == tabMgr->readerArticleModel(tab2)
                    && list0 != nullptr && list0->property("count").toInt() > 0;
                // 18b: Mid-fade (60ms) exit -> re-enter, verify healthy 700ms later
                tabMgr->exitReaderMode(tab2);
                waitMs(60);
                auto* ovMid = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2));
                bool const midWasExiting = (ovMid != nullptr && ovMid->property("_exiting").toBool());
                tabMgr->enterReaderMode(tab2);
                bool const rapid60On = waitUntil([&]() { return tabMgr->activeReaderOn(); }, 3000);
                waitMs(700);
                auto* ov60 = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2));
                auto* list60 = findVisual(ov60, QStringLiteral("readerListView_%1").arg(tab2));
                double const op60 = ov60 ? ov60->opacity() : -1.0;
                int const cnt60 = list60 ? list60->property("count").toInt() : -1;
                bool const rapid60Ok = rapid60On && ov60 != nullptr
                    && op60 >= 0.99
                    && !ov60->property("_exiting").toBool()
                    && tabMgr->readerArticleModel(tab2) != nullptr
                    && ov60->property("articleModel").value<QObject*>() == tabMgr->readerArticleModel(tab2)
                    && list60 != nullptr && cnt60 > 0;
                tabMgr->exitReaderMode(tab2);
                waitUntil([&]() {
                    return !tabMgr->activeReaderOn()
                        && findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2)) == nullptr;
                }, 1500);
                reportStep(QStringLiteral("18.rapid-reentry-fade-race"),
                    rapidStartOn && rapid0Ok && midWasExiting && rapid60Ok,
                    QStringLiteral("start=%1 r0=%2 midExit=%3 r60=%4 op60=%5 cnt60=%6")
                        .arg(rapidStartOn).arg(rapid0Ok).arg(midWasExiting).arg(rapid60Ok)
                        .arg(op60).arg(cnt60));

                // Step 19: Corner anti-aliasing fringe regression check (bright #ffffff page under Dark Reader Mode)
                config->setThemeMode(QStringLiteral("dark"));
                config->setReaderTheme(QStringLiteral("dark"));
                config->setWindowRadius(12);
                tabMgr->activateTab(tab2);
                evalJsSync(tab2View, QStringLiteral(
                    "(() => { document.documentElement.style.background = '#ffffff'; document.body.style.background = '#ffffff'; document.body.style.margin = '0'; window.scrollTo(0, 0); return 'ok'; })()"));
                auto colorLum = [](QColor const& c) -> double {
                    return 0.299 * c.red() + 0.587 * c.green() + 0.114 * c.blue();
                };
                auto sampleScenePx = [&](QImage const& img, double sx, double sy) -> QColor {
                    double const dpr = img.devicePixelRatio() > 0.0 ? img.devicePixelRatio() : 1.0;
                    int const px = std::clamp(static_cast<int>(std::lround(sx * dpr)), 0, std::max(0, img.width() - 1));
                    int const py = std::clamp(static_cast<int>(std::lround(sy * dpr)), 0, std::max(0, img.height() - 1));
                    return img.pixelColor(px, py);
                };
                QPointF const canvasOrigin = webCanvas->mapToScene(QPointF(0.0, 0.0));
                double const canvasW = webCanvas->width();
                double const canvasH = webCanvas->height();
                double preWhiteLum = 0.0;
                bool const prePageWhite = waitUntil([&]() {
                    QImage const preGrab = quickWin->grabWindow();
                    if (preGrab.isNull())
                        return false;
                    preWhiteLum = colorLum(sampleScenePx(preGrab, canvasOrigin.x() + 40.0, canvasOrigin.y() + 24.0));
                    return preWhiteLum >= 240.0;
                }, 3000);
                tabMgr->enterReaderMode(tab2);
                bool const darkReaderSettled = waitUntil([&]() {
                    auto* ov = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2));
                    return tabMgr->activeReaderOn() && ov && ov->property("settledOpaque").toBool() && ov->opacity() >= 0.999;
                }, 3000);
                waitMs(60);
                QQuickItem* tab2Loader = tab2View ? tab2View->parentItem() : nullptr;
                bool const loaderHiddenAtRest = tab2Loader && tab2Loader->opacity() < 0.001;
                bool const webViewStayedVisible = tab2View && tab2View->isVisible();
                QImage const darkReaderGrab = quickWin->grabWindow();
                double const dpr = darkReaderGrab.devicePixelRatio() > 0.0 ? darkReaderGrab.devicePixelRatio() : 1.0;
                double outerBackdropLum = 0.0;
                double readerInteriorLum = 0.0;
                double maxCornerLum = 0.0;
                int maxCornerChannel = 0;
                int fringePixelCount = 0;
                if (!darkReaderGrab.isNull()) {
                    outerBackdropLum = std::max(
                        colorLum(sampleScenePx(darkReaderGrab, std::max(0.0, canvasOrigin.x() - 4.0), canvasOrigin.y() + 6.0)),
                        colorLum(sampleScenePx(darkReaderGrab, canvasOrigin.x(), canvasOrigin.y())));
                    readerInteriorLum = colorLum(sampleScenePx(darkReaderGrab, canvasOrigin.x() + 24.0, canvasOrigin.y() + 24.0));
                    double const allowedMaxLum = std::max(outerBackdropLum, readerInteriorLum) + 32.0;
                    auto scanCorner = [&](double startX, double startY, double endX, double endY) {
                        int const x0 = std::clamp(static_cast<int>(std::floor(startX * dpr)), 0, darkReaderGrab.width() - 1);
                        int const x1 = std::clamp(static_cast<int>(std::ceil(endX * dpr)), 0, darkReaderGrab.width() - 1);
                        int const y0 = std::clamp(static_cast<int>(std::floor(startY * dpr)), 0, darkReaderGrab.height() - 1);
                        int const y1 = std::clamp(static_cast<int>(std::ceil(endY * dpr)), 0, darkReaderGrab.height() - 1);
                        for (int py = y0; py <= y1; ++py) {
                            for (int px = x0; px <= x1; ++px) {
                                QColor const c = darkReaderGrab.pixelColor(px, py);
                                double const lum = colorLum(c);
                                int const hi = std::max({ c.red(), c.green(), c.blue() });
                                maxCornerLum = std::max(maxCornerLum, lum);
                                maxCornerChannel = std::max(maxCornerChannel, hi);
                                if (lum > allowedMaxLum || hi > 95)
                                    ++fringePixelCount;
                            }
                        }
                    };
                    // Scan 16x16 logical corner boxes across all 4 rounded corners
                    scanCorner(canvasOrigin.x(), canvasOrigin.y(), canvasOrigin.x() + 16.0, canvasOrigin.y() + 16.0);
                    scanCorner(canvasOrigin.x() + canvasW - 16.0, canvasOrigin.y(), canvasOrigin.x() + canvasW - 1.0, canvasOrigin.y() + 16.0);
                    scanCorner(canvasOrigin.x(), canvasOrigin.y() + canvasH - 16.0, canvasOrigin.x() + 16.0, canvasOrigin.y() + canvasH - 1.0);
                    scanCorner(canvasOrigin.x() + canvasW - 16.0, canvasOrigin.y() + canvasH - 16.0, canvasOrigin.x() + canvasW - 1.0, canvasOrigin.y() + canvasH - 1.0);
                }
                // Immediately upon starting exit fade, webViewLoader opacity must snap back to 1.0
                tabMgr->exitReaderMode(tab2);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                bool const loaderRestoredOnExitStart = tab2Loader && tab2Loader->opacity() >= 0.999;
                bool const cornerExitDone = waitUntil([&]() {
                    return !tabMgr->activeReaderOn()
                        && findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2)) == nullptr;
                }, 1500);
                bool const step19CornerOk = prePageWhite && darkReaderSettled
                    && loaderHiddenAtRest && webViewStayedVisible
                    && !darkReaderGrab.isNull() && fringePixelCount == 0
                    && loaderRestoredOnExitStart && cornerExitDone;
                reportStep(QStringLiteral("19.corner-fringe-zero-bleed"), step19CornerOk,
                    QStringLiteral("preWhiteLum=%1 settled=%2 loaderOp0=%3 webVis=%4 outerLum=%5 bgLum=%6 maxCornerLum=%7 maxCh=%8 fringePx=%9 restoredOnExit=%10")
                        .arg(preWhiteLum, 0, 'f', 1).arg(darkReaderSettled).arg(loaderHiddenAtRest).arg(webViewStayedVisible)
                        .arg(outerBackdropLum, 0, 'f', 1).arg(readerInteriorLum, 0, 'f', 1)
                        .arg(maxCornerLum, 0, 'f', 1).arg(maxCornerChannel).arg(fringePixelCount).arg(loaderRestoredOnExitStart));

                // Step 20: Warnings & sandbox hygiene
                int const totalWarnings = static_cast<int>(qmlWarnings.size() + readerQtWarnings.size());
                if (!readerQtWarnings.isEmpty()) {
                    for (QString const& w : readerQtWarnings)
                        std::cerr << "verify-reader tracked warning: " << w.toStdString() << '\n';
                }
                bool const step20Ok = (totalWarnings == 0)
                    && config->configFilePath().startsWith(verifyConfigSandboxDir->path());
                reportStep(QStringLiteral("20.warnings-and-hygiene"), step20Ok,
                    QStringLiteral("qmlWarnings=%1 qtWarnings=%2 cfg='%3'")
                        .arg(qmlWarnings.size()).arg(readerQtWarnings.size()).arg(config->configFilePath()));

                for (auto const& c : localConns)
                    QObject::disconnect(c);
                qInstallMessageHandler(prevReaderMsgHandler);
                capturedReaderQtWarnings = nullptr;

                if (readerFailures > 0) {
                    std::cerr << "ravel-shell: verify-reader FAILED (" << readerFailures << " check(s) failed, warnings=" << totalWarnings << ")\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-reader OK (20/20 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
