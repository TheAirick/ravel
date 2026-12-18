#include "verify/VerifyGates.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"
#include "verify/VerifyContext.h"

#include <QApplication>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QString>
#include <QStringLiteral>
#include <QTimer>

#include <iostream>
#include <memory>

namespace Ravel {

namespace {

struct VerifyThemeSyncState final : std::enable_shared_from_this<VerifyThemeSyncState> {
    explicit VerifyThemeSyncState(VerifyContext& ctx)
        : app(*ctx.app)
        , engine(*ctx.engine)
        , qmlWarnings(*ctx.qmlWarnings)
        , config(ctx.config)
    {
    }

    QApplication& app;
    QQmlApplicationEngine& engine;
    QList<QQmlError>& qmlWarnings;
    RavelConfig* config { nullptr };

    QTimer renderTimeout;
    QTimer verifyThemeSyncTimer;
    bool completed { false };
    int themeStage { 0 };
    bool probeInFlight { false };
    bool middleClickSent { false };
    QString lastProbeRaw;
    QString mediaFolderId;
    int sourceTabId { -1 };
    int initialTabCount { 0 };

    QObject* rootObj { nullptr };
    TabManager* tabMgr { nullptr };

    void cleanup()
    {
        verifyThemeSyncTimer.stop();
        renderTimeout.stop();
    }

    bool start()
    {
        auto self = shared_from_this();
            rootObj = engine.rootObjects().first();
            tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
            if (!tabMgr) {
                std::cerr << "ravel-shell: verify-theme-sync FAILED (missing tabManager)\n";
                return false;
            }

                                                                                    
            auto failTheme = [&, self](QString const& reason) {
                if (completed)
                    return;
                completed = true;
                verifyThemeSyncTimer.stop();
                renderTimeout.stop();
                std::cerr << "ravel-shell: verify-theme-sync FAILED (" << reason.toStdString()
                          << ", stage=" << themeStage
                          << ", configDark=" << (config->darkMode() ? "true" : "false")
                          << ", lastProbe=" << lastProbeRaw.toStdString() << ")\n";
                QCoreApplication::exit(1);
            };

            auto probeScript = QStringLiteral(
                "JSON.stringify({"
                "dark: window.matchMedia('(prefers-color-scheme: dark)').matches,"
                "light: window.matchMedia('(prefers-color-scheme: light)').matches,"
                "bg: getComputedStyle(document.body).backgroundColor"
                "})");

            verifyThemeSyncTimer.setInterval(80);
            QObject::connect(&verifyThemeSyncTimer, &QTimer::timeout, &app, [&, self, probeScript, failTheme]() {
                if (completed)
                    return;

                auto* view = tabMgr->activeWebView();
                if (!view || !view->hasLivePageView() || view->isLoading() || view->title() != QStringLiteral("Theme Sync Probe"))
                    return;

                if (themeStage < 3) {
                    if (probeInFlight)
                        return;
                    probeInFlight = true;
                    view->evaluateJavaScript(probeScript, [&, self, failTheme](QString const& raw) {
                        probeInFlight = false;
                        lastProbeRaw = raw;
                        if (completed)
                            return;
                        QJsonDocument const doc = QJsonDocument::fromJson(raw.toUtf8());
                        if (!doc.isObject())
                            return;
                        QJsonObject const obj = doc.object();
                        bool const isDark = obj.value(QStringLiteral("dark")).toBool(false);
                        bool const isLight = obj.value(QStringLiteral("light")).toBool(false);
                        QString const bg = obj.value(QStringLiteral("bg")).toString();

                        if (themeStage == 0) {
                            if (isDark && !isLight && bg == QStringLiteral("rgb(17, 19, 24)")) {
                                themeStage = 1;
                                config->setThemeMode(QStringLiteral("light"));
                            }
                        } else if (themeStage == 1) {
                            if (!isDark && isLight && bg == QStringLiteral("rgb(250, 250, 250)")) {
                                themeStage = 2;
                                config->setThemeMode(QStringLiteral("dark"));
                            }
                        } else if (themeStage == 2) {
                            if (isDark && !isLight && bg == QStringLiteral("rgb(17, 19, 24)")) {
                                themeStage = 3;
                                sourceTabId = tabMgr->activeTabId();
                                mediaFolderId = tabMgr->createGroup(QStringLiteral("Media"), /*isPinned=*/true);
                                tabMgr->setTabGroup(sourceTabId, mediaFolderId);
                                initialTabCount = tabMgr->rowCount();
                            }
                        }
                    });
                    return;
                }

                // Stage 3: Verify real Ladybird middle-click on <a href="/video-1"> opens inside Pinned Media folder!
                if (themeStage == 3) {
                    if (!middleClickSent) {
                        middleClickSent = true;
                        view->sendSyntheticClickForTesting(120.0, 120.0, Qt::MiddleButton, Qt::NoModifier);
                        return;
                    }
                    if (tabMgr->rowCount() > initialTabCount) {
                        int const srcIdx = tabMgr->indexOfTab(sourceTabId);
                        auto const* spawned = tabMgr->tabAt(srcIdx + 1);
                        if (!spawned
                            || !spawned->url.contains(QStringLiteral("/video-1"))
                            || spawned->groupId != mediaFolderId
                            || !spawned->isPinned
                            || tabMgr->activeTabId() != sourceTabId) {
                            failTheme(QStringLiteral("middle-click did not open background tab inside Pinned Media folder (url=%1, group=%2, pinned=%3, active=%4)")
                                          .arg(spawned ? spawned->url : QStringLiteral("<null>"))
                                          .arg(spawned ? spawned->groupId : QStringLiteral("<null>"))
                                          .arg(spawned ? spawned->isPinned : false)
                                          .arg(tabMgr->activeTabId()));
                            return;
                        }
                        completed = true;
                        verifyThemeSyncTimer.stop();
                        renderTimeout.stop();
                        std::cout << "ravel-shell: verify-theme-sync OK "
                                  << "(darkMatched=true, liveLightSwitch=true, liveDarkRestore=true, "
                                  << "middleClickMediaFolderInherit=true, warnings=" << qmlWarnings.size() << ")\n"
                                  << std::flush;
                        QCoreApplication::exit(0);
                    }
                }
            });
            verifyThemeSyncTimer.start();

            renderTimeout.setSingleShot(true);
            QObject::connect(&renderTimeout, &QTimer::timeout, &app, [&, self, failTheme]() {
                failTheme(QStringLiteral("timed out waiting for theme sync / middle-click stage"));
            });
            renderTimeout.start(15000);
        return true;
    }
};

} // namespace

bool runVerifyThemeSync(VerifyContext& ctx)
{
    auto state = std::make_shared<VerifyThemeSyncState>(ctx);
    ctx.afterExecCleanups.push_back([state]() { state->cleanup(); });
    return state->start();
}

} // namespace Ravel
