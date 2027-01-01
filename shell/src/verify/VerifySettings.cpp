#include "verify/VerifyGates.h"

#include "config/AppIconManager.h"
#include "config/AppIconOverride.h"
#include "config/BrowserDiscovery.h"
#include "config/BuildInfo.h"
#include "config/FallbackLauncher.h"
#include "config/RavelConfig.h"
#include "config/UpdateWatcher.h"
#include "engine/CrashLogStore.h"
#include "engine/EngineSettings.h"
#include "engine/FaviconPalette.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "engine/StringUtils.h"
#include "importer/BrowserImportService.h"
#include "lifecycle/TabLifecycleManager.h"
#include "model/SettingsRoutes.h"
#include "model/TabManager.h"
#include "model/UrlDisplayParts.h"
#include "rules/RulesManager.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyHelpers.h"

#include <LibURL/Parser.h>
#include <LibWebView/Application.h>
#include <LibWebView/Settings.h>

#include <QApplication>
#include <QByteArray>
#include <QClipboard>
#include <QColor>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QGuiApplication>
#include <QHoverEvent>
#include <QImage>
#include <QIODevice>
#include <QJSValue>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLatin1Char>
#include <QMetaObject>
#include <QMetaType>
#include <QMouseEvent>
#include <QObject>
#include <QPainter>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRect>
#include <QRectF>
#include <QRegularExpression>
#include <QSet>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QSvgRenderer>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <utility>
#include <optional>
#include <sys/stat.h>

namespace Ravel {

bool runVerifySettings(VerifyContext& ctx)
{
    QTimer::singleShot(0, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& app = *ctx.app;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto const& verifySandboxConfigPath = ctx.verifySandboxConfigPath;
        auto const& verifySandboxSessionPath = ctx.verifySandboxSessionPath;
                auto* rootObj = engine.rootObjects().first();
                auto* rootWindow = qobject_cast<QQuickWindow*>(rootObj);
                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* peekWinObj = rootObj->findChild<QObject*>(QStringLiteral("peekWindow"));
                auto* peekWin = qobject_cast<QQuickWindow*>(peekWinObj);

                int settingsFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail = QString()) {
                    if (ok) {
                        std::cout << "PASS " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cout << " (" << detail.toStdString() << ")";
                        std::cout << "\n" << std::flush;
                    } else {
                        ++settingsFailures;
                        std::cerr << "FAIL " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cerr << " (" << detail.toStdString() << ")";
                        std::cerr << "\n" << std::flush;
                    }
                };

                // The limits leave out the time other programs kept this one from running (RAV-235).
                auto pumpUntil = [](std::function<bool()> const& pred, int timeoutMs = 1200, int napMs = 10) -> bool {
                    UnstarvedTimer t;
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        if (pred())
                            return true;
                        QThread::msleep(napMs);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    return pred();
                };

                auto pumpMs = [](int ms) { verifyWaitMs(ms, 10, 15); };

                // Goes on until `since` says `ms`, leaving out the time this program got no CPU.
                auto pumpUntilMs = [](UnstarvedTimer const& since, qint64 ms) {
                    while (since.elapsed() < ms) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        QThread::msleep(10);
                    }
                };

                auto countWebContentChildren = []() -> int {
                    QSet<qint64> visited;
                    QVector<qint64> queue;
                    queue.append(static_cast<qint64>(::getpid()));
                    int webContentCount = 0;
                    while (!queue.isEmpty()) {
                        qint64 const pid = queue.takeFirst();
                        if (visited.contains(pid))
                            continue;
                        visited.insert(pid);
                        QDir const taskDir(QStringLiteral("/proc/%1/task").arg(pid));
                        for (QString const& tid : taskDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                            QFile chFile(taskDir.filePath(tid + QStringLiteral("/children")));
                            if (!chFile.open(QIODevice::ReadOnly))
                                continue;
                            QByteArray const raw = chFile.readAll();
                            for (QByteArray const& tok : raw.simplified().split(' ')) {
                                bool ok = false;
                                qint64 const childPid = tok.toLongLong(&ok);
                                if (!ok || childPid <= 0 || visited.contains(childPid))
                                    continue;
                                queue.append(childPid);
                                QFile commFile(QStringLiteral("/proc/%1/comm").arg(childPid));
                                if (commFile.open(QIODevice::ReadOnly)) {
                                    if (commFile.readAll().trimmed() == "WebContent")
                                        ++webContentCount;
                                }
                            }
                        }
                    }
                    return webContentCount;
                };

                auto writeTempFile = [](QString const& path, QByteArray const& data, bool executable = false) {
                    QDir().mkpath(QFileInfo(path).absolutePath());
                    QFile f(path);
                    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        f.write(data);
                        f.flush();
                        f.close();
                        if (executable)
                            ::chmod(QFile::encodeName(path).constData(), 0755);
                    }
                };

                auto readTempFile = [](QString const& path) -> QString {
                    QFile f(path);
                    if (!f.open(QIODevice::ReadOnly))
                        return {};
                    return QString::fromUtf8(f.readAll());
                };

                auto findQuickItem = [](QQuickItem* root, QString const& objName) -> QQuickItem* {
                    return findVisualItem(root, objName);
                };
                auto textOf = [&](QQuickItem* root, QString const& name) -> QString {
                    auto* it = findQuickItem(root, name);
                    return it ? it->property("text").toString() : QStringLiteral("<missing %1>").arg(name);
                };
                auto clickWindowPoint = [](QQuickWindow* win, QPointF const& pt) {
                    if (!win)
                        return;
                    QPointF const gp = win->mapToGlobal(pt);
                    QMouseEvent press(QEvent::MouseButtonPress, pt, gp, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent release(QEvent::MouseButtonRelease, pt, gp, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(win, &press);
                    QCoreApplication::sendEvent(win, &release);
                };
                auto clickItem = [&](QQuickItem* it, int settleMs = 30) {
                    if (!it)
                        return;
                    QPointF const c = it->mapToScene(QPointF(it->width() * 0.5, it->height() * 0.5));
                    clickWindowPoint(rootWindow, c);
                    if (settleMs > 0)
                        pumpMs(settleMs);
                };
                auto findVisibleQuickItem = [](QQuickItem* root, QString const& objName) -> QQuickItem* {
                    if (!root || !root->isVisible())
                        return nullptr;
                    if (root->objectName() == objName)
                        return root;
                    QVector<QQuickItem*> stack;
                    stack.append(root);
                    while (!stack.isEmpty()) {
                        QQuickItem* cur = stack.takeLast();
                        if (!cur || !cur->isVisible())
                            continue;
                        if (cur->objectName() == objName)
                            return cur;
                        auto const children = cur->childItems();
                        for (QQuickItem* ch : children) {
                            if (ch && ch->isVisible())
                                stack.append(ch);
                        }
                    }
                    return nullptr;
                };

                auto findAllQuickItems = [](QQuickItem* root, QString const& prefix) -> QVector<QQuickItem*> {
                    QVector<QQuickItem*> out;
                    if (!root)
                        return out;
                    QVector<QQuickItem*> stack;
                    stack.append(root);
                    while (!stack.isEmpty()) {
                        QQuickItem* cur = stack.takeLast();
                        if (cur->objectName().startsWith(prefix))
                            out.append(cur);
                        auto const children = cur->childItems();
                        for (QQuickItem* ch : children) {
                            if (ch)
                                stack.append(ch);
                        }
                    }
                    return out;
                };

                if (!rootWindow || !tabMgr || !peekWin) {
                    reportStep(QStringLiteral("bootstrap"), false, QStringLiteral("missing rootWindow/tabManager/peekWindow"));
                    QCoreApplication::exit(1);
                    return;
                }

                // Ensure deterministic initial web tab is settled before measuring WebContent baseline
                pumpMs(150);

                // ---- Step 1: Zero WebContent + first frameSwapped timing ----
                int const webContentBefore = countWebContentChildren();
                bool sawFrameSwapped = false;
                qint64 firstFrameMs = -1;
                QElapsedTimer openTimer;
                openTimer.start();
                auto frameConn = QObject::connect(rootWindow, &QQuickWindow::frameSwapped, &app, [&]() {
                    if (!sawFrameSwapped) {
                        sawFrameSwapped = true;
                        firstFrameMs = openTimer.elapsed();
                    }
                });
                QMetaObject::invokeMethod(rootObj, "toggleSettings", Q_ARG(QVariant, QString()));
                rootWindow->requestUpdate();
                pumpUntil([&]() {
                    return tabMgr->activeInternalPage() == QStringLiteral("settings")
                        && findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(tabMgr->activeTabId())) != nullptr;
                }, 1500);
                // Force one offscreen render frame so frameSwapped fires cleanly under offscreen QPA
                QImage const initialGrab = rootWindow->grabWindow();
                pumpMs(60);
                QObject::disconnect(frameConn);

                int const settingsId = tabMgr->activeTabId();
                auto* settingsPage = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(settingsId));
                int const webContentAfter = countWebContentChildren();
                bool const step1Ok = (webContentAfter == webContentBefore)
                    && (tabMgr->webViewForTab(settingsId) == nullptr)
                    && (settingsPage != nullptr)
                    && settingsPage->isVisible()
                    && !initialGrab.isNull();
                reportStep(
                    QStringLiteral("1.zero-webcontent"),
                    step1Ok,
                    QStringLiteral("before=%1 after=%2 firstFrameMs=%3")
                        .arg(webContentBefore)
                        .arg(webContentAfter)
                        .arg(firstFrameMs >= 0 ? firstFrameMs : openTimer.elapsed()));

                // ---- RAV-195: the shell brings its own Inter and draws its text in it ----
                {
                    // Ids count up from 0 and the shell adds no other font: its six Inter files. (Medium and
                    // SemiBold list a second family name of their own.)
                    int bundled = 0;
                    while (QFontDatabase::applicationFontFamilies(bundled).contains(QStringLiteral("Ravel Inter")))
                        ++bundled;
                    reportStep(
                        QStringLiteral("1b.bundled-ui-font"),
                        bundled == 6 && config->uiFontFamily() == QStringLiteral("Ravel Inter")
                            && QFontInfo(QGuiApplication::font()).family() == QStringLiteral("Ravel Inter"),
                        QStringLiteral("bundledFaces=%1 uiFont=%2 appFont=%3")
                            .arg(bundled)
                            .arg(config->uiFontFamily(), QFontInfo(QGuiApplication::font()).family()));
                }

                // ---- Step 2: Two-way sync across every settingsControl_<section>_<key> ----
                if (settingsPage) {
                    // Enable compositor blur capability in offscreen test so glass_opacity slider is enabled too
                    config->setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/true);
                    config->setGlassMode(QStringLiteral("auto"));
                    config->flushPendingWrites();

                    struct SyncCheck {
                        QString category;
                        QString objName;
                        QString section;
                        QString key;
                        QVariant uiValue;
                        QString expectedLine;
                        QString externalTomlValue;
                        QVariant expectedExternalCurrent;
                    };

                    QVector<SyncCheck> const checks = {
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_theme_mode"), QStringLiteral("theme"), QStringLiteral("mode"),
                            QStringLiteral("light"), QStringLiteral("mode = \"light\""), QStringLiteral("\"dark\""), QStringLiteral("dark") },
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_theme_accent"), QStringLiteral("theme"), QStringLiteral("accent"),
                            QStringLiteral("#9ECE6A"), QStringLiteral("accent = \"#9ECE6A\""), QStringLiteral("\"#BB9AF7\""), QStringLiteral("#BB9AF7") },
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_appearance_app_icon"), QStringLiteral("appearance"), QStringLiteral("app_icon"),
                            QStringLiteral("slate"), QStringLiteral("app_icon = \"slate\""), QStringLiteral("\"indigo\""), QStringLiteral("indigo") },
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_appearance_app_icon_desktop"), QStringLiteral("appearance"), QStringLiteral("app_icon_desktop"),
                            false, QStringLiteral("app_icon_desktop = false"), QStringLiteral("true"), true },
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_theme_glass_opacity"), QStringLiteral("theme"), QStringLiteral("glass_opacity"),
                            0.65, QStringLiteral("glass_opacity = 0.65"), QStringLiteral("0.82"), 0.82 },
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_theme_glass_tint"), QStringLiteral("theme"), QStringLiteral("glass_tint"),
                            QStringLiteral("#161B26"), QStringLiteral("glass_tint = \"#161B26\""), QStringLiteral("\"#211A26\""), QStringLiteral("#211A26") },
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_window_glass"), QStringLiteral("window"), QStringLiteral("glass"),
                            QStringLiteral("off"), QStringLiteral("glass = \"off\""), QStringLiteral("\"auto\""), QStringLiteral("auto") },
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_chrome_mode"), QStringLiteral("chrome"), QStringLiteral("mode"),
                            QStringLiteral("none"), QStringLiteral("mode = \"none\""), QStringLiteral("\"sidebar\""), QStringLiteral("sidebar") },
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_sidebar_side"), QStringLiteral("sidebar"), QStringLiteral("side"),
                            QStringLiteral("right"), QStringLiteral("side = \"right\""), QStringLiteral("\"left\""), QStringLiteral("left") },
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_sidebar_density"), QStringLiteral("sidebar"), QStringLiteral("density"),
                            QStringLiteral("compact"), QStringLiteral("density = \"compact\""), QStringLiteral("\"default\""), QStringLiteral("default") },
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_window_inset"), QStringLiteral("window"), QStringLiteral("inset"),
                            12, QStringLiteral("inset = 12"), QStringLiteral("6"), 6 },
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_window_radius"), QStringLiteral("window"), QStringLiteral("radius"),
                            16, QStringLiteral("radius = 16"), QStringLiteral("10"), 10 },
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_window_controls"), QStringLiteral("window"), QStringLiteral("controls"),
                            QStringLiteral("left"), QStringLiteral("controls = \"left\""), QStringLiteral("\"auto\""), QStringLiteral("auto") },
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_motion_mode"), QStringLiteral("motion"), QStringLiteral("mode"),
                            QStringLiteral("reduced"), QStringLiteral("mode = \"reduced\""), QStringLiteral("\"full\""), QStringLiteral("full") },
                        { QStringLiteral("appearance"), QStringLiteral("settingsControl_motion_bounce"), QStringLiteral("motion"), QStringLiteral("bounce"),
                            QStringLiteral("playful"), QStringLiteral("bounce = \"playful\""), QStringLiteral("\"none\""), QStringLiteral("none") },
                        { QStringLiteral("general"), QStringLiteral("settingsControl_scrolling_smooth"), QStringLiteral("scrolling"), QStringLiteral("smooth"),
                            false, QStringLiteral("smooth = false"), QStringLiteral("true"), true },
                        { QStringLiteral("tabs"), QStringLiteral("settingsControl_tabs_essential_glow"), QStringLiteral("tabs"), QStringLiteral("essential_glow"),
                            QStringLiteral("workspace"), QStringLiteral("essential_glow = \"workspace\""), QStringLiteral("\"os-theme\""), QStringLiteral("os-theme") },
                        { QStringLiteral("tabs"), QStringLiteral("settingsControl_tabs_new_tab_page"), QStringLiteral("tabs"), QStringLiteral("new_tab_page"),
                            QStringLiteral("website"), QStringLiteral("new_tab_page = \"website\""), QStringLiteral("\"start-page\""), QStringLiteral("start-page") },
                        { QStringLiteral("tabs"), QStringLiteral("settingsControl_tabs_start_page_layout"), QStringLiteral("tabs"), QStringLiteral("start_page_layout"),
                            QStringLiteral("search-only"), QStringLiteral("start_page_layout = \"search-only\""), QStringLiteral("\"full\""), QStringLiteral("full") },
                        { QStringLiteral("tabs"), QStringLiteral("settingsControl_tabs_start_page_shortcut_labels"), QStringLiteral("tabs"), QStringLiteral("start_page_shortcut_labels"),
                            true, QStringLiteral("start_page_shortcut_labels = true"), QStringLiteral("false"), false },
                        { QStringLiteral("tabs"), QStringLiteral("settingsControl_tabs_start_page_shortcuts"), QStringLiteral("tabs"), QStringLiteral("start_page_shortcuts"),
                            QStringLiteral("both"), QStringLiteral("start_page_shortcuts = \"both\""), QStringLiteral("\"essentials\""), QStringLiteral("essentials") },
                        { QStringLiteral("tabs"), QStringLiteral("settingsControl_tabs_close_button_behavior"), QStringLiteral("tabs"), QStringLiteral("close_button_behavior"),
                            QStringLiteral("close"), QStringLiteral("close_button_behavior = \"close\""), QStringLiteral("\"unload-then-close\""), QStringLiteral("unload-then-close") },
                        { QStringLiteral("tabs"), QStringLiteral("settingsControl_tabs_show_close_on_active"), QStringLiteral("tabs"), QStringLiteral("show_close_on_active"),
                            true, QStringLiteral("show_close_on_active = true"), QStringLiteral("false"), false },
                        { QStringLiteral("tabs"), QStringLiteral("settingsControl_tabs_link_open_position"), QStringLiteral("tabs"), QStringLiteral("link_open_position"),
                            QStringLiteral("top"), QStringLiteral("link_open_position = \"top\""), QStringLiteral("\"bottom\""), QStringLiteral("bottom") },
                        { QStringLiteral("tabs"), QStringLiteral("settingsControl_tabs_switch_on_middle_click"), QStringLiteral("tabs"), QStringLiteral("switch_on_middle_click"),
                            true, QStringLiteral("switch_on_middle_click = true"), QStringLiteral("false"), false },
                        { QStringLiteral("tabs"), QStringLiteral("settingsControl_tabs_inherit_folder"), QStringLiteral("tabs"), QStringLiteral("inherit_folder"),
                            false, QStringLiteral("inherit_folder = false"), QStringLiteral("true"), true },
                        { QStringLiteral("tabs"), QStringLiteral("settingsControl_sidebar_new_tab_position"), QStringLiteral("sidebar"), QStringLiteral("new_tab_position"),
                            QStringLiteral("top"), QStringLiteral("new_tab_position = \"top\""), QStringLiteral("\"bottom\""), QStringLiteral("bottom") },
                        { QStringLiteral("tabs"), QStringLiteral("settingsControl_tabs_archive_after"), QStringLiteral("tabs"), QStringLiteral("archive_after"),
                            QStringLiteral("7d"), QStringLiteral("archive_after = \"7d\""), QStringLiteral("\"24h\""), QStringLiteral("24h") },
                        { QStringLiteral("tabs"), QStringLiteral("settingsControl_sidebar_stack_popover_trigger"), QStringLiteral("sidebar"), QStringLiteral("stack_popover_trigger"),
                            QStringLiteral("hover"), QStringLiteral("stack_popover_trigger = \"hover\""), QStringLiteral("\"click\""), QStringLiteral("click") },
                        { QStringLiteral("tabs"), QStringLiteral("settingsControl_tabs_collapsed_group_shows"), QStringLiteral("tabs"), QStringLiteral("collapsed_group_shows"),
                            QStringLiteral("none"), QStringLiteral("collapsed_group_shows = \"none\""), QStringLiteral("\"active-and-loaded\""), QStringLiteral("active-and-loaded") },
                        { QStringLiteral("performance"), QStringLiteral("settingsControl_lifecycle_enabled"), QStringLiteral("lifecycle"), QStringLiteral("enabled"),
                            false, QStringLiteral("enabled = false"), QStringLiteral("true"), true },
                        { QStringLiteral("performance"), QStringLiteral("settingsControl_lifecycle_freeze_after"), QStringLiteral("lifecycle"), QStringLiteral("freeze_after"),
                            QStringLiteral("5m"), QStringLiteral("freeze_after = \"5m\""), QStringLiteral("\"1m\""), QStringLiteral("1m") },
                        { QStringLiteral("performance"), QStringLiteral("settingsControl_lifecycle_today"), QStringLiteral("lifecycle.today"), QStringLiteral("sleep"),
                            QStringLiteral("unload:1h"), QStringLiteral("unload_after = \"1h\""), QStringLiteral("\"doze\""), QStringLiteral("doze") },
                        { QStringLiteral("performance"), QStringLiteral("settingsControl_lifecycle_essentials"), QStringLiteral("lifecycle.essentials"), QStringLiteral("sleep"),
                            QStringLiteral("doze"), QStringLiteral("sleep = \"doze\""), QStringLiteral("\"always-awake\""), QStringLiteral("always-awake") },
                        { QStringLiteral("performance"), QStringLiteral("settingsControl_lifecycle_notifications_doze"), QStringLiteral("lifecycle"), QStringLiteral("notifications_doze"),
                            false, QStringLiteral("notifications_doze = false"), QStringLiteral("true"), true },
                        { QStringLiteral("performance"), QStringLiteral("settingsControl_lifecycle_memory_budget"), QStringLiteral("lifecycle"), QStringLiteral("memory_budget"),
                            QStringLiteral("3gb"), QStringLiteral("memory_budget = \"3gb\""), QStringLiteral("\"auto\""), QStringLiteral("auto") },
                        { QStringLiteral("performance"), QStringLiteral("settingsControl_lifecycle_psi_discard"), QStringLiteral("lifecycle"), QStringLiteral("psi_discard"),
                            false, QStringLiteral("psi_discard = false"), QStringLiteral("true"), true },
                        { QStringLiteral("performance"), QStringLiteral("settingsControl_lifecycle_pinned"), QStringLiteral("lifecycle.pinned"), QStringLiteral("sleep"),
                            QStringLiteral("freeze"), QStringLiteral("sleep = \"freeze\""), QStringLiteral("\"unload\"\nunload_after = \"4h\""), QStringLiteral("unload:4h") },
                        { QStringLiteral("performance"), QStringLiteral("settingsControl_lifecycle_exempt_audio"), QStringLiteral("lifecycle"), QStringLiteral("exempt_audio"),
                            false, QStringLiteral("exempt_audio = false"), QStringLiteral("true"), true },
                        { QStringLiteral("media"), QStringLiteral("settingsControl_media_auto_pip"), QStringLiteral("media"), QStringLiteral("auto_pip"),
                            false, QStringLiteral("auto_pip = false"), QStringLiteral("true"), true },
                        { QStringLiteral("media"), QStringLiteral("settingsControl_media_mini_player"), QStringLiteral("media"), QStringLiteral("mini_player"),
                            false, QStringLiteral("mini_player = false"), QStringLiteral("true"), true },
                        { QStringLiteral("media"), QStringLiteral("settingsControl_media_mpris"), QStringLiteral("media"), QStringLiteral("mpris"),
                            false, QStringLiteral("mpris = false"), QStringLiteral("true"), true },
                        // RAV-62: the Sidebar Player card's new rows.
                        { QStringLiteral("media"), QStringLiteral("settingsControl_media_hide_when_watching"), QStringLiteral("media"), QStringLiteral("hide_when_watching"),
                            false, QStringLiteral("hide_when_watching = false"), QStringLiteral("true"), true },
                        { QStringLiteral("media"), QStringLiteral("settingsControl_media_playing_elsewhere"), QStringLiteral("media"), QStringLiteral("playing_elsewhere"),
                            QStringLiteral("pause"), QStringLiteral("playing_elsewhere = \"pause\""), QStringLiteral("\"stay\""), QStringLiteral("stay") },
                        { QStringLiteral("media"), QStringLiteral("settingsControl_media_paused_elsewhere"), QStringLiteral("media"), QStringLiteral("paused_elsewhere"),
                            QStringLiteral("follow"), QStringLiteral("paused_elsewhere = \"follow\""), QStringLiteral("\"stay\""), QStringLiteral("stay") },
                        { QStringLiteral("media"), QStringLiteral("settingsControl_media_left_paused"), QStringLiteral("media"), QStringLiteral("left_paused"),
                            QStringLiteral("hide"), QStringLiteral("left_paused = \"hide\""), QStringLiteral("\"show\""), QStringLiteral("show") },
                        { QStringLiteral("media"), QStringLiteral("settingsControl_media_keep_paused"), QStringLiteral("media"), QStringLiteral("keep_paused"),
                            QStringLiteral("1d"), QStringLiteral("keep_paused = \"1d\""), QStringLiteral("\"off\""), QStringLiteral("off") },
                        { QStringLiteral("general"), QStringLiteral("settingsControl_peek_enabled"), QStringLiteral("peek"), QStringLiteral("enabled"),
                            false, QStringLiteral("enabled = false"), QStringLiteral("true"), true },
                        { QStringLiteral("general"), QStringLiteral("settingsControl_peek_open_external_links_in_peek"), QStringLiteral("peek"), QStringLiteral("open_external_links_in_peek"),
                            false, QStringLiteral("open_external_links_in_peek = false"), QStringLiteral("true"), true },
                        { QStringLiteral("general"), QStringLiteral("settingsControl_peek_new_tab_links"), QStringLiteral("peek"), QStringLiteral("new_tab_links"),
                            false, QStringLiteral("new_tab_links = false"), QStringLiteral("true"), true },
                        { QStringLiteral("general"), QStringLiteral("settingsControl_peek_pinned_links"), QStringLiteral("peek"), QStringLiteral("pinned_links"),
                            QStringLiteral("normal"), QStringLiteral("pinned_links = \"normal\""), QStringLiteral("\"peek\""), QStringLiteral("peek") },
                        { QStringLiteral("general"), QStringLiteral("settingsControl_peek_tab_links"), QStringLiteral("peek"), QStringLiteral("tab_links"),
                            QStringLiteral("peek"), QStringLiteral("tab_links = \"peek\""), QStringLiteral("\"normal\""), QStringLiteral("normal") },
                        { QStringLiteral("passwords"), QStringLiteral("settingsControl_credentials_provider"), QStringLiteral("credentials"), QStringLiteral("provider"),
                            QStringLiteral("1password"), QStringLiteral("provider = \"1password\""), QStringLiteral("\"auto\""), QStringLiteral("auto") },
                        { QStringLiteral("passwords"), QStringLiteral("settingsControl_credentials_inline_popup"), QStringLiteral("credentials"), QStringLiteral("inline_popup"),
                            false, QStringLiteral("inline_popup = false"), QStringLiteral("true"), true },
                        { QStringLiteral("passwords"), QStringLiteral("settingsControl_credentials_fill_totp"), QStringLiteral("credentials"), QStringLiteral("fill_totp"),
                            false, QStringLiteral("fill_totp = false"), QStringLiteral("true"), true },
                        { QStringLiteral("passwords"), QStringLiteral("settingsControl_credentials_enabled"), QStringLiteral("credentials"), QStringLiteral("enabled"),
                            false, QStringLiteral("enabled = false"), QStringLiteral("true"), true },
                        { QStringLiteral("fallback"), QStringLiteral("settingsControl_fallback_browser"), QStringLiteral("fallback"), QStringLiteral("browser"),
                            QStringLiteral("helium"), QStringLiteral("browser = \"helium\""), QStringLiteral("\"auto\""), QStringLiteral("auto") },
                        { QStringLiteral("fallback"), QStringLiteral("settingsControl_fallback_auto_redirect"), QStringLiteral("fallback"), QStringLiteral("auto_redirect"),
                            false, QStringLiteral("auto_redirect = false"), QStringLiteral("true"), true },
                        { QStringLiteral("general"), QStringLiteral("settingsControl_palette_provider"), QStringLiteral("palette"), QStringLiteral("provider"),
                            QStringLiteral("runic"), QStringLiteral("provider = \"runic\""), QStringLiteral("\"builtin\""), QStringLiteral("builtin") },
                        { QStringLiteral("general"), QStringLiteral("settingsControl_palette_disable_builtin_when_external"), QStringLiteral("palette"), QStringLiteral("disable_builtin_when_external"),
                            false, QStringLiteral("disable_builtin_when_external = false"), QStringLiteral("true"), true },
                        { QStringLiteral("general"), QStringLiteral("settingsControl_palette_enabled"), QStringLiteral("palette"), QStringLiteral("enabled"),
                            true, QStringLiteral("enabled = true"), QStringLiteral("false"), false },
                    };

                    auto variantMatches = [](QVariant const& actual, QVariant const& expected) -> bool {
                        if (expected.typeId() == QMetaType::Bool)
                            return actual.toBool() == expected.toBool();
                        if (expected.typeId() == QMetaType::Int)
                            return actual.toInt() == expected.toInt();
                        if (expected.typeId() == QMetaType::Double)
                            return std::abs(actual.toDouble() - expected.toDouble()) < 0.015;
                        return actual.toString().compare(expected.toString(), Qt::CaseInsensitive) == 0;
                    };

                    bool allSyncOk = true;
                    QString firstSyncFailure;
                    for (auto const& sc : checks) {
                        QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, sc.category));
                        QQuickItem* ctrl = nullptr;
                        pumpUntil([&]() {
                            ctrl = findQuickItem(settingsPage, sc.objName);
                            return ctrl != nullptr;
                        }, 600);
                        if (!ctrl) {
                            allSyncOk = false;
                            if (firstSyncFailure.isEmpty())
                                firstSyncFailure = QStringLiteral("missing control ") + sc.objName;
                            continue;
                        }

                        // (a) UI -> RavelConfig -> disk
                        QMetaObject::invokeMethod(ctrl, "activate", Q_ARG(QVariant, sc.uiValue));
                        config->flushPendingWrites();
                        QString const diskAfterUi = readTempFile(verifySandboxConfigPath);
                        if (!diskAfterUi.contains(sc.expectedLine)) {
                            allSyncOk = false;
                            if (firstSyncFailure.isEmpty())
                                firstSyncFailure = QStringLiteral("%1 did not write '%2'").arg(sc.objName, sc.expectedLine);
                            continue;
                        }

                        // (b) External disk edit -> watcher -> UI currentValue
                        QString const extContent = QStringLiteral("[%1]\n%2 = %3\n")
                            .arg(sc.section, sc.key, sc.externalTomlValue);
                        writeTempFile(verifySandboxConfigPath, extContent.toUtf8());
                        bool const syncedBack = pumpUntil([&]() {
                            return variantMatches(ctrl->property("currentValue"), sc.expectedExternalCurrent);
                        }, 500);
                        if (!syncedBack) {
                            allSyncOk = false;
                            if (firstSyncFailure.isEmpty()) {
                                firstSyncFailure = QStringLiteral("%1 did not sync external value (got '%2', expected '%3')")
                                                       .arg(sc.objName,
                                                           ctrl->property("currentValue").toString(),
                                                           sc.expectedExternalCurrent.toString());
                            }
                        }
                    }
                    reportStep(
                        QStringLiteral("2.two-way-sync"),
                        allSyncOk,
                        allSyncOk ? QStringLiteral("%1 controls verified both ways").arg(checks.size()) : firstSyncFailure);

                    // ---- Step 2b (RAV-53 §4.1): Bounce row, live tokens, Reduced, System, invalid value ----
                    {
                        QObject* motion = qmlEngine(settingsPage)
                            ? qmlEngine(settingsPage)->singletonInstance<QObject*>(QStringLiteral("Ravel.Shell"), QStringLiteral("Motion"))
                            : nullptr;
                        auto mval = [&](char const* name) -> QVariant {
                            QVariant v = motion ? motion->property(name) : QVariant();
                            if (v.metaType() == QMetaType::fromType<QJSValue>())
                                v = v.value<QJSValue>().toVariant();
                            return v;
                        };
                        QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("appearance")));
                        QQuickItem* bounceCtrl = nullptr;
                        QQuickItem* bounceRow = nullptr;
                        QQuickItem* modeRow = nullptr;
                        pumpUntil([&]() {
                            bounceCtrl = findQuickItem(settingsPage, QStringLiteral("settingsControl_motion_bounce"));
                            bounceRow = findQuickItem(settingsPage, QStringLiteral("settingsRow_motion_bounce"));
                            modeRow = findQuickItem(settingsPage, QStringLiteral("settingsRow_motion_mode"));
                            return bounceCtrl && bounceRow && modeRow;
                        }, 800);
                        QString bounceFailure;
                        auto failB = [&](QString const& why) {
                            if (bounceFailure.isEmpty())
                                bounceFailure = why;
                        };
                        if (!motion || !bounceCtrl || !bounceRow || !modeRow) {
                            failB(QStringLiteral("Motion singleton or Bounce row missing"));
                        } else {
                            config->setMotionMode(QStringLiteral("full"));
                            config->flushPendingWrites();
                            pumpUntil([&]() { return bounceRow->property("rowEnabled").toBool(); }, 400);
                            struct BounceLevel {
                                QString level;
                                int springPop;
                                double popCurveY1;
                            };
                            QVariantList prevPopShape;
                            for (BounceLevel const& b : { BounceLevel { QStringLiteral("none"), 378, 1.0 },
                                     BounceLevel { QStringLiteral("playful"), 666, 1.75 },
                                     BounceLevel { QStringLiteral("subtle"), 477, 1.56 } }) {
                                QMetaObject::invokeMethod(bounceCtrl, "activate", Q_ARG(QVariant, b.level));
                                config->flushPendingWrites();
                                QString const disk = readTempFile(verifySandboxConfigPath);
                                if (!disk.contains(QStringLiteral("bounce = \"%1\"").arg(b.level)))
                                    failB(QStringLiteral("picking %1 did not write motion.bounce").arg(b.level));
                                QVariantList const popShape = mval("springPopCurve").toList();
                                if (mval("springPop").toInt() != b.springPop
                                    || std::abs(mval("popCurve").toList().value(1).toDouble() - b.popCurveY1) > 1e-9
                                    || popShape.size() != 48 || popShape == prevPopShape
                                    || mval("bounce").toString() != b.level
                                    || bounceCtrl->property("currentValue").toString() != b.level)
                                    failB(QStringLiteral("Motion tokens did not switch live to %1 (springPop %2)").arg(b.level).arg(mval("springPop").toInt()));
                                prevPopShape = popShape;
                            }
                            // Reduced (picked): row disabled, keeps showing the saved level.
                            config->setMotionMode(QStringLiteral("reduced"));
                            pumpUntil([&]() { return !bounceRow->property("rowEnabled").toBool(); }, 400);
                            if (bounceRow->property("rowEnabled").toBool()
                                || bounceRow->property("subtitle").toString() != QStringLiteral("Off while motion is reduced.")
                                || bounceCtrl->property("currentValue").toString() != QStringLiteral("subtle"))
                                failB(QStringLiteral("Bounce row not disabled under Reduced (subtitle '%1')").arg(bounceRow->property("subtitle").toString()));
                            // Reduced from the desktop, under System.
                            std::optional<bool> const desktopBefore = config->osAnimationsEnabled();
                            config->setMotionMode(QStringLiteral("system"));
                            config->setOsAnimationsEnabled(false);
                            pumpUntil([&]() { return !bounceRow->property("rowEnabled").toBool(); }, 400);
                            if (bounceRow->property("rowEnabled").toBool()
                                || modeRow->property("subtitle").toString() != QStringLiteral("Following your desktop: Reduced."))
                                failB(QStringLiteral("System + reducing desktop not shown (mode subtitle '%1')").arg(modeRow->property("subtitle").toString()));
                            config->setOsAnimationsEnabled(true);
                            pumpUntil([&]() { return bounceRow->property("rowEnabled").toBool(); }, 400);
                            if (!bounceRow->property("rowEnabled").toBool()
                                || modeRow->property("subtitle").toString() != QStringLiteral("Following your desktop: Full."))
                                failB(QStringLiteral("System + full desktop not shown (mode subtitle '%1')").arg(modeRow->property("subtitle").toString()));
                            config->setOsAnimationsEnabled(desktopBefore);
                            config->setMotionMode(QStringLiteral("full"));
                            config->flushPendingWrites();
                            // An invalid file value keeps Subtle and reports the error.
                            writeTempFile(verifySandboxConfigPath, QByteArrayLiteral("[motion]\nbounce = \"boing\"\n"));
                            bool const rejected = pumpUntil([&]() { return !config->lastConfigValid(); }, 800);
                            if (!rejected || !config->lastConfigError().contains(QStringLiteral("invalid motion.bounce 'boing'"))
                                || config->motionBounce() != QStringLiteral("subtle") || mval("springPop").toInt() != 477)
                                failB(QStringLiteral("invalid motion.bounce not reported or not kept at subtle (error '%1')").arg(config->lastConfigError()));
                            writeTempFile(verifySandboxConfigPath, QByteArrayLiteral("[motion]\nmode = \"full\"\n"));
                            pumpUntil([&]() { return config->lastConfigValid(); }, 800);
                        }
                        reportStep(QStringLiteral("2b.motion-bounce"), bounceFailure.isEmpty(),
                            bounceFailure.isEmpty()
                                ? QStringLiteral("None/Playful/Subtle write motion.bounce and switch springPop live; disabled under Reduced and a reducing desktop; invalid value keeps Subtle")
                                : bounceFailure);
                    }

                    // ---- Step 2c (RAV-67): Start page group collapsible Website Address, live check, and (i) popover ----
                    {
                        QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("tabs")));
                        QQuickItem* urlRow = nullptr;
                        QQuickItem* urlCtrl = nullptr;
                        QQuickItem* infoBtn = nullptr;
                        pumpUntil([&]() {
                            urlRow = findQuickItem(settingsPage, QStringLiteral("settingsRow_tabs_new_tab_url"));
                            urlCtrl = findQuickItem(settingsPage, QStringLiteral("settingsControl_tabs_new_tab_url"));
                            infoBtn = findVisibleQuickItem(settingsPage, QStringLiteral("settingsInfoButton_tabs_new_tab_page"));
                            return urlRow && urlCtrl && infoBtn;
                        }, 800);

                        bool collapsedInitially = false;
                        bool expandedOnWebsite = false;
                        bool validSaved = false;
                        bool invalidRejected = false;
                        bool keptOnCollapse = false;
                        bool infoOpenedAndClosed = false;
                        bool shortcutsFoldedSearchOnly = false;

                        auto* labelsRow = findQuickItem(settingsPage, QStringLiteral("settingsRow_tabs_start_page_shortcut_labels"));
                        auto* shortcutsSettingRow = findQuickItem(settingsPage, QStringLiteral("settingsRow_tabs_start_page_shortcuts"));

                        if (urlRow && urlCtrl && infoBtn) {
                            config->setNewTabPage(QStringLiteral("start-page"));
                            config->setStartPageLayout(QStringLiteral("full"));
                            config->flushPendingWrites();
                            collapsedInitially = pumpUntil([&]() { return urlRow->height() <= 0.5 && !urlRow->isVisible(); }, 500);

                            bool const expandedForFull = labelsRow && shortcutsSettingRow
                                && pumpUntil([&]() {
                                       return labelsRow->height() > 40.0 && labelsRow->isVisible()
                                           && shortcutsSettingRow->height() > 40.0 && shortcutsSettingRow->isVisible();
                                   },
                                    500);
                            config->setStartPageLayout(QStringLiteral("search-only"));
                            config->flushPendingWrites();
                            bool const foldedOnSearchOnly = labelsRow && shortcutsSettingRow
                                && pumpUntil([&]() {
                                       return labelsRow->height() <= 0.5 && !labelsRow->isVisible()
                                           && shortcutsSettingRow->height() <= 0.5 && !shortcutsSettingRow->isVisible();
                                   },
                                    500);
                            config->setStartPageLayout(QStringLiteral("full"));
                            config->flushPendingWrites();
                            shortcutsFoldedSearchOnly = expandedForFull && foldedOnSearchOnly
                                && pumpUntil([&]() {
                                       return labelsRow->height() > 40.0 && labelsRow->isVisible()
                                           && shortcutsSettingRow->height() > 40.0 && shortcutsSettingRow->isVisible();
                                   },
                                    500);

                            config->setNewTabPage(QStringLiteral("website"));
                            config->flushPendingWrites();
                            expandedOnWebsite = pumpUntil([&]() { return urlRow->height() > 40.0 && urlRow->isVisible(); }, 500);

                            auto* tabsCategory = findQuickItem(settingsPage, QStringLiteral("settingsCategory_tabs"));
                            if (tabsCategory) {
                                urlCtrl->setProperty("text", QStringLiteral("kagi.com"));
                                QMetaObject::invokeMethod(tabsCategory, "applyNewTabUrlText", Q_ARG(QVariant, QStringLiteral("kagi.com")));
                                config->flushPendingWrites();
                                auto* validIcon = findQuickItem(settingsPage, QStringLiteral("settingsNewTabUrlValidIcon"));
                                validSaved = (config->newTabUrl() == QStringLiteral("https://kagi.com"))
                                    && urlRow->property("caption").toString().isEmpty()
                                    && (validIcon && validIcon->isVisible());

                                urlCtrl->setProperty("text", QStringLiteral("javascript:alert(1)"));
                                QMetaObject::invokeMethod(tabsCategory, "applyNewTabUrlText", Q_ARG(QVariant, QStringLiteral("javascript:alert(1)")));
                                pumpMs(30);
                                invalidRejected = !urlRow->property("caption").toString().isEmpty()
                                    && urlRow->property("captionDanger").toBool()
                                    && (!validIcon || !validIcon->isVisible())
                                    && (config->newTabUrl() == QStringLiteral("https://kagi.com"));
                            }

                            config->setNewTabPage(QStringLiteral("start-page"));
                            config->flushPendingWrites();
                            keptOnCollapse = pumpUntil([&]() { return urlRow->height() <= 0.5 && !urlRow->isVisible(); }, 500)
                                && (config->newTabUrl() == QStringLiteral("https://kagi.com"));

                            bool const tabFocusOk = infoBtn->activeFocusOnTab();
                            QMetaObject::invokeMethod(infoBtn, "openPinned");
                            bool const opened = pumpUntil([&]() { return infoBtn->property("tipOpen").toBool(); }, 400);
                            QMetaObject::invokeMethod(infoBtn, "closeTip");
                            bool const closed = pumpUntil([&]() { return !infoBtn->property("tipOpen").toBool(); }, 400);
                            infoOpenedAndClosed = tabFocusOk && opened && closed;
                        }
                        config->setNewTabPage(QStringLiteral("start-page"));
                        config->setNewTabUrl(QString());
                        config->setStartPageLayout(QStringLiteral("full"));
                        config->flushPendingWrites();

                        bool const step2cOk = collapsedInitially && expandedOnWebsite && validSaved
                            && invalidRejected && keptOnCollapse && infoOpenedAndClosed && shortcutsFoldedSearchOnly;
                        reportStep(QStringLiteral("2c.start-page-group"), step2cOk,
                            QStringLiteral("collapsed=%1 expanded=%2 valid=%3 invalid=%4 kept=%5 info=%6 foldShortcuts=%7")
                                .arg(collapsedInitially).arg(expandedOnWebsite).arg(validSaved)
                                .arg(invalidRejected).arg(keptOnCollapse).arg(infoOpenedAndClosed).arg(shortcutsFoldedSearchOnly));
                    }

                    // ---- Step 2d (RAV-85): Smooth scrolling switch, InfoTip, reduced motion, reset ----
                    {
                        QString const shotDir = qEnvironmentVariable("RAVEL_SETTINGS_SHOT_DIR");
                        config->setMotionMode(QStringLiteral("full"));
                        config->setScrollingSmooth(true);
                        config->flushPendingWrites();

                        QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("general")));
                        QQuickItem* smoothRow = nullptr;
                        QQuickItem* smoothCtrl = nullptr;
                        QQuickItem* smoothInfo = nullptr;
                        pumpUntil([&]() {
                            smoothRow = findQuickItem(settingsPage, QStringLiteral("settingsRow_scrolling_smooth"));
                            smoothCtrl = findQuickItem(settingsPage, QStringLiteral("settingsControl_scrolling_smooth"));
                            smoothInfo = findVisibleQuickItem(settingsPage, QStringLiteral("settingsInfoButton_scrolling_smooth"));
                            return smoothRow && smoothCtrl && smoothInfo;
                        }, 800);

                        QString smoothFailure;
                        auto failS = [&](QString const& why) {
                            if (smoothFailure.isEmpty())
                                smoothFailure = why;
                        };
                        if (!smoothRow || !smoothCtrl || !smoothInfo) {
                            failS(QStringLiteral("Smooth scrolling row, control, or InfoTip missing"));
                        } else {
                            if (!smoothRow->property("rowEnabled").toBool()
                                || !smoothCtrl->property("currentValue").toBool()
                                || !config->effectiveSmoothScrolling()
                                || smoothRow->property("subtitle").toString()
                                    != QStringLiteral("Mouse wheel scrolling glides instead of jumping.")) {
                                failS(QStringLiteral("initial state wrong (enabled=%1 value=%2 effective=%3 sub='%4')")
                                          .arg(smoothRow->property("rowEnabled").toBool())
                                          .arg(smoothCtrl->property("currentValue").toBool())
                                          .arg(config->effectiveSmoothScrolling())
                                          .arg(smoothRow->property("subtitle").toString()));
                            }

                            auto grabSmoothShots = [&](QString const& stem, bool initDirAndChrome) {
                                if (shotDir.isEmpty())
                                    return;
                                if (initDirAndChrome) {
                                    QDir().mkpath(shotDir);
                                    config->setChromeMode(QStringLiteral("sidebar"));
                                }
                                if (auto* toast = findQuickItem(rootWindow->contentItem(), QStringLiteral("chromeToastBanner")))
                                    QMetaObject::invokeMethod(toast, "dismiss");
                                if (auto* tray = findQuickItem(rootWindow->contentItem(), QStringLiteral("sidebarTray")))
                                    QMetaObject::invokeMethod(tray, "dismissChromeError");
                                for (QString const& mode : { QStringLiteral("dark"), QStringLiteral("light") }) {
                                    config->setThemeMode(mode);
                                    config->flushPendingWrites();
                                    pumpMs(220);
                                    rootWindow->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("%1-%2.png").arg(stem, mode)));
                                }
                                config->setThemeMode(QStringLiteral("dark"));
                                config->flushPendingWrites();
                                pumpMs(120);
                            };
                            grabSmoothShots(QStringLiteral("settings-general-smooth-scrolling"), true);

                            QMetaObject::invokeMethod(smoothCtrl, "activate", Q_ARG(QVariant, false));
                            config->flushPendingWrites();
                            QString const diskOff = readTempFile(verifySandboxConfigPath);
                            if (!diskOff.contains(QStringLiteral("smooth = false"))
                                || config->scrollingSmooth()
                                || config->effectiveSmoothScrolling()) {
                                failS(QStringLiteral("toggling off did not persist smooth = false"));
                            }

                            QMetaObject::invokeMethod(smoothCtrl, "activate", Q_ARG(QVariant, true));
                            config->flushPendingWrites();
                            QString const diskOn = readTempFile(verifySandboxConfigPath);
                            if (!diskOn.contains(QStringLiteral("smooth = true"))
                                || !config->scrollingSmooth()
                                || !config->effectiveSmoothScrolling()) {
                                failS(QStringLiteral("toggling on did not persist smooth = true"));
                            }

                            bool const closedBefore = !smoothInfo->property("tipOpen").toBool();
                            QMetaObject::invokeMethod(smoothInfo, "toggleTip");
                            bool const opened = pumpUntil([&]() { return smoothInfo->property("tipOpen").toBool(); }, 400);
                            QMetaObject::invokeMethod(smoothInfo, "toggleTip");
                            bool const closedAfter = pumpUntil([&]() { return !smoothInfo->property("tipOpen").toBool(); }, 400);
                            if (!closedBefore || !opened || !closedAfter)
                                failS(QStringLiteral("InfoTip toggle failed (before=%1 opened=%2 after=%3)")
                                          .arg(closedBefore).arg(opened).arg(closedAfter));

                            // Reduced motion disables the row and shows effective state (off) while preserving the saved preference.
                            config->setMotionMode(QStringLiteral("reduced"));
                            pumpUntil([&]() { return !smoothRow->property("rowEnabled").toBool() && !smoothCtrl->property("currentValue").toBool(); }, 400);
                            if (smoothRow->property("rowEnabled").toBool()
                                || smoothRow->property("subtitle").toString()
                                    != QStringLiteral("Turned off while motion is reduced. Your choice comes back with full motion.")
                                || smoothCtrl->property("currentValue").toBool()
                                || !config->scrollingSmooth()
                                || config->effectiveSmoothScrolling()) {
                                failS(QStringLiteral("row not properly disabled under Reduced motion (enabled=%1 ctrl=%2 saved=%3 sub='%4')")
                                          .arg(smoothRow->property("rowEnabled").toBool())
                                          .arg(smoothCtrl->property("currentValue").toBool())
                                          .arg(config->scrollingSmooth())
                                          .arg(smoothRow->property("subtitle").toString()));
                            }
                            grabSmoothShots(QStringLiteral("settings-general-smooth-scrolling-reduced"), false);

                            config->setMotionMode(QStringLiteral("off"));
                            pumpMs(40);
                            if (smoothRow->property("rowEnabled").toBool() || config->effectiveSmoothScrolling())
                                failS(QStringLiteral("row not disabled under motion.mode=off"));

                            std::optional<bool> const desktopBefore = config->osAnimationsEnabled();
                            config->setMotionMode(QStringLiteral("system"));
                            config->setOsAnimationsEnabled(false);
                            pumpUntil([&]() { return !smoothRow->property("rowEnabled").toBool(); }, 400);
                            if (smoothRow->property("rowEnabled").toBool() || config->effectiveSmoothScrolling())
                                failS(QStringLiteral("row not disabled under system reduced motion"));
                            config->setOsAnimationsEnabled(desktopBefore);
                            config->setMotionMode(QStringLiteral("full"));
                            pumpUntil([&]() { return smoothRow->property("rowEnabled").toBool() && smoothCtrl->property("currentValue").toBool(); }, 400);
                            if (!smoothRow->property("rowEnabled").toBool()
                                || !smoothCtrl->property("currentValue").toBool()
                                || !config->effectiveSmoothScrolling()) {
                                failS(QStringLiteral("row did not re-enable with saved state when motion returned to full"));
                            }

                            config->setScrollingSmooth(false);
                            config->flushPendingWrites();
                            config->resetCategory(QStringLiteral("page:general"));
                            config->flushPendingWrites();
                            if (!config->scrollingSmooth() || !config->effectiveSmoothScrolling())
                                failS(QStringLiteral("resetCategory(page:general) did not restore scrollingSmooth = true"));
                        }
                        reportStep(QStringLiteral("2d.scrolling-smooth"), smoothFailure.isEmpty(),
                            smoothFailure.isEmpty()
                                ? QStringLiteral("on/off persists scrolling.smooth, InfoTip toggles, disabled under Reduced/Off/desktop-reduced, page:general resets to true")
                                : smoothFailure);
                    }
                }

                // ---- Step 2e (RAV-242, RAV-247): the button on a note reads clearly, light and dark, also under the pointer ----
                {
                    QQmlComponent component(&engine);
                    component.setData(R"(
                        import QtQuick
                        import Ravel.Shell
                        Rectangle {
                            property bool onCard: false
                            property color cardFill: onCard ? Theme.settingsCardFill : "transparent"
                            property alias note: note
                            width: 600; height: 90; z: 100000
                            color: Theme.settingsPageBg
                            Rectangle {
                                anchors.fill: parent
                                color: parent.cardFill
                                SettingsBanner { id: note; x: 10; y: 10; width: 580; variant: "warning"; text: "Not kept right now."; actionLabel: "Try again" }
                            }
                        }
                    )", QUrl(QStringLiteral("qrc:/ravel-verify-note.qml")));
                    std::unique_ptr<QObject> const made(component.create());
                    auto* const page = qobject_cast<QQuickItem*>(made.get());
                    auto* const note = page ? page->property("note").value<QQuickItem*>() : nullptr;
                    auto* const button = note ? findQuickItem(note, QStringLiteral("settingsBannerPrimaryButton")) : nullptr;
                    QQuickItem* label = nullptr;
                    for (auto* child : button ? button->childItems() : QList<QQuickItem*>()) {
                        if (child->property("text").toString() == QStringLiteral("Try again"))
                            label = child;
                    }
                    auto over = [](QColor const& top, QColor const& below) {
                        auto mix = [&](double a, double b) { return a * top.alphaF() + b * (1 - top.alphaF()); };
                        return QColor::fromRgbF(mix(top.redF(), below.redF()), mix(top.greenF(), below.greenF()), mix(top.blueF(), below.blueF()));
                    };
                    auto movePointer = [&](QPointF at) {
                        QMouseEvent move(QEvent::MouseMove, at, rootWindow->mapToGlobal(at), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(rootWindow, &move);
                        pumpMs(60);
                    };
                    // Every look of one note: on the page and on a card, without and with the pointer on its button.
                    auto measure = [&](QString const& mode, bool& ok) {
                        QStringList measured;
                        for (bool const onCard : { false, true }) {
                            page->setProperty("onCard", onCard);
                            QColor idle;
                            for (bool const hovered : { false, true }) {
                                movePointer(hovered ? button->mapToScene(QPointF(button->width() / 2, button->height() / 2)) : page->mapToScene(QPointF(5, 5)));
                                QColor const own = button->property("color").value<QColor>();
                                if (hovered)
                                    ok = ok && own != idle;
                                else
                                    idle = own;
                                QColor fill = page->property("color").value<QColor>();
                                for (QColor const& top : { page->property("cardFill").value<QColor>(), note->property("color").value<QColor>(), own })
                                    fill = over(top, fill);
                                double const a = FaviconPalette::relativeLuminance(fill), b = FaviconPalette::relativeLuminance(label->property("color").value<QColor>());
                                double const contrast = (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
                                ok = ok && contrast >= 4.5;
                                measured.append(QStringLiteral("%1%2%3 %4").arg(mode, onCard ? QStringLiteral(" card") : QString(), hovered ? QStringLiteral(" hover") : QString()).arg(contrast, 0, 'f', 2));
                            }
                        }
                        return measured;
                    };
                    bool amberOk = label != nullptr, redOk = amberOk, blueOk = amberOk;
                    QStringList amber, red, blue;
                    if (label) {
                        page->setParentItem(rootWindow->contentItem());
                        QString const modeBefore = config->themeMode();
                        WorkspaceEntry const space = *tabMgr->workspaceById(tabMgr->activeWorkspaceId());
                        for (QString const& mode : { QStringLiteral("light"), QStringLiteral("dark") }) {
                            config->setThemeMode(mode);
                            pumpMs(250);
                            note->setProperty("variant", QStringLiteral("warning"));
                            amber += measure(mode, amberOk);
                            note->setProperty("variant", QStringLiteral("danger"));
                            red += measure(mode, redOk);
                            // The blue note has the Space's color: the ones Ravel offers, and the hardest to read on.
                            note->setProperty("variant", QStringLiteral("info"));
                            for (char const* color : { "#7AA2F7", "#9ECE6A", "#E0AF68", "#F7768E", "#BB9AF7", "#7DCFFF", "#FFFFFF", "#000000", "#808080" }) {
                                tabMgr->updateWorkspace(space.id, space.name, space.icon, QColor(QLatin1StringView(color)));
                                pumpMs(30);
                                blueOk = blueOk && note->property("accentTone").value<QColor>() == QColor(QLatin1StringView(color));
                                blue += measure(mode + QLatin1Char(' ') + QLatin1StringView(color), blueOk);
                            }
                            tabMgr->updateWorkspace(space.id, space.name, space.icon, space.accent);
                        }
                        config->setThemeMode(modeBefore);
                        page->setParentItem(nullptr);
                        movePointer(QPointF(3, 3));
                    }
                    QString const error = component.errorString();
                    reportStep(QStringLiteral("2e.amber-note-button-contrast"), amberOk, error + amber.join(QStringLiteral(", ")));
                    reportStep(QStringLiteral("2e.red-note-button-contrast"), redOk, error + red.join(QStringLiteral(", ")));
                    reportStep(QStringLiteral("2e.blue-note-button-contrast"), blueOk, error + blue.join(QStringLiteral(", ")));
                }

                // ---- Step 3: Dark & Light PNG grabs + token color verification ----
                if (settingsPage) {
                    QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("appearance")));
                    config->setChromeMode(QStringLiteral("sidebar"));
                    config->setThemeMode(QStringLiteral("dark"));
                    config->flushPendingWrites();
                    pumpMs(120);
                    QImage const darkWinImg = rootWindow->grabWindow();
                    QPointF const pageTopLeft = settingsPage->mapToScene(QPointF(0, 0));
                    QRect const cropRect(
                        std::max(0, static_cast<int>(std::round(pageTopLeft.x()))),
                        std::max(0, static_cast<int>(std::round(pageTopLeft.y()))),
                        std::min(darkWinImg.width(), std::max(1, static_cast<int>(std::round(settingsPage->width())))),
                        std::min(darkWinImg.height(), std::max(1, static_cast<int>(std::round(settingsPage->height())))));
                    QImage const darkPageImg = darkWinImg.copy(cropRect);
                    bool const savedDark = darkPageImg.save(verifyConfigSandboxDir->filePath(QStringLiteral("ravel-verify-settings-dark.png")));

                    auto* cardSurfDark = findQuickItem(settingsPage, QStringLiteral("settingsCardSurface"));
                    auto* titleItemDark = findQuickItem(settingsPage, QStringLiteral("settingsHeaderTitle"));
                    QColor const darkCardColor = cardSurfDark ? cardSurfDark->property("color").value<QColor>() : QColor();
                    QColor const darkTitleColor = titleItemDark ? titleItemDark->property("color").value<QColor>() : QColor();
                    QColor const darkBgPixel = darkPageImg.pixelColor(darkPageImg.width() / 2, 12);

                    config->setThemeMode(QStringLiteral("light"));
                    config->flushPendingWrites();
                    pumpMs(120);
                    QImage const lightWinImg = rootWindow->grabWindow();
                    QImage const lightPageImg = lightWinImg.copy(cropRect);
                    bool const savedLight = lightPageImg.save(verifyConfigSandboxDir->filePath(QStringLiteral("ravel-verify-settings-light.png")));

                    QColor const lightCardColor = cardSurfDark ? cardSurfDark->property("color").value<QColor>() : QColor();
                    QColor const lightTitleColor = titleItemDark ? titleItemDark->property("color").value<QColor>() : QColor();
                    QColor const lightBgPixel = lightPageImg.pixelColor(lightPageImg.width() / 2, 12);

                    bool const step3Ok = savedDark && savedLight
                        && !darkPageImg.isNull() && !lightPageImg.isNull()
                        && darkBgPixel.lightness() < 50 && lightBgPixel.lightness() > 220
                        && darkCardColor.red() > 200 && darkTitleColor.red() > 200
                        && lightCardColor.red() < 40 && lightTitleColor.red() < 40;
                    reportStep(
                        QStringLiteral("3.dark-and-light"),
                        step3Ok,
                        QStringLiteral("darkBgL=%1 lightBgL=%2").arg(darkBgPixel.lightness()).arg(lightBgPixel.lightness()));
                    config->setThemeMode(QStringLiteral("dark"));
                    config->flushPendingWrites();
                    pumpMs(60);
                }

                // ---- Step 4: Split View (2 and 3 panes) -> narrow mode, zero row overflow, segmented degrades ----
                if (settingsPage) {
                    int const web1 = tabMgr->createTab(QStringLiteral("about:blank"), false, -1, true);
                    int const web2 = tabMgr->createTab(QStringLiteral("about:blank"), false, -1, true);
                    tabMgr->activateTab(settingsId);
                    tabMgr->splitTabs(settingsId, web1);
                    pumpMs(80);
                    QString const mode2 = settingsPage->property("layoutMode").toString();

                    tabMgr->splitTabs(settingsId, web2);
                    QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("tabs")));
                    pumpMs(100);
                    QString const mode3 = settingsPage->property("layoutMode").toString();

                    auto checkNoRowOverflow = [&](QQuickItem* page) -> bool {
                        qreal const pw = page->width();
                        auto const rows = findAllQuickItems(page, QStringLiteral("settingsRow_"));
                        for (QQuickItem* item : rows) {
                            if (!item->isVisible())
                                continue;
                            QPointF const tl = item->mapToItem(page, QPointF(0, 0));
                            if (tl.x() < -1.0 || tl.x() + item->width() > pw + 1.5)
                                return false;
                        }
                        return true;
                    };

                    bool const noOverflow3 = checkNoRowOverflow(settingsPage);
                    auto* glowCtrl = findQuickItem(settingsPage, QStringLiteral("settingsControl_tabs_essential_glow"));
                    bool const degraded3 = glowCtrl && glowCtrl->property("degradedToDropdown").toBool();

                    QImage const splitImg = rootWindow->grabWindow();
                    bool const savedSplit = splitImg.save(verifyConfigSandboxDir->filePath(QStringLiteral("ravel-verify-settings-split.png")));

                    bool const step4Ok = (mode2 == QStringLiteral("narrow"))
                        && (mode3 == QStringLiteral("narrow"))
                        && noOverflow3 && degraded3 && savedSplit;
                    reportStep(
                        QStringLiteral("4.split-view"),
                        step4Ok,
                        QStringLiteral("mode2=%1 mode3=%2 noOverflow=%3 degraded=%4")
                            .arg(mode2, mode3)
                            .arg(noOverflow3 ? "true" : "false")
                            .arg(degraded3 ? "true" : "false"));

                    tabMgr->unsplitTab(settingsId);
                    tabMgr->closeTab(web1);
                    tabMgr->closeTab(web2);
                    tabMgr->activateTab(settingsId);
                    pumpMs(60);

                    // ---- Step 5: Narrow mode (460 px & 280 px floor) -> the RAV-51 page list shows every page unclipped + no overflow + Automation 280px (RAV-33) ----
                    qreal const origW = settingsPage->width();
                    QStringList const allSectionIds = Ravel::TabManager::settingsPageSlugs();
                    auto verifyAllPillsVisibleUnclipped = [&](qreal testWidth) -> bool {
                        settingsPage->setWidth(testWidth);
                        pumpMs(40);
                        QMetaObject::invokeMethod(settingsPage, "openNarrowList");
                        pumpMs(260);
                        auto* bar = findQuickItem(settingsPage, QStringLiteral("settingsNarrowList"));
                        if (!bar || !bar->isVisible() || bar->width() <= 0.0 || bar->height() <= 0.0)
                            return false;
                        QPointF const barTopLeft = bar->mapToScene(QPointF(0.0, 0.0));
                        QRectF const barSceneRect(barTopLeft.x(), barTopLeft.y(), bar->width(), bar->height());
                        for (QString const& secId : allSectionIds) {
                            auto* pill = findQuickItem(settingsPage, QStringLiteral("settingsListItem_") + secId);
                            if (!pill || !pill->isVisible() || pill->width() <= 0.0 || pill->height() <= 0.0)
                                return false;
                            QPointF const pTL = pill->mapToScene(QPointF(0.0, 0.0));
                            QRectF const pRect(pTL.x(), pTL.y(), pill->width(), pill->height());
                            if (pRect.left() < barSceneRect.left() - 1.5
                                || pRect.right() > barSceneRect.right() + 1.5
                                || pRect.top() < barSceneRect.top() - 1.5
                                || pRect.bottom() > barSceneRect.bottom() + 1.5) {
                                return false;
                            }
                        }
                        return true;
                    };
                    bool const pillsVisible460 = verifyAllPillsVisibleUnclipped(460.0);
                    bool const pillsVisible280 = verifyAllPillsVisibleUnclipped(280.0);
                    bool const noOverflow280 = checkNoRowOverflow(settingsPage);
                    bool const pillBarAllVisible = pillsVisible460 && pillsVisible280;

                    // Navigate to Automation category at 280px narrow floor, verify 0 overflow,
                    // Dedicated Automation Space toggle visibility/reactivity, and idempotent ensureAutomationSpace!
                    QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("automation")));
                    config->setAutomationEnabled(true);
                    pumpMs(80);
                    bool const noOverflowAuto280 = checkNoRowOverflow(settingsPage);
                    auto* autoSpaceRow280 = findQuickItem(settingsPage, QStringLiteral("settingsRow_automation_space_enabled"));
                    auto* autoSpaceToggle280 = findQuickItem(settingsPage, QStringLiteral("settingsControl_automation_space_enabled"));
                    bool const autoToggleShown = autoSpaceRow280 && autoSpaceRow280->isVisible() && autoSpaceToggle280 != nullptr;
                    int const wsCountBefore = tabMgr->workspaceCount();
                    QString const autoId1 = tabMgr->ensureAutomationSpace();
                    QString const autoId2 = tabMgr->ensureAutomationSpace();
                    pumpMs(40);
                    bool const idempotentAuto = !autoId1.isEmpty() && autoId1 == autoId2
                        && tabMgr->workspaceCount() == (wsCountBefore + 1);
                    // Toggle Dedicated Automation Space OFF -> hides Automation Space card; ON -> restores it cleanly!
                    config->setAutomationSpaceEnabled(false);
                    pumpMs(40);
                    bool const hiddenWhenSpaceOff = findQuickItem(settingsPage, QStringLiteral("settingsAutomationSpaceCard_automation")) == nullptr;
                    config->setAutomationSpaceEnabled(true);
                    pumpMs(40);
                    bool const shownWhenSpaceOn = findQuickItem(settingsPage, QStringLiteral("settingsAutomationSpaceCard_automation")) != nullptr;
                    tabMgr->deleteWorkspace(autoId1);
                    config->resetCategory(QStringLiteral("automation"));
                    QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("appearance")));
                    settingsPage->setWidth(origW);
                    pumpMs(40);
                    bool const autoSettingsOk = noOverflowAuto280 && autoToggleShown && idempotentAuto
                        && hiddenWhenSpaceOff && shownWhenSpaceOn;
                    reportStep(
                        QStringLiteral("5.narrow-floor-280"),
                        noOverflow280 && pillBarAllVisible && autoSettingsOk,
                        QStringLiteral("noOverflow=%1 pills460=%2 pills280=%3 auto280=%4 idempotent=%5 spaceToggle=%6")
                            .arg(noOverflow280 ? "true" : "false")
                            .arg(pillsVisible460 ? "true" : "false")
                            .arg(pillsVisible280 ? "true" : "false")
                            .arg(noOverflowAuto280 ? "true" : "false")
                            .arg(idempotentAuto ? "true" : "false")
                            .arg((hiddenWhenSpaceOff && shownWhenSpaceOn) ? "true" : "false"));
                }

                // ---- Step 6: Mini Ravel (PeekWindow) hosting + Ctrl+O promote ----
                {
                    int const wcBeforePeek = countWebContentChildren();
                    QMetaObject::invokeMethod(
                        rootObj,
                        "openPeekWindow",
                        Q_ARG(QVariant, QStringLiteral("ravel://settings#fallback")),
                        Q_ARG(QVariant, false));
                    pumpUntil([&]() {
                        auto* loader = peekWin->findChild<QObject*>(QStringLiteral("peekSettingsLoader"));
                        return peekWin->isVisible() && loader && loader->property("active").toBool()
                            && peekWin->findChild<QQuickItem*>(QStringLiteral("peekSettingsPage")) != nullptr;
                    }, 1000);
                    pumpMs(80);
                    auto* peekSettingsLoader = peekWin->findChild<QObject*>(QStringLiteral("peekSettingsLoader"));
                    auto* peekWebLoader = peekWin->findChild<QObject*>(QStringLiteral("peekWebViewLoader"));
                    auto* peekSettingsPage = peekWin->findChild<QQuickItem*>(QStringLiteral("peekSettingsPage"));
                    int const wcAfterPeek = countWebContentChildren();
                    QImage const peekImg = peekWin->grabWindow();
                    bool const savedPeek = peekImg.save(verifyConfigSandboxDir->filePath(QStringLiteral("ravel-verify-settings-peek.png")));

                    bool const peekStateOk = peekSettingsLoader && peekSettingsLoader->property("active").toBool()
                        && peekWebLoader && !peekWebLoader->property("active").toBool()
                        && peekSettingsPage && peekSettingsPage->property("activeCategory").toString() == QStringLiteral("fallback")
                        && peekWin->property("title").toString() == QStringLiteral("Settings \u2014 Mini Ravel")
                        && wcAfterPeek == wcBeforePeek
                        && savedPeek;

                    // RAV-51: Mini Ravel keeps its own Settings back stack (not the tab's).
                    bool peekStackOk = false;
                    QString peekMode;
                    if (peekSettingsPage) {
                        peekMode = peekSettingsPage->property("layoutMode").toString();
                        bool const ownStack = !peekSettingsPage->property("usesTabHistory").toBool();
                        QVariant navRet;
                        QMetaObject::invokeMethod(peekSettingsPage, "navigateTo", Q_RETURN_ARG(QVariant, navRet),
                            Q_ARG(QVariant, QStringLiteral("tabs")));
                        pumpMs(80);
                        bool const pushed = peekSettingsPage->property("activeCategory").toString() == QStringLiteral("tabs")
                            && peekSettingsPage->property("historyCanGoBack").toBool();
                        QMetaObject::invokeMethod(peekSettingsPage, "goBack", Q_RETURN_ARG(QVariant, navRet));
                        pumpMs(80);
                        bool const back = peekSettingsPage->property("activeCategory").toString() == QStringLiteral("fallback")
                            && !peekSettingsPage->property("showingNarrowList").toBool();
                        peekStackOk = ownStack && pushed && back;
                        if (!peekStackOk)
                            std::cerr << "  step6: peek stack own=" << ownStack << " pushed=" << pushed << " back=" << back
                                      << " mode=" << peekMode.toStdString() << '\n';
                    }

                    // RAV-86 round 5: Escape on the Space menu with pointer resting on the chevron
                    // must NOT swallow the next click on the chevron, while clicking the chevron
                    // directly while open still toggles it closed cleanly.
                    {
                        QString tempWsId;
                        if (tabMgr->workspaceCount() < 2) {
                            tempWsId = tabMgr->createWorkspace(
                                QStringLiteral("VerifySpace"), QStringLiteral("V"), QColor(QStringLiteral("#34D399")));
                            pumpMs(60);
                        }
                        auto* pickerBtn = findQuickItem(peekWin->contentItem(), QStringLiteral("peekSpacePickerButton"));
                        auto* pickerPopover = peekWin->findChild<QObject*>(QStringLiteral("peekSpacePickerPopover"));
                        bool opened1 = false;
                        bool closedByEsc = false;
                        bool reopenedOnNextClick = false;
                        bool closedByChevronClick = false;
                        bool stayedClosed = false;
                        if (pickerBtn && pickerBtn->isVisible() && pickerPopover) {
                            QPointF const chevronCenter = pickerBtn->mapToScene(
                                QPointF(pickerBtn->width() * 0.5, pickerBtn->height() * 0.5));
                            auto moveToChevron = [&](QPointF const& fromPt) {
                                QPointF const gp = peekWin->mapToGlobal(chevronCenter);
                                QHoverEvent hv(QEvent::HoverMove, chevronCenter, gp, fromPt, Qt::NoModifier);
                                QCoreApplication::sendEvent(peekWin, &hv);
                                QMouseEvent mv(QEvent::MouseMove, chevronCenter, gp, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(peekWin, &mv);
                                pumpMs(25);
                            };
                            auto clickChevron = [&]() { clickWindowPoint(peekWin, chevronCenter); };

                            moveToChevron(QPointF(0, 0));
                            clickChevron();
                            opened1 = pumpUntil([&]() {
                                return pickerPopover->property("visible").toBool()
                                    && pickerPopover->property("isOpen").toBool();
                            }, 800);
                            pumpMs(40);

                            // Keep pointer resting on the chevron, then dismiss with Escape.
                            moveToChevron(chevronCenter);
                            peekWin->requestActivate();
                            QKeyEvent escPress(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                            QKeyEvent escRelease(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
                            QCoreApplication::sendEvent(peekWin, &escPress);
                            QCoreApplication::sendEvent(peekWin, &escRelease);
                            closedByEsc = pumpUntil([&]() {
                                return !pickerPopover->property("visible").toBool()
                                    && !peekWin->property("spacePickerOpen").toBool()
                                    && peekWin->isVisible();
                            }, 800);
                            pumpMs(30);

                            // One click on the chevron must immediately reopen the menu.
                            clickChevron();
                            reopenedOnNextClick = pumpUntil([&]() {
                                return pickerPopover->property("visible").toBool()
                                    && pickerPopover->property("isOpen").toBool();
                            }, 600);
                            pumpMs(40);

                            // Clicking the chevron while open must close it without bouncing back open.
                            clickChevron();
                            closedByChevronClick = pumpUntil([&]() {
                                return !pickerPopover->property("visible").toBool()
                                    && !peekWin->property("spacePickerOpen").toBool();
                            }, 800);
                            pumpMs(100);
                            stayedClosed = !pickerPopover->property("visible").toBool()
                                && !peekWin->property("spacePickerOpen").toBool();
                        }
                        if (!tempWsId.isEmpty()) {
                            tabMgr->deleteWorkspace(tempWsId);
                            pumpMs(40);
                        }
                        reportStep(QStringLiteral("6b.mini-ravel-space-menu-escape-reopen"),
                            opened1 && closedByEsc && reopenedOnNextClick && closedByChevronClick && stayedClosed,
                            QStringLiteral("opened1=%1 escClosed=%2 reopened=%3 chevronClosed=%4 stayedClosed=%5")
                                .arg(opened1).arg(closedByEsc).arg(reopenedOnNextClick)
                                .arg(closedByChevronClick).arg(stayedClosed));
                    }

                    QVariant promotedIdVar;
                    QMetaObject::invokeMethod(
                        peekWin,
                        "promoteToSpace",
                        Q_RETURN_ARG(QVariant, promotedIdVar),
                        Q_ARG(QVariant, QString()));
                    pumpUntil([&]() { return !peekWin->isVisible(); }, 3000);
                    bool const promotedOk = (promotedIdVar.toInt() == settingsId)
                        && !peekWin->isVisible()
                        && tabMgr->activeTabId() == settingsId
                        && tabMgr->activeUrl() == QStringLiteral("ravel://settings/fallback");
                    reportStep(QStringLiteral("6.mini-ravel-peek"), peekStateOk && peekStackOk && promotedOk,
                        QStringLiteral("layout=%1 ownBackStack=%2").arg(peekMode).arg(peekStackOk ? "true" : "false"));
                }

                // ---- Step 7: Zero-Chrome toggleSettings -> Peek, second closes, peekEnabled=false -> in-tab ----
                {
                    config->setChromeMode(QStringLiteral("none"));
                    config->setPeekEnabled(true);
                    config->flushPendingWrites();
                    pumpMs(80);

                    QMetaObject::invokeMethod(rootObj, "toggleSettings", Q_ARG(QVariant, QString()));
                    pumpMs(80);
                    bool const openedInPeek = peekWin->isVisible()
                        && peekWin->property("internalPage").toString() == QStringLiteral("settings");

                    QMetaObject::invokeMethod(rootObj, "toggleSettings", Q_ARG(QVariant, QString()));
                    pumpMs(80);
                    bool const closedPeek = !peekWin->isVisible();

                    config->setPeekEnabled(false);
                    config->flushPendingWrites();
                    // Switch away from settings tab first so we verify toggleSettings opens in-tab
                    int const tmpWeb = tabMgr->createTab(QStringLiteral("about:blank"), true, -1, true);
                    QMetaObject::invokeMethod(rootObj, "toggleSettings", Q_ARG(QVariant, QString()));
                    pumpMs(60);
                    bool const fellBackToTab = !peekWin->isVisible()
                        && tabMgr->activeInternalPage() == QStringLiteral("settings");

                    tabMgr->closeTab(tmpWeb);
                    config->setChromeMode(QStringLiteral("sidebar"));
                    config->setPeekEnabled(true);
                    config->flushPendingWrites();
                    pumpMs(60);

                    reportStep(
                        QStringLiteral("7.zero-chrome"),
                        openedInPeek && closedPeek && fellBackToTab,
                        QStringLiteral("openPeek=%1 closePeek=%2 fallbackTab=%3")
                            .arg(openedInPeek ? "true" : "false")
                            .arg(closedPeek ? "true" : "false")
                            .arg(fellBackToTab ? "true" : "false"));
                }

                // ---- Step 8: Session round-trip restores Settings with zero WebContent ----
                {
                    int const wcBeforeSess = countWebContentChildren();
                    tabMgr->setSessionPathForTesting(verifySandboxSessionPath);
                    bool const savedOk = tabMgr->saveSessionNow();
                    Ravel::TabManager restored;
                    restored.setConfigForTesting(config);
                    restored.setSessionPathForTesting(verifySandboxSessionPath);
                    bool const loadedOk = restored.loadSession(/*deferAllTabs=*/true);
                    bool foundRestoredSettings = false;
                    for (auto const& t : restored.tabs()) {
                        if (t.internalPage == QStringLiteral("settings") && t.isLoaded && t.title == QStringLiteral("Settings")) {
                            foundRestoredSettings = true;
                            break;
                        }
                    }
                    int const wcAfterSess = countWebContentChildren();
                    reportStep(
                        QStringLiteral("8.session-round-trip"),
                        savedOk && loadedOk && foundRestoredSettings && wcAfterSess == wcBeforeSess);
                }

                // ---- Step 9: Read-only symlink -> session-only + banner visible + target unchanged ----
                if (settingsPage) {
                    QString const roTarget = verifyConfigSandboxDir->filePath(QStringLiteral("ro-managed.toml"));
                    QByteArray const roContent = "[theme]\nmode = \"dark\"\n";
                    writeTempFile(roTarget, roContent);
                    ::chmod(QFile::encodeName(roTarget).constData(), 0444);
                    QFile::remove(verifySandboxConfigPath);
                    QFile::link(roTarget, verifySandboxConfigPath);
                    config->reload();
                    pumpMs(100);

                    auto* roBanner = findQuickItem(settingsPage, QStringLiteral("settingsReadOnlyBanner"));
                    config->setThemeMode(QStringLiteral("light"));
                    config->flushPendingWrites();
                    bool const step9Ok = (config->saveState() == QStringLiteral("session-only"))
                        && roBanner && roBanner->isVisible()
                        && (readTempFile(roTarget).toUtf8() == roContent);
                    reportStep(QStringLiteral("9.read-only-symlink"), step9Ok);

                    ::chmod(QFile::encodeName(roTarget).constData(), 0644);
                    QFile::remove(verifySandboxConfigPath);
                }

                // ---- Step 10: Invalid config.toml -> danger banner, controls disabled, file untouched ----
                if (settingsPage) {
                    QByteArray const invalidBytes = "[sidebar]\nwidth = 9999\n";
                    writeTempFile(verifySandboxConfigPath, invalidBytes);
                    config->reload();
                    pumpMs(100);

                    auto* invalidBanner = findQuickItem(settingsPage, QStringLiteral("settingsInvalidConfigBanner"));
                    config->setWindowRadius(24);
                    config->flushPendingWrites();
                    QMetaObject::invokeMethod(settingsPage, "setSearchText", Q_ARG(QVariant, QStringLiteral("smooth")));
                    pumpMs(60);
                    auto* match = findQuickItem(settingsPage, QStringLiteral("settingsSearchResult_scrolling_smooth"));
                    auto* disabled = findQuickItem(match, QStringLiteral("settingsControl_scrolling_smooth"));
                    bool const step10Ok = disabled && !disabled->isEnabled() && !config->configEditable()
                        && invalidBanner && invalidBanner->isVisible()
                        && !settingsPage->property("controlsEditable").toBool()
                        && (readTempFile(verifySandboxConfigPath).toUtf8() == invalidBytes);
                    reportStep(QStringLiteral("10.invalid-config"), step10Ok);
                    QMetaObject::invokeMethod(settingsPage, "clearSearch");

                    // Restore clean valid config for step 11
                    writeTempFile(verifySandboxConfigPath, "[theme]\nmode = \"dark\"\n");
                    config->reload();
                    pumpMs(100);
                }

                // ---- Step 11: Fallback discovery fixture list ----
                if (settingsPage) {
                    QString const fbRoot = verifyConfigSandboxDir->filePath(QStringLiteral("fb-fixture"));
                    QString const fbData = fbRoot + QStringLiteral("/share");
                    QString const fbCfg = fbRoot + QStringLiteral("/config");
                    QString const fbBin = fbRoot + QStringLiteral("/bin");
                    writeTempFile(fbBin + QStringLiteral("/appimage-run"), "#!/bin/sh\nexit 0\n", true);
                    writeTempFile(fbBin + QStringLiteral("/helium"), "#!/bin/sh\nexit 0\n", true);
                    writeTempFile(fbBin + QStringLiteral("/helium-launcher"), "#!/bin/sh\nexit 0\n", true);
                    writeTempFile(fbBin + QStringLiteral("/ardia"), "#!/bin/sh\nexit 0\n", true);

                    writeTempFile(fbData + QStringLiteral("/applications/ardia.desktop"),
                        "[Desktop Entry]\nType=Application\nName=Ardia\nExec=appimage-run /opt/Ardia.AppImage %U\nMimeType=x-scheme-handler/https;\n");
                    writeTempFile(fbData + QStringLiteral("/applications/ardia-nightly.desktop"),
                        "[Desktop Entry]\nType=Application\nName=Ardia Nightly\nExec=appimage-run /opt/Ardia-Nightly.AppImage %U\nMimeType=x-scheme-handler/https;\n");
                    writeTempFile(fbData + QStringLiteral("/applications/helium.desktop"),
                        "[Desktop Entry]\nType=Application\nName=Helium\nExec=helium-launcher %U\nMimeType=x-scheme-handler/https;\n");
                    writeTempFile(fbCfg + QStringLiteral("/mimeapps.list"),
                        "[Default Applications]\nx-scheme-handler/https=ardia-nightly.desktop\n");

                    Ravel::DiscoveryEnv fbEnv;
                    fbEnv.dataDirs = { fbData };
                    fbEnv.configDirs = { fbCfg };
                    fbEnv.pathDirs = { fbBin };
                    fbEnv.selfExecutable = QCoreApplication::applicationFilePath();

                    auto* fb = Ravel::FallbackLauncher::instance();
                    fb->setDiscoveryEnvForTesting(fbEnv);
                    fb->refreshBrowsers();
                    pumpUntil([&]() { return !fb->discovering() && !fb->availableBrowsers().isEmpty(); }, 2000);

                    QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("fallback")));
                    QQuickItem* fbDrop = nullptr;
                    pumpUntil([&]() {
                        fbDrop = findQuickItem(settingsPage, QStringLiteral("settingsControl_fallback_browser"));
                        return fbDrop != nullptr;
                    }, 600);

                    QStringList labels;
                    if (fbDrop) {
                        QVariantList const modelList = fbDrop->property("model").toList();
                        for (QVariant const& item : modelList)
                            labels.append(item.toMap().value(QStringLiteral("label")).toString());
                    }
                    bool const step11Ok = labels.contains(QStringLiteral("Auto (Ardia Nightly)"))
                        && labels.contains(QStringLiteral("Ardia"))
                        && labels.contains(QStringLiteral("Ardia Nightly"))
                        && labels.contains(QStringLiteral("Helium"));
                    reportStep(
                        QStringLiteral("11.fallback-discovery"),
                        step11Ok,
                        labels.join(QStringLiteral(", ")));
                    fb->clearTestingOverrides();
                }

                // ---- Step 12: Shortcut catalog parity ----
                {
                    QString const catalog = readTempFile(QStringLiteral(":/qt/qml/Ravel/Shell/components/SettingsShortcutCatalog.js"));
                    QStringList extracted;
                    QRegularExpression const singleRe(QStringLiteral(R"re(\bsequence\s*:\s*("([^"]+)"|(RavelConfig\.\w+)))re"));
                    QRegularExpression const multiRe(QStringLiteral(R"re(\bsequences\s*:\s*\[([^\]]+)\])re"));
                    QRegularExpression const tokRe(QStringLiteral(R"re("([^"]+)"|(StandardKey\.\w+))re"));

                    for (QString const& qrc : {
                             QStringLiteral(":/qt/qml/Ravel/Shell/CoreShortcuts.qml"),
                             QStringLiteral(":/qt/qml/Ravel/Shell/components/PeekWindow.qml") }) {
                        QString const src = readTempFile(qrc);
                        auto it1 = singleRe.globalMatch(src);
                        while (it1.hasNext()) {
                            auto const m = it1.next();
                            QString const t = !m.captured(2).isEmpty() ? m.captured(2) : m.captured(3);
                            if (!t.isEmpty() && !extracted.contains(t))
                                extracted.append(t);
                        }
                        auto it2 = multiRe.globalMatch(src);
                        while (it2.hasNext()) {
                            auto itT = tokRe.globalMatch(it2.next().captured(1));
                            while (itT.hasNext()) {
                                auto const tm = itT.next();
                                QString const t = !tm.captured(1).isEmpty() ? tm.captured(1) : tm.captured(2);
                                if (!t.isEmpty() && !extracted.contains(t))
                                    extracted.append(t);
                            }
                        }
                    }

                    QStringList missing;
                    for (QString const& seq : extracted) {
                        if (!catalog.contains(QStringLiteral("\"") + seq + QStringLiteral("\"")))
                            missing.append(seq);
                    }

                    // Also verify rendered Shortcuts page shows non-empty keycap labels with width>0 && height>0
                    // strictly inside each shortcut row's visible bounds (regression for RAV-33 #bug-01a272dc-77c5).
                    bool keycapsRenderedOk = false;
                    int renderedShortcutRows = 0;
                    int renderedKeycapCount = 0;
                    if (settingsPage) {
                        QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("shortcuts")));
                        pumpMs(100);
                        auto* scCat = findQuickItem(settingsPage, QStringLiteral("settingsCategory_shortcuts"));
                        if (scCat) {
                            auto const rowItems = findAllQuickItems(scCat, QStringLiteral("settingsShortcutRow_"));
                            int invalidRows = 0;
                            for (auto* item : rowItems) {
                                if (!item || !item->isVisible())
                                    continue;
                                ++renderedShortcutRows;
                                QPointF const rowTL = item->mapToScene(QPointF(0.0, 0.0));
                                QRectF const rowRect(rowTL.x(), rowTL.y(), item->width(), item->height());
                                int rowCaps = 0;
                                for (auto* cap : findAllQuickItems(item, QStringLiteral("settingsKeyCapLabel"))) {
                                    if (!cap || cap->objectName() != QStringLiteral("settingsKeyCapLabel"))
                                        continue;
                                    QString const txt = cap->property("text").toString().trimmed();
                                    QPointF const capTL = cap->mapToScene(QPointF(0.0, 0.0));
                                    QRectF const capRect(capTL.x(), capTL.y(), cap->width(), cap->height());
                                    bool const inRow = capRect.left() >= rowRect.left() - 1.5
                                        && capRect.right() <= rowRect.right() + 1.5
                                        && capRect.top() >= rowRect.top() - 1.5
                                        && capRect.bottom() <= rowRect.bottom() + 1.5;
                                    if (cap->isVisible() && !txt.isEmpty() && cap->width() > 0.0 && cap->height() > 0.0 && inRow) {
                                        ++rowCaps;
                                        ++renderedKeycapCount;
                                    }
                                }
                                if (rowCaps == 0)
                                    ++invalidRows;
                            }
                            keycapsRenderedOk = renderedShortcutRows >= 25 && renderedKeycapCount >= 50 && invalidRows == 0;
                        }
                    }

                    bool const step12Ok = !catalog.isEmpty() && extracted.size() >= 20 && missing.isEmpty() && keycapsRenderedOk;
                    reportStep(
                        QStringLiteral("12.shortcut-catalog"),
                        step12Ok,
                        step12Ok ? QStringLiteral("%1 sequences verified, %2 shortcut rows / %3 keycaps visible")
                                       .arg(extracted.size())
                                       .arg(renderedShortcutRows)
                                       .arg(renderedKeycapCount)
                                 : QStringLiteral("missing=[%1] rows=%2 caps=%3 keycapsOk=%4")
                                       .arg(missing.join(QStringLiteral(", ")))
                                       .arg(renderedShortcutRows)
                                       .arg(renderedKeycapCount)
                                       .arg(keycapsRenderedOk ? "true" : "false"));
                }

                // ---- Step 13: Automation Settings AOT reactivity, Per-Space Controls, non-truncated Logins & #automation nav ----
                if (settingsPage && tabMgr) {
                    config->resetCategory(QStringLiteral("automation"));
                    config->setAutomationEnabled(false);
                    QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("automation")));
                    bool const canSeparateLogins = pumpUntil([&] {
                        auto* control = findQuickItem(settingsPage, QStringLiteral("settingsControl_space_logins_default"));
                        return control && control->isVisible() && control->isEnabled();
                    }, 1500);
                    reportStep(QStringLiteral("13a.separate-logins-without-automation"), canSeparateLogins, QString());
                    config->setAutomationEnabled(true);
                    pumpMs(50);
                    QQuickItem* autoSpaceToggle = nullptr;
                    QQuickItem* perSpaceTitle = nullptr;
                    QQuickItem* defaultCard = nullptr;
                    QQuickItem* defaultTrustSeg = nullptr;
                    QQuickItem* defaultLoginsRow = nullptr;
                    QQuickItem* defaultLoginsSeg = nullptr;
                    QQuickItem* defaultDomainsRow = nullptr;
                    QQuickItem* defaultDomains = nullptr;
                    QQuickItem* defaultPublicWebRow = nullptr;
                    QQuickItem* defaultPublicWebToggle = nullptr;
                    pumpUntil([&]() {
                        autoSpaceToggle = findQuickItem(settingsPage, QStringLiteral("settingsControl_automation_space_enabled"));
                        perSpaceTitle = findQuickItem(settingsPage, QStringLiteral("settingsAutomationPerSpaceTitle"));
                        defaultCard = findQuickItem(settingsPage, QStringLiteral("settingsAutomationSpaceCard_default"));
                        defaultTrustSeg = findQuickItem(settingsPage, QStringLiteral("settingsControl_space_trust_default"));
                        defaultLoginsRow = findQuickItem(settingsPage, QStringLiteral("settingsRow_space_logins_default"));
                        defaultLoginsSeg = findQuickItem(settingsPage, QStringLiteral("settingsControl_space_logins_default"));
                        defaultDomainsRow = findQuickItem(settingsPage, QStringLiteral("settingsRow_space_domains_default"));
                        defaultDomains = findQuickItem(settingsPage, QStringLiteral("settingsControl_space_domains_default"));
                        defaultPublicWebRow = findQuickItem(settingsPage, QStringLiteral("settingsRow_space_public_web_default"));
                        defaultPublicWebToggle = findQuickItem(settingsPage, QStringLiteral("settingsControl_space_public_web_default"));
                        return autoSpaceToggle && perSpaceTitle && defaultCard && defaultTrustSeg
                            && defaultLoginsRow && defaultLoginsSeg && defaultDomainsRow && defaultDomains
                            && defaultPublicWebRow && defaultPublicWebToggle;
                    }, 800);

                    // Check the displayed explanation, since a clipped label can still have the full source text.
                    auto showsEssentialsRule = [&](QQuickItem* row, QString const& space) {
                        if (!row)
                            return false;
                        auto* button = findQuickItem(row, QStringLiteral("settingsInfoButton_space_logins_") + space);
                        if (!button || !QMetaObject::invokeMethod(button, "openPinned"))
                            return false;
                        bool const readable = pumpUntil([&] {
                            auto* popup = button->findChild<QObject*>("infoTipPopup");
                            auto* content = popup ? popup->property("contentItem").value<QQuickItem*>() : nullptr;
                            auto* label = content ? findQuickItem(content, QStringLiteral("ravelToolTipLabel")) : nullptr;
                            return label && label->isVisible() && label->width() > 0 && label->property("lineCount").toInt() > 0
                                && !label->property("truncated").toBool()
                                && label->property("text").toString().contains(QStringLiteral("Agents can only use Essentials you share."));
                        }, 800);
                        QMetaObject::invokeMethod(button, "closeTip");
                        return readable;
                    };
                    auto* limited = findQuickItem(settingsPage, QStringLiteral("settingsControl_space_shared_only_default"));
                    bool const toggledOn = limited && QMetaObject::invokeMethod(limited, "activate", Q_ARG(QVariant, true))
                        && config->spaceSharedOnly("default") && limited->property("currentValue").toBool();
                    bool const toggledOff = limited && QMetaObject::invokeMethod(limited, "activate", Q_ARG(QVariant, false))
                        && !config->spaceSharedOnly("default") && !limited->property("currentValue").toBool();
                    reportStep(QStringLiteral("13a.only-what-I-share"), toggledOn && toggledOff, QString());

                    bool const urlIsAuto = tabMgr->activeUrl() == QStringLiteral("ravel://settings/automation");
                    bool const headerOk = perSpaceTitle
                        && perSpaceTitle->property("text").toString() == QStringLiteral("Per-Space Controls")
                        && perSpaceTitle->property("textFormat").toInt() == static_cast<int>(Qt::PlainText);
                    bool const noDupAllowToggle = findQuickItem(settingsPage, QStringLiteral("settingsControl_space_allow_auth_default")) == nullptr;
                    bool const collapsedWhenOff = defaultLoginsRow && defaultLoginsRow->isVisible() && defaultLoginsSeg && defaultLoginsSeg->isEnabled()
                        && defaultDomainsRow && !defaultDomainsRow->isVisible()
                        && defaultPublicWebRow && !defaultPublicWebRow->isVisible();
                    bool clickReactiveOk = false;
                    bool loginsLabelsOk = false;
                    if (defaultCard && defaultTrustSeg && defaultLoginsRow && defaultLoginsSeg && defaultDomainsRow && defaultDomains) {
                        QMetaObject::invokeMethod(defaultTrustSeg, "activate", Q_ARG(QVariant, QStringLiteral("read-only")));
                        pumpMs(40);
                        reportStep(QStringLiteral("13a.personal-essentials-tip"), showsEssentialsRule(defaultLoginsRow, "default"));
                        // Changing Access MUST NOT silently escalate allow_agent_auth or falsely show "Share saved logins"
                        // RAV-49: Off is selectable explicitly, Allowed websites hides unless Share saved logins is picked.
                        QString const offSub = defaultLoginsRow->property("subtitle").toString();
                        QString const loginsTip = defaultLoginsRow->property("infoTip").toString();
                        bool const offCopyOk = offSub.contains(QStringLiteral("never see pages where you're signed in"))
                            && loginsTip.contains(QStringLiteral("Off:"))
                            && loginsTip.contains(QStringLiteral("Sandboxed"))
                            && loginsTip.contains(QStringLiteral("Share saved logins"));
                        bool const noSilentEscalation = !config->spaceAutomationAllowAuth(QStringLiteral("default"))
                            && defaultLoginsSeg->property("currentValue").toString() == QStringLiteral("off")
                            && !defaultDomainsRow->isVisible()
                            && offCopyOk;
                        QMetaObject::invokeMethod(defaultLoginsSeg, "activate", Q_ARG(QVariant, QStringLiteral("shared")));
                        pumpMs(40);
                        bool const explicitShareWorks = config->spaceAutomationAllowAuth(QStringLiteral("default"))
                            && defaultLoginsSeg->property("currentValue").toString() == QStringLiteral("shared")
                            && defaultDomainsRow->isVisible()
                            && defaultDomains->isEnabled();
                        config->setSpaceSharedOnly("default", true);
                        config->setSpaceAutomationTrust("default", "full-control");
                        auto const folder = tabMgr->createGroup("Desk setup", true);
                        auto const key = "folder:" + folder;
                        int const member = tabMgr->createTabInGroup(folder, "about:blank", false);
                        tabMgr->setTabLoaded(member, false);
                        tabMgr->setTabUrlForTesting(member, "https://example.com/desk");
                        tabMgr->setTabPresentationForTesting(member, "Example desk", {});
                        bool const shared = config->spaceAutomationAllowedDomains("default").isEmpty()
                            && tabMgr->grantAutomation(key, "read-only", "5m");
                        auto sharePage = [&](QString const& title, QString const& level) {
                            int const id = tabMgr->createTab("about:blank", false);
                            tabMgr->setTabLoaded(id, false);
                            tabMgr->setTabUrlForTesting(id, "https://example.com/guide");
                            tabMgr->setTabPresentationForTesting(id, title, {});
                            tabMgr->grantAutomation("tab:" + QString::number(id), level, "1h");
                            return id;
                        };
                        int const guide = sharePage("Travel guide", "browse_site");
                        int const notes = sharePage("Trip notes", "read_page");
                        pumpMs(160);
                        auto const notesKey = "tab:" + QString::number(notes);
                        auto* selector = findQuickItem(defaultCard, "sharingLevel_" + notesKey);
                        if (selector)
                            QMetaObject::invokeMethod(selector, "activate", Q_ARG(QVariant, QStringLiteral("full-control")));
                        pumpMs(160);
                        auto* notesStatus = findQuickItem(defaultCard, "sharingStatus_" + notesKey);
                        bool const switched = notesStatus && notesStatus->property("text").toString().contains("Control site")
                            && tabMgr->automationSummary(notesKey).value("remainingMs").toLongLong() > 3500000;
                        auto* stop = findQuickItem(defaultCard, "sharingStop_" + key);
                        auto* status = findQuickItem(defaultCard, "sharingStatus_" + key);
                        auto* flick = findQuickItem(settingsPage, "settingsContentFlickable");
                        if (stop && flick) {
                            auto const y = stop->mapToItem(flick, QPointF()).y() + flick->property("contentY").toReal();
                            flick->setProperty("contentY", qBound(0., y - flick->height() * 0.55,
                                qMax(0., flick->property("contentHeight").toReal() - flick->height())));
                            pumpMs(160);
                        }
                        auto const dir = qEnvironmentVariable("RAVEL_SHARING_SHOT_DIR");
                        if (!dir.isEmpty() && QDir().mkpath(dir)) {
                            // Let the previous invalid-config test's banner time out.
                            pumpMs(6300);
                            rootWindow->grabWindow().save(dir + "/settings.png");
                        }
                        bool const shown = shared && switched && status && status->isVisible() && stop && stop->isVisible()
                            && status->property("text").toString() == "1 tab · Read page · 5m left"
                            && tabMgr->automationShares("default").size() == 3;
                        clickItem(stop);
                        tabMgr->closeTab(guide);
                        tabMgr->closeTab(notes);
                        config->setSpaceAutomationTrust("default", "read-only");
                        reportStep("13a.live-shares", shown && tabMgr->automationShares("default").isEmpty()
                            && !tabMgr->tabAutomationSummary(member).value("shared").toBool(),
                            QString("shared=%1 shown=%2").arg(shared).arg(shown));
                        tabMgr->closeGroup(folder);
                        config->setSpaceSharedOnly("default", false);
                        // RAV-49: Switching Share -> Off takes effect at once, hides Allowed websites, and persists across reload.
                        QMetaObject::invokeMethod(defaultLoginsSeg, "activate", Q_ARG(QVariant, QStringLiteral("off")));
                        pumpMs(40);
                        config->flushPendingWrites();
                        Ravel::RavelConfig reloadedDefault(false);
                        reloadedDefault.loadFromPaths(verifySandboxConfigPath, config->themeFilePath(), false);
                        bool const offAfterShareWorks = !config->spaceAutomationAllowAuth(QStringLiteral("default"))
                            && defaultLoginsSeg->property("currentValue").toString() == QStringLiteral("off")
                            && !defaultDomainsRow->isVisible()
                            && reloadedDefault.spaceEffectiveLoginsMode(QStringLiteral("default")) == QStringLiteral("off");
                        bool const noDupFooterClear = findQuickItem(settingsPage, QStringLiteral("settingsButton_clear_sandbox")) == nullptr;
                        clickReactiveOk = defaultCard->property("currentTrust").toString() == QStringLiteral("read-only")
                            && defaultLoginsRow->isVisible()
                            && noSilentEscalation
                            && explicitShareWorks
                            && offAfterShareWorks
                            && noDupFooterClear;

                        // RAV-49: "Let agents browse public websites" toggle writes web = public / allowed-only.
                        if (defaultPublicWebRow && defaultPublicWebToggle) {
                            bool const publicOffByDefault = defaultPublicWebRow->isVisible()
                                && !defaultPublicWebToggle->property("currentValue").toBool()
                                && config->spaceWebMode(QStringLiteral("default")) == QStringLiteral("allowed-only");
                            QMetaObject::invokeMethod(defaultPublicWebToggle, "activate", Q_ARG(QVariant, true));
                            pumpMs(40);
                            bool const publicOn = config->spaceWebMode(QStringLiteral("default")) == QStringLiteral("public")
                                && defaultPublicWebToggle->property("currentValue").toBool()
                                && defaultPublicWebRow->property("title").toString() == QStringLiteral("Let agents browse public websites");
                            QMetaObject::invokeMethod(defaultPublicWebToggle, "activate", Q_ARG(QVariant, false));
                            pumpMs(40);
                            bool const publicOff = config->spaceWebMode(QStringLiteral("default")) == QStringLiteral("allowed-only")
                                && !defaultPublicWebToggle->property("currentValue").toBool();
                            clickReactiveOk = clickReactiveOk && publicOffByDefault && publicOn && publicOff;
                        } else {
                            clickReactiveOk = false;
                        }

                        QVariantList const lm = defaultLoginsSeg->property("model").toList();
                        loginsLabelsOk = lm.size() == 3
                            && lm[0].toMap().value(QStringLiteral("value")).toString() == QStringLiteral("off")
                            && lm[0].toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Off")
                            && lm[1].toMap().value(QStringLiteral("value")).toString() == QStringLiteral("sandboxed")
                            && lm[1].toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Sandboxed (no logins)")
                            && lm[2].toMap().value(QStringLiteral("value")).toString() == QStringLiteral("shared")
                            && lm[2].toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Share saved logins");
                    }

                    // Dedicated Automation Space toggle hides/shows Automation Space cleanly
                    bool dedicatedToggleOk = false;
                    if (autoSpaceToggle) {
                        QMetaObject::invokeMethod(autoSpaceToggle, "activate", Q_ARG(QVariant, false));
                        pumpMs(40);
                        bool const hiddenOff = !config->automationSpaceEnabled()
                            && findQuickItem(settingsPage, QStringLiteral("settingsAutomationSpaceCard_automation")) == nullptr;
                        QMetaObject::invokeMethod(autoSpaceToggle, "activate", Q_ARG(QVariant, true));
                        pumpMs(40);
                        auto* autoCardOn = findQuickItem(settingsPage, QStringLiteral("settingsAutomationSpaceCard_automation"));
                        auto* autoLoginsRow = findQuickItem(settingsPage, QStringLiteral("settingsRow_space_logins_automation"));
                        auto* autoLoginsSeg = findQuickItem(settingsPage, QStringLiteral("settingsControl_space_logins_automation"));
                        auto* autoDomainsRow = findQuickItem(settingsPage, QStringLiteral("settingsRow_space_domains_automation"));
                        reportStep(QStringLiteral("13a.automation-essentials-tip"), showsEssentialsRule(autoLoginsRow, "automation"));
                        bool const shownOn = config->automationSpaceEnabled() && autoCardOn != nullptr;
                        auto* autoSignOutRow = findQuickItem(settingsPage, QStringLiteral("settingsRow_space_sign_out_automation"));
                        auto* autoSignOutBanner = findQuickItem(settingsPage, QStringLiteral("settingsBanner_space_sign_out_automation"));
                        auto* autoSwitchBanner = findQuickItem(settingsPage, QStringLiteral("settingsBanner_space_logins_reload_automation"));
                        auto* autoNotKeptBanner = findQuickItem(settingsPage, QStringLiteral("settingsBanner_agent_logins_not_kept_automation"));
                        // RAV-130: the Automation Space starts with logins of its own, kept, never the person's.
                        bool const autoDefaultsOk = config->spaceAutomationTrust(QStringLiteral("automation")) == QStringLiteral("read-only")
                            && !config->spaceAutomationAllowAuth(QStringLiteral("automation"))
                            && autoLoginsSeg && autoLoginsSeg->property("currentValue").toString() == QStringLiteral("own")
                            && autoDomainsRow && autoDomainsRow->isVisible()
                            && autoLoginsRow
                            && autoLoginsRow->property("subtitle").toString().contains(QStringLiteral("never yours"))
                            && autoLoginsRow->property("infoTip").toString().contains(QStringLiteral("Essentials"));
                        bool autoCycleOk = false;
                        if (autoLoginsSeg && autoLoginsRow && autoDomainsRow && autoSignOutRow && autoSignOutBanner && autoSwitchBanner && autoNotKeptBanner) {
                            QVariantList const am = autoLoginsSeg->property("model").toList();
                            bool const labelsOk = am.size() == 3
                                && am[0].toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Its own, kept")
                                && am[1].toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Private")
                                && am[2].toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Share saved logins");
                            // This run saves nothing, and Settings says so instead of promising to keep logins.
                            bool const saysNotKept = autoNotKeptBanner->isVisible()
                                && autoNotKeptBanner->property("text").toString().startsWith(QStringLiteral("Not kept"));
                            // Sign out agents asks once; Cancel does nothing.
                            QMetaObject::invokeMethod(autoSignOutRow, "captionActionClicked");
                            pumpMs(40);
                            bool const asksOnce = autoSignOutRow->isVisible() && autoSignOutBanner->isVisible()
                                && autoSignOutBanner->property("actionLabel").toString() == QStringLiteral("Sign out agents")
                                && autoSignOutBanner->property("text").toString().startsWith(QStringLiteral("This signs out agents"))
                                && autoSignOutBanner->property("text").toString().endsWith(QStringLiteral("archived tabs are forgotten."));
                            QMetaObject::invokeMethod(autoSignOutBanner, "secondaryActionClicked");
                            pumpMs(40);
                            bool const cancelled = !autoSignOutBanner->isVisible();
                            QMetaObject::invokeMethod(autoSignOutRow, "captionActionClicked");
                            pumpMs(40);
                            QMetaObject::invokeMethod(autoSignOutBanner, "actionClicked");
                            pumpMs(40);
                            bool const signedOut = autoSignOutBanner->isVisible()
                                && autoSignOutBanner->property("text").toString() == QStringLiteral("Agents are signed out everywhere.");
                            QMetaObject::invokeMethod(autoSignOutBanner, "actionClicked");

                            QMetaObject::invokeMethod(autoLoginsSeg, "activate", Q_ARG(QVariant, QStringLiteral("shared")));
                            pumpMs(40);
                            bool const shareWorks = autoDomainsRow->isVisible() && !autoSignOutRow->isVisible() && !autoNotKeptBanner->isVisible()
                                && config->spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("shared");
                            QMetaObject::invokeMethod(autoLoginsSeg, "activate", Q_ARG(QVariant, QStringLiteral("own")));
                            pumpMs(40);
                            bool const ownWorks = autoSignOutRow->isVisible()
                                && config->spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("own")
                                && config->spaceLoginsMode(QStringLiteral("automation")) == QStringLiteral("sandboxed");
                            // Private deletes what was kept, so it asks first.
                            QMetaObject::invokeMethod(autoLoginsSeg, "activate", Q_ARG(QVariant, QStringLiteral("sandboxed")));
                            pumpMs(40);
                            bool const privateAsks = autoSwitchBanner->isVisible()
                                && config->spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("own");
                            QMetaObject::invokeMethod(autoSwitchBanner, "actionClicked");
                            pumpMs(40);
                            bool const privateWorks = !autoSwitchBanner->isVisible() && autoSignOutRow->isVisible() && !autoNotKeptBanner->isVisible()
                                && config->spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("sandboxed")
                                && autoLoginsRow->property("subtitle").toString().contains(QStringLiteral("wiped when Ravel closes"))
                                && autoLoginsRow->property("captionActionLabel").toString().isEmpty();
                            QMetaObject::invokeMethod(autoLoginsSeg, "activate", Q_ARG(QVariant, QStringLiteral("own")));
                            pumpMs(40);
                            config->flushPendingWrites();
                            Ravel::RavelConfig reloadedAuto(false);
                            reloadedAuto.loadFromPaths(verifySandboxConfigPath, config->themeFilePath(), false);
                            bool const ownPersists = autoLoginsSeg->property("currentValue").toString() == QStringLiteral("own")
                                && !config->spaceAutomationAllowAuth(QStringLiteral("automation"))
                                && reloadedAuto.spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("own");
                            autoCycleOk = labelsOk && saysNotKept && asksOnce && cancelled && signedOut && shareWorks && ownWorks
                                && privateAsks && privateWorks && ownPersists;
                            if (!autoCycleOk) {
                                std::cerr << "ravel-shell: verify-settings agent logins: labels=" << labelsOk << " saysNotKept=" << saysNotKept
                                          << " asksOnce=" << asksOnce << " cancelled=" << cancelled << " signedOut=" << signedOut
                                          << " share=" << shareWorks << " own=" << ownWorks << " privateAsks=" << privateAsks
                                          << " private=" << privateWorks << " persists=" << ownPersists << '\n';
                            }
                        }
                        dedicatedToggleOk = hiddenOff && shownOn && autoDefaultsOk && autoCycleOk;
                    }

                    // Leaving automation -> tabs MUST stay on #tabs without snapping back to #appearance!
                    QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("tabs")));
                    pumpMs(40);
                    bool const leftAutoCleanly = settingsPage->property("activeCategory").toString() == QStringLiteral("tabs")
                        && tabMgr->activeUrl() == QStringLiteral("ravel://settings/tabs");

                    // Switching back to automation preserves Per-Space Controls cleanly.
                    QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("automation")));
                    pumpMs(40);
                    bool const returnedCleanly = settingsPage->property("activeCategory").toString() == QStringLiteral("automation")
                        && perSpaceTitle && perSpaceTitle->isVisible();

                    if (tabMgr->hasAutomationSpace())
                        tabMgr->deleteWorkspace(QStringLiteral("automation"));
                    config->resetCategory(QStringLiteral("automation"));
                    config->flushPendingWrites();

                    bool const step13AutoOk = urlIsAuto && headerOk && noDupAllowToggle && collapsedWhenOff
                        && clickReactiveOk && loginsLabelsOk && dedicatedToggleOk && leftAutoCleanly && returnedCleanly;
                    reportStep(
                        QStringLiteral("13.automation-ui-and-section-nav"),
                        step13AutoOk,
                        QStringLiteral("urlAuto=%1 header=%2 noDup=%3 collapsedOff=%4 reactive=%5 logins=%6 dedicated=%7 leftToTabs=%8")
                            .arg(urlIsAuto ? "true" : "false")
                            .arg(headerOk ? "true" : "false")
                            .arg(noDupAllowToggle ? "true" : "false")
                            .arg(collapsedWhenOff ? "true" : "false")
                            .arg(clickReactiveOk ? "true" : "false")
                            .arg(loginsLabelsOk ? "true" : "false")
                            .arg(dedicatedToggleOk ? "true" : "false")
                            .arg(leftAutoCleanly ? "true" : "false"));
                }

                // ---- Step 14: CLI internal-URL rejection, zero QML warnings & untouched real ~/.config/ravel ----
                {
                    auto runCliReject = [](QStringList const& args) -> bool {
                        QProcess proc;
                        QProcessEnvironment procEnv = QProcessEnvironment::systemEnvironment();
                        procEnv.insert(QStringLiteral("RAVEL_NO_SESSION"), QStringLiteral("1"));
                        procEnv.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
                        proc.setProcessEnvironment(procEnv);
                        proc.start(QCoreApplication::applicationFilePath(), args);
                        if (!proc.waitForFinished(3000)) {
                            proc.kill();
                            return false;
                        }
                        return proc.exitStatus() == QProcess::NormalExit && proc.exitCode() != 0;
                    };
                    bool const cliRejected = runCliReject({ QStringLiteral("--peek"), QStringLiteral("ravel://settings") })
                        && runCliReject({ QStringLiteral("about:settings") })
                        && runCliReject({ QStringLiteral("chrome://settings") })
                        && runCliReject({ QStringLiteral("data:text/html,<script>1</script>") })
                        && runCliReject({ QStringLiteral("--peek"), QStringLiteral("data:text/html,<script>1</script>") })
                        && runCliReject({ QStringLiteral("javascript:alert(1)") })
                        && runCliReject({ QStringLiteral("file:///etc/passwd") })
                        && runCliReject({ QStringLiteral("/etc/passwd") });

                    bool const userConfigUntouched = ctx.snapshots.ravelConfigDir.isUntouched();
                    bool const step14Ok = cliRejected && qmlWarnings.isEmpty() && userConfigUntouched;
                    reportStep(
                        QStringLiteral("14.warnings-and-user-config"),
                        step14Ok,
                        QStringLiteral("cliRejected=%1 qmlWarnings=%2 userConfigUntouched=%3")
                            .arg(cliRejected ? "true" : "false")
                            .arg(qmlWarnings.size())
                            .arg(userConfigUntouched ? "true" : "false"));
                }

                // ---- Step 15: Real Ctrl+, shortcut across WebView, SettingsPage, UrlPill, and Sidebar (RAV-33) ----
                {
                    config->setChromeMode(QStringLiteral("sidebar"));
                    config->flushPendingWrites();
                    rootWindow->requestActivate();
                    pumpMs(60);

                    auto sendCtrlComma = [&]() {
                        QKeyEvent kp(QEvent::KeyPress, Qt::Key_Comma, Qt::ControlModifier, QStringLiteral(","));
                        QKeyEvent kr(QEvent::KeyRelease, Qt::Key_Comma, Qt::ControlModifier, QStringLiteral(","));
                        QCoreApplication::sendEvent(rootWindow, &kp);
                        QCoreApplication::sendEvent(rootWindow, &kr);
                        pumpMs(80);
                    };

                    // Start from a non-Settings web tab with RavelWebViewItem actively focused
                    if (tabMgr->activeInternalPage() == QStringLiteral("settings")) {
                        tabMgr->toggleSettings(QString());
                        pumpMs(60);
                    }
                    int step15WebTab = -1;
                    if (!tabMgr->activeWebView()) {
                        step15WebTab = tabMgr->createTab(QStringLiteral("about:blank"), true, -1, true);
                        pumpUntil([&]() { return tabMgr->activeWebView() != nullptr; }, 1500);
                        pumpMs(40);
                    }
                    auto* webView = tabMgr->activeWebView();
                    bool webViewIgnoredDirect = false;
                    bool webViewFocusOpened = false;
                    if (webView) {
                        webView->forceActiveFocus();
                        pumpMs(40);
                        QKeyEvent directKp(QEvent::KeyPress, Qt::Key_Comma, Qt::ControlModifier, QStringLiteral(","));
                        QCoreApplication::sendEvent(webView, &directKp);
                        webViewIgnoredDirect = !directKp.isAccepted();
                        bool const hadWebFocus = webView->hasActiveFocus();
                        sendCtrlComma();
                        webViewFocusOpened = hadWebFocus
                            && tabMgr->activeInternalPage() == QStringLiteral("settings")
                            && tabMgr->activeUrl().startsWith(QStringLiteral("ravel://settings"));
                    }

                    // Pressing Ctrl+, while SettingsPage has focus toggles back to previous web tab
                    bool settingsFocusClosed = false;
                    if (auto* sp = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(tabMgr->activeTabId()))) {
                        sp->forceActiveFocus();
                        pumpMs(40);
                        sendCtrlComma();
                        settingsFocusClosed = tabMgr->activeInternalPage().isEmpty();
                    }

                    // Pressing Ctrl+, while UrlPill input has focus opens Settings
                    bool urlBarFocusOpened = false;
                    if (auto* urlInput = findQuickItem(rootWindow->contentItem(), QStringLiteral("urlInput"))) {
                        urlInput->forceActiveFocus();
                        pumpMs(40);
                        sendCtrlComma();
                        urlBarFocusOpened = tabMgr->activeInternalPage() == QStringLiteral("settings");
                    }

                    // Toggle back to web tab, focus Sidebar, press Ctrl+, -> opens Settings
                    bool sidebarFocusOpened = false;
                    if (tabMgr->activeInternalPage() == QStringLiteral("settings")) {
                        tabMgr->toggleSettings(QString());
                        pumpMs(60);
                    }
                    if (auto* sidebarItem = findQuickItem(rootWindow->contentItem(), QStringLiteral("sidebarList"))) {
                        sidebarItem->forceActiveFocus();
                        pumpMs(40);
                        sendCtrlComma();
                        sidebarFocusOpened = tabMgr->activeInternalPage() == QStringLiteral("settings");
                    }
                    if (step15WebTab >= 0)
                        tabMgr->closeTab(step15WebTab);

                    bool const step15Ok = webViewIgnoredDirect && webViewFocusOpened
                        && settingsFocusClosed && urlBarFocusOpened && sidebarFocusOpened && qmlWarnings.isEmpty();
                    reportStep(
                        QStringLiteral("15.ctrl-comma-shortcut"),
                        step15Ok,
                        QStringLiteral("wvIgnored=%1 wvOpen=%2 settingsClose=%3 urlOpen=%4 sidebarOpen=%5")
                            .arg(webViewIgnoredDirect ? "true" : "false")
                            .arg(webViewFocusOpened ? "true" : "false")
                            .arg(settingsFocusClosed ? "true" : "false")
                            .arg(urlBarFocusOpened ? "true" : "false")
                            .arg(sidebarFocusOpened ? "true" : "false"));
                }

                // ---- Step 16: RAV-44 Import from Browser rail item & category loader ----
                if (settingsPage && tabMgr) {
                    if (tabMgr->activeInternalPage() != QStringLiteral("settings")) {
                        tabMgr->openSettings(QStringLiteral("import"));
                        pumpMs(100);
                        settingsPage = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(tabMgr->activeTabId()));
                    } else {
                        QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("general")));
                        pumpMs(60);
                    }
                    // RAV-51: Import is a General sub-page, reached from General's "Your Data" card.
                    auto* importRailItem = settingsPage
                        ? findQuickItem(settingsPage, QStringLiteral("settingsRow_import"))
                        : nullptr;
                    if (settingsPage) {
                        QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("import")));
                        pumpMs(100);
                    }
                    auto* importCategory = settingsPage
                        ? findQuickItem(settingsPage, QStringLiteral("settingsCategory_import"))
                        : nullptr;
                    Ravel::BrowserImportService::instance()->waitForIdleForTesting(3000);
                    bool const step16Ok = (importRailItem != nullptr)
                        && (importCategory != nullptr)
                        && importCategory->isVisible()
                        && qmlWarnings.isEmpty();
                    reportStep(
                        QStringLiteral("16.import-category"),
                        step16Ok,
                        QStringLiteral("railItem=%1 categoryLoaded=%2 warnings=%3")
                            .arg(importRailItem != nullptr ? "true" : "false")
                            .arg(importCategory != nullptr && importCategory->isVisible() ? "true" : "false")
                            .arg(qmlWarnings.size()));
                }

                // ---- Step 17: RAV-13 App Icon live window icon, safe XDG override & Onboarding sync ----
                if (settingsPage && tabMgr) {
                    QMetaObject::invokeMethod(settingsPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("appearance")));
                    pumpMs(80);
                    auto* iconMgr = Ravel::AppIconManager::instance();
                    QString const sandboxDataHome = Ravel::AppIconOverride::resolveXdgDataHome();
                    QString const sandboxStateHome = Ravel::AppIconOverride::resolveXdgStateHome();
                    QString const sandboxHicolor = QDir(sandboxDataHome).filePath(QStringLiteral("icons/hicolor"));
                    QString const sandboxManifest = QDir(sandboxStateHome).filePath(QStringLiteral("ravel/app-icon.json"));

                    // Review artifact grabs of the App Icon card in dark and light (non-blocking)
                    if (auto* appIconCard = findQuickItem(settingsPage, QStringLiteral("settingsCard_app_icon"))) {
                        config->setThemeMode(QStringLiteral("dark"));
                        config->flushPendingWrites();
                        pumpMs(80);
                        QImage const fullDark = rootWindow->grabWindow();
                        QPointF const cardPos = appIconCard->mapToScene(QPointF(0, 0));
                        QRect const cardRect(
                            std::max(0, static_cast<int>(std::round(cardPos.x()))),
                            std::max(0, static_cast<int>(std::round(cardPos.y()))),
                            std::min(fullDark.width(), std::max(1, static_cast<int>(std::round(appIconCard->width())))),
                            std::min(fullDark.height(), std::max(1, static_cast<int>(std::round(appIconCard->height())))));
                        fullDark.copy(cardRect).save(verifyConfigSandboxDir->filePath(QStringLiteral("ravel-verify-settings-app-icon.png")));

                        config->setThemeMode(QStringLiteral("light"));
                        config->flushPendingWrites();
                        pumpMs(80);
                        QImage const fullLight = rootWindow->grabWindow();
                        fullLight.copy(cardRect).save(verifyConfigSandboxDir->filePath(QStringLiteral("ravel-verify-settings-app-icon-light.png")));
                    }

                    auto imagesMatchAt5Samples = [](QImage const& aRaw, QImage const& bRaw) -> bool {
                        QImage const a = aRaw.convertToFormat(QImage::Format_ARGB32);
                        QImage const b = bRaw.convertToFormat(QImage::Format_ARGB32);
                        if (a.size() != b.size() || a.width() < 64 || a.height() < 64)
                            return false;
                        constexpr QPoint pts[5] = { { 32, 32 }, { 16, 16 }, { 48, 16 }, { 16, 48 }, { 48, 48 } };
                        for (QPoint const& pt : pts) {
                            if (a.pixel(pt) != b.pixel(pt))
                                return false;
                        }
                        return true;
                    };

                    // (a) Switch to vapor -> live window icon matches QRC vapor-64 and differs from carbon-64
                    qint64 const stepStartSec = QDateTime::currentSecsSinceEpoch() - 1;
                    config->setAppIcon(QStringLiteral("vapor"));
                    config->setAppIconDesktop(true);
                    config->flushPendingWrites();
                    iconMgr->applyNow();
                    pumpMs(40);

                    QImage const winIconVapor = QGuiApplication::windowIcon().pixmap(64, 64).toImage();
                    QImage const qrcVapor64(QStringLiteral(":/qt/qml/Ravel/Shell/icons/variants/ravel-vapor-64.png"));
                    QImage const qrcCarbon64(QStringLiteral(":/qt/qml/Ravel/Shell/icons/ravel-64.png"));
                    bool const step17a = imagesMatchAt5Samples(winIconVapor, qrcVapor64)
                        && !imagesMatchAt5Samples(winIconVapor, qrcCarbon64);

                    // (b) Verify XDG override files, modes, decoded sizes, SVG render, manifest hashes, hicolor mtime
                    auto readFileBytes = [](QString const& p) -> QByteArray {
                        QFile f(p);
                        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray {};
                    };
                    bool step17b = true;
                    QStringList const requiredRels = {
                        QStringLiteral("64x64/apps/ravel.png"),
                        QStringLiteral("128x128/apps/ravel.png"),
                        QStringLiteral("256x256/apps/ravel.png"),
                        QStringLiteral("scalable/apps/ravel.svg"),
                    };
                    QJsonObject const manifestFilesObj = QJsonDocument::fromJson(readFileBytes(sandboxManifest))
                                                             .object()
                                                             .value(QStringLiteral("files"))
                                                             .toObject();
                    for (QString const& rel : requiredRels) {
                        QString const full = QDir(sandboxHicolor).filePath(rel);
                        struct stat st {};
                        if (::lstat(QFile::encodeName(full).constData(), &st) != 0
                            || !S_ISREG(st.st_mode)
                            || (st.st_mode & 0777) != 0644) {
                            step17b = false;
                            break;
                        }
                        QByteArray const bytes = readFileBytes(full);
                        if (manifestFilesObj.value(rel).toString() != Ravel::AppIconOverride::sha256Hex(bytes)) {
                            step17b = false;
                            break;
                        }
                    }
                    QImage const img64(QDir(sandboxHicolor).filePath(QStringLiteral("64x64/apps/ravel.png")));
                    QImage const img128(QDir(sandboxHicolor).filePath(QStringLiteral("128x128/apps/ravel.png")));
                    QImage const img256(QDir(sandboxHicolor).filePath(QStringLiteral("256x256/apps/ravel.png")));
                    step17b = step17b
                        && img64.size() == QSize(64, 64)
                        && img128.size() == QSize(128, 128)
                        && img256.size() == QSize(256, 256);
                    QSvgRenderer svgRenderer(QDir(sandboxHicolor).filePath(QStringLiteral("scalable/apps/ravel.svg")));
                    QImage svgImg(256, 256, QImage::Format_ARGB32);
                    svgImg.fill(Qt::transparent);
                    if (svgRenderer.isValid()) {
                        QPainter painter(&svgImg);
                        svgRenderer.render(&painter, QRectF(0, 0, 256, 256));
                    }
                    QImage const img256Argb = img256.convertToFormat(QImage::Format_ARGB32);
                    step17b = step17b
                        && svgRenderer.isValid()
                        && svgImg.pixel(128, 128) == img256Argb.pixel(128, 128);
                    struct stat hicolorSt {};
                    step17b = step17b
                        && ::stat(QFile::encodeName(sandboxHicolor).constData(), &hicolorSt) == 0
                        && hicolorSt.st_mtim.tv_sec >= stepStartSec;

                    // (c) Pre-seed foreign 128x128 and symlink 512x512 -> outside.png, then switch to slate
                    QByteArray const foreign128Bytes("ravel-verify-foreign-128-icon-bytes");
                    QString const path128 = QDir(sandboxHicolor).filePath(QStringLiteral("128x128/apps/ravel.png"));
                    writeTempFile(path128, foreign128Bytes);
                    QByteArray const outsideBytes("ravel-verify-outside-symlink-target");
                    QString const outsidePath = verifyConfigSandboxDir->filePath(QStringLiteral("outside.png"));
                    writeTempFile(outsidePath, outsideBytes);
                    QString const path512 = QDir(sandboxHicolor).filePath(QStringLiteral("512x512/apps/ravel.png"));
                    QDir().mkpath(QFileInfo(path512).absolutePath());
                    QFile::remove(path512);
                    bool const linked512 = ::symlink(
                        QFile::encodeName(outsidePath).constData(),
                        QFile::encodeName(path512).constData()) == 0;

                    config->setAppIcon(QStringLiteral("slate"));
                    config->flushPendingWrites();
                    iconMgr->applyNow();
                    pumpMs(40);

                    struct stat sym512St {};
                    bool const stillSymlink512 = ::lstat(QFile::encodeName(path512).constData(), &sym512St) == 0
                        && S_ISLNK(sym512St.st_mode);
                    QByteArray const qrcSlate64Bytes = readFileBytes(QStringLiteral(":/qt/qml/Ravel/Shell/icons/variants/ravel-slate-64.png"));
                    bool const step17c = linked512
                        && readFileBytes(path128) == foreign128Bytes
                        && stillSymlink512
                        && readFileBytes(outsidePath) == outsideBytes
                        && iconMgr->desktopStatus() == QStringLiteral("partial-custom")
                        && readFileBytes(QDir(sandboxHicolor).filePath(QStringLiteral("64x64/apps/ravel.png"))) == qrcSlate64Bytes;

                    // (d) Revert to carbon -> owned files & empty dirs removed, foreign & symlink kept, manifest gone, Carbon icon back
                    config->setAppIcon(QStringLiteral("carbon"));
                    config->flushPendingWrites();
                    iconMgr->applyNow();
                    pumpMs(40);

                    QImage const winIconCarbon = QGuiApplication::windowIcon().pixmap(64, 64).toImage();
                    bool const step17d = !QFileInfo::exists(QDir(sandboxHicolor).filePath(QStringLiteral("64x64/apps/ravel.png")))
                        && !QFileInfo::exists(QDir(sandboxHicolor).filePath(QStringLiteral("256x256/apps/ravel.png")))
                        && !QFileInfo::exists(QDir(sandboxHicolor).filePath(QStringLiteral("scalable/apps/ravel.svg")))
                        && !QFileInfo::exists(QDir(sandboxHicolor).filePath(QStringLiteral("64x64")))
                        && readFileBytes(path128) == foreign128Bytes
                        && (::lstat(QFile::encodeName(path512).constData(), &sym512St) == 0 && S_ISLNK(sym512St.st_mode))
                        && !QFileInfo::exists(sandboxManifest)
                        && iconMgr->desktopStatus() == QStringLiteral("default")
                        && imagesMatchAt5Samples(winIconCarbon, qrcCarbon64);

                    // (e) app_icon_desktop = false with vapor writes nothing, status = off
                    config->setAppIconDesktop(false);
                    config->setAppIcon(QStringLiteral("vapor"));
                    config->flushPendingWrites();
                    iconMgr->applyNow();
                    pumpMs(40);

                    bool const step17e = !QFileInfo::exists(QDir(sandboxHicolor).filePath(QStringLiteral("64x64/apps/ravel.png")))
                        && !QFileInfo::exists(sandboxManifest)
                        && iconMgr->desktopStatus() == QStringLiteral("off");

                    // (f) Real-home snapshots unchanged & zero QML warnings
                    bool const step17f = ctx.snapshots.hicolorDir.isUntouched()
                        && ctx.snapshots.scalableIcon.isUntouched()
                        && ctx.snapshots.appIconManifest.isUntouched()
                        && qmlWarnings.isEmpty();

                    bool const step17Ok = step17a && step17b && step17c && step17d && step17e && step17f;
                    reportStep(
                        QStringLiteral("17.app-icon"),
                        step17Ok,
                        QStringLiteral("a=%1 b=%2 c=%3 d=%4 e=%5 f=%6 warnings=%7")
                            .arg(step17a ? "true" : "false")
                            .arg(step17b ? "true" : "false")
                            .arg(step17c ? "true" : "false")
                            .arg(step17d ? "true" : "false")
                            .arg(step17e ? "true" : "false")
                            .arg(step17f ? "true" : "false")
                            .arg(qmlWarnings.size()));
                }

                // Step 21 checks that steps 18-20 add no QML warnings.
                qsizetype const warningsBeforeRav51 = qmlWarnings.size();

                // ---- Step 18: RAV-51 grouped rail, header, history, deep links, About, tint ----
                if (tabMgr) {
                    QSize const step18OrigSize = rootWindow->size();
                    rootWindow->resize(1600, 1000);
                    config->setChromeMode(QStringLiteral("sidebar"));
                    config->setThemeMode(QStringLiteral("dark"));
                    config->setMotionMode(QStringLiteral("full"));
                    config->setPeekEnabled(true);
                    config->setDesktopOpenSuppressedForTesting(true);
                    config->flushPendingWrites();
                    pumpMs(80);

                    QStringList step18Fail;
                    auto fail18 = [&](QString const& why) { step18Fail.append(why); };
                    auto pageForTab = [&](int tabId) -> QQuickItem* {
                        QQuickItem* page = nullptr;
                        pumpUntil([&]() {
                            page = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(tabId));
                            return page != nullptr && page->isVisible();
                        }, 800);
                        return page;
                    };
                    auto sceneY = [](QQuickItem* it) -> qreal { return it ? it->mapToScene(QPointF(0, 0)).y() : -1.0; };
                    QStringList const slugs = Ravel::TabManager::settingsPageSlugs();

                    // (a) Fresh tab: General, Back disabled, rail groups/order, footer opens config.toml.
                    int const freshTab = tabMgr->createTab(QStringLiteral("ravel://settings"), true);
                    QQuickItem* page = pageForTab(freshTab);
                    pumpMs(60);
                    if (!page) {
                        fail18(QStringLiteral("fresh settings tab has no page"));
                    } else {
                        if (tabMgr->activeUrl() != QStringLiteral("ravel://settings/general"))
                            fail18(QStringLiteral("bare ravel://settings -> %1").arg(tabMgr->activeUrl()));
                        if (page->property("activeCategory").toString() != QStringLiteral("general"))
                            fail18(QStringLiteral("bare ravel://settings page=%1").arg(page->property("activeCategory").toString()));
                        auto* hdrBack = findQuickItem(page, QStringLiteral("settingsHeaderBack"));
                        auto* sideBack = findQuickItem(rootWindow->contentItem(), QStringLiteral("backButton"));
                        if (!hdrBack || hdrBack->property("active").toBool() || tabMgr->settingsCanGoBack(freshTab))
                            fail18(QStringLiteral("Back enabled on a fresh Settings tab"));
                        if (sideBack && sideBack->property("enabled").toBool())
                            fail18(QStringLiteral("sidebar Back enabled on a fresh Settings tab"));

                        qreal lastY = -1.0;
                        for (QString const& slug : slugs) {
                            auto* item = findQuickItem(page, QStringLiteral("settingsRailItem_") + slug);
                            if (!item || !item->isVisible()) {
                                fail18(QStringLiteral("rail item %1 missing").arg(slug));
                                continue;
                            }
                            qreal const y = sceneY(item);
                            if (y <= lastY)
                                fail18(QStringLiteral("rail item %1 out of order").arg(slug));
                            lastY = y;
                            QString const label = textOf(page, QStringLiteral("settingsRailLabel_") + slug);
                            if (label != Ravel::settings_page_title(slug))
                                fail18(QStringLiteral("rail label %1='%2'").arg(slug, label));
                        }
                        struct GroupExpect { QString id; QString title; QString before; QString after; };
                        QVector<GroupExpect> const groupsExpected {
                            { QStringLiteral("browsing"), QStringLiteral("Browsing"), QStringLiteral("performance"), QStringLiteral("passwords") },
                            { QStringLiteral("advanced"), QStringLiteral("Advanced"), QStringLiteral("fallback"), QStringLiteral("shortcuts") },
                            { QStringLiteral("ravel"), QStringLiteral("Ravel"), QStringLiteral("rules"), QStringLiteral("about") },
                        };
                        for (auto const& g : groupsExpected) {
                            auto* group = findQuickItem(page, QStringLiteral("settingsRailGroup_") + g.id);
                            auto* title = findQuickItem(page, QStringLiteral("settingsRailGroupTitle_") + g.id);
                            if (!group || !title || !title->isVisible() || title->property("text").toString() != g.title) {
                                fail18(QStringLiteral("rail group %1 missing").arg(g.id));
                                continue;
                            }
                            qreal const ty = sceneY(title);
                            if (!(ty > sceneY(findQuickItem(page, QStringLiteral("settingsRailItem_") + g.before))
                                    && ty < sceneY(findQuickItem(page, QStringLiteral("settingsRailItem_") + g.after))))
                                fail18(QStringLiteral("rail group %1 not between %2 and %3").arg(g.id, g.before, g.after));
                        }
                        auto* footer = findQuickItem(page, QStringLiteral("settingsRailFooter"));
                        int const opensBefore = config->desktopOpenRequestCountForTesting();
                        if (footer && footer->isVisible())
                            clickItem(footer, 30);
                        if (!footer || config->desktopOpenRequestCountForTesting() != opensBefore + 1
                            || !config->lastDesktopOpenTargetForTesting().endsWith(QStringLiteral("config.toml")))
                            fail18(QStringLiteral("rail footer did not open config.toml (target '%1')").arg(config->lastDesktopOpenTargetForTesting()));
                    }

                    // (b) History: General -> Appearance (scrolled) -> Tabs; Back x2; Forward; new pick drops forward.
                    if (page) {
                        auto* flick = findQuickItem(page, QStringLiteral("settingsContentFlickable"));
                        auto* hdrBack = findQuickItem(page, QStringLiteral("settingsHeaderBack"));
                        auto* hdrFwd = findQuickItem(page, QStringLiteral("settingsHeaderForward"));
                        auto* sideBack = findQuickItem(rootWindow->contentItem(), QStringLiteral("backButton"));
                        auto* sideFwd = findQuickItem(rootWindow->contentItem(), QStringLiteral("forwardButton"));
                        auto mirrorOk = [&]() -> bool {
                            bool const hb = hdrBack && hdrBack->property("active").toBool();
                            bool const hf = hdrFwd && hdrFwd->property("active").toBool();
                            bool ok = hb == tabMgr->settingsCanGoBack(freshTab) && hf == tabMgr->settingsCanGoForward(freshTab);
                            if (sideBack)
                                ok = ok && sideBack->property("enabled").toBool() == hb;
                            if (sideFwd)
                                ok = ok && sideFwd->property("enabled").toBool() == hf;
                            return ok;
                        };
                        auto settle = [&](QString const& slug) {
                            pumpUntil([&]() { return page->property("activeCategory").toString() == slug; }, 600);
                            pumpMs(60);
                        };
                        QMetaObject::invokeMethod(page, "selectCategory", Q_ARG(QVariant, QStringLiteral("appearance")));
                        settle(QStringLiteral("appearance"));
                        qreal const maxY = flick ? flick->property("contentHeight").toReal() - flick->height() : 0.0;
                        qreal const wantY = std::max<qreal>(0.0, std::min<qreal>(180.0, maxY));
                        if (flick)
                            flick->setProperty("contentY", wantY);
                        pumpMs(30);
                        QMetaObject::invokeMethod(page, "selectCategory", Q_ARG(QVariant, QStringLiteral("tabs")));
                        settle(QStringLiteral("tabs"));
                        bool const lenOk = tabMgr->settingsHistoryLength(freshTab) == 3;
                        bool const mirror1 = mirrorOk();
                        // Back (the sidebar / Alt+Left path) shows the page where it was, and at once.
                        auto const isRestored = [&]() { return flick && std::abs(flick->property("contentY").toReal() - wantY) < 2.0; };
                        bool wentBack = false;
                        TimeLimitResult const restoreTime = checkTimeLimit(115, [&]() {
                            if (std::exchange(wentBack, true)) {
                                tabMgr->settingsForward(freshTab);
                                settle(QStringLiteral("tabs"));
                            }
                            tabMgr->goBack();
                            UnstarvedTimer back;
                            pumpUntil(isRestored, 1200);
                            return back.read();
                        });
                        std::cout << "  18 scroll restored after " << restoreTime.log.toStdString() << "\n";
                        if (!restoreTime.ok)
                            fail18(QStringLiteral("scroll position not back at once: %1").arg(restoreTime.log));
                        settle(QStringLiteral("appearance"));
                        bool const back1 = page->property("activeCategory").toString() == QStringLiteral("appearance");
                        qreal const restoredY = flick ? flick->property("contentY").toReal() : -1.0;
                        qreal const savedY = tabMgr->settingsViewState(freshTab).value(QStringLiteral("scrollY")).toReal();
                        qreal const maxYBack = flick ? flick->property("contentHeight").toReal() - flick->height() : -1.0;
                        bool const scrollRestored = std::abs(restoredY - wantY) < 2.0;
                        QString const backTip = page->property("historyBackTitle").toString();
                        tabMgr->settingsBack(freshTab);
                        settle(QStringLiteral("general"));
                        bool const atGeneral = page->property("activeCategory").toString() == QStringLiteral("general")
                            && !tabMgr->settingsCanGoBack(freshTab) && mirrorOk();
                        tabMgr->settingsForward(freshTab);
                        settle(QStringLiteral("appearance"));
                        bool const fwdOk = page->property("activeCategory").toString() == QStringLiteral("appearance")
                            && tabMgr->settingsCanGoForward(freshTab) && mirrorOk();
                        QMetaObject::invokeMethod(page, "selectCategory", Q_ARG(QVariant, QStringLiteral("media")));
                        settle(QStringLiteral("media"));
                        bool const forwardDropped = !tabMgr->settingsCanGoForward(freshTab)
                            && tabMgr->settingsHistoryLength(freshTab) == 3 && mirrorOk();
                        // Re-picking the current page never pushes.
                        QMetaObject::invokeMethod(page, "selectCategory", Q_ARG(QVariant, QStringLiteral("media")));
                        pumpMs(30);
                        bool const noRepush = tabMgr->settingsHistoryLength(freshTab) == 3;
                        // Mouse back button (offscreen window, synthetic event to our own QQuickWindow).
                        QPointF const mid = page->mapToScene(QPointF(page->width() * 0.6, page->height() * 0.5));
                        QMouseEvent bpress(QEvent::MouseButtonPress, mid, mid, Qt::BackButton, Qt::BackButton, Qt::NoModifier);
                        QMouseEvent brelease(QEvent::MouseButtonRelease, mid, mid, Qt::BackButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(rootWindow, &bpress);
                        QCoreApplication::sendEvent(rootWindow, &brelease);
                        settle(QStringLiteral("appearance"));
                        bool const mouseBack = page->property("activeCategory").toString() == QStringLiteral("appearance");
                        if (!(lenOk && mirror1 && back1 && scrollRestored && backTip == QStringLiteral("General") && atGeneral && fwdOk
                                && forwardDropped && noRepush && mouseBack)) {
                            fail18(QStringLiteral("history len=%1 mirror=%2 back=%3 scroll=%4(%5/%6) tip='%7' general=%8 fwd=%9 dropped=%10 norepush=%11 mouse=%12")
                                       .arg(lenOk).arg(mirror1).arg(back1).arg(scrollRestored).arg(QStringLiteral("%1 saved=%2 max=%3").arg(restoredY).arg(savedY).arg(maxYBack)).arg(wantY)
                                       .arg(backTip).arg(atGeneral).arg(fwdOk).arg(forwardDropped).arg(noRepush).arg(mouseBack));
                        }
                    }

                    // (c) Selected glyph tint, neutral tile (Q1), animated under full motion, instant under reduced.
                    if (page) {
                        QMetaObject::invokeMethod(page, "selectCategory", Q_ARG(QVariant, QStringLiteral("tabs")));
                        pumpMs(400);
                        auto colorOf = [&](QString const& name, char const* prop) -> QColor {
                            auto* it = findQuickItem(page, name);
                            return it ? it->property(prop).value<QColor>() : QColor();
                        };
                        QColor const selGlyph = colorOf(QStringLiteral("settingsRailGlyph_tabs"), "color");
                        QColor const idleGlyph = colorOf(QStringLiteral("settingsRailGlyph_general"), "color");
                        QColor const idleGlyph2 = colorOf(QStringLiteral("settingsRailGlyph_about"), "color");
                        QColor const selTile = colorOf(QStringLiteral("settingsRailTile_tabs"), "color");
                        QColor const idleTile = colorOf(QStringLiteral("settingsRailTile_general"), "color");
                        auto* selTileItem = findQuickItem(page, QStringLiteral("settingsRailTile_tabs"));
                        auto* idleTileItem = findQuickItem(page, QStringLiteral("settingsRailTile_general"));
                        QColor const selRim = selTileItem ? selTileItem->property("border").value<QObject*>()->property("color").value<QColor>() : QColor();
                        QColor const idleRim = idleTileItem ? idleTileItem->property("border").value<QObject*>()->property("color").value<QColor>() : QColor();
                        QColor const tabsHue(QStringLiteral("#7AA2F7"));
                        auto near = [](QColor const& a, QColor const& b) {
                            return std::abs(a.red() - b.red()) <= 3 && std::abs(a.green() - b.green()) <= 3 && std::abs(a.blue() - b.blue()) <= 3;
                        };
                        bool const tintOk = near(selGlyph, tabsHue) && selGlyph.alphaF() > 0.98;
                        bool const idleOk = idleGlyph == idleGlyph2 && !near(idleGlyph, tabsHue);
                        bool const tileNeutral = selTile == idleTile && selRim == idleRim && selTile.isValid();

                        // Full motion: right after the switch the glyph is still mid cross-fade.
                        QMetaObject::invokeMethod(page, "selectCategory", Q_ARG(QVariant, QStringLiteral("appearance")));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                        QColor const midFade = colorOf(QStringLiteral("settingsRailGlyph_appearance"), "color");
                        bool const animated = !near(midFade, QColor(QStringLiteral("#BB9AF7")));
                        pumpMs(400);
                        bool const appearanceTint = near(colorOf(QStringLiteral("settingsRailGlyph_appearance"), "color"), QColor(QStringLiteral("#BB9AF7")))
                            && colorOf(QStringLiteral("settingsRailGlyph_tabs"), "color") == idleGlyph;
                        // Reduced motion: instant.
                        config->setMotionMode(QStringLiteral("reduced"));
                        config->flushPendingWrites();
                        pumpMs(40);
                        QMetaObject::invokeMethod(page, "selectCategory", Q_ARG(QVariant, QStringLiteral("passwords")));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                        bool const instant = near(colorOf(QStringLiteral("settingsRailGlyph_passwords"), "color"), QColor(QStringLiteral("#E0AF68")));
                        config->setMotionMode(QStringLiteral("full"));
                        config->flushPendingWrites();
                        pumpMs(40);
                        if (!(tintOk && idleOk && tileNeutral && animated && appearanceTint && instant)) {
                            fail18(QStringLiteral("tint sel=%1 idle=%2 neutralTile=%3 animated=%4 switch=%5 reducedInstant=%6 (glyph %7 tile %8/%9)")
                                       .arg(tintOk).arg(idleOk).arg(tileNeutral).arg(animated).arg(appearanceTint).arg(instant)
                                       .arg(selGlyph.name(QColor::HexArgb), selTile.name(QColor::HexArgb), idleTile.name(QColor::HexArgb)));
                        }
                    }

                    // (d) Every page by openSettings() and by URL: rail selection + header title.
                    for (QString const& slug : slugs) {
                        tabMgr->activateTab(freshTab);
                        tabMgr->openSettings(slug);
                        QQuickItem* p = pageForTab(tabMgr->activeTabId());
                        pumpMs(30);
                        QString const expectTitle = Ravel::settings_page_title(slug);
                        if (!p || tabMgr->activeUrl() != QStringLiteral("ravel://settings/") + slug
                            || p->property("activeCategory").toString() != slug
                            || textOf(p, QStringLiteral("settingsHeaderTitle")) != expectTitle) {
                            fail18(QStringLiteral("openSettings(%1) -> url=%2 title='%3'").arg(slug, tabMgr->activeUrl(), p ? textOf(p, QStringLiteral("settingsHeaderTitle")) : QString()));
                        }
                        auto* pill = p ? findQuickItem(p, QStringLiteral("settingsRailSelectionPill")) : nullptr;
                        auto* item = p ? findQuickItem(p, QStringLiteral("settingsRailItem_") + slug) : nullptr;
                        if (pill && item) {
                            pumpUntil([&]() { return std::abs(sceneY(pill) - sceneY(item)) < 1.0; }, 600);
                            if (std::abs(sceneY(pill) - sceneY(item)) >= 1.0)
                                fail18(QStringLiteral("selection pill not on %1").arg(slug));
                        }
                        int const urlTab = tabMgr->createTab(QStringLiteral("ravel://settings/") + slug, true);
                        QQuickItem* up = pageForTab(urlTab);
                        if (!up || up->property("activeCategory").toString() != slug
                            || textOf(up, QStringLiteral("settingsHeaderTitle")) != expectTitle)
                            fail18(QStringLiteral("ravel://settings/%1 opened '%2'").arg(slug, up ? up->property("activeCategory").toString() : QString()));
                        tabMgr->closeTab(urlTab);
                        pumpMs(20);
                    }

                    // (e) Legacy #section links (all 9), sub-pages, anchors, unsafe paths.
                    struct LegacyCase { QString in; QString url; QString page; QString title; };
                    QVector<LegacyCase> const legacy {
                        { QStringLiteral("ravel://settings#appearance"), QStringLiteral("ravel://settings/appearance"), QStringLiteral("appearance"), QStringLiteral("Appearance") },
                        { QStringLiteral("ravel://settings#tabs"), QStringLiteral("ravel://settings/tabs"), QStringLiteral("tabs"), QStringLiteral("Tabs") },
                        { QStringLiteral("ravel://settings#import"), QStringLiteral("ravel://settings/general/import"), QStringLiteral("general"), QStringLiteral("Import") },
                        { QStringLiteral("ravel://settings#media"), QStringLiteral("ravel://settings/media"), QStringLiteral("media"), QStringLiteral("Media") },
                        { QStringLiteral("ravel://settings#passwords"), QStringLiteral("ravel://settings/passwords"), QStringLiteral("passwords"), QStringLiteral("Passwords & Autofill") },
                        { QStringLiteral("ravel://settings#fallback"), QStringLiteral("ravel://settings/fallback"), QStringLiteral("fallback"), QStringLiteral("Fallback Browser") },
                        { QStringLiteral("ravel://settings#automation"), QStringLiteral("ravel://settings/automation"), QStringLiteral("automation"), QStringLiteral("Automation") },
                        { QStringLiteral("ravel://settings#shortcuts"), QStringLiteral("ravel://settings/shortcuts"), QStringLiteral("shortcuts"), QStringLiteral("Shortcuts") },
                        { QStringLiteral("ravel://settings#search"), QStringLiteral("ravel://settings/general#search-engine"), QStringLiteral("general"), QStringLiteral("General") },
                        { QStringLiteral("ravel://settings/about/licenses"), QStringLiteral("ravel://settings/about/licenses"), QStringLiteral("about"), QStringLiteral("Open-source licenses") },
                        { QStringLiteral("about:preferences/tabs"), QStringLiteral("ravel://settings/tabs"), QStringLiteral("tabs"), QStringLiteral("Tabs") },
                        { QStringLiteral("ravel://settings/evil"), QStringLiteral("ravel://settings/general"), QStringLiteral("general"), QStringLiteral("General") },
                        { QStringLiteral("ravel://settings/../general"), QStringLiteral("ravel://settings/general"), QStringLiteral("general"), QStringLiteral("General") },
                        { QStringLiteral("ravel://settings/appearance#nope-not-a-row"), QStringLiteral("ravel://settings/appearance#nope-not-a-row"), QStringLiteral("appearance"), QStringLiteral("Appearance") },
                    };
                    int const warningsBeforeLinks = qmlWarnings.size();
                    for (auto const& lc : legacy) {
                        int const t = tabMgr->createTab(lc.in, true);
                        QQuickItem* p = pageForTab(t);
                        pumpMs(40);
                        QString const url = tabMgr->activeUrl();
                        QString const title = p ? textOf(p, QStringLiteral("settingsHeaderTitle")) : QString();
                        if (url != lc.url || !p || p->property("activeCategory").toString() != lc.page || title != lc.title)
                            fail18(QStringLiteral("%1 -> %2 page=%3 title='%4'").arg(lc.in, url, p ? p->property("activeCategory").toString() : QString(), title));
                        if (p && lc.in.contains(QStringLiteral("nope-not-a-row"))) {
                            auto* f = findQuickItem(p, QStringLiteral("settingsContentFlickable"));
                            if (!f || f->property("contentY").toReal() > 0.5)
                                fail18(QStringLiteral("unknown anchor scrolled the page"));
                        }
                        tabMgr->closeTab(t);
                        pumpMs(20);
                    }
                    if (qmlWarnings.size() != warningsBeforeLinks)
                    {
                        QStringList w;
                        for (qsizetype i = warningsBeforeLinks; i < qmlWarnings.size(); ++i)
                            w.append(qmlWarnings.at(i).toString());
                        fail18(QStringLiteral("deep links produced QML warnings: %1").arg(w.join(QStringLiteral(" | "))));
                    }
                    if (!Ravel::TabManager::internalPageForUrl(QStringLiteral("ravel://settings@evil.com/general")).isEmpty()
                        || !Ravel::TabManager::internalPageForUrl(QStringLiteral("ravel://settings/general@evil.com")).isEmpty()
                        || !Ravel::TabManager::internalPageForUrl(QStringLiteral("ravel://settingsx/general")).isEmpty())
                        fail18(QStringLiteral("userinfo / look-alike settings URL accepted"));

                    // (f) A pre-RAV-51 session file restores to the right page.
                    {
                        tabMgr->activateTab(freshTab);
                        tabMgr->settingsNavigate(freshTab, QStringLiteral("fallback"));
                        pumpMs(40);
                        QString const legacySessionPath = verifySandboxSessionPath + QStringLiteral(".rav51-legacy");
                        tabMgr->setSessionPathForTesting(legacySessionPath);
                        tabMgr->saveSessionNow();
                        QString sessionText = readTempFile(legacySessionPath);
                        bool const hadUrl = sessionText.contains(QStringLiteral("ravel://settings/fallback"));
                        sessionText.replace(QStringLiteral("ravel://settings/fallback"), QStringLiteral("ravel://settings#import"));
                        writeTempFile(legacySessionPath, sessionText.toUtf8());
                        Ravel::TabManager restored;
                        restored.setConfigForTesting(config);
                        restored.setSessionPathForTesting(legacySessionPath);
                        bool const loaded = restored.loadSession(/*deferAllTabs=*/true);
                        bool foundImport = false;
                        for (auto const& t : restored.tabs()) {
                            if (t.internalPage == QStringLiteral("settings") && t.url == QStringLiteral("ravel://settings/general/import"))
                                foundImport = true;
                        }
                        tabMgr->setSessionPathForTesting(verifySandboxSessionPath);
                        if (!(hadUrl && loaded && foundImport))
                            fail18(QStringLiteral("legacy session restore hadUrl=%1 loaded=%2 import=%3").arg(hadUrl).arg(loaded).arg(foundImport));
                    }

                    // (g) About: version, engine rev from pins/ladybird.json, channel, update state from UpdateWatcher.
                    {
                        tabMgr->activateTab(freshTab);
                        tabMgr->settingsNavigate(freshTab, QStringLiteral("about"));
                        QQuickItem* p = pageForTab(freshTab);
                        pumpMs(60);
                        QString pinRev;
                        QFile pinFile(QStringLiteral(RAVEL_PIN_FILE_FOR_VERIFY));
                        if (pinFile.open(QIODevice::ReadOnly))
                            pinRev = QJsonDocument::fromJson(pinFile.readAll()).object().value(QStringLiteral("rev")).toString();
                        QString const engineValue = p ? textOf(p, QStringLiteral("settingsValue_about_engine")) : QString();
                        QString const channelValue = p ? textOf(p, QStringLiteral("settingsValue_about_channel")) : QString();
                        QString const versionText = p ? textOf(p, QStringLiteral("settingsAboutVersion")) : QString();
                        QString const expectedVersionLine = Ravel::BuildInfo::versionLine();
                        QString const buildRev = Ravel::BuildInfo::buildRev();
                        QString const buildDateIso = Ravel::BuildInfo::buildDateIso();
                        QString const copiedInfo = Ravel::BuildInfo::versionInfoText();
                        QString const reportBody = QUrlQuery(QUrl(Ravel::BuildInfo::reportProblemUrl()))
                                                       .queryItemValue(QStringLiteral("body"), QUrl::FullyDecoded);
                        bool const versionOk = p
                            && versionText == expectedVersionLine
                            && versionText.startsWith(QStringLiteral("Version ") + Ravel::BuildInfo::formatDisplayVersion(Ravel::BuildInfo::version()))
                            && !versionText.contains(QStringLiteral("+dev"))
                            && !versionText.contains(QStringLiteral("1980"))
                            && !versionText.contains(QStringLiteral("1970"))
                            && (buildRev.isEmpty() || !versionText.contains(buildRev))
                            && copiedInfo.contains(Ravel::BuildInfo::version())
                            && Ravel::BuildInfo::cliVersion().startsWith(Ravel::BuildInfo::version())
                            && reportBody.contains(Ravel::BuildInfo::version())
                            && (buildRev.isEmpty() || copiedInfo.contains(buildRev))
                            && (buildDateIso.isEmpty() || copiedInfo.contains(buildDateIso));
                        bool const engineOk = pinRev.size() >= 7
                            ? (engineValue.contains(pinRev.left(7)) && Ravel::BuildInfo::engineRev() == pinRev.left(7))
                            : !Ravel::BuildInfo::engineRev().isEmpty();
                        bool const channelOk = !channelValue.isEmpty() && channelValue == Ravel::BuildInfo::channel();
                        auto* updRow = p ? findQuickItem(p, QStringLiteral("settingsRow_about_update")) : nullptr;
                        auto* restartBtn = p ? findQuickItem(p, QStringLiteral("settingsAboutRestartButton")) : nullptr;
                        bool const upToDate = updRow && updRow->property("updateState").toString() == QStringLiteral("current")
                            && updRow->property("title").toString() == QStringLiteral("You’re up to date")
                            && updRow->property("subtitle").toString().contains(Ravel::BuildInfo::channel())
                            && restartBtn && !restartBtn->isVisible();
                        auto* watcher = Ravel::UpdateWatcher::instance();
                        watcher->triggerUpdateAvailableForTesting(true, QStringLiteral("Ravel 9.9.9 is installed"));
                        pumpMs(60);
                        auto* sidebarRestart = findQuickItem(rootWindow->contentItem(), QStringLiteral("updateRestartButton"));
                        bool const readyShown = updRow && updRow->property("updateState").toString() == QStringLiteral("ready")
                            && updRow->property("title").toString() == QStringLiteral("Ravel 9.9.9 is installed")
                            && restartBtn && restartBtn->isVisible()
                            && (!sidebarRestart || sidebarRestart->isVisible());
                        watcher->triggerUpdateAvailableForTesting(false);
                        pumpMs(40);
                        bool const backToCurrent = updRow && updRow->property("updateState").toString() == QStringLiteral("current");
                        watcher->resetForTesting();
                        // RAV-261: Release notes opens our own page, at this build if it is a nightly, in a normal tab.
                        // The click goes to a tab list with no web pages behind it, so no real site is opened.
                        {
                            QString const version = Ravel::BuildInfo::version();
                            bool const nightly = version.contains(QStringLiteral("-nightly.")) && !version.contains(QLatin1Char('+'));
                            QString const expectedUrl = QStringLiteral("https://ravelbrowser.com/release-notes/")
                                + (nightly ? QLatin1Char('#') + version : QString());
                            Ravel::TabManager linkTabs;
                            linkTabs.setConfigForTesting(config);
                            linkTabs.setSessionPathForTesting(verifySandboxSessionPath + QStringLiteral(".rav261-links"));
                            auto* notesRow = p ? findQuickItem(p, QStringLiteral("settingsRow_about_release_notes")) : nullptr;
                            QQuickItem* about = notesRow;
                            while (about && !about->property("copiedRowId").isValid())
                                about = about->parentItem();
                            QString openedUrl;
                            bool normalTab = false;
                            if (about) {
                                QVariant const realTabs = about->property("tabManager");
                                about->setProperty("tabManager", QVariant::fromValue<QObject*>(&linkTabs));
                                QMetaObject::invokeMethod(notesRow, "rowClicked");
                                about->setProperty("tabManager", realTabs);
                                if (auto const* opened = linkTabs.tabById(linkTabs.activeTabId())) {
                                    openedUrl = opened->url;
                                    normalTab = !opened->isPinned && !opened->isEssential && opened->internalPage.isEmpty();
                                }
                            }
                            std::cout << "  step18: Release notes opens " << openedUrl.toStdString() << "\n";
                            if (openedUrl != expectedUrl || !normalTab)
                                fail18(QStringLiteral("release notes opened '%1' (expected '%2') normalTab=%3").arg(openedUrl, expectedUrl).arg(normalTab));
                        }
                        // Open-source licenses: every listed component's text is bundled in the binary
                        // (RAV-57: toml++ is compiled in to read config.toml and theme.toml).
                        for (char const* key : { "ladybird", "qt", "inter", "lucide", "tomlplusplus", "easylist" }) {
                            if (Ravel::BuildInfo::licenseText(QString::fromLatin1(key)).isEmpty())
                                fail18(QStringLiteral("licenses: no bundled license text for %1").arg(QString::fromLatin1(key)));
                        }
                        if (!Ravel::BuildInfo::licenseText(QStringLiteral("tomlplusplus")).contains(QStringLiteral("Mark Gillard")))
                            fail18(QStringLiteral("licenses: toml++ text is not its MIT license"));
                        if (!Ravel::BuildInfo::licenseText(QStringLiteral("easylist")).contains(QStringLiteral("EasyList")))
                            fail18(QStringLiteral("licenses: easylist text missing EasyList attribution"));
                        if (!(versionOk && engineOk && channelOk && upToDate && readyShown && backToCurrent)) {
                            fail18(QStringLiteral("about version=%1 engine=%2('%3' pin %4) channel=%5('%6') upToDate=%7 ready=%8 back=%9")
                                       .arg(versionOk).arg(engineOk).arg(engineValue, pinRev.left(7)).arg(channelOk).arg(channelValue)
                                       .arg(upToDate).arg(readyShown).arg(backToCurrent));
                        }
                    }

                    // (h) Every pre-RAV-51 row still exists on its new page.
                    {
                        struct Moved { QString page; QStringList rows; };
                        QVector<Moved> const moved {
                            { QStringLiteral("general"), { QStringLiteral("search_engine"), QStringLiteral("search_custom_url"), QStringLiteral("palette_provider"),
                                QStringLiteral("palette_enabled"), QStringLiteral("palette_disable_builtin_when_external"), QStringLiteral("palette_helper"),
                                QStringLiteral("peek_enabled"), QStringLiteral("peek_open_external_links_in_peek"),
                                QStringLiteral("peek_new_tab_links"),
                                QStringLiteral("peek_pinned_links"), QStringLiteral("peek_tab_links") } },
                            { QStringLiteral("appearance"), { QStringLiteral("theme_mode"), QStringLiteral("theme_accent"), QStringLiteral("appearance_app_icon_desktop"),
                                QStringLiteral("window_glass"), QStringLiteral("theme_glass_opacity"), QStringLiteral("theme_glass_tint"), QStringLiteral("chrome_mode"),
                                QStringLiteral("sidebar_side"), QStringLiteral("sidebar_density"), QStringLiteral("window_inset"), QStringLiteral("window_radius"),
                                QStringLiteral("window_controls"), QStringLiteral("motion_mode") } },
                            { QStringLiteral("tabs"), { QStringLiteral("tabs_essential_glow"), QStringLiteral("tabs_close_button_behavior"), QStringLiteral("tabs_show_close_on_active"),
                                QStringLiteral("tabs_hover_cards"), QStringLiteral("tabs_link_open_position"), QStringLiteral("tabs_switch_on_middle_click"), QStringLiteral("tabs_inherit_folder"),
                                QStringLiteral("sidebar_new_tab_position"), QStringLiteral("tabs_archive_after"), QStringLiteral("sidebar_stack_popover_trigger"),
                                QStringLiteral("tabs_collapsed_group_shows") } },
                            // RAV-48: "Unload inactive tabs after" and "Keep pinned & Essential tabs awake" became the
                            // Today / Pinned / Essentials rows of the Defaults card.
                            { QStringLiteral("performance"), { QStringLiteral("lifecycle_enabled"), QStringLiteral("lifecycle_freeze_after"), QStringLiteral("lifecycle_today"),
                                QStringLiteral("lifecycle_psi_discard"), QStringLiteral("lifecycle_pinned"), QStringLiteral("lifecycle_essentials"),
                                QStringLiteral("lifecycle_exempt_audio"), QStringLiteral("lifecycle_notifications_doze") } },
                            { QStringLiteral("passwords"), { QStringLiteral("credentials_enabled"), QStringLiteral("credentials_provider"), QStringLiteral("credentials_status"),
                                QStringLiteral("credentials_inline_popup"), QStringLiteral("credentials_fill_totp"), QStringLiteral("credentials_privacyNote") } },
                            { QStringLiteral("boosts"), { QStringLiteral("boosts_enabled"), QStringLiteral("boosts_allow_js"), QStringLiteral("boosts_manage") } },
                            { QStringLiteral("media"), { QStringLiteral("media_auto_pip"), QStringLiteral("media_mini_player"), QStringLiteral("media_mpris"),
                                QStringLiteral("media_hide_when_watching"), QStringLiteral("media_playing_elsewhere"), QStringLiteral("media_paused_elsewhere"),
                                QStringLiteral("media_left_paused"), QStringLiteral("media_keep_paused") } },
                            { QStringLiteral("fallback"), { QStringLiteral("fallback_browser"), QStringLiteral("fallback_auto_redirect"), QStringLiteral("fallback_domains") } },
                            { QStringLiteral("shortcuts"), { QStringLiteral("actions_enabled"), QStringLiteral("actions_folder"), QStringLiteral("vim_enabled"), QStringLiteral("vim_hint_chars") } },
                            { QStringLiteral("automation"), { QStringLiteral("automation_enabled"), QStringLiteral("automation_space_enabled") } },
                        };
                        bool const actionsWas = config->actionsEnabled();
                        bool const vimWas = config->vimEnabled();
                        config->setAutomationEnabled(true);
                        config->setActionsEnabled(true);
                        config->setVimEnabled(true);
                        config->flushPendingWrites();
                        tabMgr->activateTab(freshTab);
                        QStringList missing;
                        int found = 0;
                        for (auto const& m : moved) {
                            tabMgr->settingsNavigate(freshTab, m.page);
                            QQuickItem* p = pageForTab(freshTab);
                            pumpMs(40);
                            QQuickItem* cat = p ? findQuickItem(p, QStringLiteral("settingsCategory_") + m.page) : nullptr;
                            for (QString const& row : m.rows) {
                                auto* it = cat ? findQuickItem(cat, QStringLiteral("settingsRow_") + row) : nullptr;
                                if (it)
                                    ++found;
                                else
                                    missing.append(m.page + QLatin1Char('/') + row);
                            }
                        }
                        config->resetCategory(QStringLiteral("automation"));
                        config->setActionsEnabled(actionsWas);
                        config->setVimEnabled(vimWas);
                        config->flushPendingWrites();
                        if (!missing.isEmpty())
                            fail18(QStringLiteral("rows lost in the move: %1").arg(missing.join(QStringLiteral(", "))));
                        else
                            std::cout << "  step18: " << found << " pre-RAV-51 rows found on their new pages\n";
                    }

                    // (j) RAV-75: while hidden tabs can't doze or freeze, Performance says why, above the choices it is
                    // about. The note comes and goes by itself with what it says.
                    {
                        using Support = Ravel::CgroupFreezer::Support;
                        QString const shotDir = qEnvironmentVariable("RAVEL_SETTINGS_SHOT_DIR");
                        if (!shotDir.isEmpty())
                            QDir().mkpath(shotDir);
                        auto* lifecycle = Ravel::TabLifecycleManager::instance();
                        bool const lifecycleWas = config->lifecycleEnabled();
                        config->setLifecycleEnabled(true);
                        tabMgr->activateTab(freshTab);
                        tabMgr->settingsNavigate(freshTab, QStringLiteral("performance"));
                        auto const isolated = tabMgr->createWorkspace(QStringLiteral("Performance check"));
                        config->setSpaceLoginsMode(isolated, QStringLiteral("sandboxed"));
                        int const privateId = tabMgr->createTabInWorkspace(isolated, QStringLiteral("https://private.invalid/"), false);
                        bool masked = false;
                        for (auto const& row : lifecycle->performanceRows()) {
                            auto const fields = row.toMap();
                            if (fields.value("tabId").toInt() == privateId)
                                masked = fields.value("title").toString() == "Private tab" && fields.value("url").toString().isEmpty()
                                    && fields.value("favicon").toString().isEmpty();
                        }
                        if (!masked)
                            fail18(QStringLiteral("Performance must hide Private tab details in Shared Spaces"));
                        tabMgr->closeTab(privateId);
                        tabMgr->deleteWorkspace(isolated);
                        config->removeSpaceAutomationPolicy(isolated);
                        auto shownNote = [&]() {
                            auto* p = pageForTab(freshTab);
                            auto* note = p ? findQuickItem(p, QStringLiteral("settingsFreezeNote")) : nullptr;
                            return note && note->isVisible() && note->height() > 0 ? note->property("text").toString() : QString();
                        };
                        for (Support const support : { Support::WaitingForSession, Support::Working, Support::CantWork, Support::Stopped }) {
                            lifecycle->freezer().setSupportForTesting(support);
                            QString const expected = lifecycle->freezeNote();
                            if (expected.isEmpty() != (support == Support::Working) || !pumpUntil([&]() { return shownNote() == expected; }, 15000))
                                fail18(QStringLiteral("freezing note %1: shows '%2', not '%3'").arg(int(support)).arg(shownNote(), expected));
                            if (!shotDir.isEmpty() && support != Support::Working)
                                rootWindow->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("settings-freeze-note-%1.png").arg(int(support))));
                        }
                        lifecycle->freezer().clearTestBackendHooks();
                        config->setLifecycleEnabled(lifecycleWas);
                    }

                    tabMgr->closeTab(freshTab);
                    config->setDesktopOpenSuppressedForTesting(false);
                    rootWindow->resize(step18OrigSize);
                    pumpMs(60);
                    reportStep(QStringLiteral("18.rav51-rail-history-links"), step18Fail.isEmpty(), step18Fail.join(QStringLiteral("; ")));
                }

                // ---- Step 19: RAV-51 search (index parity, filter + dim, jump, Back/Esc, deep-link anchors) ----
                if (tabMgr) {
                    QSize const step19OrigSize = rootWindow->size();
                    rootWindow->resize(1600, 1000);
                    config->setChromeMode(QStringLiteral("sidebar"));
                    config->setThemeMode(QStringLiteral("dark"));
                    config->setMotionMode(QStringLiteral("full"));
                    config->setAutomationEnabled(true);
                    config->flushPendingWrites();
                    pumpMs(60);
                    QStringList step19Fail;
                    auto fail19 = [&](QString const& why) { step19Fail.append(why); };
                    int const searchTab = tabMgr->createTab(QStringLiteral("ravel://settings/general"), true);
                    QQuickItem* page = nullptr;
                    pumpUntil([&]() {
                        page = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(searchTab));
                        return page && page->isVisible();
                    }, 800);
                    pumpMs(40);
                    auto callPage = [&](char const* method, QVariant const& arg = QVariant()) -> QVariant {
                        QVariant ret;
                        if (arg.isValid())
                            QMetaObject::invokeMethod(page, method, Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, arg));
                        else
                            QMetaObject::invokeMethod(page, method, Q_RETURN_ARG(QVariant, ret));
                        return ret;
                    };
                    auto settleOn = [&](QString const& route) {
                        pumpUntil([&]() { return page->property("currentPath").toString() == route; }, 800);
                        pumpMs(80);
                    };
                    constexpr qint64 kHighlightHoldMs = 700; // how long a jump's highlight stays before it fades

                    if (!page) {
                        fail19(QStringLiteral("no settings page"));
                    } else {
                        // (a) Index parity: every row has one entry, every entry has a row.
                        QStringList const dups = callPage("indexDuplicateIds").toStringList();
                        if (!dups.isEmpty())
                            fail19(QStringLiteral("duplicate index ids: %1").arg(dups.join(QStringLiteral(", "))));
                        QStringList routes = Ravel::TabManager::settingsPageSlugs();
                        routes << QStringLiteral("general/import") << QStringLiteral("about/licenses");
                        QStringList rowsWithoutEntry;
                        QStringList entriesWithoutRow;
                        QStringList titleMismatches;
                        int rowsSeen = 0;
                        int titlesChecked = 0;
                        for (QString const& route : routes) {
                            QMetaObject::invokeMethod(page, "selectCategory", Q_ARG(QVariant, route));
                            settleOn(route);
                            QString const catName = QStringLiteral("settingsCategory_") + route.section(QLatin1Char('/'), -1);
                            QQuickItem* cat = findQuickItem(page, catName);
                            if (!cat) {
                                fail19(QStringLiteral("page %1 not loaded").arg(route));
                                continue;
                            }
                            QSet<QString> names;
                            for (QQuickItem* it : findAllQuickItems(cat, QStringLiteral("settingsRow_"))) {
                                QString const id = it->objectName().mid(12);
                                names.insert(it->objectName());
                                ++rowsSeen;
                                if (!callPage("indexCovers", id).toBool())
                                    rowsWithoutEntry.append(route + QLatin1Char('/') + id);
                                QString const idxTitle = callPage("indexTitleForId", id).toString();
                                if (!idxTitle.isEmpty() && id != QStringLiteral("about_update")
                                    && it->metaObject()->indexOfProperty("title") >= 0) {
                                    QString const rowTitle = it->property("title").toString();
                                    ++titlesChecked;
                                    if (rowTitle != idxTitle) {
                                        titleMismatches.append(QStringLiteral("%1/%2: row='%3' idx='%4'")
                                                                   .arg(route, id, rowTitle, idxTitle));
                                    }
                                }
                            }
                            for (QQuickItem* it : findAllQuickItems(cat, QStringLiteral("settingsControl_")))
                                names.insert(it->objectName());
                            for (QQuickItem* it : findAllQuickItems(cat, QStringLiteral("settingsCard_")))
                                names.insert(it->objectName());
                            for (QString const& id : callPage("indexIdsForRoute", route).toStringList()) {
                                if (!names.contains(QStringLiteral("settingsRow_") + id)
                                    && !names.contains(QStringLiteral("settingsControl_") + id)
                                    && !names.contains(QStringLiteral("settingsCard_") + id))
                                    entriesWithoutRow.append(route + QLatin1Char('/') + id);
                            }
                        }
                        if (!rowsWithoutEntry.isEmpty())
                            fail19(QStringLiteral("rows without an index entry: %1").arg(rowsWithoutEntry.join(QStringLiteral(", "))));
                        if (!entriesWithoutRow.isEmpty())
                            fail19(QStringLiteral("index entries without a row: %1").arg(entriesWithoutRow.join(QStringLiteral(", "))));
                        if (titlesChecked < 70)
                            fail19(QStringLiteral("too few row titles checked (%1)").arg(titlesChecked));
                        if (!titleMismatches.isEmpty())
                            fail19(QStringLiteral("row/index title mismatch: %1").arg(titleMismatches.join(QStringLiteral("; "))));
                        std::cout << "  step19: index parity over " << rowsSeen << " rows (" << titlesChecked << " titles matched)\n";

                        // (b) "close": result ids, rail counts, dimmed rail items, header title.
                        QMetaObject::invokeMethod(page, "selectCategory", Q_ARG(QVariant, QStringLiteral("general")));
                        settleOn(QStringLiteral("general"));
                        int const histBeforeSearch = tabMgr->settingsHistoryLength(searchTab);
                        QMetaObject::invokeMethod(page, "setSearchText", Q_ARG(QVariant, QStringLiteral("close")));
                        pumpMs(300);
                        QStringList const ids = callPage("searchResultIds").toStringList();
                        QStringList const expectIds {
                            QStringLiteral("tabs_close_button_behavior"), QStringLiteral("tabs_show_close_on_active"), QStringLiteral("window_controls"),
                            QStringLiteral("shortcut_navigation_close_menus_or_mini_ravel"), QStringLiteral("shortcut_tabs_split_view_close_tab"),
                            QStringLiteral("shortcut_tabs_split_view_reopen_closed_tab"),
                        };
                        if (ids != expectIds)
                            fail19(QStringLiteral("close -> %1").arg(ids.join(QLatin1Char(','))));
                        QVariantMap const counts = page->property("searchResult").toMap().value(QStringLiteral("counts")).toMap();
                        if (counts.value(QStringLiteral("tabs")).toInt() != 2 || counts.value(QStringLiteral("appearance")).toInt() != 1
                            || counts.value(QStringLiteral("shortcuts")).toInt() != 3 || counts.size() != 3)
                            fail19(QStringLiteral("close counts wrong"));
                        for (QString const& slug : Ravel::TabManager::settingsPageSlugs()) {
                            auto* item = findQuickItem(page, QStringLiteral("settingsRailItem_") + slug);
                            bool const hit = counts.contains(slug);
                            qreal const op = item ? item->opacity() : -1.0;
                            if (!item || (hit ? op < 0.99 : std::abs(op - 0.38) > 0.01))
                                fail19(QStringLiteral("rail %1 opacity %2").arg(slug).arg(op));
                            auto* countText = findQuickItem(page, QStringLiteral("settingsRailCount_") + slug);
                            if (hit && (!countText || !countText->isVisible()
                                    || countText->property("text").toString() != QString::number(counts.value(slug).toInt())))
                                fail19(QStringLiteral("rail count for %1 missing").arg(slug));
                        }
                        auto* pill = findQuickItem(page, QStringLiteral("settingsRailSelectionPill"));
                        if (pill && pill->isVisible())
                            fail19(QStringLiteral("selection pill visible while searching"));
                        auto* title = findQuickItem(page, QStringLiteral("settingsHeaderTitle"));
                        if (!title || title->property("text").toString() != QStringLiteral("6 results for “close”"))
                            fail19(QStringLiteral("header title '%1'").arg(title ? title->property("text").toString() : QString()));
                        if (tabMgr->settingsHistoryLength(searchTab) != histBeforeSearch)
                            fail19(QStringLiteral("typing pushed history"));

                        // (c) Matching: glass synonyms, empty state.
                        for (QString const& q : { QStringLiteral("glass effect"), QStringLiteral("window glass"), QStringLiteral("window.glass") }) {
                            QMetaObject::invokeMethod(page, "setSearchText", Q_ARG(QVariant, q));
                            pumpMs(20);
                            QStringList const r = callPage("searchResultIds").toStringList();
                            if (r.isEmpty() || r.first() != QStringLiteral("window_glass"))
                                fail19(QStringLiteral("'%1' -> %2").arg(q, r.join(QLatin1Char(','))));
                        }
                        QMetaObject::invokeMethod(page, "setSearchText", Q_ARG(QVariant, QStringLiteral("zzzz")));
                        pumpMs(60);
                        auto* emptyCard = findQuickItem(page, QStringLiteral("settingsSearchEmpty"));
                        auto* footer = findQuickItem(page, QStringLiteral("settingsRailFooter"));
                        if (!emptyCard || !emptyCard->isVisible() || !footer || !footer->property("accentLook").toBool())
                            fail19(QStringLiteral("zzzz: empty state or footer highlight missing"));

                        // (d) Enter on the first "close" result jumps to Tabs, row in view, highlighted, focused.
                        QMetaObject::invokeMethod(page, "setSearchText", Q_ARG(QVariant, QStringLiteral("close")));
                        pumpMs(40);
                        page->setProperty("searchHighlight", 0);
                        // A real Return in the search field (the handleSearchKey path), not activateResult().
                        bool enterFocused = false;
                        if (auto* searchField = findQuickItem(page, QStringLiteral("settingsSearchField"))) {
                            searchField->forceActiveFocus();
                            pumpMs(20);
                            enterFocused = searchField->hasActiveFocus();
                            QKeyEvent enterPress(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                            QKeyEvent enterRelease(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier);
                            QCoreApplication::sendEvent(rootWindow, &enterPress);
                            QCoreApplication::sendEvent(rootWindow, &enterRelease);
                        }
                        if (!enterFocused)
                            fail19(QStringLiteral("search field could not take focus for Enter"));
                        // The highlight is only there for a moment, so look for it while the page settles, not
                        // after a fixed pause: on a busy PC it can be over by then (RAV-235).
                        auto const closeButtonRow = [&]() {
                            return findQuickItem(findQuickItem(page, QStringLiteral("settingsCategory_tabs")), QStringLiteral("settingsRow_tabs_close_button_behavior"));
                        };
                        pumpUntil([&]() { return page->property("currentPath").toString() == QStringLiteral("tabs"); }, 800);
                        UnstarvedTimer const sinceJump;
                        bool const lit = pumpUntil([&]() {
                            auto* target = closeButtonRow();
                            return target && target->property("highlighted").toBool();
                        }, 480);
                        QElapsedTimer litFor;
                        litFor.start();
                        pumpUntilMs(sinceJump, 480);
                        auto* flick = findQuickItem(page, QStringLiteral("settingsContentFlickable"));
                        auto* row = closeButtonRow();
                        bool inView = false;
                        auto* headerItem = findQuickItem(page, QStringLiteral("settingsHeader"));
                        qreal const headerH = headerItem ? headerItem->height() : 52.0;
                        if (row && flick) {
                            QPointF const tl = row->mapToItem(flick, QPointF(0, 0));
                            inView = tl.y() >= headerH - 0.5 && tl.y() + row->height() <= flick->height() + 0.5;
                        }
                        bool const highlighted = lit && row && (row->property("highlighted").toBool() || litFor.elapsed() >= kHighlightHoldMs);
                        auto* ctrl = findQuickItem(page, QStringLiteral("settingsControl_tabs_close_button_behavior"));
                        bool focused = false;
                        if (ctrl && rootWindow->activeFocusItem()) {
                            for (QQuickItem* f = rootWindow->activeFocusItem(); f; f = f->parentItem()) {
                                if (f == ctrl) {
                                    focused = true;
                                    break;
                                }
                            }
                        }
                        bool const onTabs = page->property("activeCategory").toString() == QStringLiteral("tabs")
                            && tabMgr->activeUrl() == QStringLiteral("ravel://settings/tabs#tabs-close-button-behavior")
                            && !page->property("searching").toBool();
                        bool const fadedOut = pumpUntil([&]() { return row && !row->property("highlighted").toBool(); }, 2500);
                        if (!(onTabs && inView && highlighted && focused && fadedOut))
                            fail19(QStringLiteral("jump onTabs=%1 inView=%2 highlighted=%3 focused=%4 fadedOut=%5")
                                       .arg(onTabs).arg(inView).arg(highlighted).arg(focused).arg(fadedOut));

                        // (e) Back shows the same results again; Esc restores the page without touching history.
                        tabMgr->goBack();
                        settleOn(QStringLiteral("general"));
                        bool const backToResults = page->property("searching").toBool()
                            && page->property("searchQuery").toString() == QStringLiteral("close")
                            && findQuickItem(page, QStringLiteral("settingsSearchResults"))->isVisible();
                        int const histLen = tabMgr->settingsHistoryLength(searchTab);
                        int const histIdx = tabMgr->settingsHistoryIndex(searchTab);
                        QKeyEvent escPress(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                        page->forceActiveFocus();
                        QCoreApplication::sendEvent(rootWindow, &escPress);
                        pumpMs(40);
                        bool const escOk = !page->property("searching").toBool()
                            && page->property("activeCategory").toString() == QStringLiteral("general")
                            && tabMgr->settingsHistoryLength(searchTab) == histLen
                            && tabMgr->settingsHistoryIndex(searchTab) == histIdx;
                        if (!(backToResults && escOk))
                            fail19(QStringLiteral("back-to-results=%1 esc=%2").arg(backToResults).arg(escOk));

                        // (e2) Sidebar Back and Alt+Left (TabManager::goBack) act like the header Back:
                        // they clear an active search first, even on the first history entry.
                        {
                            // With history behind: the first Back clears the search and stays.
                            QMetaObject::invokeMethod(page, "selectCategory", Q_ARG(QVariant, QStringLiteral("media")));
                            settleOn(QStringLiteral("media"));
                            callPage("setSearchText", QStringLiteral("close"));
                            pumpMs(40);
                            int const idxMedia = tabMgr->settingsHistoryIndex(searchTab);
                            tabMgr->goBack();
                            pumpMs(40);
                            bool const clearedStayed = idxMedia > 0 && !page->property("searching").toBool()
                                && page->property("searchQuery").toString().isEmpty()
                                && page->property("activeCategory").toString() == QStringLiteral("media")
                                && tabMgr->settingsHistoryIndex(searchTab) == idxMedia && tabMgr->activeCanGoBack();
                            tabMgr->goBack();
                            settleOn(QStringLiteral("general"));
                            bool const thenLeft = page->property("activeCategory").toString() == QStringLiteral("general")
                                && tabMgr->settingsHistoryIndex(searchTab) == idxMedia - 1;

                            // A fresh Settings tab: Back is only enabled by the search, and only clears it.
                            int const freshTab = tabMgr->createTab(QStringLiteral("ravel://settings/general"), true);
                            QQuickItem* freshPage = nullptr;
                            pumpUntil([&]() {
                                freshPage = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(freshTab));
                                return freshPage && freshPage->isVisible();
                            }, 800);
                            pumpMs(40);
                            bool enabledFresh = false;
                            bool clearedFresh = false;
                            if (freshPage) {
                                bool const disabledBefore = !tabMgr->activeCanGoBack();
                                QMetaObject::invokeMethod(freshPage, "setSearchText", Q_ARG(QVariant, QStringLiteral("close")));
                                pumpMs(40);
                                enabledFresh = disabledBefore && tabMgr->activeTabId() == freshTab && tabMgr->activeCanGoBack()
                                    && !tabMgr->settingsCanGoBack(freshTab) && freshPage->property("searching").toBool();
                                tabMgr->goBack();
                                pumpMs(40);
                                clearedFresh = !freshPage->property("searching").toBool()
                                    && freshPage->property("searchQuery").toString().isEmpty()
                                    && freshPage->property("activeCategory").toString() == QStringLiteral("general")
                                    && tabMgr->settingsHistoryIndex(freshTab) == 0
                                    && !tabMgr->activeCanGoBack();
                            }
                            tabMgr->closeTab(freshTab);
                            tabMgr->activateTab(searchTab);
                            pumpUntil([&]() {
                                page = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(searchTab));
                                return page && page->isVisible();
                            }, 800);
                            pumpMs(60);
                            if (!(clearedStayed && thenLeft && enabledFresh && clearedFresh))
                                fail19(QStringLiteral("sidebar back clearedStayed=%1 thenLeft=%2 enabledFresh=%3 clearedFresh=%4")
                                           .arg(clearedStayed).arg(thenLeft).arg(enabledFresh).arg(clearedFresh));
                        }

                        // (f) Ctrl+F in the Settings tab focuses the search field (not the page find bar).
                        QMetaObject::invokeMethod(rootObj, "openFindBar");
                        pumpMs(40);
                        auto* field = findQuickItem(page, QStringLiteral("settingsSearchField"));
                        if (!field || !field->hasActiveFocus())
                            fail19(QStringLiteral("Ctrl+F did not focus Settings search"));
                        page->forceActiveFocus();

                        // (g) Deep-link anchor: highlighted; unknown anchor: top, no warning.
                        int const warnBefore = qmlWarnings.size();
                        int const deepTab = tabMgr->createTab(QStringLiteral("ravel://settings/appearance#theme-glass-opacity"), true);
                        QQuickItem* deepPage = nullptr;
                        pumpUntil([&]() {
                            deepPage = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(deepTab));
                            return deepPage && deepPage->isVisible();
                        }, 800);
                        UnstarvedTimer const sinceDeepPage;
                        bool const deepHighlighted = pumpUntil([&]() {
                            auto* opacityRow = deepPage ? findQuickItem(deepPage, QStringLiteral("settingsRow_theme_glass_opacity")) : nullptr;
                            return opacityRow && opacityRow->property("highlighted").toBool();
                        }, 200);
                        pumpUntilMs(sinceDeepPage, 200); // time for a warning to show up
                        tabMgr->closeTab(deepTab);
                        if (!deepHighlighted || qmlWarnings.size() != warnBefore)
                            fail19(QStringLiteral("deep link highlight=%1 warnings=%2").arg(deepHighlighted).arg(qmlWarnings.size() - warnBefore));

                        // (h) Reduced motion: the same jump, every animation instant, highlight still shown.
                        config->setMotionMode(QStringLiteral("reduced"));
                        config->flushPendingWrites();
                        pumpMs(40);
                        tabMgr->activateTab(searchTab);
                        // Instant means: the first time the highlight can be seen, it and the page are already
                        // fully there, and that is soon. An animation would be caught part of the way.
                        auto const isLitR = [&]() {
                            auto* target = closeButtonRow();
                            return target && target->property("highlighted").toBool();
                        };
                        QString halfway;
                        TimeLimitResult const jumpTime = checkTimeLimit(75, [&]() {
                            QMetaObject::invokeMethod(page, "selectCategory", Q_ARG(QVariant, QStringLiteral("general")));
                            pumpUntil([&]() { return !isLitR(); }, 3000);
                            QMetaObject::invokeMethod(page, "setSearchText", Q_ARG(QVariant, QStringLiteral("close")));
                            pumpMs(20);
                            callPage("activateResult", 0);
                            UnstarvedTimer jump;
                            // Short naps: the jump takes a few steps of 16 ms, and naps between them would count.
                            bool const seen = pumpUntil(isLitR, 1200, 1);
                            UnstarvedTimer::Reading const took = jump.read();
                            auto* rowR = closeButtonRow();
                            qreal const hitR = rowR ? rowR->property("hitOpacity").toReal() : 0.0;
                            qreal const pageR = page->property("pageTransitionOpacity").toReal();
                            if (!seen || std::abs(hitR - 1.0) >= 0.01 || pageR <= 0.99)
                                halfway += QStringLiteral(" highlighted=%1 opacity=%2 page=%3").arg(seen).arg(hitR).arg(pageR);
                            return took;
                        });
                        std::cout << "  19 reduced-motion jump: " << jumpTime.log.toStdString() << "\n";
                        if (!jumpTime.ok || !halfway.isEmpty())
                            fail19(QStringLiteral("reduced-motion jump not instant:%1 %2").arg(halfway, jumpTime.log));
                        config->setMotionMode(QStringLiteral("full"));
                        config->flushPendingWrites();

                        // (h2) RAV-477 regressions: interrupting an in-flight full-motion jump with Back
                        // or a plain category switch must cancel jumpAnim (not overwrite the destination's
                        // scroll position), and unloading SettingsPage in the same turn as a cached jump
                        // must not emit any QML error from a stale Qt.callLater callback.
                        {
                            rootWindow->resize(1600, 560);
                            pumpMs(40);
                            int const intTab = tabMgr->createTab(QStringLiteral("ravel://settings/general"), true);
                            QQuickItem* intPage = nullptr;
                            pumpUntil([&]() {
                                intPage = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(intTab));
                                return intPage && intPage->isVisible();
                            }, 800);
                            bool backOk = false;
                            bool switchOk = false;
                            qreal backFinalY = -1.0;
                            qreal switchFinalY = -1.0;
                            if (intPage) {
                                auto warmCat = [&](QString const& slug) {
                                    QMetaObject::invokeMethod(intPage, "selectCategory", Q_ARG(QVariant, slug));
                                    pumpUntil([&]() { return intPage->property("currentPath").toString() == slug; }, 600);
                                    pumpMs(80);
                                };
                                warmCat(QStringLiteral("appearance"));
                                warmCat(QStringLiteral("tabs"));
                                warmCat(QStringLiteral("general"));
                                auto* intFlick = findQuickItem(intPage, QStringLiteral("settingsContentFlickable"));
                                qreal const wantBackY = 180.0;
                                if (intFlick)
                                    intFlick->setProperty("contentY", wantBackY);
                                pumpMs(30);
                                // 1a: Jump to bottom of Appearance (starts 260 ms jumpAnim), then Go Back mid-flight.
                                QMetaObject::invokeMethod(intPage, "navigateTo", Q_ARG(QVariant, QStringLiteral("appearance#motion-mode")));
                                bool const animStartedBack = pumpUntil([&]() {
                                    return intFlick && intFlick->property("contentY").toReal() > 20.0;
                                }, 500, 5);
                                tabMgr->goBack();
                                pumpMs(360); // Wait past the 260 ms jumpAnim duration.
                                backFinalY = intFlick ? intFlick->property("contentY").toReal() : -1.0;
                                backOk = animStartedBack
                                    && intPage->property("activeCategory").toString() == QStringLiteral("general")
                                    && std::abs(backFinalY - wantBackY) < 2.0;

                                // 1b: Full-motion search jump to bottom of Appearance, then plain switch to Tabs mid-flight.
                                QMetaObject::invokeMethod(intPage, "setSearchText", Q_ARG(QVariant, QStringLiteral("motion")));
                                pumpMs(40);
                                QMetaObject::invokeMethod(intPage, "activateResult", Q_ARG(QVariant, 0));
                                bool const animStartedSwitch = pumpUntil([&]() {
                                    return intFlick && intFlick->property("contentY").toReal() > 20.0;
                                }, 500, 5);
                                QMetaObject::invokeMethod(intPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("tabs")));
                                pumpMs(360); // Wait past the 260 ms jumpAnim duration.
                                switchFinalY = intFlick ? intFlick->property("contentY").toReal() : -1.0;
                                switchOk = animStartedSwitch
                                    && intPage->property("activeCategory").toString() == QStringLiteral("tabs")
                                    && switchFinalY >= -0.5 && switchFinalY < 1.0;
                            }
                            tabMgr->closeTab(intTab);
                            rootWindow->resize(1600, 1000);
                            pumpMs(40);

                            // 2: Same-turn host unload after scheduling a cached immediate settle via Qt.callLater.
                            int const warnBeforeUnload = qmlWarnings.size();
                            int const unloadTab = tabMgr->createTab(QStringLiteral("ravel://settings/general"), true);
                            QQuickItem* unloadPage = nullptr;
                            pumpUntil([&]() {
                                unloadPage = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(unloadTab));
                                return unloadPage && unloadPage->isVisible();
                            }, 800);
                            bool activatedOk = false;
                            bool selectedAppearance = false;
                            bool immediatePending = false;
                            bool loaderMatched = false;
                            bool loaderReleased = false;
                            bool pageDetachedOrGone = false;
                            bool pageDestroyed = false;
                            if (unloadPage) {
                                QMetaObject::invokeMethod(unloadPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("appearance")));
                                pumpUntil([&]() { return unloadPage->property("currentPath").toString() == QStringLiteral("appearance"); }, 600);
                                pumpMs(80);
                                QMetaObject::invokeMethod(unloadPage, "selectCategory", Q_ARG(QVariant, QStringLiteral("general")));
                                pumpUntil([&]() { return unloadPage->property("currentPath").toString() == QStringLiteral("general"); }, 600);
                                pumpMs(80);
                                QMetaObject::invokeMethod(unloadPage, "setSearchText", Q_ARG(QVariant, QStringLiteral("motion")));
                                pumpMs(40);
                                // Queue Qt.callLater(_runImmediateSettle) and deactivate the parent Loader synchronously
                                // before pumping any events so the queued callback faces an unloaded/detached page.
                                QVariant activatedRet;
                                bool const invoked = QMetaObject::invokeMethod(
                                    unloadPage, "activateResult", Q_RETURN_ARG(QVariant, activatedRet), Q_ARG(QVariant, 0));
                                activatedOk = invoked && activatedRet.toBool();
                                selectedAppearance = unloadPage->property("activeCategory").toString() == QStringLiteral("appearance");
                                immediatePending = unloadPage->property("_settleImmediatePending").toBool();
                                QPointer<QQuickItem> guardedPage(unloadPage);
                                QPointer<QQuickItem> parentLoader(unloadPage->parentItem());
                                loaderMatched = parentLoader
                                    && parentLoader->property("item").value<QObject*>() == unloadPage
                                    && parentLoader->property("active").toBool();
                                if (parentLoader) {
                                    parentLoader->setProperty("active", false);
                                    loaderReleased = parentLoader->property("item").value<QObject*>() == nullptr;
                                }
                                pageDetachedOrGone = guardedPage.isNull() || guardedPage->parentItem() == nullptr;
                                pumpMs(100);
                                // QCoreApplication::processEvents() inside the QTimer::singleShot callback runs at
                                // a deeper loop level, so flush DeferredDelete explicitly to verify destruction.
                                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                                pumpMs(20);
                                pageDestroyed = guardedPage.isNull();
                            }
                            tabMgr->closeTab(unloadTab);
                            int const unloadWarnings = qmlWarnings.size() - warnBeforeUnload;
                            bool const unloadOk = (unloadPage != nullptr)
                                && activatedOk
                                && selectedAppearance
                                && immediatePending
                                && loaderMatched
                                && loaderReleased
                                && pageDetachedOrGone
                                && pageDestroyed
                                && (unloadWarnings == 0);

                            tabMgr->activateTab(searchTab);
                            pumpUntil([&]() {
                                page = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(searchTab));
                                return page && page->isVisible();
                            }, 800);
                            pumpMs(40);

                            if (!(backOk && switchOk && unloadOk)) {
                                fail19(QStringLiteral("RAV-477 interruptions backOk=%1(y=%2) switchOk=%3(y=%4) unloadOk=%5(act=%6 app=%7 pend=%8 ldr=%9 rel=%10 det=%11 dst=%12 warn=%13)")
                                           .arg(backOk).arg(backFinalY).arg(switchOk).arg(switchFinalY)
                                           .arg(unloadOk).arg(activatedOk).arg(selectedAppearance)
                                           .arg(immediatePending).arg(loaderMatched).arg(loaderReleased)
                                           .arg(pageDetachedOrGone).arg(pageDestroyed).arg(unloadWarnings));
                            } else {
                                std::cout << "  step19: RAV-477 interrupted-jump (backY=" << backFinalY
                                          << ", switchY=" << switchFinalY
                                          << ") and same-turn-unload (pending=" << immediatePending
                                          << ", released=" << loaderReleased
                                          << ", detached=" << pageDetachedOrGone
                                          << ", destroyed=" << pageDestroyed
                                          << ", warnings=" << unloadWarnings << ") OK\n";
                            }
                        }

                        // (d2) RAV-84: single-row hover, plain labels (no dot-separated internal keys),
                        // click/Enter jump across pages, cards, dropdowns, inputs, conditional rows,
                        // and same-page repeat jumps.
                        {
                            QString const origNewTabPage = config->newTabPage();
                            QString const origStartPageLayout = config->startPageLayout();
                            QString const origFreezeAfter = config->lifecycleFreezeAfter();
                            config->setNewTabPage(QStringLiteral("start-page"));
                            config->setStartPageLayout(QStringLiteral("full"));
                            config->setLifecycleFreezeAfter(QStringLiteral("5m"));
                            config->flushPendingWrites();
                            pumpMs(40);

                            auto findSearchRowBg = [&](QQuickItem* r) -> QQuickItem* {
                                if (!r)
                                    return nullptr;
                                if (auto* named = findQuickItem(r, QStringLiteral("settingsSearchResultBg")))
                                    return named;
                                for (QQuickItem* ch : r->childItems()) {
                                    if (!ch || ch->metaObject()->indexOfProperty("border") < 0)
                                        continue;
                                    if (ch->height() >= r->height() - 4.0 && ch->width() >= r->width() - 4.0)
                                        return ch;
                                }
                                return nullptr;
                            };
                            auto bgBorderWidth = [&](QQuickItem* r) -> qreal {
                                auto* bg = findSearchRowBg(r);
                                if (!bg)
                                    return -1.0;
                                auto* border = bg->property("border").value<QObject*>();
                                return border ? border->property("width").toReal() : -1.0;
                            };
                            auto bgColorAlpha = [&](QQuickItem* r) -> int {
                                auto* bg = findSearchRowBg(r);
                                return bg ? bg->property("color").value<QColor>().alpha() : -1;
                            };
                            auto rowVisuallyHighlighted = [&](QQuickItem* r) -> bool {
                                return r && (r->property("keyboardHighlighted").toBool()
                                             || bgBorderWidth(r) > 0.0
                                             || bgColorAlpha(r) > 0);
                            };
                            QPointF lastHoverPt(4.0, 4.0);
                            auto hoverItem = [&](QQuickItem* item) {
                                if (!item)
                                    return;
                                QPointF const pt = item->mapToScene(QPointF(item->width() * 0.5, item->height() * 0.5));
                                QHoverEvent hv(QEvent::HoverMove, pt, pt, lastHoverPt, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &hv);
                                lastHoverPt = pt;
                                pumpMs(40);
                            };
                            auto clickItemAt = [&](QQuickItem* item) {
                                if (!item)
                                    return;
                                auto* flickEl = findQuickItem(page, QStringLiteral("settingsContentFlickable"));
                                auto* hdrEl = findQuickItem(page, QStringLiteral("settingsHeader"));
                                qreal const hdrH = hdrEl ? hdrEl->height() : 52.0;
                                if (flickEl) {
                                    QPointF const tl = item->mapToItem(flickEl, QPointF(0, 0));
                                    qreal const cy = flickEl->property("contentY").toReal();
                                    if (tl.y() < hdrH + 4.0 || tl.y() + item->height() > flickEl->height() - 4.0) {
                                        qreal const nextY = std::max<qreal>(0.0, cy + tl.y() - hdrH - 24.0);
                                        flickEl->setProperty("contentY", nextY);
                                        pumpMs(30);
                                    }
                                }
                                clickItem(item, 40);
                            };
                            auto clickSearchRow = [&](QQuickItem* item) {
                                clickItemAt(findQuickItem(item, QStringLiteral("settingsShowInSection")));
                            };
                            auto collectVisibleTexts = [](QQuickItem* root) -> QStringList {
                                QStringList out;
                                if (!root || !root->isVisible())
                                    return out;
                                QVector<QQuickItem*> stack;
                                stack.append(root);
                                while (!stack.isEmpty()) {
                                    QQuickItem* cur = stack.takeLast();
                                    if (!cur || !cur->isVisible())
                                        continue;
                                    if (cur->metaObject()->indexOfProperty("text") >= 0) {
                                        QVariant const tv = cur->property("text");
                                        if (tv.typeId() == QMetaType::QString) {
                                            QString const s = tv.toString().trimmed();
                                            if (!s.isEmpty())
                                                out.append(s);
                                        }
                                    }
                                    for (QQuickItem* ch : cur->childItems()) {
                                        if (ch && ch->isVisible())
                                            stack.append(ch);
                                    }
                                }
                                return out;
                            };
                            auto findTargetItem = [&](QQuickItem* cat, QString const& targetId) -> QQuickItem* {
                                if (!cat)
                                    return nullptr;
                                for (QString const& pref : { QStringLiteral("settingsRow_"),
                                                             QStringLiteral("settingsControl_"),
                                                             QStringLiteral("settingsCard_") }) {
                                    if (auto* it = findQuickItem(cat, pref + targetId))
                                        return it;
                                }
                                return nullptr;
                            };
                            auto hasEnclosingHighlight = [&](QQuickItem* it) -> bool {
                                for (QQuickItem* p = it; p; p = p->parentItem()) {
                                    if (p->property("highlighted").isValid() && p->property("highlighted").toBool())
                                        return true;
                                }
                                return false;
                            };
                            auto verifyLanded = [&](QString const& label,
                                                    QString const& expectedRoute,
                                                    QString const& expectedTargetId,
                                                    QString const& expectedFocusObj,
                                                    bool checkHighlighted = true) -> bool {
                                bool const arrived = pumpUntil([&]() {
                                    return page->property("currentPath").toString() == expectedRoute
                                        && !page->property("searching").toBool();
                                }, 1200);
                                UnstarvedTimer const sinceArrival;
                                bool const seenLit = !checkHighlighted || pumpUntil([&]() {
                                    QQuickItem* landed = findTargetItem(findQuickItem(page, QStringLiteral("settingsCategory_") + expectedRoute.section(QLatin1Char('/'), -1)), expectedTargetId);
                                    return landed && hasEnclosingHighlight(landed);
                                }, 220);
                                QElapsedTimer litFor;
                                litFor.start();
                                pumpUntilMs(sinceArrival, 220);
                                QQuickItem* cat = findQuickItem(page, QStringLiteral("settingsCategory_") + expectedRoute.section(QLatin1Char('/'), -1));
                                QQuickItem* target = findTargetItem(cat, expectedTargetId);
                                QQuickItem* focusObj = cat ? findQuickItem(cat, expectedFocusObj) : nullptr;
                                QQuickItem* flickEl = findQuickItem(page, QStringLiteral("settingsContentFlickable"));
                                QQuickItem* hdrEl = findQuickItem(page, QStringLiteral("settingsHeader"));
                                qreal const hdrH = hdrEl ? hdrEl->height() : 52.0;
                                bool inView = false;
                                if (target && flickEl && target->isVisible()) {
                                    QPointF const tl = target->mapToItem(flickEl, QPointF(0, 0));
                                    inView = tl.y() >= hdrH - 1.0 && tl.y() + target->height() <= flickEl->height() + 1.0;
                                }
                                bool const lit = !checkHighlighted
                                    || (seenLit && target && (hasEnclosingHighlight(target) || litFor.elapsed() >= kHighlightHoldMs));
                                QQuickItem* activeFocus = rootWindow->activeFocusItem();
                                QQuickItem* searchFieldEl = findQuickItem(page, QStringLiteral("settingsSearchField"));
                                bool focused = false;
                                if (activeFocus && activeFocus != searchFieldEl && focusObj) {
                                    for (QQuickItem* f = activeFocus; f; f = f->parentItem()) {
                                        if (f == focusObj) {
                                            focused = true;
                                            break;
                                        }
                                    }
                                }
                                if (!(arrived && target && inView && lit && focused)) {
                                    fail19(QStringLiteral("RAV-84 land %1: arrived=%2 target=%3 inView=%4 lit=%5 focused=%6(active='%7' want='%8') path='%9'")
                                               .arg(label)
                                               .arg(arrived)
                                               .arg(target != nullptr)
                                               .arg(inView)
                                               .arg(lit)
                                               .arg(focused)
                                               .arg(activeFocus ? activeFocus->objectName() : QStringLiteral("null"))
                                               .arg(expectedFocusObj)
                                               .arg(page->property("currentPath").toString()));
                                    return false;
                                }
                                return true;
                            };

                            QString const shotDir84 = qEnvironmentVariable("RAVEL_SETTINGS_SHOT_DIR");
                            if (!shotDir84.isEmpty())
                                QDir().mkpath(shotDir84);

                            auto openSearch = [&](QString const& q) -> QStringList {
                                QMetaObject::invokeMethod(page, "setSearchText", Q_ARG(QVariant, q));
                                pumpMs(120);
                                return callPage("searchResultIds").toStringList();
                            };

                            // RAV-358. Drive the real window, including the label, switch,
                            // Tab chain and popup. Only the last button should jump.
                            {
                                QStringList problems;
                                auto check = [&](bool ok, char const* what) {
                                    if (!ok)
                                        problems.append(QString::fromLatin1(what));
                                };
                                auto key = [&](int code, QString const& text = {}, Qt::KeyboardModifiers mods = Qt::NoModifier) {
                                    QKeyEvent press(QEvent::KeyPress, code, mods, text);
                                    QKeyEvent release(QEvent::KeyRelease, code, mods, text);
                                    QCoreApplication::sendEvent(rootWindow, &press);
                                    QCoreApplication::sendEvent(rootWindow, &release);
                                    pumpMs(40);
                                };
                                auto result = [&](char const* id) {
                                    return findQuickItem(page, QStringLiteral("settingsSearchResult_") + QString::fromLatin1(id));
                                };
                                auto control = [&](char const* id) {
                                    return findQuickItem(result(id), QStringLiteral("settingsControl_") + QString::fromLatin1(id));
                                };
                                auto focusMatch = [&]() {
                                    if (auto* field = findQuickItem(page, QStringLiteral("settingsSearchField")))
                                        field->forceActiveFocus();
                                    key(Qt::Key_Tab);
                                };
                                auto searching = [&](QString const& query) {
                                    return page->property("searching").toBool() && page->property("searchQuery").toString() == query;
                                };
                                bool const smoothBefore = config->scrollingSmooth();
                                int const insetBefore = config->windowInset();
                                QString const urlBefore = config->newTabUrl();
                                QString const accentBefore = config->themeAccent();
                                int const history = tabMgr->settingsHistoryLength(searchTab);
                                config->setScrollingSmooth(true);
                                config->flushPendingWrites();
                                auto const smooth = QStringLiteral("smooth");
                                auto const idsBefore = openSearch(smooth);
                                QPointer<QQuickItem> toggle = control("scrolling_smooth");
                                auto* flick = findQuickItem(page, QStringLiteral("settingsContentFlickable"));
                                auto scroll = [&]() { return flick ? flick->property("contentY").toReal() : -1.0; };
                                auto const scrollBefore = scroll();
                                int flips = 0;
                                bool last = config->scrollingSmooth();
                                auto subscription = QObject::connect(config, &RavelConfig::configChanged, page, [&]() {
                                    if (last != config->scrollingSmooth()) {
                                        ++flips;
                                        last = config->scrollingSmooth();
                                    }
                                });
                                focusMatch();
                                check(toggle && toggle->hasActiveFocus() && flips == 0, "Tab to switch");
                                key(Qt::Key_Space, QStringLiteral(" "));
                                check(toggle && toggle->hasActiveFocus() && flips == 1 && !config->scrollingSmooth(), "Space once");
                                clickItemAt(toggle);
                                check(flips == 2 && config->scrollingSmooth(), "pointer switch once");
                                auto* label = findVisibleQuickItem(result("scrolling_smooth"), QStringLiteral("settingsRowLabel"));
                                clickItemAt(label);
                                config->flushPendingWrites();
                                check(flips == 3 && !config->scrollingSmooth()
                                    && readTempFile(verifySandboxConfigPath).contains(QStringLiteral("smooth = false")), "pointer label once and save");
                                check(toggle && toggle == control("scrolling_smooth") && searching(smooth)
                                    && callPage("searchResultIds").toStringList() == idsBefore && scroll() == scrollBefore
                                    && tabMgr->settingsHistoryLength(searchTab) == history, "edit retained matches, scroll and history");
                                config->setMotionMode(QStringLiteral("reduced"));
                                pumpMs(80);
                                clickItemAt(toggle);
                                clickItemAt(findVisibleQuickItem(result("scrolling_smooth"), QStringLiteral("settingsRowLabel")));
                                check(toggle && !toggle->isEnabled() && flips == 3 && searching(smooth), "disabled under reduced motion");
                                config->setMotionMode(QStringLiteral("full"));
                                config->flushPendingWrites();
                                auto const disk = readTempFile(verifySandboxConfigPath);
                                clickSearchRow(result("scrolling_smooth"));
                                pumpMs(180);
                                check(!page->property("searching").toBool() && flips == 3
                                    && disk == readTempFile(verifySandboxConfigPath), "arrow navigates without writing");
                                QObject::disconnect(subscription);
                                tabMgr->goBack();
                                pumpMs(180);
                                check(searching(smooth), "Back restores search");

                                auto const start = QStringLiteral("start");
                                openSearch(start);
                                focusMatch();
                                key(Qt::Key_Space, QStringLiteral(" "));
                                key(Qt::Key_Down);
                                key(Qt::Key_Escape);
                                check(searching(start) && config->startPageLayout() == QStringLiteral("full"), "menu Escape stays in search");
                                clickItemAt(control("tabs_start_page_layout"));
                                key(Qt::Key_Down);
                                key(Qt::Key_Return);
                                pumpMs(300);
                                check(searching(start) && config->startPageLayout() == QStringLiteral("search-only")
                                    && result("tabs_start_page_shortcut_labels") && !result("tabs_start_page_shortcut_labels")->property("hasEditor").toBool(),
                                    "dropdown updates dependent result");
                                config->setStartPageLayout(QStringLiteral("full"));
                                openSearch(QStringLiteral("new tabs open"));
                                focusMatch();
                                key(Qt::Key_Right);
                                check(config->newTabPage() == QStringLiteral("website")
                                    && searching(QStringLiteral("new tabs open")), "segment keyboard");
                                openSearch(start);
                                pumpMs(320);
                                clickItemAt(control("tabs_new_tab_url"));
                                key(Qt::Key_A, {}, Qt::ControlModifier);
                                key(Qt::Key_X, QStringLiteral("https://example.test/"));
                                key(Qt::Key_Return);
                                check(searching(start) && config->newTabUrl().startsWith(QStringLiteral("https://example.test")), "text Enter edits only");
                                key(Qt::Key_A, {}, Qt::ControlModifier);
                                key(Qt::Key_X, QStringLiteral("file:///tmp/invalid"));
                                auto* urlRow = findQuickItem(result("tabs_new_tab_url"), QStringLiteral("settingsRow_tabs_new_tab_url"));
                                check(urlRow && urlRow->property("captionDanger").toBool()
                                    && config->newTabUrl().startsWith(QStringLiteral("https://example.test")), "invalid address retained previous value");
                                config->setNewTabPage(QStringLiteral("start-page"));
                                config->setNewTabUrl(urlBefore);
                                openSearch(QStringLiteral("window inset"));
                                focusMatch();
                                key(insetBefore == 32 ? Qt::Key_Left : Qt::Key_Right);
                                check(config->windowInset() != insetBefore && searching(QStringLiteral("window inset")), "slider key");
                                config->setWindowInset(insetBefore);
                                openSearch(QStringLiteral("accent color"));
                                focusMatch();
                                key(Qt::Key_Tab);
                                key(Qt::Key_Space, QStringLiteral(" "));
                                check(config->themeAccent().compare(QStringLiteral("#7AA2F7"), Qt::CaseInsensitive) == 0
                                    && searching(QStringLiteral("accent color")), "swatch keyboard");
                                config->setThemeAccent(accentBefore);

                                rootWindow->resize(660, 900);
                                pumpMs(120);
                                openSearch(smooth);
                                auto* narrow = control("scrolling_smooth");
                                auto* arrow = findQuickItem(result("scrolling_smooth"), QStringLiteral("settingsShowInSection"));
                                check(page->property("isNarrow").toBool() && narrow && arrow
                                    && narrow->mapToItem(arrow, QPointF(narrow->width(), 0)).x() <= 0, "narrow targets separate");
                                clickItemAt(narrow);
                                check(searching(smooth) && config->scrollingSmooth(), "narrow switch");
                                if (!shotDir84.isEmpty())
                                    rootWindow->grabWindow().save(QDir(shotDir84).filePath(QStringLiteral("settings-search-narrow.png")));
                                rootWindow->resize(1600, 1000);
                                config->flushPendingWrites();
                                pumpMs(160);

                                // Replace the disposable file between a click and its debounced
                                // save. The pending edit must not overwrite someone else's error.
                                auto const clean = readTempFile(verifySandboxConfigPath).toUtf8();
                                QByteArray const broken("[scrolling\n");
                                clickItemAt(control("scrolling_smooth"));
                                writeTempFile(verifySandboxConfigPath, broken);
                                config->flushPendingWrites();
                                check(config->saveState() == QStringLiteral("blocked") && config->hasUnsavedChanges()
                                    && readTempFile(verifySandboxConfigPath).toUtf8() == broken && searching(smooth), "save conflict");
                                writeTempFile(verifySandboxConfigPath, clean);
                                config->flushPendingWrites();
                                check(!config->hasUnsavedChanges() && readTempFile(verifySandboxConfigPath).contains(QStringLiteral("smooth = false")),
                                    "save retry");
                                config->setScrollingSmooth(smoothBefore);
                                config->flushPendingWrites();
                                pumpMs(160);
                                reportStep(QStringLiteral("19a.inline-settings"), problems.isEmpty(), problems.join(QStringLiteral("; ")));

                                // Turning assistants on adds results for each Space above the switch. The switch keeps
                                // its place on screen and the keyboard, however it is flipped.
                                problems.clear();
                                {
                                    bool const automationBefore = config->automationEnabled();
                                    bool const spaceBefore = config->automationSpaceEnabled();
                                    auto const automationId = QStringLiteral("automation");
                                    auto hasAutomationSpace = [&]() {
                                        auto const& spaces = tabMgr->workspaces();
                                        return std::any_of(spaces.begin(), spaces.end(), [&](auto const& ws) { return ws.id == automationId; });
                                    };
                                    bool const hadAutomationSpace = hasAutomationSpace();
                                    auto ids = [&]() { return callPage("searchResultIds").toStringList(); };
                                    auto top = [&](char const* id) {
                                        auto* row = result(id);
                                        return row && flick ? row->mapToItem(flick, QPointF(0, 0)).y() : -9999.0;
                                    };
                                    auto* field = findQuickItem(page, QStringLiteral("settingsSearchField"));
                                    // Some controls, such as Off / Read-only / Full, keep the focus in a part of theirs.
                                    auto hasKeyboard = [&](QQuickItem* item) {
                                        auto* active = rootWindow->activeFocusItem();
                                        return item && active && (item == active || item->isAncestorOf(active));
                                    };
                                    // From the first result down, one Tab at a time.
                                    auto tabTo = [&](char const* id) {
                                        openSearch(automationId);
                                        focusMatch();
                                        for (int i = 0; i < 40 && !hasKeyboard(control(id)); ++i)
                                            key(Qt::Key_Tab);
                                        return hasKeyboard(control(id));
                                    };
                                    auto room = [&]() { return page->property("heldRoom").toReal(); };
                                    // Flips a switch twice; `focus` is where the keyboard is and has to stay.
                                    auto flipTwice = [&](char const* id, char const* focus, bool pointer, bool resultsChange) {
                                        QPointer<QQuickItem> const sw = control(id);
                                        QPointer<QQuickItem> const focused = control(focus);
                                        for (int press = 1; press <= 2; ++press) {
                                            QString const what = QStringLiteral("%1 %2 press %3").arg(QString::fromLatin1(id), pointer ? QStringLiteral("pointer") : QStringLiteral("Space")).arg(press);
                                            bool const was = sw && sw->property("currentValue").toBool();
                                            auto const count = ids().size();
                                            qreal const y = top(id);
                                            if (pointer)
                                                clickItemAt(sw);
                                            else
                                                key(Qt::Key_Space, QStringLiteral(" "));
                                            pumpMs(600);
                                            if (!sw || sw != control(id) || sw->property("currentValue").toBool() == was)
                                                problems.append(what + QStringLiteral(": switch replaced or not flipped"));
                                            if (resultsChange && ids().size() == count)
                                                problems.append(what + QStringLiteral(": results did not change"));
                                            if (qAbs(top(id) - y) > 1.0)
                                                problems.append(what + QStringLiteral(": moved from %1 to %2").arg(y).arg(top(id)));
                                            if (!hasKeyboard(focused))
                                                problems.append(what + QStringLiteral(": lost the keyboard"));
                                        }
                                    };

                                    // More edits right after assistants is turned on, while there is room below the results. They
                                    // leave the list the same and only make results taller or shorter.
                                    auto editsStay = [&]() {
                                        auto say = [&](QString const& what) { problems.append(what); };
                                        auto turnOn = [&]() {
                                            config->setAutomationEnabled(false);
                                            config->setAutomationSpaceEnabled(true);
                                            config->setSpaceAutomationTrust(automationId, QStringLiteral("read-only"));
                                            config->setSpaceAutomationAllowAuth(automationId, false);
                                            config->setSpaceLoginsMode(automationId, QStringLiteral("own"));
                                            pumpMs(160);
                                            openSearch(smooth);
                                            check(tabTo("automation_enabled"), "edits: Tab reaches the assistants switch");
                                            key(Qt::Key_Space, QStringLiteral(" "));
                                            pumpMs(600);
                                            check(room() > 0.0, "edits: room below the results");
                                            return ids();
                                        };
                                        auto const list = turnOn();
                                        char const* const logins = "space_logins_automation";
                                        char const* const access = "space_trust_automation";
                                        // A segment, or a button of the login confirmation, by its words.
                                        auto button = [&](char const* id, QString const& words) {
                                            std::function<QQuickItem*(QQuickItem*)> find = [&](QQuickItem* item) -> QQuickItem* {
                                                if (!item || !item->isVisible())
                                                    return nullptr;
                                                if (item->property("text").toString() == words)
                                                    return item->parentItem();
                                                for (auto* child : item->childItems()) {
                                                    if (auto* found = find(child))
                                                        return found;
                                                }
                                                return nullptr;
                                            };
                                            return find(result(id));
                                        };
                                        auto asking = [&]() { return button(logins, QStringLiteral("Cancel")) != nullptr; };
                                        auto edit = [&](char const* id, char const* focus, char const* what, std::function<void()> const& act) {
                                            qreal const y = top(id);
                                            qreal const below = flick ? flick->property("ownHeight").toReal() : 0.0;
                                            qreal const roomBefore = room();
                                            qreal const scrollBefore = scroll();
                                            QPointer<QQuickItem> const focused = control(focus);
                                            act();
                                            qreal drift = 0.0;
                                            for (int i = 0; i < 40; ++i) {
                                                drift = std::max(drift, qAbs(top(id) - y));
                                                pumpMs(15);
                                            }
                                            std::cout << "  19a edit at " << (flick ? qRound(flick->height()) : 0) << " px, " << what << ": row " << y << " -> " << top(id)
                                                      << ", most off " << drift << ", results " << below << " -> " << (flick ? flick->property("ownHeight").toReal() : 0.0)
                                                      << ", room " << roomBefore << " -> " << room() << "\n";
                                            // At 988 px there is no extra room yet when Access is in view.
                                            if (scrollBefore <= 0.0 || (roomBefore <= 0.0 && (id == logins || flick->height() > 1000.0)))
                                                say(QStringLiteral("%1: not scrolled, or no extra room").arg(QString::fromLatin1(what)));
                                            if (qAbs(top(id) - y) > 1.0 || drift > 1.0)
                                                say(QStringLiteral("%1: moved from %2 to %3, at most %4").arg(QString::fromLatin1(what)).arg(y).arg(top(id)).arg(drift));
                                            if (ids() != list)
                                                say(QStringLiteral("%1: the list changed").arg(QString::fromLatin1(what)));
                                            if (!focused || focused != control(focus) || !hasKeyboard(focused))
                                                say(QStringLiteral("%1: lost the keyboard").arg(QString::fromLatin1(what)));
                                        };
                                        // Clear of the header, without using up the room.
                                        auto show = [&](char const* id) {
                                            if (flick && top(id) < 80.0)
                                                flick->setProperty("contentY", scroll() + top(id) - 80.0);
                                            pumpMs(600);
                                        };
                                        auto trust = [&]() { return config->spaceAutomationTrust(automationId); };
                                        auto kept = [&]() { return config->spaceEffectiveLoginsMode(automationId) == QStringLiteral("own"); };

                                        show(logins);
                                        edit(logins, "automation_enabled", "pointer, Logins to Private", [&]() { clickItemAt(button(logins, QStringLiteral("Private"))); });
                                        check(asking() && kept(), "pointer: Private asks first");
                                        edit(logins, "automation_enabled", "pointer, Cancel", [&]() { clickItemAt(button(logins, QStringLiteral("Cancel"))); });
                                        check(!asking() && kept(), "pointer: Cancel keeps the logins");
                                        show(access);
                                        edit(access, "automation_enabled", "pointer, Access to Off", [&]() { clickItemAt(button(access, QStringLiteral("Off"))); });
                                        check(trust() == QStringLiteral("off") && result(logins)->property("hasEditor").toBool(), "pointer: Logins remain editable with Access off");
                                        edit(access, "automation_enabled", "pointer, Access to Read-only", [&]() { clickItemAt(button(access, QStringLiteral("Read-only"))); });
                                        check(trust() == QStringLiteral("read-only") && result(logins)->property("hasEditor").toBool(), "pointer: Access is back");

                                        auto backTo = [&](char const* id) {
                                            for (int i = 0; i < 40 && !hasKeyboard(control(id)); ++i)
                                                key(Qt::Key_Backtab, {}, Qt::ShiftModifier);
                                            pumpMs(600);
                                            return hasKeyboard(control(id));
                                        };
                                        check(turnOn() == list, "edits: the same results again");
                                        check(backTo(logins), "Shift+Tab reaches Logins");
                                        edit(logins, logins, "keys, Logins to Private", [&]() { key(Qt::Key_Right); });
                                        check(asking() && kept(), "keys: Private asks first");
                                        edit(logins, logins, "keys, Logins back", [&]() { key(Qt::Key_Left); });
                                        check(!asking() && kept(), "keys: going back keeps the logins");
                                        check(backTo(access), "Shift+Tab reaches Access");
                                        edit(access, access, "keys, Access to Off", [&]() { key(Qt::Key_Left); });
                                        check(trust() == QStringLiteral("off"), "keys: Access is Off");

                                        // Back returns here, a section has no room, and scrolling up leaves none behind.
                                        qreal const at = scroll();
                                        qreal const accessTop = top(access);
                                        check(at > 0.0 && room() > 0.0, "edits: still scrolled, with room");
                                        clickSearchRow(result(access));
                                        pumpMs(180);
                                        check(!page->property("searching").toBool() && room() == 0.0, "edits: the section has no extra room");
                                        tabMgr->goBack();
                                        pumpMs(700);
                                        check(ids() == list && qAbs(scroll() - at) <= 1.0 && qAbs(top(access) - accessTop) <= 1.0, "edits: Back shows the same place");
                                        if (flick)
                                            flick->setProperty("contentY", at / 2);
                                        pumpMs(100);
                                        check(qAbs(scroll() - at / 2) <= 1.0, "edits: the page scrolls up");
                                        // The wheel right after an edit still scrolls; the row isn't pulled back.
                                        clickItemAt(button(access, QStringLiteral("Read-only")));
                                        qreal const beforeWheel = scroll();
                                        check(trust() == QStringLiteral("read-only") && page->property("heldRow").value<QQuickItem*>() == result(access),
                                            "edits: the row is held just after an edit");
                                        if (flick) {
                                            QPointF const pt = flick->mapToScene(QPointF(flick->width() / 2, flick->height() / 2));
                                            QWheelEvent turn(pt, pt, QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
                                            QCoreApplication::sendEvent(rootWindow, &turn);
                                        }
                                        pumpMs(700);
                                        std::cout << "  19a wheel right after an edit: scroll " << beforeWheel << " -> " << scroll() << ", room " << room() << "\n";
                                        // One notch is about 72 px, more than what is left to the top.
                                        check(beforeWheel > 10.0 && scroll() < 1.0 && room() == 0.0, "edits: the wheel scrolls as far as usual right after an edit");
                                        if (flick)
                                            flick->setProperty("contentY", 0.0);
                                        pumpMs(100);
                                        check(scroll() == 0.0 && room() == 0.0, "edits: no room left at the top");
                                        config->setSpaceAutomationTrust(automationId, QStringLiteral("off"));
                                        pumpMs(600);
                                        check(scroll() == 0.0 && room() == 0.0, "edits: a change elsewhere leaves the top alone");
                                        clickSearchRow(result(access));
                                        pumpMs(180);
                                        tabMgr->goBack();
                                        pumpMs(700);
                                        check(ids() == list && scroll() == 0.0 && room() == 0.0, "edits: Back to the top stays at the top");
                                    };

                                    config->setAutomationEnabled(false);
                                    config->setAutomationSpaceEnabled(true);
                                    pumpMs(160);
                                    openSearch(automationId);
                                    check(tabTo("automation_enabled"), "Tab reaches the assistants switch");
                                    flipTwice("automation_enabled", "automation_enabled", false, true);
                                    flipTwice("automation_enabled", "automation_enabled", true, true);
                                    check(scroll() == 0.0 && room() == 0.0, "back at the top once the added results are gone");

                                    // These results end too soon to scroll that far, so the page makes room below them. Back
                                    // returns to the same place, and the room goes away on the way up.
                                    check(tabTo("automation_enabled"), "Tab reaches the assistants switch again");
                                    qreal const switchTop = top("automation_enabled");
                                    key(Qt::Key_Space, QStringLiteral(" "));
                                    pumpMs(600);
                                    qreal const heldAt = scroll();
                                    qreal const madeRoom = room();
                                    check(madeRoom > 0.0 && qAbs(top("automation_enabled") - switchTop) <= 1.0, "room below keeps the switch in place");
                                    auto const longer = ids();
                                    key(Qt::Key_Tab);
                                    key(Qt::Key_Return);
                                    pumpMs(180);
                                    check(!page->property("searching").toBool() && room() == 0.0, "the section has no extra room");
                                    tabMgr->goBack();
                                    pumpMs(300);
                                    check(ids() == longer && qAbs(scroll() - heldAt) <= 1.0 && qAbs(top("automation_enabled") - switchTop) <= 1.0,
                                        "Back keeps the place below the results' own end");
                                    if (flick)
                                        flick->setProperty("contentY", heldAt - madeRoom / 2);
                                    check(qAbs(room() - madeRoom / 2) <= 1.0 && qAbs(scroll() - (heldAt - madeRoom / 2)) <= 1.0, "room shrinks on the way up");
                                    if (flick)
                                        flick->setProperty("contentY", 0.0);
                                    check(room() == 0.0, "no room left at the top");

                                    // The pointer on one switch, the keyboard on another.
                                    // Keep both switches in view after adding per-Space Agent mode.
                                    if (flick && rootWindow->height() < 1120) {
                                        rootWindow->resize(1600, 1120);
                                        pumpMs(160);
                                    }
                                    openSearch(smooth);
                                    openSearch(automationId);
                                    check(tabTo("automation_enabled"), "Tab reaches the assistants switch when on");
                                    flipTwice("automation_space_enabled", "automation_enabled", true, true);
                                    check(tabTo("automation_space_enabled"), "Tab reaches the Automation Space switch");
                                    flipTwice("automation_space_enabled", "automation_space_enabled", false, true);

                                    // With assistants off, the other switches are disabled, so the keyboard can't be on one.
                                    qreal const pointerTop = top("automation_enabled");
                                    clickItemAt(control("automation_enabled"));
                                    pumpMs(600);
                                    check(!config->automationEnabled() && control("automation_space_enabled") && !control("automation_space_enabled")->isEnabled()
                                        && hasKeyboard(page), "a disabled switch leaves the keyboard on the page");
                                    // The results above are gone and the page is at its top, so the switch can only be higher up.
                                    qreal const offTop = top("automation_enabled");
                                    check(qAbs(offTop - std::min(pointerTop, offTop + scroll())) <= 1.0, "place kept as far as the page scrolls");
                                    clickItemAt(control("automation_enabled"));
                                    pumpMs(600);
                                    openSearch(smooth);
                                    openSearch(automationId);
                                    check(tabTo("automation_space_enabled"), "Tab reaches the Automation Space switch when on again");

                                    // Tab, arrows and Back go by the results now shown.
                                    auto const shown = ids();
                                    check(shown.value(page->property("searchHighlight").toInt()) == QStringLiteral("automation_space_enabled"),
                                        "highlight follows its result");
                                    key(Qt::Key_Tab);
                                    auto* spaceArrow = findQuickItem(result("automation_space_enabled"), QStringLiteral("settingsShowInSection"));
                                    check(spaceArrow && spaceArrow->hasActiveFocus(), "Tab goes on to the arrow");
                                    qreal const leftAt = scroll();
                                    key(Qt::Key_Return);
                                    pumpMs(180);
                                    check(!page->property("searching").toBool(), "arrow opens the section");
                                    tabMgr->goBack();
                                    pumpMs(300);
                                    check(searching(automationId) && ids() == shown && qAbs(scroll() - leftAt) <= 1.0, "Back shows the same results and place");

                                    // A change from elsewhere, while typing: the list stays at the top and the field keeps the keyboard.
                                    openSearch(smooth);
                                    check(!result("automation_enabled") && ids() == idsBefore, "a new search leaves no old rows");
                                    if (field)
                                        field->forceActiveFocus();
                                    openSearch(automationId);
                                    check(scroll() == 0.0, "a new search starts at the top");
                                    config->setAutomationEnabled(false);
                                    pumpMs(600);
                                    auto const fewer = ids();
                                    config->setAutomationEnabled(true);
                                    pumpMs(600);
                                    check(ids().size() > fewer.size() && scroll() == 0.0 && field && field->hasActiveFocus()
                                        && page->property("searchHighlight").toInt() == 0, "typing is not disturbed");

                                    // A new Space makes the controls of every Space again; the focused one gets its focus back.
                                    config->setSpaceAutomationTrust(automationId, QStringLiteral("read-only"));
                                    pumpMs(160);
                                    check(tabTo("space_trust_automation"), "Tab reaches a Space's access");
                                    qreal const trustTop = top("space_trust_automation");
                                    QString const extra = tabMgr->createWorkspace(QStringLiteral("Extra"));
                                    pumpMs(600);
                                    check(ids().contains(QStringLiteral("space_trust_") + extra) && control("space_trust_automation")
                                        && hasKeyboard(control("space_trust_automation")) && qAbs(top("space_trust_automation") - trustTop) <= 1.0,
                                        "focus and place survive a new Space");
                                    tabMgr->deleteWorkspace(extra);
                                    pumpMs(160);
                                    // Include the per-Space sharing & Agent mode results and the expanded login
                                    // question. Leave room below the scrolled row while the results
                                    // still extend beyond the viewport at the top.
                                    if (flick)
                                        rootWindow->resize(1600, rootWindow->height() + 1250 - qRound(flick->height()));
                                    pumpMs(600);
                                    editsStay();
                                    reportStep(QStringLiteral("19a.changing-results"), problems.isEmpty(), problems.join(QStringLiteral("; ")));

                                    // The same in a window taller than the results, such as full height at 1440p.
                                    problems.clear();
                                    config->setAutomationEnabled(false);
                                    config->setAutomationSpaceEnabled(true);
                                    if (flick)
                                        rootWindow->resize(1600, rootWindow->height() + 1400 - qRound(flick->height()));
                                    pumpMs(600);
                                    // How far the results reach past the bottom of the view; negative when they end above it.
                                    auto end = [&]() { return flick ? flick->property("ownHeight").toReal() - flick->height() : 0.0; };
                                    check(tabTo("automation_enabled"), "Tab reaches the assistants switch");
                                    check(flick && qAbs(flick->height() - 1400.0) <= 1.0 && scroll() == 0.0 && room() == 0.0, "starts at the top of a 1400 px view");
                                    qreal const tallTop = top("automation_enabled");
                                    auto stays = [&](char const* what) {
                                        if (qAbs(top("automation_enabled") - tallTop) > 1.0)
                                            problems.append(QStringLiteral("%1: moved from %2 to %3").arg(QString::fromLatin1(what)).arg(tallTop).arg(top("automation_enabled")));
                                    };
                                    auto const tallFewer = ids();
                                    key(Qt::Key_Space, QStringLiteral(" "));
                                    pumpMs(600);
                                    auto const tallMore = ids();
                                    qreal const tallAt = scroll();
                                    check(tallMore.size() > tallFewer.size() && end() < 0.0, "more results, still shorter than the view");
                                    check(hasKeyboard(control("automation_enabled")), "the switch keeps the keyboard");
                                    stays("assistants on");

                                    key(Qt::Key_Tab);
                                    key(Qt::Key_Return);
                                    pumpMs(180);
                                    check(!page->property("searching").toBool() && room() == 0.0, "the section has no extra room");
                                    tabMgr->goBack();
                                    pumpMs(300);
                                    check(searching(automationId) && ids() == tallMore && tallAt > 0.0 && qAbs(scroll() - tallAt) <= 1.0, "Back shows the same results and place");
                                    stays("Back");

                                    // Something below getting taller uses up the room and moves nothing.
                                    auto* hint = findQuickItem(page, QStringLiteral("settingsSearchHint"));
                                    qreal const endBefore = end();
                                    if (hint)
                                        hint->setHeight(hint->height() + 20.0);
                                    pumpMs(100);
                                    check(qAbs(end() - endBefore - 20.0) <= 1.0, "the results grow at the bottom");
                                    stays("growing below");

                                    if (flick)
                                        flick->setProperty("contentY", tallAt / 2);
                                    check(qAbs(scroll() - tallAt / 2) <= 1.0 && qAbs(room() - (scroll() - end())) <= 1.0, "room shrinks on the way up");
                                    if (flick)
                                        flick->setProperty("contentY", 0.0);
                                    check(room() == 0.0, "no room left at the top");
                                    if (hint)
                                        hint->resetHeight();
                                    clickItemAt(control("automation_enabled"));
                                    pumpMs(600);
                                    check(ids() == tallFewer && scroll() == 0.0 && room() == 0.0, "assistants off is back at the top");
                                    stays("assistants off");

                                    check(tabTo("automation_enabled"), "Tab reaches the assistants switch again");
                                    flipTwice("automation_enabled", "automation_enabled", false, true);
                                    flipTwice("automation_enabled", "automation_enabled", true, true);
                                    check(scroll() == 0.0 && room() == 0.0, "back at the top once the added results are gone");
                                    editsStay();
                                    rootWindow->resize(1600, 1000);
                                    pumpMs(160);

                                    if (!hadAutomationSpace && hasAutomationSpace())
                                        tabMgr->deleteWorkspace(automationId);
                                    config->setAutomationSpaceEnabled(spaceBefore);
                                    config->setAutomationEnabled(automationBefore);
                                    config->flushPendingWrites();
                                    pumpMs(160);
                                }
                                reportStep(QStringLiteral("19a.changing-results-tall"), problems.isEmpty(), problems.join(QStringLiteral("; ")));

                                // Typing the saved hint letters again clears an earlier error and writes nothing.
                                problems.clear();
                                {
                                    bool const vimBefore = config->vimEnabled();
                                    config->setVimEnabled(true);
                                    config->flushPendingWrites();
                                    QString const letters = config->vimHintChars();
                                    auto retype = [&](QString const& where, std::function<QQuickItem*()> const& root) {
                                        auto* input = findQuickItem(root(), QStringLiteral("settingsControl_vim_hint_chars"));
                                        auto* row = findQuickItem(root(), QStringLiteral("settingsRow_vim_hint_chars"));
                                        if (!input || !row) {
                                            problems.append(where + QStringLiteral(": no Hint characters field"));
                                            return;
                                        }
                                        auto type = [&](QString const& text) {
                                            input->forceActiveFocus();
                                            key(Qt::Key_A, {}, Qt::ControlModifier);
                                            for (QChar const c : text)
                                                key(Qt::Key_A + (c.toLower().unicode() - 'a'), QString(c));
                                            key(Qt::Key_Return);
                                        };
                                        int writes = 0;
                                        auto const file = readTempFile(verifySandboxConfigPath);
                                        auto const changes = QObject::connect(config, &RavelConfig::configChanged, page, [&]() { ++writes; });
                                        type(QStringLiteral("ab"));
                                        bool const refused = !row->property("caption").toString().isEmpty() && config->vimHintChars() == letters;
                                        type(letters);
                                        bool const cleared = row->property("caption").toString().isEmpty() && input->property("text").toString() == letters;
                                        QObject::disconnect(changes);
                                        if (!refused)
                                            problems.append(where + QStringLiteral(": two letters not refused"));
                                        if (!cleared)
                                            problems.append(where + QStringLiteral(": error stays: ") + row->property("caption").toString());
                                        if (writes != 0 || config->hasUnsavedChanges() || file != readTempFile(verifySandboxConfigPath))
                                            problems.append(where + QStringLiteral(": wrote the settings file"));
                                    };
                                    openSearch(QStringLiteral("hint characters"));
                                    retype(QStringLiteral("search"), [&]() { return result("vim_hint_chars"); });
                                    openSearch({});
                                    callPage("navigateTo", QStringLiteral("shortcuts"));
                                    pumpMs(300);
                                    retype(QStringLiteral("section"), [&]() { return findQuickItem(page, QStringLiteral("settingsCategory_shortcuts")); });
                                    tabMgr->goBack();
                                    config->setVimEnabled(vimBefore);
                                    config->flushPendingWrites();
                                    pumpMs(180);
                                }
                                reportStep(QStringLiteral("19a.hint-characters"), problems.isEmpty(), problems.join(QStringLiteral("; ")));

                                // RAV-389: search and the Tabs page show the same middle-click switch, not only an arrow to
                                // it. One click in either flips it once, shows in the other and is saved.
                                problems.clear();
                                {
                                    char const* const id = "tabs_switch_on_middle_click";
                                    auto const query = QStringLiteral("middle click");
                                    bool const before = config->switchOnMiddleClick();
                                    config->setSwitchOnMiddleClick(false);
                                    config->flushPendingWrites();
                                    int flips = 0;
                                    bool last = false;
                                    auto const changes = QObject::connect(config, &RavelConfig::configChanged, page, [&]() {
                                        if (last != config->switchOnMiddleClick()) {
                                            ++flips;
                                            last = config->switchOnMiddleClick();
                                        }
                                    });
                                    auto inTabs = [&](QString const& prefix, char const* row) {
                                        return findQuickItem(findQuickItem(page, QStringLiteral("settingsCategory_tabs")), prefix + QString::fromLatin1(row));
                                    };
                                    auto shows = [&](QQuickItem* sw, bool on) {
                                        return sw && sw->isVisible() && sw->isEnabled() && sw->property("currentValue").toBool() == on;
                                    };
                                    // A second reader of the same file, as after a restart.
                                    auto saved = [&](bool on) {
                                        config->flushPendingWrites();
                                        Ravel::RavelConfig reread(false);
                                        reread.loadFromPaths(verifySandboxConfigPath, config->themeFilePath(), false);
                                        return reread.switchOnMiddleClick() == on && config->switchOnMiddleClick() == on
                                            && readTempFile(verifySandboxConfigPath).contains(QStringLiteral("switch_on_middle_click = %1").arg(on ? QStringLiteral("true") : QStringLiteral("false")));
                                    };

                                    openSearch(query);
                                    QPointer<QQuickItem> const found = control(id);
                                    check(result(id) && result(id)->property("hasEditor").toBool() && shows(found, false), "search shows the switch, off");
                                    clickItemAt(found);
                                    check(flips == 1 && shows(found, true) && saved(true), "one click in search turns it on and saves");
                                    check(searching(query) && found && found == control(id), "the click stays in search");
                                    if (!shotDir84.isEmpty()) {
                                        pumpMs(300);
                                        rootWindow->grabWindow().save(QDir(shotDir84).filePath(QStringLiteral("settings-middle-click-search.png")));
                                    }

                                    openSearch({});
                                    callPage("navigateTo", QStringLiteral("tabs"));
                                    pumpMs(300);
                                    auto const rowPrefix = QStringLiteral("settingsRow_");
                                    auto rowY = [&](char const* row) {
                                        auto* item = inTabs(rowPrefix, row);
                                        return item ? item->mapToItem(page, QPointF(0, 0)).y() : -1.0;
                                    };
                                    check(rowY("tabs_link_open_position") < rowY(id) && rowY(id) < rowY("tabs_inherit_folder"), "place in Opening");
                                    QPointer<QQuickItem> const section = inTabs(QStringLiteral("settingsControl_"), id);
                                    check(shows(section, true), "Tabs shows the change made in search");
                                    clickItemAt(section);
                                    check(flips == 2 && shows(section, false) && saved(false), "one click in Tabs turns it off and saves");

                                    openSearch(query);
                                    check(shows(control(id), false), "search shows the change made in Tabs");
                                    QObject::disconnect(changes);
                                    config->setSwitchOnMiddleClick(before);
                                    config->flushPendingWrites();
                                    openSearch({});
                                    tabMgr->goBack();
                                    pumpMs(180);
                                }
                                reportStep(QStringLiteral("19a.middle-click-switch"), problems.isEmpty(), problems.join(QStringLiteral("; ")));
                            }

                            // Reset hover away from results first.
                            QHoverEvent awayHv(QEvent::HoverMove, QPointF(4.0, 4.0), QPointF(4.0, 4.0), lastHoverPt, Qt::NoModifier);
                            QCoreApplication::sendEvent(rootWindow, &awayHv);
                            lastHoverPt = QPointF(4.0, 4.0);

                            // 1. Search "start" -> 6 results across Tabs and Performance.
                            QStringList const startIds = openSearch(QStringLiteral("start"));
                            QStringList const expectStartIds {
                                QStringLiteral("tabs_start_page_layout"),
                                QStringLiteral("tabs_new_tab_page"),
                                QStringLiteral("tabs_new_tab_url"),
                                QStringLiteral("tabs_start_page_shortcut_labels"),
                                QStringLiteral("tabs_start_page_shortcuts"),
                                QStringLiteral("lifecycle_freeze_after"),
                            };
                            if (startIds != expectStartIds)
                                fail19(QStringLiteral("RAV-84 start ids -> %1").arg(startIds.join(QLatin1Char(','))));

                            QVector<QQuickItem*> startRows;
                            for (QString const& id : expectStartIds)
                                startRows.append(findQuickItem(page, QStringLiteral("settingsSearchResult_") + id));

                            // 2. Bug 1: hovering row 0 highlights ONLY row 0; rows 1..5 unhighlighted.
                            if (startRows.size() == 6 && startRows[0]) {
                                hoverItem(startRows[0]);
                                if (!shotDir84.isEmpty()) {
                                    pumpMs(120);
                                    rootWindow->grabWindow().save(QDir(shotDir84).filePath(QStringLiteral("settings-search-start-hover.png")));
                                }
                                QStringList hoverBad0;
                                for (int i = 0; i < startRows.size(); ++i) {
                                    QQuickItem* r = startRows[i];
                                    int const fi = r ? r->property("flatIndex").toInt() : -99;
                                    bool const kh = r && r->property("keyboardHighlighted").toBool();
                                    qreal const bw = bgBorderWidth(r);
                                    int const alpha = bgColorAlpha(r);
                                    if (fi != i)
                                        hoverBad0.append(QStringLiteral("r%1.fi=%2").arg(i).arg(fi));
                                    if (i == 0) {
                                        if (!(kh && bw > 0.0))
                                            hoverBad0.append(QStringLiteral("r0 not lit(kh=%1 bw=%2)").arg(kh).arg(bw));
                                    } else {
                                        if (kh || bw != 0.0 || alpha != 0)
                                            hoverBad0.append(QStringLiteral("r%1 lit(kh=%2 bw=%3 a=%4)").arg(i).arg(kh).arg(bw).arg(alpha));
                                    }
                                }
                                if (!hoverBad0.isEmpty())
                                    fail19(QStringLiteral("RAV-84 hover row0: %1").arg(hoverBad0.join(QStringLiteral(", "))));

                                // Hover row 5 -> ONLY row 5 lit; rows 0..4 unlit.
                                hoverItem(startRows[5]);
                                QStringList hoverBad5;
                                for (int i = 0; i < startRows.size(); ++i) {
                                    bool const lit = rowVisuallyHighlighted(startRows[i]);
                                    if ((i == 5) != lit)
                                        hoverBad5.append(QStringLiteral("r%1 lit=%2").arg(i).arg(lit));
                                }
                                if (!hoverBad5.isEmpty())
                                    fail19(QStringLiteral("RAV-84 hover row5: %1").arg(hoverBad5.join(QStringLiteral(", "))));

                                // Arrow Up from search field -> ONLY row 4 lit, row 5 under stationary pointer unlit.
                                if (auto* sf = findQuickItem(page, QStringLiteral("settingsSearchField"))) {
                                    sf->forceActiveFocus();
                                    pumpMs(20);
                                    QKeyEvent upPress(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
                                    QKeyEvent upRel(QEvent::KeyRelease, Qt::Key_Up, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &upPress);
                                    QCoreApplication::sendEvent(rootWindow, &upRel);
                                    pumpMs(40);
                                    QStringList arrowBad;
                                    for (int i = 0; i < startRows.size(); ++i) {
                                        bool const kh = startRows[i] && startRows[i]->property("keyboardHighlighted").toBool();
                                        int const alpha = bgColorAlpha(startRows[i]);
                                        if (i == 4) {
                                            if (!kh)
                                                arrowBad.append(QStringLiteral("r4 not kh"));
                                        } else if (kh || alpha != 0) {
                                            arrowBad.append(QStringLiteral("r%1(kh=%2 a=%3)").arg(i).arg(kh).arg(alpha));
                                        }
                                    }
                                    if (!arrowBad.isEmpty())
                                        fail19(QStringLiteral("RAV-84 arrow-up after hover: %1").arg(arrowBad.join(QStringLiteral(", "))));
                                }
                            } else {
                                fail19(QStringLiteral("RAV-84 missing start search result rows"));
                            }

                            // 3. Bug 3: no dot-separated internal key in any visible result text across
                            // "start", "close", and "window.glass"; plain section names & values shown.
                            QRegularExpression const internalKeyRe(QStringLiteral("\\b[a-z][a-z0-9_]*\\.[a-z][a-z0-9_.]*\\b"));
                            for (QString const& q : { QStringLiteral("start"), QStringLiteral("close"), QStringLiteral("window.glass") }) {
                                QStringList const qIds = openSearch(q);
                                for (QString const& id : qIds) {
                                    auto* r = findQuickItem(page, QStringLiteral("settingsSearchResult_") + id);
                                    if (!r)
                                        continue;
                                    for (QString const& txt : collectVisibleTexts(r)) {
                                        if (internalKeyRe.match(txt).hasMatch())
                                            fail19(QStringLiteral("RAV-84 key leak query='%1' id=%2 text='%3'").arg(q, id, txt));
                                    }
                                }
                            }
                            openSearch(QStringLiteral("start"));
                            if (auto* r0 = findQuickItem(page, QStringLiteral("settingsSearchResult_tabs_start_page_layout"))) {
                                QString const joined = collectVisibleTexts(r0).join(QStringLiteral(" | "));
                                if (!joined.contains(QStringLiteral("Start page"))
                                    || !joined.contains(QStringLiteral("Search, shortcuts and recently closed"))) {
                                    fail19(QStringLiteral("RAV-84 row0 plain text='%1'").arg(joined));
                                }
                            }
                            if (auto* r5 = findQuickItem(page, QStringLiteral("settingsSearchResult_lifecycle_freeze_after"))) {
                                QString const joined = collectVisibleTexts(r5).join(QStringLiteral(" | "));
                                if (!joined.contains(QStringLiteral("Defaults"))
                                    || !joined.contains(QStringLiteral("5 minutes"))
                                    || joined.contains(QStringLiteral("5m"))
                                    || joined.contains(QStringLiteral("lifecycle.freeze_after"))) {
                                    fail19(QStringLiteral("RAV-84 row5 plain text='%1'").arg(joined));
                                }
                            }

                            // 4. Bug 2: click row 0 (Tabs dropdown) and row 5 (Performance dropdown),
                            // same-page repeat, arrow+Enter, hidden conditional child row, and multi-page matrix.
                            clickSearchRow(findQuickItem(page, QStringLiteral("settingsSearchResult_tabs_start_page_layout")));
                            if (verifyLanded(QStringLiteral("start-row0-tabs"), QStringLiteral("tabs"),
                                             QStringLiteral("tabs_start_page_layout"), QStringLiteral("settingsControl_tabs_start_page_layout"))
                                && !shotDir84.isEmpty()) {
                                pumpMs(120);
                                rootWindow->grabWindow().save(QDir(shotDir84).filePath(QStringLiteral("settings-search-start-landed-tabs.png")));
                            }

                            openSearch(QStringLiteral("middle click"));
                            clickSearchRow(findQuickItem(page, QStringLiteral("settingsSearchResult_tabs_switch_on_middle_click")));
                            if (verifyLanded(QStringLiteral("middle-click-tabs"), QStringLiteral("tabs"),
                                             QStringLiteral("tabs_switch_on_middle_click"), QStringLiteral("settingsControl_tabs_switch_on_middle_click"))
                                && !shotDir84.isEmpty()) {
                                pumpMs(120);
                                rootWindow->grabWindow().save(QDir(shotDir84).filePath(QStringLiteral("settings-middle-click.png")));
                            }

                            openSearch(QStringLiteral("start"));
                            clickSearchRow(findQuickItem(page, QStringLiteral("settingsSearchResult_lifecycle_freeze_after")));
                            if (verifyLanded(QStringLiteral("start-row5-perf"), QStringLiteral("performance"),
                                             QStringLiteral("lifecycle_freeze_after"), QStringLiteral("settingsControl_lifecycle_freeze_after"))
                                && !shotDir84.isEmpty()) {
                                pumpMs(120);
                                rootWindow->grabWindow().save(QDir(shotDir84).filePath(QStringLiteral("settings-search-start-landed-perf.png")));
                            }

                            // Same-page repeat click on performance#lifecycle-freeze-after.
                            openSearch(QStringLiteral("start"));
                            clickSearchRow(findQuickItem(page, QStringLiteral("settingsSearchResult_lifecycle_freeze_after")));
                            verifyLanded(QStringLiteral("start-row5-repeat"), QStringLiteral("performance"),
                                         QStringLiteral("lifecycle_freeze_after"), QStringLiteral("settingsControl_lifecycle_freeze_after"));

                            // Arrow Down x5 + Enter in search field.
                            // Move pointer off the results so opening search starts cleanly at row 0.
                            {
                                QHoverEvent awayArrow(QEvent::HoverMove, QPointF(4.0, 4.0), QPointF(4.0, 4.0), lastHoverPt, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &awayArrow);
                                lastHoverPt = QPointF(4.0, 4.0);
                            }
                            openSearch(QStringLiteral("start"));
                            if (auto* sf = findQuickItem(page, QStringLiteral("settingsSearchField"))) {
                                sf->forceActiveFocus();
                                pumpMs(20);
                                for (int k = 0; k < 5; ++k) {
                                    QKeyEvent downPress(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
                                    QKeyEvent downRel(QEvent::KeyRelease, Qt::Key_Down, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &downPress);
                                    QCoreApplication::sendEvent(rootWindow, &downRel);
                                }
                                pumpMs(30);
                                QKeyEvent retPress(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                                QKeyEvent retRel(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &retPress);
                                QCoreApplication::sendEvent(rootWindow, &retRel);
                            }
                            verifyLanded(QStringLiteral("start-arrow-enter-perf"), QStringLiteral("performance"),
                                         QStringLiteral("lifecycle_freeze_after"), QStringLiteral("settingsControl_lifecycle_freeze_after"));

                            // Hidden conditional child row: tabs_new_tab_url while newTabPage == "start-page".
                            openSearch(QStringLiteral("start"));
                            clickSearchRow(findQuickItem(page, QStringLiteral("settingsSearchResult_tabs_new_tab_url")));
                            verifyLanded(QStringLiteral("start-hidden-child"), QStringLiteral("tabs"),
                                         QStringLiteral("tabs_new_tab_page"), QStringLiteral("settingsControl_tabs_new_tab_page"));
                            if (config->newTabPage() != QStringLiteral("start-page"))
                                fail19(QStringLiteral("RAV-84 hidden child changed newTabPage to '%1'").arg(config->newTabPage()));

                            // Multi-page click matrix covering every page, card, dropdown, slider, block, chips, input, sub-page.
                            struct JumpCase {
                                char const* query;
                                char const* resultId;
                                char const* route;
                                char const* targetId;
                                char const* focusObj;
                            };
                            JumpCase const matrix[] = {
                                { "search engine", "search_engine", "general", "search_engine", "settingsControl_search_engine" },
                                { "glass opacity", "theme_glass_opacity", "appearance", "theme_glass_opacity", "settingsControl_theme_glass_opacity" },
                                { "app icon", "appearance_app_icon", "appearance", "appearance_app_icon", "settingsControl_appearance_app_icon" },
                                { "password manager", "credentials_provider", "passwords", "credentials_provider", "settingsControl_credentials_provider" },
                                { "allowed sites", "privacy_allowed_sites", "privacy", "privacy_allowed_sites", "settingsControl_privacy_allowed_sites" },
                                { "enable site boosts", "boosts_enabled", "boosts", "boosts_enabled", "settingsControl_boosts_enabled" },
                                { "playing media", "media_playing_elsewhere", "media", "media_playing_elsewhere", "settingsControl_media_playing_elsewhere" },
                                { "fallback browser", "fallback_browser", "fallback", "fallback_browser", "settingsControl_fallback_browser" },
                                { "enable right-click actions", "actions_enabled", "shortcuts", "actions_enabled", "settingsControl_actions_enabled" },
                                { "allow local scripts", "automation_enabled", "automation", "automation_enabled", "settingsControl_automation_enabled" },
                                { "test a link", "rules_test", "rules", "rules_test", "settingsRulesTestInput" },
                                { "open-source licenses", "about_licenses", "about", "about_licenses", "settingsRow_about_licenses" },
                                { "ladybird", "license_ladybird", "about/licenses", "license_ladybird", "settingsRow_license_ladybird" },
                            };
                            for (auto const& mc : matrix) {
                                openSearch(QString::fromLatin1(mc.query));
                                auto* resItem = findQuickItem(page, QStringLiteral("settingsSearchResult_") + QString::fromLatin1(mc.resultId));
                                if (!resItem) {
                                    fail19(QStringLiteral("RAV-84 matrix missing result '%1' for '%2'")
                                               .arg(QString::fromLatin1(mc.resultId), QString::fromLatin1(mc.query)));
                                    continue;
                                }
                                clickSearchRow(resItem);
                                verifyLanded(QString::fromLatin1(mc.resultId),
                                             QString::fromLatin1(mc.route),
                                             QString::fromLatin1(mc.targetId),
                                             QString::fromLatin1(mc.focusObj));
                            }

                            // 5. RAV-84 round-2 review checks:
                            //    (a) Hidden child hint on Website address when Start page is selected.
                            openSearch(QStringLiteral("start"));
                            if (auto* urlRow = findQuickItem(page, QStringLiteral("settingsSearchResult_tabs_new_tab_url"))) {
                                QString const joined = collectVisibleTexts(urlRow).join(QStringLiteral(" | "));
                                if (!joined.contains(QStringLiteral("Shown when New tabs open is A website")))
                                    fail19(QStringLiteral("RAV-84 missing hidden-child hint on tabs_new_tab_url: '%1'").arg(joined));
                            }

                            //    (b) Fallback browser value never shows a .desktop file name (Must-Fix #2).
                            {
                                QString const origFb = config->fallbackBrowser();
                                config->setFallbackBrowser(QStringLiteral("org.mozilla.firefox.desktop"));
                                config->flushPendingWrites();
                                openSearch(QStringLiteral("fallback"));
                                if (auto* fbRow = findQuickItem(page, QStringLiteral("settingsSearchResult_fallback_browser"))) {
                                    QString const joined = collectVisibleTexts(fbRow).join(QStringLiteral(" | "));
                                    if (joined.contains(QStringLiteral(".desktop"), Qt::CaseInsensitive))
                                        fail19(QStringLiteral("RAV-84 fallback_browser leaked .desktop: '%1'").arg(joined));
                                }
                                config->setFallbackBrowser(origFb);
                                config->flushPendingWrites();
                            }

                            //    (c) Sleep level values show plain durations, never raw "2h" (Must-Fix #3).
                            {
                                QRegularExpression const rawDurRe(QStringLiteral("(^|\\s)\\d+[smhd]$"));
                                openSearch(QStringLiteral("sleep"));
                                for (QString const& id : callPage("searchResultIds").toStringList()) {
                                    auto* sr = findQuickItem(page, QStringLiteral("settingsSearchResult_") + id);
                                    if (!sr)
                                        continue;
                                    for (auto const& text : collectVisibleTexts(sr)) {
                                        if (rawDurRe.match(text.trimmed()).hasMatch())
                                            fail19(QStringLiteral("RAV-84 raw duration in sleep result %1: '%2'").arg(id, text));
                                    }
                                }
                            }

                            //    (d) Scroll under stationary pointer does not steal keyboard highlight (Nit #1).
                            {
                                QStringList const tabIds = openSearch(QStringLiteral("tab"));
                                auto* flickScroll = findQuickItem(page, QStringLiteral("settingsContentFlickable"));
                                if (tabIds.size() >= 10 && flickScroll) {
                                    if (auto* firstRow = findQuickItem(page, QStringLiteral("settingsSearchResult_") + tabIds.first()))
                                        hoverItem(firstRow);
                                    if (auto* sf = findQuickItem(page, QStringLiteral("settingsSearchField"))) {
                                        sf->forceActiveFocus();
                                        pumpMs(20);
                                        bool scrolled = false;
                                        int expectedIdx = 0;
                                        QStringList stealBad;
                                        int const limit = std::min<int>(int(tabIds.size()) - 1, 35);
                                        for (int k = 1; k <= limit; ++k) {
                                            QKeyEvent downPress(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
                                            QKeyEvent downRel(QEvent::KeyRelease, Qt::Key_Down, Qt::NoModifier);
                                            QCoreApplication::sendEvent(rootWindow, &downPress);
                                            QCoreApplication::sendEvent(rootWindow, &downRel);
                                            pumpMs(30);
                                            expectedIdx = k;
                                            int const actual = page->property("searchHighlight").toInt();
                                            if (actual != expectedIdx)
                                                stealBad.append(QStringLiteral("step%1 got=%2").arg(k).arg(actual));
                                            if (flickScroll->property("contentY").toReal() > 20.0) {
                                                scrolled = true;
                                                break;
                                            }
                                        }
                                        if (!scrolled || !stealBad.isEmpty())
                                            fail19(QStringLiteral("RAV-84 scroll-hover scrolled=%1 bad=[%2]")
                                                       .arg(scrolled).arg(stealBad.join(QStringLiteral(", "))));
                                    }
                                }
                            }

                            //    (e) RAV-580 M7: Automation OFF hides per-Space Automation rows from search
                            //        while keeping master automation_enabled and space_logins_* searchable;
                            //        turning Automation ON restores per-Space rows and H2 gates Agent mode
                            //        to Automation Space only (never Personal Space).
                            {
                                config->setAutomationEnabled(false);
                                config->flushPendingWrites();
                                pumpMs(60);
                                QStringList const accIdsOff = openSearch(QStringLiteral("access"));
                                QStringList const webIdsOff = openSearch(QStringLiteral("public websites"));
                                QStringList const domIdsOff = openSearch(QStringLiteral("allowed websites"));
                                QStringList const signOutOff = openSearch(QStringLiteral("sign out agents"));
                                QStringList const loginsOff = openSearch(QStringLiteral("logins"));
                                QStringList const masterOff = openSearch(QStringLiteral("local scripts"));
                                auto hasPrefix = [](QStringList const& list, QString const& prefix) {
                                    for (QString const& id : list) {
                                        if (id.startsWith(prefix))
                                            return true;
                                    }
                                    return false;
                                };
                                if (hasPrefix(accIdsOff, QStringLiteral("space_trust_"))
                                    || hasPrefix(webIdsOff, QStringLiteral("space_public_web_"))
                                    || hasPrefix(domIdsOff, QStringLiteral("space_domains_"))
                                    || hasPrefix(signOutOff, QStringLiteral("space_sign_out_"))) {
                                    fail19(QStringLiteral("RAV-580 M7 leaked Automation rows while OFF (acc=%1 web=%2 dom=%3 so=%4)")
                                               .arg(accIdsOff.join(QLatin1Char(',')), webIdsOff.join(QLatin1Char(',')),
                                                    domIdsOff.join(QLatin1Char(',')), signOutOff.join(QLatin1Char(','))));
                                }
                                if (!hasPrefix(loginsOff, QStringLiteral("space_logins_"))
                                    || !masterOff.contains(QStringLiteral("automation_enabled"))) {
                                    fail19(QStringLiteral("RAV-580 M7 hid logins or master toggle while OFF (logins=%1 master=%2)")
                                               .arg(loginsOff.join(QLatin1Char(',')), masterOff.join(QLatin1Char(','))));
                                }

                                // Turn Automation ON and verify H2: Agent mode searchable for Automation Space only
                                config->setAutomationEnabled(true);
                                config->setAutomationSpaceEnabled(true);
                                tabMgr->ensureAutomationSpace();
                                config->setSpaceAutomationTrust(QStringLiteral("default"), QStringLiteral("read-only"));
                                config->flushPendingWrites();
                                pumpMs(80);
                                QStringList const modeIdsOn = openSearch(QStringLiteral("agent mode"));
                                if (!modeIdsOn.contains(QStringLiteral("space_agent_mode_automation"))
                                    || modeIdsOn.contains(QStringLiteral("space_agent_mode_default"))) {
                                    fail19(QStringLiteral("RAV-580 H2 wrong agent mode search results: '%1'")
                                               .arg(modeIdsOn.join(QLatin1Char(','))));
                                }
                                config->setSpaceAutomationTrust(QStringLiteral("default"), QStringLiteral("off"));
                                config->setAutomationEnabled(false);
                                config->flushPendingWrites();
                                pumpMs(60);
                            }

                            //    (f) Every-entry sweep (Must-Fix #4a): walk every static entry (except kind:where)
                            //        plus live expandTemplates() with Automation OFF, then repeat Space entries with ON.
                            {
                                config->setMotionMode(QStringLiteral("reduced"));
                                config->setAutomationEnabled(false);
                                config->flushPendingWrites();
                                pumpMs(60);

                                auto runSweepEntry = [&](QVariantMap const& entry, bool automationOn) -> QString {
                                    QString const id = entry.value(QStringLiteral("id")).toString();
                                    QString const pg = entry.value(QStringLiteral("page")).toString();
                                    QString const sub = entry.value(QStringLiteral("sub")).toString();
                                    QString const expectedPath = sub.isEmpty() ? pg : (pg + QLatin1Char('/') + sub);
                                    if (auto* sf = findQuickItem(page, QStringLiteral("settingsSearchField")))
                                        sf->forceActiveFocus();
                                    QVariant okVar;
                                    QMetaObject::invokeMethod(page, "jumpToSearchEntry",
                                                              Q_RETURN_ARG(QVariant, okVar),
                                                              Q_ARG(QVariant, QVariant(entry)));
                                    bool const arrived = pumpUntil([&]() {
                                        return page->property("currentPath").toString() == expectedPath
                                            && !page->property("searching").toBool()
                                            && page->property("_pendingJump").isNull();
                                    }, 1200);
                                    pumpMs(30);
                                    auto* landed = qobject_cast<QQuickItem*>(page->property("lastLandedRow").value<QObject*>());
                                    bool const vis = landed && landed->isVisible() && landed->height() > 0.0;
                                    bool const lit = landed && hasEnclosingHighlight(landed);
                                    QQuickItem* af = rootWindow->activeFocusItem();
                                    QQuickItem* sf = findQuickItem(page, QStringLiteral("settingsSearchField"));
                                    bool const focused = af && af != sf;
                                    if (!(okVar.toBool() && arrived && vis && lit && focused)) {
                                        return QStringLiteral("%1(ok=%2 arr=%3 vis=%4 lit=%5 foc=%6 path=%7)")
                                            .arg(id)
                                            .arg(okVar.toBool())
                                            .arg(arrived)
                                            .arg(vis)
                                            .arg(lit)
                                            .arg(focused)
                                            .arg(page->property("currentPath").toString());
                                    }
                                    if (automationOn && id.startsWith(QStringLiteral("space_trust_"))) {
                                        if (landed->objectName() != QStringLiteral("settingsRow_") + id)
                                            return QStringLiteral("%1(autoOn landed=%2)").arg(id, landed->objectName());
                                    }
                                    if (automationOn && id.startsWith(QStringLiteral("space_public_web_"))) {
                                        if (!landed->objectName().startsWith(QStringLiteral("settingsRow_space_")))
                                            return QStringLiteral("%1(autoOn landed=%2)").arg(id, landed->objectName());
                                    }
                                    return QString();
                                };

                                QVariantList const allEntriesOff = callPage("allSearchableEntries").toList();
                                QStringList sweepBad;
                                int spaceCountOff = 0;
                                for (QVariant const& v : allEntriesOff) {
                                    QVariantMap const e = v.toMap();
                                    if (e.value(QStringLiteral("id")).toString().startsWith(QStringLiteral("space_")))
                                        ++spaceCountOff;
                                    QString const err = runSweepEntry(e, false);
                                    if (!err.isEmpty())
                                        sweepBad.append(err);
                                }
                                if (spaceCountOff == 0)
                                    sweepBad.append(QStringLiteral("no live space_logins_* entries in OFF sweep"));

                                config->setAutomationEnabled(true);
                                config->flushPendingWrites();
                                pumpMs(60);
                                QVariantList const allEntriesOn = callPage("allSearchableEntries").toList();
                                int spaceCountOn = 0;
                                for (QVariant const& v : allEntriesOn) {
                                    QVariantMap const e = v.toMap();
                                    if (!e.value(QStringLiteral("id")).toString().startsWith(QStringLiteral("space_")))
                                        continue;
                                    ++spaceCountOn;
                                    QString const err = runSweepEntry(e, true);
                                    if (!err.isEmpty())
                                        sweepBad.append(err);
                                }
                                if (spaceCountOn <= spaceCountOff)
                                    sweepBad.append(QStringLiteral("automation ON did not expose space automation rows"));
                                std::cout << "  step19: RAV-84 sweep checked " << allEntriesOff.size() << " entries (space off="
                                          << spaceCountOff << " on=" << spaceCountOn << ")\n";
                                if (!sweepBad.isEmpty())
                                    fail19(QStringLiteral("RAV-84 sweep failed: %1").arg(sweepBad.mid(0, 12).join(QStringLiteral(", "))));
                                config->setMotionMode(QStringLiteral("full"));
                                config->flushPendingWrites();
                            }

                            //    (g) Light-mode review screenshots (Nit #7).
                            if (!shotDir84.isEmpty()) {
                                openSearch(QStringLiteral("smooth"));
                                rootWindow->grabWindow().save(QDir(shotDir84).filePath(QStringLiteral("settings-search-smooth-dark.png")));
                                config->setThemeMode(QStringLiteral("light"));
                                config->flushPendingWrites();
                                pumpMs(120);
                                QHoverEvent awayLt(QEvent::HoverMove, QPointF(4.0, 4.0), QPointF(4.0, 4.0), lastHoverPt, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &awayLt);
                                lastHoverPt = QPointF(4.0, 4.0);
                                openSearch(QStringLiteral("start"));
                                if (auto* r0 = findQuickItem(page, QStringLiteral("settingsSearchResult_tabs_start_page_layout")))
                                    hoverItem(r0);
                                pumpMs(120);
                                rootWindow->grabWindow().save(QDir(shotDir84).filePath(QStringLiteral("settings-search-start-hover-light.png")));
                                clickSearchRow(findQuickItem(page, QStringLiteral("settingsSearchResult_lifecycle_freeze_after")));
                                pumpMs(320);
                                rootWindow->grabWindow().save(QDir(shotDir84).filePath(QStringLiteral("settings-search-start-landed-perf-light.png")));
                                config->setThemeMode(QStringLiteral("dark"));
                                config->flushPendingWrites();
                                pumpMs(80);
                            }

                            config->setNewTabPage(origNewTabPage);
                            config->setStartPageLayout(origStartPageLayout);
                            config->setLifecycleFreezeAfter(origFreezeAfter);
                            config->flushPendingWrites();
                            QMetaObject::invokeMethod(page, "selectCategory", Q_ARG(QVariant, QStringLiteral("general")));
                            settleOn(QStringLiteral("general"));
                        }

                        // (i) Review screenshots for the search states.
                        QString const shotDir = qEnvironmentVariable("RAVEL_SETTINGS_SHOT_DIR");
                        if (!shotDir.isEmpty()) {
                            QMetaObject::invokeMethod(page, "selectCategory", Q_ARG(QVariant, QStringLiteral("general")));
                            settleOn(QStringLiteral("general"));
                            QMetaObject::invokeMethod(page, "focusSearch");
                            QMetaObject::invokeMethod(page, "setSearchText", Q_ARG(QVariant, QStringLiteral("close")));
                            pumpMs(400);
                            rootWindow->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("settings-search-close.png")));
                            callPage("activateResult", 0);
                            pumpMs(450);
                            rootWindow->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("settings-search-jump.png")));
                        }
                    }
                    config->resetCategory(QStringLiteral("automation"));
                    config->flushPendingWrites();
                    tabMgr->closeTab(searchTab);
                    rootWindow->resize(step19OrigSize);
                    pumpMs(60);
                    reportStep(QStringLiteral("19.rav51-search"), step19Fail.isEmpty(), step19Fail.join(QStringLiteral("; ")));
                }

                // ---- Step 20: RAV-51 cards, rows, medium rail, narrow list, light mode ----
                if (tabMgr) {
                    QSize const step20OrigSize = rootWindow->size();
                    rootWindow->resize(1600, 1000);
                    config->setChromeMode(QStringLiteral("sidebar"));
                    config->setThemeMode(QStringLiteral("dark"));
                    config->setMotionMode(QStringLiteral("full"));
                    config->setDensity(QStringLiteral("default"));
                    config->setAutomationEnabled(true);
                    config->flushPendingWrites();
                    pumpMs(60);
                    QStringList step20Fail;
                    auto fail20 = [&](QString const& why) { step20Fail.append(why); };
                    QStringList const slugs20 = Ravel::TabManager::settingsPageSlugs();
                    int const cardTab = tabMgr->createTab(QStringLiteral("ravel://settings/general"), true);
                    QQuickItem* page = nullptr;
                    pumpUntil([&]() {
                        page = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(cardTab));
                        return page && page->isVisible();
                    }, 800);
                    pumpMs(60);
                    auto goTo = [&](QString const& route) {
                        tabMgr->settingsNavigate(cardTab, route);
                        pumpUntil([&]() { return page && page->property("currentPath").toString() == route; }, 800);
                        pumpMs(120);
                    };
                    auto activeLoaderItem = [&](QString const& route) -> QQuickItem* {
                        return page ? findQuickItem(page, QStringLiteral("settingsCategory_") + route.section(QLatin1Char('/'), -1)) : nullptr;
                    };
                    // Row metrics on every page at one density: min height, 26 px controls, full-width
                    // dividers, regular-weight labels.
                    auto checkRows = [&](QString const& density, qreal minH, qreal controlH, bool full) {
                        config->setDensity(density);
                        config->flushPendingWrites();
                        pumpMs(80);
                        int rowsChecked = 0;
                        QStringList bad;
                        for (QString const& slug : slugs20) {
                            goTo(slug);
                            QQuickItem* cat = activeLoaderItem(slug);
                            if (!cat) {
                                bad.append(slug + QStringLiteral(" not loaded"));
                                continue;
                            }
                            for (QQuickItem* row : findAllQuickItems(cat, QStringLiteral("settingsRow_"))) {
                                if (!row->isVisible() || !row->property("rowEnabled").isValid())
                                    continue; // not a SettingsRow
                                ++rowsChecked;
                                if (row->height() + 0.5 < minH)
                                    bad.append(QStringLiteral("%1 h=%2").arg(row->objectName()).arg(row->height()));
                                if (!full)
                                    continue;
                                if (auto* label = findQuickItem(row, QStringLiteral("settingsRowLabel"))) {
                                    QFont const f = label->property("font").value<QFont>();
                                    if (f.weight() != QFont::Normal)
                                        bad.append(QStringLiteral("%1 weight=%2").arg(row->objectName()).arg(int(f.weight())));
                                }
                                QQuickItem* divider = nullptr;
                                for (QQuickItem* ch : row->childItems()) {
                                    if (ch->objectName() == QStringLiteral("settingsRowDivider"))
                                        divider = ch;
                                }
                                if (divider && divider->isVisible() && std::abs(divider->width() - (row->width() - 2.0)) > 0.6)
                                    bad.append(QStringLiteral("%1 divider=%2/%3").arg(row->objectName()).arg(divider->width()).arg(row->width()));
                            }
                            for (QQuickItem* ctl : findAllQuickItems(cat, QStringLiteral("settingsControl_"))) {
                                if (!ctl->isVisible())
                                    continue;
                                bool const isDropdown = ctl->property("displayLabel").isValid();
                                bool const isSegmented = ctl->property("degradedToDropdown").isValid();
                                if ((isDropdown || isSegmented) && std::abs(ctl->height() - controlH) > 0.6)
                                    bad.append(QStringLiteral("%1 controlH=%2").arg(ctl->objectName()).arg(ctl->height()));
                            }
                        }
                        if (!bad.isEmpty())
                            fail20(QStringLiteral("%1 rows: %2").arg(density, bad.mid(0, 8).join(QStringLiteral(", "))));
                        std::cout << "  step20: " << density.toStdString() << " " << rowsChecked << " rows checked\n";
                    };
                    checkRows(QStringLiteral("default"), 44.0, 26.0, true);
                    checkRows(QStringLiteral("compact"), 40.0, 24.0, false);
                    checkRows(QStringLiteral("comfortable"), 48.0, 28.0, false);
                    config->setDensity(QStringLiteral("default"));
                    config->flushPendingWrites();
                    pumpMs(60);

                    // Cards: dark fill alpha 0.045, no clip.
                    goTo(QStringLiteral("appearance"));
                    auto cardAlpha = [&]() -> qreal {
                        auto* surf = findQuickItem(activeLoaderItem(QStringLiteral("appearance")), QStringLiteral("settingsCardSurface"));
                        return surf ? surf->property("color").value<QColor>().alphaF() : -1.0;
                    };
                    {
                        auto* surf = findQuickItem(activeLoaderItem(QStringLiteral("appearance")), QStringLiteral("settingsCardSurface"));
                        if (!surf || surf->clip())
                            fail20(QStringLiteral("card surface missing or clipping"));
                    }
                    qreal const darkAlpha = cardAlpha();
                    if (std::abs(darkAlpha - 0.045) > 0.004)
                        fail20(QStringLiteral("dark card alpha %1").arg(darkAlpha));

                    // Medium (700 px): 52 px rail, one tile per page, no labels.
                    {
                        qreal const sidebarW = rootWindow->width() - page->width();
                        rootWindow->resize(int(sidebarW + 700), 1000);
                        pumpMs(160);
                        auto* rail = findQuickItem(page, QStringLiteral("settingsRail"));
                        int tiles = 0;
                        int labels = 0;
                        for (QString const& slug : slugs20) {
                            auto* tile = findQuickItem(page, QStringLiteral("settingsRailTile_") + slug);
                            auto* label = findQuickItem(page, QStringLiteral("settingsRailLabel_") + slug);
                            if (tile && tile->isVisible())
                                ++tiles;
                            if (label && label->isVisible())
                                ++labels;
                        }
                        bool const mediumOk = page->property("layoutMode").toString() == QStringLiteral("medium")
                            && rail && rail->isVisible() && std::abs(rail->width() - 52.0) < 0.6
                            && tiles == slugs20.size() && labels == 0;
                        if (!mediumOk)
                            fail20(QStringLiteral("medium rail mode=%1 w=%2 tiles=%3 labels=%4 (page w=%5)")
                                       .arg(page->property("layoutMode").toString()).arg(rail ? rail->width() : -1)
                                       .arg(tiles).arg(labels).arg(page->width()));
                        rootWindow->resize(1600, 1000);
                        pumpMs(80);
                    }

                    // Narrow (420 px): a fresh Settings tab opens on the page list; picking Tabs pushes it;
                    // Back returns to the list.
                    QString const shotDir = qEnvironmentVariable("RAVEL_SETTINGS_SHOT_DIR");
                    auto shootPage = [&](QQuickItem* p, QString const& name) {
                        if (shotDir.isEmpty() || !p)
                            return;
                        QDir().mkpath(shotDir);
                        QImage const img = rootWindow->grabWindow();
                        QPointF const tl = p->mapToScene(QPointF(0, 0));
                        qreal const dpr = img.devicePixelRatio() > 0 ? img.devicePixelRatio() : 1.0;
                        QRect const r(int(tl.x() * dpr), int(tl.y() * dpr), int(p->width() * dpr), int(p->height() * dpr));
                        img.copy(r).save(QDir(shotDir).filePath(name));
                    };
                    {
                        int const listTab = tabMgr->createTab(QStringLiteral("ravel://settings"), true);
                        QQuickItem* lp = nullptr;
                        pumpUntil([&]() {
                            lp = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(listTab));
                            return lp && lp->isVisible();
                        }, 800);
                        qreal const sidebarW = rootWindow->width() - (lp ? lp->width() : 0);
                        rootWindow->resize(int(sidebarW + 420), 760);
                        pumpMs(200);
                        auto* list = lp ? findQuickItem(lp, QStringLiteral("settingsNarrowList")) : nullptr;
                        auto* pillBar = lp ? findQuickItem(lp, QStringLiteral("settingsNarrowPillBar")) : nullptr;
                        auto* hdrTitle = lp ? findQuickItem(lp, QStringLiteral("settingsHeaderTitle")) : nullptr;
                        bool const listShown = lp && lp->property("layoutMode").toString() == QStringLiteral("narrow")
                            && list && list->isVisible() && !pillBar
                            && hdrTitle && hdrTitle->property("text").toString() == QStringLiteral("Settings");
                        int listItems = 0;
                        for (QString const& slug : slugs20) {
                            auto* it = lp ? findQuickItem(lp, QStringLiteral("settingsListItem_") + slug) : nullptr;
                            if (it && it->isVisible())
                                ++listItems;
                        }
                        shootPage(lp, QStringLiteral("settings-narrow-list.png"));
                        int const histBefore = tabMgr->settingsHistoryLength(listTab);
                        bool picked = false;
                        if (auto* tabsItem = lp ? findQuickItem(lp, QStringLiteral("settingsListItem_tabs")) : nullptr) {
                            clickItem(tabsItem, 300);
                            picked = lp->property("activeCategory").toString() == QStringLiteral("tabs")
                                && !lp->property("showingNarrowList").toBool()
                                && tabMgr->settingsHistoryLength(listTab) == histBefore + 1
                                && hdrTitle && hdrTitle->property("text").toString() == QStringLiteral("Tabs");
                        }
                        shootPage(lp, QStringLiteral("settings-narrow-tabs.png"));
                        bool backToList = false;
                        if (auto* hb = lp ? findQuickItem(lp, QStringLiteral("settingsHeaderBack")) : nullptr) {
                            bool const active = hb->property("active").toBool();
                            // The sidebar / Alt+Left path must return to the list too, like the header.
                            bool const sidebarActive = tabMgr->activeTabId() == listTab && tabMgr->activeCanGoBack();
                            int const idxBeforeBack = tabMgr->settingsHistoryIndex(listTab);
                            tabMgr->goBack();
                            pumpMs(300);
                            backToList = active && sidebarActive && lp->property("showingNarrowList").toBool()
                                && tabMgr->settingsHistoryIndex(listTab) == idxBeforeBack
                                && list && list->isVisible()
                                && hdrTitle && hdrTitle->property("text").toString() == QStringLiteral("Settings");
                        }
                        if (!(listShown && listItems == slugs20.size() && picked && backToList))
                            fail20(QStringLiteral("narrow list shown=%1 items=%2/%3 picked=%4 backToList=%5")
                                       .arg(listShown).arg(listItems).arg(slugs20.size()).arg(picked).arg(backToList));

                        // 280 px floor: nothing overflows horizontally on any page.
                        rootWindow->resize(int(sidebarW + 280), 760);
                        pumpMs(120);
                        QStringList overflow;
                        for (QString const& slug : slugs20) {
                            tabMgr->settingsNavigate(listTab, slug);
                            pumpUntil([&]() { return lp->property("currentPath").toString() == slug; }, 800);
                            pumpMs(120);
                            qreal const pw = lp->width();
                            QVector<QQuickItem*> items = findAllQuickItems(lp, QStringLiteral("settingsRow_"));
                            items += findAllQuickItems(lp, QStringLiteral("settingsControl_"));
                            for (QQuickItem* item : items) {
                                if (!item->isVisible())
                                    continue;
                                QPointF const tl = item->mapToItem(lp, QPointF(0, 0));
                                if (tl.x() < -1.0 || tl.x() + item->width() > pw + 1.5) {
                                    overflow.append(slug + QLatin1Char('/') + item->objectName());
                                    break;
                                }
                            }
                        }
                        if (!overflow.isEmpty())
                            fail20(QStringLiteral("overflow at 280: %1").arg(overflow.join(QStringLiteral(", "))));
                        tabMgr->closeTab(listTab);
                        rootWindow->resize(1600, 1000);
                        pumpMs(80);
                    }

                    // Light mode: same structure, card fill uses the light alpha.
                    tabMgr->activateTab(cardTab);
                    goTo(QStringLiteral("appearance"));
                    config->setThemeMode(QStringLiteral("light"));
                    config->flushPendingWrites();
                    pumpMs(200);
                    qreal const lightAlpha = cardAlpha();
                    if (std::abs(lightAlpha - 0.03) > 0.004)
                        fail20(QStringLiteral("light card alpha %1").arg(lightAlpha));
                    if (!shotDir.isEmpty())
                        rootWindow->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("settings-appearance-light.png")));
                    config->setThemeMode(QStringLiteral("dark"));
                    config->flushPendingWrites();
                    pumpMs(120);
                    if (!shotDir.isEmpty()) {
                        for (QString const& slug : slugs20) {
                            goTo(slug);
                            pumpMs(330);
                            rootWindow->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("settings-%1.png").arg(slug)));
                        }
                    }

                    config->resetCategory(QStringLiteral("automation"));
                    config->flushPendingWrites();
                    tabMgr->closeTab(cardTab);
                    rootWindow->resize(step20OrigSize);
                    pumpMs(60);
                    reportStep(QStringLiteral("20.rav51-cards-and-widths"), step20Fail.isEmpty(), step20Fail.join(QStringLiteral("; ")));
                }

                // ---- Step 21: no QML warnings from the RAV-51 steps (search, medium rail, narrow list, light mode) ----
                {
                    pumpMs(60);
                    QStringList newWarnings;
                    for (qsizetype i = warningsBeforeRav51; i < qmlWarnings.size(); ++i)
                        newWarnings.append(qmlWarnings.at(i).toString());
                    reportStep(QStringLiteral("21.rav51-no-qml-warnings"), newWarnings.isEmpty(),
                        QStringLiteral("%1 new warning(s)%2")
                            .arg(newWarnings.size())
                            .arg(newWarnings.isEmpty() ? QString() : QStringLiteral(": ") + newWarnings.mid(0, 5).join(QStringLiteral(" | "))));
                }

                // ---- Step 22: RAV-48 Settings → Rules (read-only page over the sandbox rules.toml) ----
                {
                    QStringList step22Fail;
                    auto fail22 = [&](QString const& why) { step22Fail.append(why); };
                    qsizetype const warnBefore = qmlWarnings.size();
                    auto* rules = Ravel::RulesManager::instance();
                    QString const rulesPath = QFileInfo(verifySandboxConfigPath).dir().filePath(QStringLiteral("rules.toml"));
                    QString const shotDir = qEnvironmentVariable("RAVEL_SETTINGS_SHOT_DIR");
                    QFile::remove(rulesPath);
                    rules->reloadNow();
                    auto saveRules = [&](QByteArray const& bytes) {
                        QDir().mkpath(QFileInfo(rulesPath).absolutePath());
                        QString const tmp = rulesPath + QStringLiteral(".tmp~");
                        QFile f(tmp);
                        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                            f.write(bytes);
                            f.close();
                        }
                        ::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(rulesPath).constData());
                    };
                    auto visibleItem = [&](QQuickItem* root, QString const& name) {
                        auto* it = root ? findQuickItem(root, name) : nullptr;
                        return it && it->isVisible();
                    };

                    QSize const origSize = rootWindow->size();
                    rootWindow->resize(1600, 1000);
                    int const rulesTab = tabMgr->createTab(QStringLiteral("ravel://settings/rules"), true);
                    QQuickItem* cat = nullptr;
                    pumpUntil([&]() {
                        QQuickItem* page = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(rulesTab));
                        cat = page ? findQuickItem(page, QStringLiteral("settingsCategory_rules")) : nullptr;
                        return cat && cat->isVisible();
                    }, 1500);
                    pumpMs(120);
                    if (!cat) {
                        fail22(QStringLiteral("Rules page didn't load"));
                    } else {
                        // (a) No file: the empty state with Create rules.toml.
                        if (!visibleItem(cat, QStringLiteral("settingsRulesEmpty")) || !visibleItem(cat, QStringLiteral("settingsRulesCreateButton")))
                            fail22(QStringLiteral("empty state missing"));

                        // (b) A saved file shows up within 300 ms: files, problems, rules, Later tags.
                        QByteArray const sample =
                            "# Settings → Rules review sample\n"
                            "version = 1\n"
                            "\n"
                            "# Chat and mail keep running.\n"
                            "[[rule]]\n"
                            "name = \"Chat stays reachable\"\n"
                            "host = [\"slack.com\", \"discord.com\", \"app.element.io\"]\n"
                            "sleep = \"doze\"\n"
                            "\n"
                            "[[rule]]\n"
                            "name = \"YouTube watch pages\"\n"
                            "url = \"https://www.youtube.com/watch*\"\n"
                            "sleep = \"freeze\"\n"
                            "\n"
                            "[[rule]]\n"
                            "name = \"Chat apps\"\n"
                            "host = \"*.slack.com\"\n"
                            "sleeep = \"freeze\"\n"
                            "sleep = \"freeze\"\n"
                            "\n"
                            "[[rule]]\n"
                            "name = \"Shopping goes quickly\"\n"
                            "folder = \"Shopping\"\n"
                            "sleep = \"unload\"\n"
                            "unload_after = \"15m\"\n"
                            "\n"
                            "[[rule]]\n"
                            "name = \"Wall dashboard\"\n"
                            "space = \"Work\"\n"
                            "host = \"grafana.example.internal\"\n"
                            "sleep = \"always-awake\"\n"
                            "unload_after = \"90\"\n"
                            "\n"
                            "[[rule]]\n"
                            "name = \"Slack links open in Work\"\n"
                            "host = \"*.slack.com\"\n"
                            "open_in_space = \"Work\"\n"
                            "\n"
                            "[[rule]]\n"
                            "name = \"Old Reddit\"\n"
                            "url = [\"https://reddit.com/*\", \"https://www.reddit.com/*\"]\n"
                            "rewrite = \"https://old.reddit.com{path}{query}\"\n"
                            "\n"
                            "[[rule]]\n"
                            "name = \"Papers\"\n"
                            "host = \"*\"\n"
                            "download = [\"pdf\"]\n"
                            "download_to = \"~/Documents/Papers\"\n"
                            "\n"
                            "[[rule]]\n"
                            "name = \"Paper notification\"\n"
                            "host = \"*\"\n"
                            "download = [\"pdf\"]\n"
                            "on = \"download-finished\"\n"
                            "run = [\"notify-send\", \"Saved paper\", \"{file}\"]\n";
                        bool live = false;
                        bool saved = false;
                        TimeLimitResult const liveTime = checkTimeLimit(300, [&]() {
                            if (std::exchange(saved, true)) {
                                QFile::remove(rulesPath);
                                pumpUntil([&]() { return rules->ruleCount() == 0; }, 2000);
                                pumpMs(150);
                            }
                            UnstarvedTimer sinceSave;
                            saveRules(sample);
                            // The page is told of new rules in the same call, so its own work on them counts too.
                            live = pumpUntil([&]() { return rules->ruleCount() == 9; }, 2000);
                            return sinceSave.read();
                        });
                        std::cout << "  22 rules save live after " << liveTime.log.toStdString() << "\n";
                        if (!live)
                            fail22(QStringLiteral("rules.toml not loaded (rules=%1)").arg(rules->ruleCount()));
                        else if (!liveTime.ok)
                            fail22(QStringLiteral("save took too long to go live: %1").arg(liveTime.log));
                        pumpMs(150);
                        QString const fileDetail = textOf(cat, QStringLiteral("settingsRulesFileDetail_0"));
                        if (!fileDetail.startsWith(QStringLiteral("9 rules · 2 problems")))
                            fail22(QStringLiteral("file detail '%1'").arg(fileDetail));
                        if (visibleItem(cat, QStringLiteral("settingsRulesEmpty")))
                            fail22(QStringLiteral("empty state still shown"));
                        if (!visibleItem(cat, QStringLiteral("settingsRulesProblems"))
                            || !textOf(cat, QStringLiteral("settingsRulesProblem_0")).contains(QStringLiteral("\"sleeep\""))
                            || !textOf(cat, QStringLiteral("settingsRulesProblem_1")).contains(QStringLiteral("unload_after")))
                            fail22(QStringLiteral("problems box wrong: '%1' / '%2'")
                                       .arg(textOf(cat, QStringLiteral("settingsRulesProblem_0")), textOf(cat, QStringLiteral("settingsRulesProblem_1"))));
                        if (findAllQuickItems(cat, QStringLiteral("settingsRulesRule_")).size() != 9)
                            fail22(QStringLiteral("expected 9 rule rows"));
                        if (textOf(cat, QStringLiteral("settingsRulesRuleLine_0")) != QStringLiteral("L5")
                            || textOf(cat, QStringLiteral("settingsRulesRuleAction_0")) != QStringLiteral("Sleep: Doze"))
                            fail22(QStringLiteral("first rule row '%1' '%2'")
                                       .arg(textOf(cat, QStringLiteral("settingsRulesRuleLine_0")), textOf(cat, QStringLiteral("settingsRulesRuleAction_0"))));
                        if (!textOf(cat, QStringLiteral("settingsRulesRuleDetail_2")).startsWith(QStringLiteral("Never applies: rule “Chat stays reachable” wins")))
                            fail22(QStringLiteral("never-applies '%1'").arg(textOf(cat, QStringLiteral("settingsRulesRuleDetail_2"))));
                        if (textOf(cat, QStringLiteral("settingsRulesRuleAction_3")) != QStringLiteral("Sleep: Unload after 15 min"))
                            fail22(QStringLiteral("unload action '%1'").arg(textOf(cat, QStringLiteral("settingsRulesRuleAction_3"))));
                        for (int i = 5; i < 9; ++i) {
                            if (!visibleItem(cat, QStringLiteral("settingsRulesRuleLater_%1").arg(i)))
                                fail22(QStringLiteral("rule %1 has no Later tag").arg(i));
                        }
                        if (visibleItem(cat, QStringLiteral("settingsRulesRuleLater_0")))
                            fail22(QStringLiteral("a sleep rule is tagged Later"));
                        if (textOf(cat, QStringLiteral("settingsRulesRuleDetail_8")) != QStringLiteral("needs [automation] enabled"))
                            fail22(QStringLiteral("run hint '%1'").arg(textOf(cat, QStringLiteral("settingsRulesRuleDetail_8"))));

                        // (c) Test a link names the winner and its line.
                        cat->setProperty("testText", QStringLiteral("https://app.slack.com/client/T01/C02"));
                        QMetaObject::invokeMethod(cat, "runTest");
                        pumpMs(80);
                        if (textOf(cat, QStringLiteral("settingsRulesTestDetail_sleep")) != QStringLiteral("rule “Chat stays reachable” · rules.toml:5")
                            || textOf(cat, QStringLiteral("settingsRulesTestDetail_open_in_space")) != QStringLiteral("rule “Slack links open in Work” · rules.toml:34")
                            || textOf(cat, QStringLiteral("settingsRulesTestDetail_rewrite")) != QStringLiteral("no rule matches"))
                            fail22(QStringLiteral("test a link: '%1' / '%2' / '%3'")
                                       .arg(textOf(cat, QStringLiteral("settingsRulesTestDetail_sleep")),
                                           textOf(cat, QStringLiteral("settingsRulesTestDetail_open_in_space")),
                                           textOf(cat, QStringLiteral("settingsRulesTestDetail_rewrite"))));

                        // (d) Clicking a rule opens the editor at its line (suppressed here).
                        int const opensBefore = rules->desktopOpenRequests();
                        clickItem(findQuickItem(cat, QStringLiteral("settingsRulesRule_0")));
                        if (rules->desktopOpenRequests() != opensBefore + 1 || rules->lastOpenTarget() != rulesPath)
                            fail22(QStringLiteral("clicking a rule didn't open rules.toml (%1 -> %2, %3)")
                                       .arg(opensBefore).arg(rules->desktopOpenRequests()).arg(rules->lastOpenTarget()));
                        if (!shotDir.isEmpty()) {
                            QDir().mkpath(shotDir);
                            cat->setProperty("testText", QStringLiteral("https://app.slack.com/client/T01/C02"));
                            QMetaObject::invokeMethod(cat, "runTest");
                            pumpMs(200);
                            rootWindow->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("settings-rules-full.png")));
                        }

                        // (e) A syntax error keeps the last good rules and shows the danger banner.
                        saveRules(sample + "\n[[rule]]\nhost \"broken.example\"\n");
                        pumpUntil([&]() { return !rules->syntaxErrors().isEmpty(); }, 2000);
                        pumpMs(120);
                        if (rules->ruleCount() != 9 || !visibleItem(cat, QStringLiteral("settingsRulesSyntaxError")))
                            fail22(QStringLiteral("syntax error: rules=%1").arg(rules->ruleCount()));
                        if (!shotDir.isEmpty())
                            rootWindow->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("settings-rules-error.png")));

                        // (f) Deleting the file brings back the empty state; Create writes the starter.
                        QFile::remove(rulesPath);
                        pumpUntil([&]() { return rules->ruleCount() == 0 && !rules->mainFileExists(); }, 2000);
                        pumpMs(120);
                        clickItem(findQuickItem(cat, QStringLiteral("settingsRulesCreateButton")));
                        pumpMs(120);
                        QFile created(rulesPath);
                        bool const createdOk = created.open(QIODevice::ReadOnly)
                            && created.readAll() == Ravel::RulesManager::starterTemplate().toUtf8();
                        if (!createdOk || rules->ruleCount() != 0 || rules->problemCount() != 0)
                            fail22(QStringLiteral("Create rules.toml didn't write the starter (rules=%1 problems=%2)")
                                       .arg(rules->ruleCount()).arg(rules->problemCount()));
                        QFile::remove(rulesPath);
                        rules->reloadNow();
                    }
                    tabMgr->closeTab(rulesTab);
                    rootWindow->resize(origSize);
                    pumpMs(60);
                    for (qsizetype i = warnBefore; i < qmlWarnings.size(); ++i)
                        fail22(QStringLiteral("QML warning: %1").arg(qmlWarnings.at(i).toString()));
                    reportStep(QStringLiteral("22.rav48-rules-page"), step22Fail.isEmpty(), step22Fail.join(QStringLiteral("; ")));
                }

                // ---- Step 23 (RAV-98 S3): Engine telemetry settings stay locked off, about:settings opens ravel://settings,
                // and renderer-initiated top-level navigations to about: WebUI hosts are refused ----
                {
                    QStringList step23Fail;
                    auto& engSettings = WebView::Application::settings();
                    // Counts what the engine reports, to know that it took each change below before Ravel undid it: a
                    // change it ignored would also leave every lock on.
                    struct ChangeCounter final : public WebView::SettingsObserver {
                        using WebView::SettingsObserver::SettingsObserver;
                        void crash_report_sending_changed() override { ++crash; }
                        void background_networking_settings_changed() override { ++background; }
                        int crash { 0 };
                        int background { 0 };
                    };
                    ChangeCounter counter { engSettings };
                    // One at a time, so that a download of filter lists is not allowed for a moment.
                    auto const turnOn = [&](char const* name, AK::StringView json, int const& count) {
                        int const before = count;
                        Ravel::EngineSettings::change(engSettings, MUST(JsonValue::from_string(json)).as_object());
                        if (count < before + 2)
                            step23Fail << QStringLiteral("the engine ignored the change to %1, so its lock was not tested").arg(QLatin1String(name));
                    };
                    turnOn("crash reports", R"({"crashReportSending":"ask"})"sv, counter.crash);
                    turnOn("background networking", R"({"backgroundNetworking":{"enabled":true}})"sv, counter.background);
                    turnOn("filter list updates", R"({"backgroundNetworking":{"features":{"contentBlockerSubscriptionUpdates":true}}})"sv, counter.background);
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
                    turnOn("update checks", R"({"backgroundNetworking":{"features":{"updateChecks":true}}})"sv, counter.background);
#endif
                    pumpMs(30);

                    // What the engine would save: the features also have to be off by themselves, not only through the main switch.
                    JsonObject const engJson = Ravel::EngineSettings::read(engSettings);
                    auto const featureOff = [&](AK::StringView name) {
                        auto const background = engJson.get_object("backgroundNetworking"sv);
                        auto const features = background.has_value() ? background->get_object("features"sv) : Optional<JsonObject const&> {};
                        return features.has_value() && features->get_bool(name) == false;
                    };
                    bool const crashOff = engSettings.crash_report_sending() == WebView::CrashReportSending::NeverSend;
                    bool const bgOff = !engSettings.background_networking_enabled();
                    bool const filterOff = featureOff("contentBlockerSubscriptionUpdates"sv) && !engSettings.automatic_filter_list_updates_allowed();
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
                    bool const updateOff = featureOff("updateChecks"sv) && !engSettings.automatic_update_checks_allowed();
#else
                    bool const updateOff = true;
#endif
                    if (!crashOff)
                        step23Fail << QStringLiteral("crash_report_sending stayed enabled");
                    if (!bgOff)
                        step23Fail << QStringLiteral("background_networking stayed enabled");
                    if (!filterOff)
                        step23Fail << QStringLiteral("filter_list_updates stayed enabled");
                    if (!updateOff)
                        step23Fail << QStringLiteral("update_checks stayed enabled");

                    // Typing about:settings (including query variants) resolves to ravel://settings and opens Ravel Settings.
                    QString const resolvedPlain = Ravel::RavelConfig::resolveAddressInput(
                        QStringLiteral("about:settings"), QStringLiteral("https://duckduckgo.com/?q=%s"));
                    QString const resolvedQuery = Ravel::RavelConfig::resolveAddressInput(
                        QStringLiteral("about:settings?x=1"), QStringLiteral("https://duckduckgo.com/?q=%s"));
                    if (!resolvedPlain.startsWith(QStringLiteral("ravel://settings")))
                        step23Fail << QStringLiteral("resolveAddressInput(about:settings)='%1'").arg(resolvedPlain);
                    if (!resolvedQuery.startsWith(QStringLiteral("ravel://settings")))
                        step23Fail << QStringLiteral("resolveAddressInput(about:settings?x=1)='%1'").arg(resolvedQuery);

                    int const scratchWeb = tabMgr->createTab(QStringLiteral("about:blank"), true, -1, true);
                    pumpMs(80);
                    tabMgr->navigateActive(QStringLiteral("about:settings"));
                    pumpMs(80);
                    if (tabMgr->activeInternalPage() != QStringLiteral("settings")
                        || !tabMgr->activeUrl().startsWith(QStringLiteral("ravel://settings"))) {
                        step23Fail << QStringLiteral("navigateActive(about:settings) landed on '%1'").arg(tabMgr->activeUrl());
                    }
                    tabMgr->activateTab(scratchWeb);
                    pumpMs(40);
                    tabMgr->navigateActive(QStringLiteral("about:settings?x=1"));
                    pumpMs(80);
                    if (tabMgr->activeInternalPage() != QStringLiteral("settings")
                        || !tabMgr->activeUrl().startsWith(QStringLiteral("ravel://settings"))) {
                        step23Fail << QStringLiteral("navigateActive(about:settings?x=1) landed on '%1'").arg(tabMgr->activeUrl());
                    }
                    tabMgr->closeTab(scratchWeb);

                    // Renderer-initiated top-level navigations to any non-allowlisted about: host (including
                    // welcome, percent-encoded, mixed-case, meta-refresh, HTTP 302 redirect, and window.open/new-tab)
                    // are refused; about:blank still works.
                    if (!ctx.verifyPeekHttpServer || !ctx.verifyPeekHttpServer->start()) {
                        step23Fail << QStringLiteral("failed to start local loopback server");
                    } else {
                        QString const localBase = QStringLiteral("http://127.0.0.1:%1").arg(ctx.verifyPeekHttpServer->port());
                        static QStringList const forbiddenTitles {
                            QStringLiteral("Settings"),
                            QStringLiteral("Welcome"),
                            QStringLiteral("Crash Reports"),
                            QStringLiteral("Extensions"),
                            QStringLiteral("Support"),
                            QStringLiteral("About URLs"),
                            QStringLiteral("Untrusted Certificate"),
                        };
                        QStringList const navRoutes {
                            QStringLiteral("/nav-about-settings"),
                            QStringLiteral("/nav-about-pct-settings"),
                            QStringLiteral("/nav-about-mixed-settings"),
                            QStringLiteral("/nav-about-crashes"),
                            QStringLiteral("/nav-about-pct-crashes"),
                            QStringLiteral("/nav-about-welcome"),
                            QStringLiteral("/nav-about-pct-welcome"),
                            QStringLiteral("/nav-about-mixed-welcome"),
                            QStringLiteral("/nav-about-extensions"),
                            QStringLiteral("/nav-about-support"),
                            QStringLiteral("/nav-about-about"),
                            QStringLiteral("/nav-about-certificate"),
                            QStringLiteral("/meta-about-pct-settings"),
                            QStringLiteral("/meta-about-welcome"),
                            QStringLiteral("/redir-about-pct-settings"),
                            QStringLiteral("/redir-about-welcome"),
                        };
                        for (QString const& route : navRoutes) {
                            int const navTab = tabMgr->createTab(localBase + route, true, -1, true);
                            pumpUntil([&]() {
                                auto* v = tabMgr->webViewForTab(navTab);
                                return v && v->hasLivePageView();
                            }, 4000);
                            pumpMs(500);
                            auto* v = tabMgr->webViewForTab(navTab);
                            auto const* te = tabMgr->tabById(navTab);
                            QString const curUrl = v ? v->url() : QString();
                            QString const curTitle = te ? te->title : QString();
                            bool const blockedUrlStillLoaded = Ravel::is_blocked_about_webui_url(curUrl, /*hasCertificateWarning=*/false);
                            bool const landedOnForbiddenTitle = forbiddenTitles.contains(curTitle);
                            if (blockedUrlStillLoaded || landedOnForbiddenTitle) {
                                step23Fail << QStringLiteral("route %1 reached blocked about: page (url='%2' title='%3')")
                                                  .arg(route, curUrl, curTitle);
                            }
                            tabMgr->closeTab(navTab);
                            pumpMs(30);
                        }

                        // window.open + Application::open_url_in_new_tab must also refuse blocked about: URLs.
                        int const tabsBeforeNewTab = tabMgr->rowCount();
                        int const winOpenTab = tabMgr->createTab(localBase + QStringLiteral("/winopen-about-welcome"), true, -1, true);
                        pumpUntil([&]() {
                            auto* v = tabMgr->webViewForTab(winOpenTab);
                            return v && v->hasLivePageView();
                        }, 4000);
                        pumpMs(400);
                        if (tabMgr->rowCount() != tabsBeforeNewTab + 1)
                            step23Fail << QStringLiteral("winopen-about-welcome opened extra tab (%1 vs %2)")
                                              .arg(tabMgr->rowCount()).arg(tabsBeforeNewTab + 1);
                        tabMgr->closeTab(winOpenTab);
                        pumpMs(40);

                        int const tabsBeforeAppOpen = tabMgr->rowCount();
                        for (QString const& raw : { QStringLiteral("about:welcome"), QStringLiteral("about:%73ettings"),
                                 QStringLiteral("about:%57elcome"), QStringLiteral("about:crashes"),
                                 QStringLiteral("AbOuT:SeTtInGs") }) {
                            auto const rawAk = Ravel::ak_byte_string_from_qstring(raw);
                            if (auto parsed = URL::Parser::basic_parse(rawAk.view()); parsed.has_value())
                                WebView::Application::the().open_url_in_new_tab(*parsed, Web::HTML::ActivateTab::Yes);
                        }
                        pumpMs(150);
                        if (tabMgr->rowCount() != tabsBeforeAppOpen) {
                            step23Fail << QStringLiteral("open_url_in_new_tab opened blocked about: tab (%1 vs %2)")
                                              .arg(tabMgr->rowCount()).arg(tabsBeforeAppOpen);
                        }

                        int const blankTab = tabMgr->createTab(QStringLiteral("about:blank"), true, -1, true);
                        bool const blankOk = pumpUntil([&]() {
                            auto* v = tabMgr->webViewForTab(blankTab);
                            return v && v->hasLivePageView() && !v->isLoading()
                                && v->url() == QStringLiteral("about:blank");
                        }, 4000);
                        if (!blankOk)
                            step23Fail << QStringLiteral("about:blank failed to load");
                        tabMgr->closeTab(blankTab);
                        ctx.verifyPeekHttpServer->stop();
                    }

                    reportStep(QStringLiteral("23.rav98-engine-telemetry-and-about-webui"), step23Fail.isEmpty(),
                        step23Fail.isEmpty() ? QStringLiteral("telemetryLocked=true aboutSettingsMapped=true webUiBlocked=true")
                                             : step23Fail.join(QStringLiteral("; ")));
                }

                // ---- Step 24: RAV-120 consistent "Mini Ravel" user-visible naming & search ----
                {
                    QStringList step24Fail;
                    static QRegularExpression const kPeekWordRe(QStringLiteral("\\bpeek\\b"), QRegularExpression::CaseInsensitiveOption);
                    static QRegularExpression const kQsTrRe(QStringLiteral("qsTr\\s*\\(\\s*\"((?:\\\\.|[^\"])*)\""), QRegularExpression::DotMatchesEverythingOption);
                    static QRegularExpression const kJsFieldRe(QStringLiteral("\\b(?:card|title|label|desc)\\s*:\\s*\"((?:\\\\.|[^\"])*)\""));

                    QDirIterator qmlIt(QStringLiteral(":/qt/qml/Ravel/Shell"), { QStringLiteral("*.qml"), QStringLiteral("*.js") },
                        QDir::Files, QDirIterator::Subdirectories);
                    int scannedFiles = 0;
                    while (qmlIt.hasNext()) {
                        QString const path = qmlIt.next();
                        QFile f(path);
                        if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
                            continue;
                        ++scannedFiles;
                        QString const text = QString::fromUtf8(f.readAll());
                        if (path.endsWith(QLatin1String(".qml"))) {
                            auto matches = kQsTrRe.globalMatch(text);
                            while (matches.hasNext()) {
                                auto const m = matches.next();
                                if (kPeekWordRe.match(m.captured(1)).hasMatch())
                                    step24Fail << QStringLiteral("%1 qsTr(\"%2\")").arg(QFileInfo(path).fileName(), m.captured(1));
                            }
                        } else if (path.endsWith(QLatin1String("/SettingsShortcutCatalog.js"))
                            || path.endsWith(QLatin1String("/SettingsIndex.js"))) {
                            auto matches = kJsFieldRe.globalMatch(text);
                            while (matches.hasNext()) {
                                auto const m = matches.next();
                                if (kPeekWordRe.match(m.captured(1)).hasMatch())
                                    step24Fail << QStringLiteral("%1 field \"%2\"").arg(QFileInfo(path).fileName(), m.captured(1));
                            }
                        }
                    }
                    if (scannedFiles == 0)
                        step24Fail << QStringLiteral("scanned 0 QML/JS resource files");

                    // Live Mini Ravel window title check (replaces brittle PeekWindow.qml line scan).
                    if (auto* peekWinObj24 = rootObj->findChild<QQuickWindow*>(QStringLiteral("peekWindow"))) {
                        QString const idleTitle = peekWinObj24->title();
                        if (!peekWinObj24->isVisible() && idleTitle != QStringLiteral("Mini Ravel"))
                            step24Fail << QStringLiteral("peekWindow idle title '%1' (want 'Mini Ravel')").arg(idleTitle);
                        if (idleTitle.contains(QStringLiteral("Peek"), Qt::CaseInsensitive))
                            step24Fail << QStringLiteral("peekWindow title contains Peek: '%1'").arg(idleTitle);
                    } else {
                        step24Fail << QStringLiteral("peekWindow not found for title check");
                    }

                    // Settings search still finds Mini Ravel.
                    tabMgr->openSettings(QStringLiteral("general"));
                    pumpUntil([&]() {
                        return findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(tabMgr->activeTabId())) != nullptr;
                    }, 1000);
                    if (auto* page = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(tabMgr->activeTabId()))) {
                        QMetaObject::invokeMethod(page, "setSearchText", Q_ARG(QVariant, QStringLiteral("mini ravel")));
                        pumpMs(40);
                        QVariant resVar;
                        QMetaObject::invokeMethod(page, "searchResultIds", Q_RETURN_ARG(QVariant, resVar));
                        QStringList const ids = resVar.toStringList();
                        if (!ids.contains(QStringLiteral("peek_enabled")))
                            step24Fail << QStringLiteral("settings search 'mini ravel' missing peek_enabled (got %1)").arg(ids.join(QLatin1Char(',')));
                        QMetaObject::invokeMethod(page, "setSearchText", Q_ARG(QVariant, QString()));
                    } else {
                        step24Fail << QStringLiteral("settingsPage not found for mini ravel search");
                    }

                    // PaletteProvider open-peek action uses Mini Ravel, not Peek.
                    if (auto* pal = engine.singletonInstance<QObject*>(QStringLiteral("Ravel.Shell"), QStringLiteral("PaletteProvider"))) {
                        QVariantList itemsList;
                        QMetaObject::invokeMethod(pal, "search", Q_RETURN_ARG(QVariantList, itemsList),
                            Q_ARG(QString, QStringLiteral("mini ravel")),
                            Q_ARG(QString, QStringLiteral("action")),
                            Q_ARG(int, 20));
                        bool foundOpenPeek = false;
                        for (QVariant const& entry : itemsList) {
                            QVariantMap const m = entry.toMap();
                            if (m.value(QStringLiteral("id")).toString() == QStringLiteral("action:open-peek")
                                || m.value(QStringLiteral("id")).toString() == QStringLiteral("open-peek")) {
                                foundOpenPeek = true;
                                QString const title = m.value(QStringLiteral("title")).toString();
                                QString const sub = m.value(QStringLiteral("subtitle")).toString();
                                if (kPeekWordRe.match(title).hasMatch() || kPeekWordRe.match(sub).hasMatch())
                                    step24Fail << QStringLiteral("palette open-peek contains Peek: '%1' / '%2'").arg(title, sub);
                            }
                        }
                        if (!foundOpenPeek)
                            step24Fail << QStringLiteral("palette action 'open-peek' not found for 'mini ravel'");
                    } else {
                        step24Fail << QStringLiteral("PaletteProvider singleton missing");
                    }

                    reportStep(QStringLiteral("24.mini-ravel-naming-consistency"), step24Fail.isEmpty(),
                        step24Fail.isEmpty()
                            ? QStringLiteral("scanned=%1 files, 0 user-visible Peek strings, settingsSearch+palette OK").arg(scannedFiles)
                            : step24Fail.join(QStringLiteral("; ")));
                }

                // ---- Step 25 (RAV-148): Settings > About > Crash log UI, empty state, NeverSend, Copy, Clear ----
                {
                    QStringList step25Fail;
                    auto* crashLog = Ravel::CrashLogStore::instance();
                    crashLog->clear();

                    tabMgr->openSettings(QStringLiteral("about"));
                    pumpUntil([&]() {
                        return findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsCard_about_crash_log")) != nullptr;
                    }, 1200);
                    pumpMs(80);

                    auto* card = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsCard_about_crash_log"));
                    auto* hdrRow = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsRow_about_crash_log"));
                    auto* emptyTxt = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsCrashLogEmpty"));
                    auto* copyBtn = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsCrashLogCopyButton"));
                    auto* clearBtn = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsCrashLogClearButton"));

                    if (!card || !card->isVisible() || !hdrRow)
                        step25Fail << QStringLiteral("crash log card/header missing");
                    if (!emptyTxt || !emptyTxt->isVisible() || emptyTxt->property("text").toString() != QStringLiteral("No crashes so far."))
                        step25Fail << QStringLiteral("empty state missing or wrong text");
                    if (!copyBtn || copyBtn->isEnabled() || !clearBtn || clearBtn->isEnabled())
                        step25Fail << QStringLiteral("copy/clear buttons should be disabled when empty");
                    if (WebView::Application::settings().crash_report_sending() != WebView::CrashReportSending::NeverSend)
                        step25Fail << QStringLiteral("engine crash_report_sending is not NeverSend");

                    // Record two crashes (normal + private/Essential) and verify newest-first rows, expand, Copy, Clear confirm.
                    crashLog->recordCrash(
                        QStringLiteral("ProcessCrash"),
                        QStringLiteral("https://example.com/secret?k=1"),
                        { QStringLiteral("VERIFICATION FAILED: normal-crash") },
                        /*hideSite=*/false,
                        1766270000000LL);
                    crashLog->recordCrash(
                        QStringLiteral("ExceededMemoryLimit"),
                        QStringLiteral("https://private.example/secret"),
                        { QStringLiteral("VERIFICATION FAILED: private-crash") },
                        /*hideSite=*/true,
                        1766270005000LL);
                    pumpMs(100);

                    auto* row0 = findQuickItem(rootWindow->contentItem(), QStringLiteral("crashLogEntry_0"));
                    auto* row1 = findQuickItem(rootWindow->contentItem(), QStringLiteral("crashLogEntry_1"));
                    if (!row0 || !row1) {
                        step25Fail << QStringLiteral("crash log rows missing after record");
                    } else {
                        if (row0->property("title").toString() != QStringLiteral("Private"))
                            step25Fail << QStringLiteral("row0 title='%1' (want 'Private')").arg(row0->property("title").toString());
                        if (row0->property("subtitle").toString() != QStringLiteral("Page ran out of memory"))
                            step25Fail << QStringLiteral("row0 subtitle='%1'").arg(row0->property("subtitle").toString());
                        if (row1->property("title").toString() != QStringLiteral("https://example.com"))
                            step25Fail << QStringLiteral("row1 title='%1'").arg(row1->property("title").toString());

                        // Expand row 0.
                        QMetaObject::invokeMethod(row0, "rowClicked");
                        pumpMs(60);
                        auto* det0 = findQuickItem(rootWindow->contentItem(), QStringLiteral("crashLogEntryDetails_0"));
                        if (!det0 || !det0->isVisible() || !det0->property("text").toString().contains(QStringLiteral("ExceededMemoryLimit"))
                            || det0->property("text").toString().contains(QStringLiteral("private.example"))) {
                            step25Fail << QStringLiteral("row0 expanded details missing or leaked site");
                        }
                    }

                    // Like the release-notes test, use real tabs without any web views.
                    auto checkDraft = [&](QString const& name, bool withCrash) {
                        Ravel::TabManager linkTabs;
                        linkTabs.setConfigForTesting(config);
                        linkTabs.setSessionPathForTesting(verifySandboxSessionPath + QStringLiteral(".rav149-links"));
                        auto* row = findQuickItem(rootWindow->contentItem(), name);
                        auto* about = row;
                        while (about && !about->property("copiedRowId").isValid())
                            about = about->parentItem();
                        if (about && row->isVisible()) {
                            QVariant const realTabs = about->property("tabManager");
                            if (about->setProperty("tabManager", QVariant::fromValue<QObject*>(&linkTabs)))
                                QMetaObject::invokeMethod(row, "rowClicked");
                            about->setProperty("tabManager", realTabs);
                        }
                        QString const draft = linkTabs.activeUrl();
                        if (!draft.startsWith(QStringLiteral("https://github.com/TheAirick/ravel/issues/new?title="))
                            || draft.contains(QStringLiteral("Crash%20details")) != withCrash
                            || draft.contains(QStringLiteral("private.example")) || draft.contains(QStringLiteral("private-crash")))
                            step25Fail << QStringLiteral("bad GitHub draft from ") + name;
                    };
                    checkDraft(QStringLiteral("settingsRow_about_report_problem"), false);
                    checkDraft(QStringLiteral("crashLogEntryReport_0"), true);

                    // Copy copies all entries in plain text.
                    if (copyBtn) {
                        if (auto* cb = QGuiApplication::clipboard())
                            cb->setText(QString(), QClipboard::Clipboard);
                        QMetaObject::invokeMethod(copyBtn, "triggerCopy");
                        pumpMs(40);
                        QString const clip = QGuiApplication::clipboard()
                            ? QGuiApplication::clipboard()->text(QClipboard::Clipboard)
                            : QString();
                        if (!clip.contains(QStringLiteral("URL: https://example.com"))
                            || !clip.contains(QStringLiteral("ExceededMemoryLimit"))
                            || clip.contains(QStringLiteral("private.example"))) {
                            step25Fail << QStringLiteral("Copy clipboard content wrong");
                        }
                    }

                    // Clear requires confirm banner; Cancel keeps entries; confirming clears.
                    if (clearBtn) {
                        auto triggerClear = [&]() {
                            clearBtn->forceActiveFocus();
                            QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                            QKeyEvent release(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier);
                            QCoreApplication::sendEvent(clearBtn, &press);
                            QCoreApplication::sendEvent(clearBtn, &release);
                        };
                        triggerClear();
                        pumpMs(60);
                        auto* confirmBanner = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsCrashLogClearConfirm"));
                        if (!confirmBanner || !confirmBanner->isVisible() || crashLog->count() != 2) {
                            step25Fail << QStringLiteral("Clear confirm banner missing or cleared prematurely");
                        } else {
                            QMetaObject::invokeMethod(confirmBanner, "secondaryActionClicked");
                            pumpMs(40);
                            if (crashLog->count() != 2 || confirmBanner->isVisible())
                                step25Fail << QStringLiteral("Cancel did not keep crash log entries");

                            triggerClear();
                            pumpMs(40);
                            QMetaObject::invokeMethod(confirmBanner, "actionClicked");
                            pumpMs(80);
                            if (crashLog->count() != 0 || !emptyTxt || !emptyTxt->isVisible())
                                step25Fail << QStringLiteral("Confirm clear did not empty crash log");
                        }
                    }

                    // Settings search finds Crash log.
                    if (auto* page = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsPage_%1").arg(tabMgr->activeTabId()))) {
                        QMetaObject::invokeMethod(page, "setSearchText", Q_ARG(QVariant, QStringLiteral("crash log")));
                        pumpMs(40);
                        QVariant resVar;
                        QMetaObject::invokeMethod(page, "searchResultIds", Q_RETURN_ARG(QVariant, resVar));
                        if (!resVar.toStringList().contains(QStringLiteral("about_crash_log")))
                            step25Fail << QStringLiteral("search 'crash log' missing about_crash_log");
                        QMetaObject::invokeMethod(page, "setSearchText", Q_ARG(QVariant, QString()));
                    }

                    crashLog->clear();
                    reportStep(QStringLiteral("25.rav148-crash-log"), step25Fail.isEmpty(),
                        step25Fail.isEmpty() ? QStringLiteral("card+empty+NeverSend+expand+report+copy+clearConfirm+search OK")
                                             : step25Fail.join(QStringLiteral("; ")));
                }

                if (settingsFailures > 0) {
                    std::cerr << "ravel-shell: verify-settings FAILED (" << settingsFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-settings OK (26/26 checks passed)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
