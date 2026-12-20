#include "actions/ContextActionsManager.h"
#include "config/RavelConfig.h"
#include "engine/EmbeddedMetadata.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"

#include <QApplication>
#include <QByteArray>
#include <QClipboard>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLatin1Char>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QSet>
#include <QString>
#include <QTemporaryDir>
#include <QStringList>
#include <QStringLiteral>
#include <QThread>
#include <QTimer>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>

#include <algorithm>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

bool runVerifyContextActions(VerifyContext& ctx)
{
    QTimer::singleShot(120, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto& verifyPeekHttpServer = *ctx.verifyPeekHttpServer;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto const& realUserRavelConfigDir = ctx.snapshots.realUserRavelConfigDir;
        auto const& realUserRavelExistedBefore = ctx.snapshots.realUserRavelExistedBefore;
        auto const& realUserRavelMtimeBefore = ctx.snapshots.realUserRavelMtimeBefore;
        auto const& realUserRavelRuntimeDir = ctx.snapshots.realUserRavelRuntimeDir;
        auto const& realRuntimeExistedBefore = ctx.snapshots.realRuntimeExistedBefore;
        auto const& realRuntimeMtimeBefore = ctx.snapshots.realRuntimeMtimeBefore;
        auto* rootObj = engine.rootObjects().first();
                int ctxFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-context-actions [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL") << " (" << detail.toStdString() << ")\n"
                              << std::flush;
                    if (!ok)
                        ++ctxFailures;
                };

                auto waitUntil = [](std::function<bool()> const& pred, int timeoutMs) -> bool {
                    QElapsedTimer deadline;
                    deadline.start();
                    while (deadline.elapsed() < timeoutMs) {
                        if (pred())
                            return true;
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        QThread::msleep(5);
                    }
                    return pred();
                };

                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* webCanvas = rootObj->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                auto* webContextMenu = rootObj->findChild<QObject*>(QStringLiteral("webContextMenu"));
                auto* actionToast = rootObj->findChild<QObject*>(QStringLiteral("actionToastBanner"));
                auto* actionsMgr = Ravel::ContextActionsManager::instance();

                if (!tabMgr || !webCanvas || !webContextMenu || !actionToast || !verifyConfigSandboxDir || !verifyConfigSandboxDir->isValid()) {
                    std::cerr << "ravel-shell: verify-context-actions FAILED: missing shell components or sandbox\n";
                    QCoreApplication::exit(1);
                    return;
                }

                // 1. Set up sandboxed actions dir + executable stub + shell-injection marker
                QString const sandboxRoot = verifyConfigSandboxDir->path();
                QString const actionsDir = sandboxRoot + QStringLiteral("/custom-actions");
                QString const binDir = sandboxRoot + QStringLiteral("/custom-bin");
                QDir().mkpath(actionsDir);
                QDir().mkpath(binDir);

                QString const pwnMarker = sandboxRoot + QStringLiteral("/pwned-by-shell");
                QString const capturedJsonPath = sandboxRoot + QStringLiteral("/captured-stdin.json");
                QString const capturedArgvPath = sandboxRoot + QStringLiteral("/captured-argv.txt");
                QString const stubPath = binDir + QStringLiteral("/ravel-verify-action");
                {
                    QFile f(stubPath);
                    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        QByteArray const script = QStringLiteral(
                            "#!/bin/sh\n"
                            "printf '%s\\n' \"$@\" > \"%1\"\n"
                            "cat > \"%2\"\n")
                                                      .arg(capturedArgvPath, capturedJsonPath)
                                                      .toUtf8();
                        f.write(script);
                        f.close();
                        ::chmod(QFile::encodeName(stubPath).constData(), 0755);
                    }
                }
                {
                    QFile f(actionsDir + QStringLiteral("/verify-capture.toml"));
                    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        f.write(
                            "id = \"verify-capture\"\n"
                            "label = \"Capture to Vault\"\n"
                            "scopes = [\"page\", \"link\"]\n"
                            "command = [\"ravel-verify-action\", \"--title\", \"{title}\", \"--url\", \"{target_url}\"]\n"
                            "stdin_json = true\n"
                            "enabled = true\n");
                        f.close();
                    }
                }

                actionsMgr->setActionsDirForTesting(actionsDir, false);
                actionsMgr->setSearchPathsForTesting({ binDir });
                config->setActionsEnabled(true);

                QString copiedClipboard;
                actionsMgr->setClipboardHookForTesting([&](QString const& text) {
                    copiedClipboard = text;
                    return true;
                });

                QString const rawTitle = QStringLiteral("Ravel Guide $(touch %1)").arg(pwnMarker);
                QByteArray const pageHtml = QStringLiteral(
                    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>%1</title>"
                    "<link rel=\"canonical\" href=\"/canonical/ravel-guide\">"
                    "<meta property=\"og:title\" content=\"Ravel Embedded Guide\">"
                    "<meta property=\"og:description\" content=\"Structured metadata for Send-To-Anything actions.\">"
                    "<meta property=\"og:image\" content=\"/assets/poster.jpg\">"
                    "<meta property=\"og:type\" content=\"article\">"
                    "<meta property=\"og:site_name\" content=\"Ravel Docs\">"
                    "<meta property=\"og:url\" content=\"javascript:alert(1)\">"
                    "<meta name=\"twitter:card\" content=\"summary_large_image\">"
                    "<meta name=\"twitter:image\" content=\"file:///etc/passwd\">"
                    "<script type=\"application/ld+json\">{malformed json-ld!!!</script>"
                    "<script type=\"application/ld+json\">{\"@context\":\"https://schema.org\",\"@type\":\"Movie\",\"name\":\"Dune: Part Two\",\"image\":\"/posters/dune.jpg\",\"director\":{\"@type\":\"Person\",\"name\":\"Denis Villeneuve\"}}</script>"
                    "<script type=\"application/ld+json\">{\"@context\":\"https://schema.org\",\"@type\":\"Restaurant\",\"name\":\"Noma\",\"servesCuisine\":\"Nordic\",\"image\":\"javascript:alert(2)\"}</script>"
                    "<script type=\"application/ld+json\">{\"@context\":\"https://schema.org\",\"@type\":\"Product\",\"name\":\"Mechanical Keyboard\",\"offers\":{\"@type\":\"Offer\",\"price\":\"199.00\",\"priceCurrency\":\"USD\"}}</script>"
                    "<style>html,body{margin:0;padding:16px;background:#111827;color:#f8fafc;font:500 18px sans-serif}"
                    "#hero-link{display:inline-block;padding:24px 36px;background:#2563eb;color:#fff;text-decoration:none;border-radius:8px}</style>"
                    "</head><body>"
                    "<article>"
                    "<h1>Ravel Context Actions</h1>"
                    "<p>Composed for Linux with declarative right-click actions.</p>"
                    "<p><a id=\"hero-link\" href=\"/context-linked\">Open Linked Guide</a></p>"
                    "<img id=\"hero-img\" width=\"64\" height=\"64\" src=\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=\">"
                    "<p id=\"wiki-para\">Linux was created by <a id=\"linus-link\" href=\"/context-linked\">Linus Torvalds</a> in 1991.</p>"
                    "<p><a id=\"url-link\" href=\"/context-linked\">example.com/linux</a></p>"
                    "<p id=\"img-link-para\">Photo: <a id=\"img-link\" href=\"/context-linked\"><img id=\"linked-img\" style=\"display:inline-block;vertical-align:middle\" width=\"48\" height=\"48\" src=\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=\"><span>Penguin Portrait</span></a></p>"
                    "</article></body></html>")
                                                .arg(rawTitle)
                                                .toUtf8();

                // Hostile page fixture for Step 5: huge (>64 KiB) JSON-LD + malformed JSON-LD + unsafe og:image/og:url
                QJsonArray hostileReviews;
                for (int i = 0; i < 100; ++i) {
                    hostileReviews.append(QJsonObject {
                        { QStringLiteral("@type"), QStringLiteral("Review") },
                        { QStringLiteral("reviewBody"), QString(750, QLatin1Char('H')) },
                    });
                }
                QJsonObject hostileProduct {
                    { QStringLiteral("@context"), QStringLiteral("https://schema.org") },
                    { QStringLiteral("@type"), QStringLiteral("Product") },
                    { QStringLiteral("name"), QStringLiteral("Hostile Bounded Gadget") },
                    { QStringLiteral("description"), QString(12000, QLatin1Char('Z')) },
                    { QStringLiteral("review"), hostileReviews },
                };
                QByteArray const hostileLdBytes = QJsonDocument(hostileProduct).toJson(QJsonDocument::Compact);
                QByteArray const hostileHtml = QByteArrayLiteral(
                    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Hostile Embedded Page</title>"
                    "<meta property=\"og:title\" content=\"Hostile Bound Page\">"
                    "<meta property=\"og:image\" content=\"javascript:alert(1)\">"
                    "<meta property=\"og:url\" content=\"file:///etc/shadow\">"
                    "<script type=\"application/ld+json\">{broken json-ld</script>"
                    "<script type=\"application/ld+json\">")
                    + hostileLdBytes
                    + QByteArrayLiteral(
                        "</script></head><body><article><h1>Hostile Bound Page</h1><p>Bounded embedded metadata test.</p></article></body></html>");

                verifyPeekHttpServer.setContextActionsHtml(pageHtml);
                verifyPeekHttpServer.setContextActionsHostileHtml(hostileHtml);
                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-context-actions FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const pageUrl = QStringLiteral("http://127.0.0.1:%1/context-actions").arg(verifyPeekHttpServer.port());
                QString const linkedUrl = QStringLiteral("http://127.0.0.1:%1/context-linked").arg(verifyPeekHttpServer.port());

                int const srcTab = tabMgr->createTab(pageUrl, true, -1, true);
                waitUntil([&]() { return tabMgr->activeWebView() != nullptr && tabMgr->activeTabId() == srcTab; }, 3000);
                auto* webView = tabMgr->activeWebView();

                QObject verifyConnGuard;
                bool loadedPage = false;
                if (webView) {
                    QObject::connect(webView, &Ravel::RavelWebViewItem::loadFinished, &verifyConnGuard, [&](QString const& u) {
                        if (u.contains(QStringLiteral("/context-actions")))
                            loadedPage = true;
                    });
                    waitUntil([&]() { return loadedPage && webView->title().contains(QStringLiteral("Ravel Guide")); }, 8000);
                }

                // Step 1: Real Ladybird right-click + programmatic link/page context menu -> PopoverCard opens with standard + custom items
                bool sawRealRightClick = false;
                if (webView) {
                    QObject::connect(webView, &Ravel::RavelWebViewItem::contextMenuRequested, &verifyConnGuard, [&](QVariantMap const&) {
                        sawRealRightClick = true;
                    });
                    webView->sendSyntheticClickForTesting(40.0, 40.0, Qt::RightButton);
                    waitUntil([&]() { return sawRealRightClick && webContextMenu->property("visible").toBool(); }, 3000);
                    QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                    QVariantMap linkCtx;
                    linkCtx.insert(QStringLiteral("x"), 90.0);
                    linkCtx.insert(QStringLiteral("y"), 140.0);
                    linkCtx.insert(QStringLiteral("tabId"), srcTab);
                    linkCtx.insert(QStringLiteral("kind"), QStringLiteral("link"));
                    linkCtx.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("link"), QStringLiteral("page") }));
                    linkCtx.insert(QStringLiteral("pageUrl"), pageUrl);
                    linkCtx.insert(QStringLiteral("pageTitle"), webView->title());
                    linkCtx.insert(QStringLiteral("linkUrl"), linkedUrl);
                    linkCtx.insert(QStringLiteral("linkText"), QStringLiteral("Open Linked Guide"));
                    linkCtx.insert(QStringLiteral("canGoBack"), false);
                    linkCtx.insert(QStringLiteral("canGoForward"), false);
                    webView->triggerContextMenuForTesting(linkCtx);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                }

                QVariantList const items = webContextMenu->property("menuItems").toList();
                QStringList itemIds;
                for (QVariant const& it : items) {
                    QString const id = it.toMap().value(QStringLiteral("id")).toString();
                    if (!id.isEmpty())
                        itemIds.append(id);
                }
                bool const step1Ok = loadedPage
                    && sawRealRightClick
                    && webContextMenu->property("visible").toBool()
                    && itemIds.contains(QStringLiteral("web:open-link-new-tab"))
                    && itemIds.contains(QStringLiteral("web:copy-link"))
                    && itemIds.contains(QStringLiteral("web:reload"))
                    && itemIds.contains(QStringLiteral("web:open-fallback"))
                    && itemIds.contains(QStringLiteral("action:builtin:copy-markdown-link"))
                    && itemIds.contains(QStringLiteral("action:verify-capture"));
                reportStep(
                    QStringLiteral("1.real-page-and-context-menu"),
                    step1Ok,
                    QStringLiteral("loaded=%1 realRightClick=%2 popupVisible=%3 itemCount=%4")
                        .arg(loadedPage ? "true" : "false")
                        .arg(sawRealRightClick ? "true" : "false")
                        .arg(webContextMenu->property("visible").toBool() ? "true" : "false")
                        .arg(itemIds.size()));

                // Step 2: Execute custom Send-To-Anything action -> verify JSON stdin + page_markdown + ZERO shell injection
                bool customSucceeded = false;
                QObject::connect(actionsMgr, &Ravel::ContextActionsManager::actionSucceeded, &verifyConnGuard,
                    [&](QString const& id, QString const&, QString const&) {
                        if (id == QStringLiteral("verify-capture"))
                            customSucceeded = true;
                    });
                QMetaObject::invokeMethod(
                    webCanvas,
                    "handleWebContextMenuAction",
                    Q_ARG(QVariant, QStringLiteral("action:verify-capture")));
                waitUntil([&]() { return customSucceeded; }, 5000);

                QByteArray stdinRaw;
                if (QFile f(capturedJsonPath); f.open(QIODevice::ReadOnly))
                    stdinRaw = f.readAll();
                QJsonObject const stdinObj = QJsonDocument::fromJson(stdinRaw).object();
                bool const noShellInjection = !QFileInfo::exists(pwnMarker);
                bool const jsonValid = stdinObj.value(QStringLiteral("url")).toString() == pageUrl
                    && stdinObj.value(QStringLiteral("title")).toString() == rawTitle
                    && stdinObj.value(QStringLiteral("link_url")).toString() == linkedUrl
                    && stdinObj.value(QStringLiteral("page_markdown")).toString().contains(QStringLiteral("Ravel Context Actions"))
                    && stdinObj.value(QStringLiteral("page_markdown")).toString().contains(QStringLiteral("Composed for Linux"))
                    && !stdinObj.value(QStringLiteral("space")).toString().isEmpty();
                reportStep(
                    QStringLiteral("2.custom-action-json-and-no-shell-injection"),
                    customSucceeded && jsonValid && noShellInjection,
                    QStringLiteral("succeeded=%1 jsonValid=%2 noShellPwn=%3 mdLen=%4")
                        .arg(customSucceeded ? "true" : "false")
                        .arg(jsonValid ? "true" : "false")
                        .arg(noShellInjection ? "true" : "false")
                        .arg(stdinObj.value(QStringLiteral("page_markdown")).toString().size()));

                // Step 3: Trigger Open Link in New Tab -> creates background tab cleanly
                int const tabsBefore = tabMgr->rowCount();
                QMetaObject::invokeMethod(
                    webCanvas,
                    "handleWebContextMenuAction",
                    Q_ARG(QVariant, QStringLiteral("web:open-link-new-tab")));
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                bool foundLinkedTab = false;
                for (int i = 0; i < tabMgr->rowCount(); ++i) {
                    if (auto const* t = tabMgr->tabAt(i); t && t->url == linkedUrl && t->id != srcTab) {
                        foundLinkedTab = true;
                        break;
                    }
                }
                bool const step3Ok = (tabMgr->rowCount() == tabsBefore + 1)
                    && (tabMgr->activeTabId() == srcTab)
                    && foundLinkedTab;
                reportStep(
                    QStringLiteral("3.open-link-new-tab"),
                    step3Ok,
                    QStringLiteral("tabsBefore=%1 tabsAfter=%2 activeKept=%3 foundLinked=%4")
                        .arg(tabsBefore)
                        .arg(tabMgr->rowCount())
                        .arg(tabMgr->activeTabId() == srcTab ? "true" : "false")
                        .arg(foundLinkedTab ? "true" : "false"));

                // Step 4: Trigger Copy Markdown Link -> formats [Title](URL) cleanly
                copiedClipboard.clear();
                QMetaObject::invokeMethod(
                    webCanvas,
                    "handleWebContextMenuAction",
                    Q_ARG(QVariant, QStringLiteral("action:builtin:copy-markdown-link")));
                waitUntil([&]() { return !copiedClipboard.isEmpty(); }, 2000);
                QString const expectedMd = QStringLiteral("[Open Linked Guide](%1)").arg(linkedUrl);
                bool const step4Ok = (copiedClipboard == expectedMd)
                    && (actionToast->property("message").toString() == QStringLiteral("Copied Markdown link"));
                reportStep(
                    QStringLiteral("4.copy-markdown-link"),
                    step4Ok,
                    QStringLiteral("copied=%1 toast=%2")
                        .arg(copiedClipboard)
                        .arg(actionToast->property("message").toString()));

                // Step 5: Verify RAV-38 embedded metadata extraction (OG, canonical, Movie/Restaurant/Product JSON-LD,
                // unsafe URL stripping, huge >64 KiB JSON-LD <= 32 KiB bounding, >256 KiB page_markdown progressive
                // truncation preserving embedded, and zero embedded extraction when includeEmbedded=false)
                QString const expectedCanon = QStringLiteral("http://127.0.0.1:%1/canonical/ravel-guide").arg(verifyPeekHttpServer.port());
                QString const expectedPoster = QStringLiteral("http://127.0.0.1:%1/assets/poster.jpg").arg(verifyPeekHttpServer.port());
                QString const expectedMoviePoster = QStringLiteral("http://127.0.0.1:%1/posters/dune.jpg").arg(verifyPeekHttpServer.port());

                QJsonObject const emb = stdinObj.value(QStringLiteral("embedded")).toObject();
                QJsonObject const embOg = emb.value(QStringLiteral("open_graph")).toObject();
                QJsonObject const embMeta = emb.value(QStringLiteral("meta")).toObject();
                QJsonArray const embLd = emb.value(QStringLiteral("json_ld")).toArray();

                bool const ogCanonOk = emb.value(QStringLiteral("canonical")).toString() == expectedCanon
                    && embOg.value(QStringLiteral("og:title")).toString() == QStringLiteral("Ravel Embedded Guide")
                    && embOg.value(QStringLiteral("og:description")).toString() == QStringLiteral("Structured metadata for Send-To-Anything actions.")
                    && embOg.value(QStringLiteral("og:image")).toString() == expectedPoster
                    && embOg.value(QStringLiteral("og:type")).toString() == QStringLiteral("article")
                    && embOg.value(QStringLiteral("og:site_name")).toString() == QStringLiteral("Ravel Docs")
                    && !embOg.contains(QStringLiteral("og:url"))
                    && embMeta.value(QStringLiteral("twitter:card")).toString() == QStringLiteral("summary_large_image")
                    && !embMeta.contains(QStringLiteral("twitter:image"));

                bool ldTypesOk = (embLd.size() == 3);
                if (ldTypesOk) {
                    QJsonObject const m0 = embLd.at(0).toObject();
                    QJsonObject const r1 = embLd.at(1).toObject();
                    QJsonObject const p2 = embLd.at(2).toObject();
                    ldTypesOk = m0.value(QStringLiteral("@type")).toString() == QStringLiteral("Movie")
                        && m0.value(QStringLiteral("name")).toString() == QStringLiteral("Dune: Part Two")
                        && m0.value(QStringLiteral("image")).toString() == expectedMoviePoster
                        && r1.value(QStringLiteral("@type")).toString() == QStringLiteral("Restaurant")
                        && r1.value(QStringLiteral("name")).toString() == QStringLiteral("Noma")
                        && !r1.contains(QStringLiteral("image"))
                        && p2.value(QStringLiteral("@type")).toString() == QStringLiteral("Product")
                        && p2.value(QStringLiteral("offers")).toObject().value(QStringLiteral("price")).toString() == QStringLiteral("199.00");
                }

                // Verify includeEmbedded=false skips embedded extraction completely (zero extra JS work on plain/clipboard actions)
                bool noEmbExtractedDone = false;
                QVariantMap noEmbExtracted;
                if (webView) {
                    webView->extractReadabilityPayload(
                        [&](QVariantMap data) {
                            noEmbExtracted = std::move(data);
                            noEmbExtractedDone = true;
                        },
                        -1,
                        -1,
                        500,
                        /*includeEmbedded=*/false);
                    waitUntil([&]() { return noEmbExtractedDone; }, 2000);
                }
                bool const skippedWhenNotNeeded = noEmbExtractedDone && !noEmbExtracted.contains(QStringLiteral("embedded"));

                // Load hostile >64 KiB JSON-LD page in real Ladybird tab and verify <= 32 KiB bounding + >256 KiB truncation order
                QString const hostileUrl = QStringLiteral("http://127.0.0.1:%1/context-actions-hostile").arg(verifyPeekHttpServer.port());
                int const hostileTab = tabMgr->createTab(hostileUrl, true, -1, true);
                waitUntil([&]() { return tabMgr->activeWebView() != nullptr && tabMgr->activeTabId() == hostileTab; }, 3000);
                auto* hostileView = tabMgr->activeWebView();
                bool hostileLoaded = false;
                if (hostileView) {
                    QObject::connect(hostileView, &Ravel::RavelWebViewItem::loadFinished, &verifyConnGuard, [&](QString const& u) {
                        if (u.contains(QStringLiteral("/context-actions-hostile")))
                            hostileLoaded = true;
                    });
                    waitUntil([&]() { return hostileLoaded && hostileView->title() == QStringLiteral("Hostile Embedded Page"); }, 8000);
                }

                bool hostileExtractDone = false;
                QVariantMap hostileExtracted;
                if (hostileView && hostileLoaded) {
                    hostileView->extractReadabilityPayload(
                        [&](QVariantMap data) {
                            hostileExtracted = std::move(data);
                            hostileExtractDone = true;
                        },
                        -1,
                        -1,
                        800,
                        /*includeEmbedded=*/true);
                    waitUntil([&]() { return hostileExtractDone; }, 3000);
                }
                QJsonObject const hostileEmb = QJsonValue::fromVariant(hostileExtracted.value(QStringLiteral("embedded"))).toObject();
                qsizetype const hostileEmbBytes = QJsonDocument(hostileEmb).toJson(QJsonDocument::Compact).size();
                QJsonObject const hostileOg = hostileEmb.value(QStringLiteral("open_graph")).toObject();
                QJsonArray const hostileLd = hostileEmb.value(QStringLiteral("json_ld")).toArray();
                bool const hostileBoundedOk = hostileExtractDone
                    && !hostileEmb.isEmpty()
                    && hostileEmbBytes <= Ravel::EmbeddedMetadata::kMaxEmbeddedBytes
                    && hostileOg.value(QStringLiteral("og:title")).toString() == QStringLiteral("Hostile Bound Page")
                    && !hostileOg.contains(QStringLiteral("og:image"))
                    && !hostileOg.contains(QStringLiteral("og:url"))
                    && !hostileLd.isEmpty()
                    && hostileLd.first().toObject().value(QStringLiteral("@type")).toString() == QStringLiteral("Product");

                // Progressive truncation with huge >256 KiB page_markdown: embedded survives intact while page_markdown shrinks
                Ravel::ContextActionPayload truncPayload;
                truncPayload.url = pageUrl;
                truncPayload.title = QStringLiteral("Huge Markdown Page");
                truncPayload.pageMarkdown = QString(300 * 1024, QLatin1Char('A'));
                truncPayload.embedded = emb;
                QByteArray const truncJson = Ravel::ContextActionParser::buildJsonPayload(
                    truncPayload, Ravel::ContextActionParser::kMaxStdinJsonBytes);
                QJsonObject const truncObj = QJsonDocument::fromJson(truncJson).object();
                bool const progressiveTruncOk = !truncJson.isEmpty()
                    && truncJson.size() <= Ravel::ContextActionParser::kMaxStdinJsonBytes
                    && truncObj.value(QStringLiteral("embedded")).toObject() == emb
                    && truncObj.value(QStringLiteral("page_markdown")).toString().size() < 260 * 1024;

                bool const step5EmbeddedOk = ogCanonOk && ldTypesOk && skippedWhenNotNeeded && hostileBoundedOk && progressiveTruncOk;
                reportStep(
                    QStringLiteral("5.embedded-metadata-and-bounds"),
                    step5EmbeddedOk,
                    QStringLiteral("ogCanon=%1 ldTypes=%2 skipWhenOff=%3 hostileBounded=%4(%5B) progTrunc=%6")
                        .arg(ogCanonOk ? QStringLiteral("true") : QStringLiteral("false"),
                             ldTypesOk ? QStringLiteral("true") : QStringLiteral("false"),
                             skippedWhenNotNeeded ? QStringLiteral("true") : QStringLiteral("false"),
                             hostileBoundedOk ? QStringLiteral("true") : QStringLiteral("false"),
                             QString::number(hostileEmbBytes),
                             progressiveTruncOk ? QStringLiteral("true") : QStringLiteral("false")));

                // Step 6 (RAV-123): Selection context menu order, truncation, web-address open, no-send-before-click,
                // folder/Space placement, Mini Ravel, and Sandboxed Space privacy.
                {
                    QString const prevEngine = config->searchEngine();
                    QString const prevCustomUrl = config->searchCustomUrl();
                    bool const prevPeekEnabled = config->peekEnabled();
                    config->setSearchEngine(QStringLiteral("kagi"));
                    config->setPeekEnabled(true);

                    QVariantMap selCtx;
                    selCtx.insert(QStringLiteral("x"), 100.0);
                    selCtx.insert(QStringLiteral("y"), 100.0);
                    selCtx.insert(QStringLiteral("tabId"), srcTab);
                    selCtx.insert(QStringLiteral("kind"), QStringLiteral("page"));
                    selCtx.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("selection"), QStringLiteral("page") }));
                    selCtx.insert(QStringLiteral("pageUrl"), pageUrl);
                    selCtx.insert(QStringLiteral("pageTitle"), rawTitle);
                    selCtx.insert(QStringLiteral("hasSelection"), true);
                    selCtx.insert(QStringLiteral("selectedText"), QStringLiteral("Three Fingers Lookout"));
                    selCtx.insert(QStringLiteral("canGoBack"), true);
                    selCtx.insert(QStringLiteral("canGoForward"), true);

                    int const reqsBeforeOpen = verifyPeekHttpServer.requestCount();
                    QVariant builtSelVar;
                    QMetaObject::invokeMethod(webCanvas, "buildWebContextMenuItems",
                        Q_RETURN_ARG(QVariant, builtSelVar), Q_ARG(QVariant, selCtx));
                    QStringList selIds;
                    QStringList selLabels;
                    for (QVariant const& v : builtSelVar.toList()) {
                        QVariantMap const m = v.toMap();
                        if (!m.value(QStringLiteral("separator")).toBool()) {
                            selIds.append(m.value(QStringLiteral("id")).toString());
                            selLabels.append(m.value(QStringLiteral("label")).toString());
                        }
                    }
                    bool const orderOk = selIds.size() >= 5
                        && selIds.at(0) == QStringLiteral("web:search-selection")
                        && selLabels.at(0) == QStringLiteral("Search Kagi for \u201CThree Fingers Lookout\u201D")
                        && selIds.at(1) == QStringLiteral("web:search-selection-peek")
                        && selLabels.at(1) == QStringLiteral("Search in Mini Ravel")
                        && selIds.contains(QStringLiteral("web:copy-selection"))
                        && selIds.contains(QStringLiteral("action:builtin:copy-markdown-link"))
                        && selIds.contains(QStringLiteral("action:builtin:copy-selection-markdown"))
                        && !selIds.contains(QStringLiteral("web:back"))
                        && !selIds.contains(QStringLiteral("web:forward"))
                        && !selIds.contains(QStringLiteral("web:reload"))
                        && !selIds.contains(QStringLiteral("web:open-fallback"));

                    // Long selection truncated at a nearby space with ellipsis; web-address selection adds Open item.
                    selCtx.insert(QStringLiteral("selectedText"), QStringLiteral("Three Fingers Lookout trailhead in the North Cascades"));
                    QVariant longSelVar;
                    QMetaObject::invokeMethod(webCanvas, "buildWebContextMenuItems",
                        Q_RETURN_ARG(QVariant, longSelVar), Q_ARG(QVariant, selCtx));
                    QString const longFirstLabel = longSelVar.toList().isEmpty()
                        ? QString()
                        : longSelVar.toList().first().toMap().value(QStringLiteral("label")).toString();
                    bool const truncatedOk = longFirstLabel == QStringLiteral("Search Kagi for \u201CThree Fingers Lookout\u2026\u201D");

                    auto hasOpenSelectionItem = [&](QString const& text, QString* outLabel = nullptr) {
                        QVariantMap c = selCtx;
                        c.insert(QStringLiteral("selectedText"), text);
                        QVariant built;
                        QMetaObject::invokeMethod(webCanvas, "buildWebContextMenuItems",
                            Q_RETURN_ARG(QVariant, built), Q_ARG(QVariant, c));
                        for (QVariant const& v : built.toList()) {
                            QVariantMap const m = v.toMap();
                            if (m.value(QStringLiteral("id")).toString() == QStringLiteral("web:open-selection-url")) {
                                if (outLabel)
                                    *outLabel = m.value(QStringLiteral("label")).toString();
                                return true;
                            }
                        }
                        return false;
                    };

                    QString wwwMuseumLabel;
                    bool const rejectedNoOpen = !hasOpenSelectionItem(QStringLiteral("README.md"))
                        && !hasOpenSelectionItem(QStringLiteral("node.js"))
                        && !hasOpenSelectionItem(QStringLiteral("file.tar.gz"))
                        && !hasOpenSelectionItem(QStringLiteral("https://example.com/") + QString(3000, QLatin1Char('a')))
                        && !hasOpenSelectionItem(QStringLiteral("exam\x07ple.com"))
                        && hasOpenSelectionItem(QStringLiteral("www.example.museum"), &wwwMuseumLabel)
                        && wwwMuseumLabel == QStringLiteral("Open \u201Cexample.museum\u201D");

                    selCtx.insert(QStringLiteral("selectedText"), QStringLiteral("example.com"));
                    QVariant urlSelVar;
                    QMetaObject::invokeMethod(webCanvas, "buildWebContextMenuItems",
                        Q_RETURN_ARG(QVariant, urlSelVar), Q_ARG(QVariant, selCtx));
                    QStringList urlSelIds;
                    QString openUrlLabel;
                    for (QVariant const& v : urlSelVar.toList()) {
                        QVariantMap const m = v.toMap();
                        if (!m.value(QStringLiteral("separator")).toBool()) {
                            QString const id = m.value(QStringLiteral("id")).toString();
                            urlSelIds.append(id);
                            if (id == QStringLiteral("web:open-selection-url"))
                                openUrlLabel = m.value(QStringLiteral("label")).toString();
                        }
                    }
                    bool const urlItemOk = urlSelIds.size() >= 3
                        && urlSelIds.at(2) == QStringLiteral("web:open-selection-url")
                        && openUrlLabel == QStringLiteral("Open \u201Cexample.com\u201D")
                        && !urlSelIds.contains(QStringLiteral("web:open-fallback"))
                        && rejectedNoOpen;

                    bool const noSendBeforeClick = (verifyPeekHttpServer.requestCount() == reqsBeforeOpen);

                    // Route live clicks to loopback custom search URL (zero external traffic).
                    config->setSearchEngine(QStringLiteral("custom"));
                    config->setSearchCustomUrl(QStringLiteral("http://127.0.0.1:%1/context-actions?q=%s").arg(verifyPeekHttpServer.port()));
                    QString const sbWs = tabMgr->createWorkspace(QStringLiteral("RAV123 Sandbox"));
                    config->setSpaceLoginsMode(sbWs, QStringLiteral("sandboxed"));
                    tabMgr->switchWorkspace(sbWs);
                    QString const sbFolder = tabMgr->createGroup(QStringLiteral("Lookouts"));
                    int const sbSrc = tabMgr->createTabInGroup(sbFolder, pageUrl, true);
                    tabMgr->createTabInGroup(sbFolder, linkedUrl, false);
                    int const sbSrcIdx = tabMgr->indexOfTab(sbSrc);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    QVariantMap liveSelCtx = selCtx;
                    liveSelCtx.insert(QStringLiteral("tabId"), sbSrc);
                    liveSelCtx.insert(QStringLiteral("selectedText"), QStringLiteral("Three Fingers Lookout"));
                    QMetaObject::invokeMethod(webCanvas, "openWebContextMenu",
                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tabMgr->activeWebView()))),
                        Q_ARG(QVariant, liveSelCtx));
                    QMetaObject::invokeMethod(webCanvas, "handleWebContextMenuAction",
                        Q_ARG(QVariant, QStringLiteral("web:search-selection")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    int const searchTabId = tabMgr->activeTabId();
                    auto const* searchTab = tabMgr->tabById(searchTabId);
                    bool const newTabPlacementOk = searchTab != nullptr
                        && searchTabId != sbSrc
                        && tabMgr->indexOfTab(searchTabId) == sbSrcIdx + 1
                        && searchTab->groupId == sbFolder
                        && searchTab->workspaceId == sbWs
                        && tabMgr->isTabSandboxedSession(*searchTab)
                        && searchTab->url.contains(QStringLiteral("q=Three%20Fingers%20Lookout"));

                    // Search in Mini Ravel stays in Sandboxed Space & private session.
                    auto* peekWinObj = rootObj->findChild<QObject*>(QStringLiteral("peekWindow"));
                    QMetaObject::invokeMethod(webCanvas, "openWebContextMenu",
                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tabMgr->webViewForTab(sbSrc)))),
                        Q_ARG(QVariant, liveSelCtx));
                    QMetaObject::invokeMethod(webCanvas, "handleWebContextMenuAction",
                        Q_ARG(QVariant, QStringLiteral("web:search-selection-peek")));
                    bool const peekOpened = peekWinObj != nullptr
                        && waitUntil([&]() {
                            return peekWinObj->property("visible").toBool()
                                && peekWinObj->property("peekPrivateSession").toBool()
                                && peekWinObj->property("sourceWorkspaceId").toString() == sbWs;
                        }, 3000);
                    auto* peekView = peekWinObj ? peekWinObj->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("peekWebView")) : nullptr;
                    bool const peekPrivateOk = peekOpened
                        && waitUntil([&]() { return peekView != nullptr && peekView->privateSession() && peekView->url().contains(QStringLiteral("q=Three%20Fingers%20Lookout")); }, 5000)
                        && peekView != nullptr
                        && peekView->isPageViewPrivate();
                    if (peekWinObj)
                        QMetaObject::invokeMethod(peekWinObj, "dismissPeek");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    config->setSpaceLoginsMode(sbWs, QStringLiteral("shared"));
                    tabMgr->switchWorkspace(QStringLiteral("default"));
                    config->setSearchEngine(prevEngine);
                    config->setSearchCustomUrl(prevCustomUrl);
                    config->setPeekEnabled(prevPeekEnabled);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    bool const step6SelOk = orderOk && truncatedOk && urlItemOk && noSendBeforeClick && newTabPlacementOk && peekPrivateOk;
                    reportStep(
                        QStringLiteral("6.selection-search-and-sandbox"),
                        step6SelOk,
                        QStringLiteral("order=%1 trunc=%2 urlOpen=%3 noSend=%4 newTabPlace=%5 peekPriv=%6")
                            .arg(orderOk ? "true" : "false",
                                 truncatedOk ? "true" : "false",
                                 urlItemOk ? "true" : "false",
                                 noSendBeforeClick ? "true" : "false",
                                 newTabPlacementOk ? "true" : "false",
                                 peekPrivateOk ? "true" : "false"));
                }

                // Step 7 (RAV-123): Real right-clicks on selected text inside a link, selected web address
                // inside a link, plain link without selection, image inside a link with selected text, and
                // Sandboxed Space privacy on real selected-link right-click.
                {
                    QString const prevEngine = config->searchEngine();
                    QString const prevCustomUrl = config->searchCustomUrl();
                    bool const prevPeekEnabled = config->peekEnabled();
                    config->setSearchEngine(QStringLiteral("kagi"));
                    config->setPeekEnabled(true);
                    tabMgr->switchWorkspace(QStringLiteral("default"));
                    tabMgr->activateTab(srcTab);
                    waitUntil([&]() { return tabMgr->activeWebView() == webView && tabMgr->activeTabId() == srcTab; }, 3000);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    auto evalJsSync = [&](Ravel::RavelWebViewItem* view, QString const& js, int timeoutMs = 4000) -> QString {
                        if (!view)
                            return {};
                        bool done = false;
                        QString out;
                        view->evaluateJavaScript(js, [&](QString const& res) {
                            out = res;
                            done = true;
                        });
                        waitUntil([&]() { return done; }, timeoutMs);
                        return out;
                    };

                    auto selectElementAndCenter = [&](Ravel::RavelWebViewItem* view,
                                                      QString const& selectId,
                                                      QString const& clickId,
                                                      qreal& outCx,
                                                      qreal& outCy,
                                                      QString& outSelected) -> bool {
                        QString const js = QStringLiteral(
                            "(() => {"
                            "  var sel = window.getSelection();"
                            "  sel.removeAllRanges();"
                            "  var selectId = '%1';"
                            "  if (selectId.length > 0) {"
                            "    var se = document.getElementById(selectId);"
                            "    if (!se) return '';"
                            "    var r = document.createRange();"
                            "    r.selectNodeContents(se);"
                            "    sel.addRange(r);"
                            "  }"
                            "  var ce = document.getElementById('%2');"
                            "  if (!ce) return '';"
                            "  if (ce.scrollIntoView) ce.scrollIntoView({ block: 'center', inline: 'center' });"
                            "  var rect = ce.getBoundingClientRect();"
                            "  if (rect.width < 2 || rect.height < 2) return '';"
                            "  var cx = rect.left + rect.width * 0.5;"
                            "  var cy = rect.top + rect.height * 0.5;"
                            "  return Math.round(cx) + ',' + Math.round(cy) + '|' + sel.toString();"
                            "})()")
                                               .arg(selectId, clickId);
                        QString res;
                        bool const ok = waitUntil([&]() {
                            res = evalJsSync(view, js, 1500);
                            return res.contains(QLatin1Char('|')) && res.contains(QLatin1Char(','));
                        }, 4000);
                        if (!ok)
                            return false;
                        qsizetype const pipe = res.indexOf(QLatin1Char('|'));
                        QStringList const xy = res.left(pipe).split(QLatin1Char(','));
                        if (xy.size() != 2)
                            return false;
                        bool okX = false;
                        bool okY = false;
                        outCx = xy.at(0).toDouble(&okX);
                        outCy = xy.at(1).toDouble(&okY);
                        outSelected = res.mid(pipe + 1);
                        return okX && okY;
                    };

                    auto verifyMenuStructure = [](QVariantList const& menuItems) -> bool {
                        QSet<QString> seenIds;
                        QSet<QString> seenLabels;
                        for (int i = 0; i < menuItems.size(); ++i) {
                            QVariantMap const m = menuItems.at(i).toMap();
                            if (m.value(QStringLiteral("separator")).toBool()) {
                                if (i == 0 || i == menuItems.size() - 1
                                    || menuItems.at(i - 1).toMap().value(QStringLiteral("separator")).toBool()) {
                                    return false;
                                }
                                continue;
                            }
                            QString const id = m.value(QStringLiteral("id")).toString();
                            QString const label = m.value(QStringLiteral("label")).toString();
                            if (!id.isEmpty()) {
                                if (seenIds.contains(id))
                                    return false;
                                seenIds.insert(id);
                            }
                            if (!label.isEmpty()) {
                                if (seenLabels.contains(label))
                                    return false;
                                seenLabels.insert(label);
                            }
                        }
                        return !menuItems.isEmpty();
                    };

                    auto nonSepIds = [](QVariantList const& menuItems) -> QStringList {
                        QStringList ids;
                        for (QVariant const& v : menuItems) {
                            QVariantMap const m = v.toMap();
                            if (!m.value(QStringLiteral("separator")).toBool())
                                ids.append(m.value(QStringLiteral("id")).toString());
                        }
                        return ids;
                    };

                    auto itemLabelById = [](QVariantList const& menuItems, QString const& targetId) -> QString {
                        for (QVariant const& v : menuItems) {
                            QVariantMap const m = v.toMap();
                            if (m.value(QStringLiteral("id")).toString() == targetId)
                                return m.value(QStringLiteral("label")).toString();
                        }
                        return {};
                    };

                    auto attachAndRightClick = [&](Ravel::RavelWebViewItem* view,
                                                   qreal cx,
                                                   qreal cy,
                                                   QVariantMap& outCtx,
                                                   QVariantList& outItems) -> bool {
                        if (!view)
                            return false;
                        QObject guard;
                        int seq = 0;
                        QVariantMap lastCtx;
                        QObject::connect(view, &Ravel::RavelWebViewItem::contextMenuRequested, &guard,
                            [&](QVariantMap const& c) {
                                lastCtx = c;
                                ++seq;
                            });
                        QMetaObject::invokeMethod(webContextMenu, "closeInternally");
                        waitUntil([&]() { return !webContextMenu->property("visible").toBool(); }, 1000);
                        int const before = seq;
                        view->sendSyntheticClickForTesting(cx, cy, Qt::RightButton);
                        bool const got = waitUntil([&]() {
                            return seq > before && webContextMenu->property("visible").toBool();
                        }, 3000);
                        if (!got)
                            return false;
                        outCtx = lastCtx;
                        outItems = webContextMenu->property("menuItems").toList();
                        return true;
                    };

                    // 7a. Selected text inside a link ("Linus Torvalds").
                    qreal cx = 0.0;
                    qreal cy = 0.0;
                    QString domSel;
                    QVariantMap ctx7a;
                    QVariantList items7a;
                    bool const rc7a = selectElementAndCenter(webView, QStringLiteral("linus-link"), QStringLiteral("linus-link"), cx, cy, domSel)
                        && domSel == QStringLiteral("Linus Torvalds")
                        && attachAndRightClick(webView, cx, cy, ctx7a, items7a);
                    QStringList const ids7a = nonSepIds(items7a);
                    bool const menu7aOk = rc7a
                        && verifyMenuStructure(items7a)
                        && ctx7a.value(QStringLiteral("kind")).toString() == QStringLiteral("link")
                        && ctx7a.value(QStringLiteral("linkUrl")).toString() == linkedUrl
                        && ctx7a.value(QStringLiteral("hasSelection")).toBool()
                        && ctx7a.value(QStringLiteral("selectedText")).toString() == QStringLiteral("Linus Torvalds")
                        && items7a.size() >= 6
                        && items7a.at(0).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("web:search-selection")
                        && items7a.at(0).toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Search Kagi for \u201CLinus Torvalds\u201D")
                        && items7a.at(1).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("web:search-selection-peek")
                        && items7a.at(1).toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Search in Mini Ravel")
                        && items7a.at(2).toMap().value(QStringLiteral("separator")).toBool()
                        && items7a.at(3).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("web:open-link-new-tab")
                        && items7a.at(4).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("web:open-link-peek")
                        && items7a.at(5).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("web:copy-link")
                        && ids7a.contains(QStringLiteral("web:copy-selection"))
                        && itemLabelById(items7a, QStringLiteral("web:copy-selection")) == QStringLiteral("Copy")
                        && !ids7a.contains(QStringLiteral("web:back"))
                        && !ids7a.contains(QStringLiteral("web:forward"))
                        && !ids7a.contains(QStringLiteral("web:reload"))
                        && !ids7a.contains(QStringLiteral("web:open-fallback"));

                    bool copy7aOk = false;
                    if (menu7aOk) {
                        if (auto* cb = QGuiApplication::clipboard()) {
                            cb->clear(QClipboard::Clipboard);
                            QMetaObject::invokeMethod(webCanvas, "handleWebContextMenuAction",
                                Q_ARG(QVariant, QStringLiteral("web:copy-selection")));
                            bool const copiedTextOk = waitUntil([&]() {
                                return cb->text(QClipboard::Clipboard) == QStringLiteral("Linus Torvalds");
                            }, 2000);
                            QMetaObject::invokeMethod(webCanvas, "handleWebContextMenuAction",
                                Q_ARG(QVariant, QStringLiteral("web:copy-link")));
                            bool const copiedLinkOk = waitUntil([&]() {
                                return cb->text(QClipboard::Clipboard) == linkedUrl;
                            }, 2000);
                            copy7aOk = copiedTextOk && copiedLinkOk;
                        }
                    }

                    // 7b. Selected web address inside a link ("example.com/linux").
                    QVariantMap ctx7b;
                    QVariantList items7b;
                    bool const rc7b = selectElementAndCenter(webView, QStringLiteral("url-link"), QStringLiteral("url-link"), cx, cy, domSel)
                        && domSel == QStringLiteral("example.com/linux")
                        && attachAndRightClick(webView, cx, cy, ctx7b, items7b);
                    QStringList const ids7b = nonSepIds(items7b);
                    bool const menu7bOk = rc7b
                        && verifyMenuStructure(items7b)
                        && ctx7b.value(QStringLiteral("kind")).toString() == QStringLiteral("link")
                        && ctx7b.value(QStringLiteral("hasSelection")).toBool()
                        && ctx7b.value(QStringLiteral("selectedText")).toString() == QStringLiteral("example.com/linux")
                        && items7b.size() >= 7
                        && items7b.at(0).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("web:search-selection")
                        && items7b.at(1).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("web:search-selection-peek")
                        && items7b.at(2).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("web:open-selection-url")
                        && items7b.at(2).toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Open \u201Cexample.com/linux\u201D")
                        && items7b.at(3).toMap().value(QStringLiteral("separator")).toBool()
                        && items7b.at(4).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("web:open-link-new-tab")
                        && items7b.at(5).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("web:open-link-peek")
                        && items7b.at(6).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("web:copy-link")
                        && !ids7b.contains(QStringLiteral("web:back"))
                        && !ids7b.contains(QStringLiteral("web:forward"))
                        && !ids7b.contains(QStringLiteral("web:reload"))
                        && !ids7b.contains(QStringLiteral("web:open-fallback"));

                    // 7c. Plain link right-click with NO selection (unchanged) + no stale leak from prior selection.
                    QVariantMap ctx7c;
                    QVariantList items7c;
                    bool const rc7c = selectElementAndCenter(webView, QString(), QStringLiteral("linus-link"), cx, cy, domSel)
                        && domSel.isEmpty()
                        && attachAndRightClick(webView, cx, cy, ctx7c, items7c);
                    QStringList const ids7c = nonSepIds(items7c);
                    bool const plainLinkOk = rc7c
                        && verifyMenuStructure(items7c)
                        && ctx7c.value(QStringLiteral("kind")).toString() == QStringLiteral("link")
                        && ctx7c.value(QStringLiteral("linkUrl")).toString() == linkedUrl
                        && !ctx7c.value(QStringLiteral("hasSelection")).toBool()
                        && ctx7c.value(QStringLiteral("selectedText")).toString().isEmpty()
                        && ids7c.size() >= 7
                        && ids7c.at(0) == QStringLiteral("web:open-link-new-tab")
                        && ids7c.at(1) == QStringLiteral("web:open-link-peek")
                        && ids7c.at(2) == QStringLiteral("web:copy-link")
                        && ids7c.contains(QStringLiteral("web:back"))
                        && ids7c.contains(QStringLiteral("web:forward"))
                        && ids7c.contains(QStringLiteral("web:reload"))
                        && ids7c.contains(QStringLiteral("web:open-fallback"))
                        && !ids7c.contains(QStringLiteral("web:search-selection"))
                        && !ids7c.contains(QStringLiteral("web:search-selection-peek"))
                        && !ids7c.contains(QStringLiteral("web:open-selection-url"))
                        && !ids7c.contains(QStringLiteral("web:copy-selection"));

                    // First select + right-click #linus-link to populate m_lastContextSelectedText, then
                    // left-click plain heading text to naturally clear the selection, then right-click
                    // #hero-link (without touching selection in JS) to confirm zero stale selection leaks.
                    QVariantMap ctx7cPrime;
                    QVariantList items7cPrime;
                    bool const rc7cPrime = selectElementAndCenter(webView, QStringLiteral("linus-link"), QStringLiteral("linus-link"), cx, cy, domSel)
                        && domSel == QStringLiteral("Linus Torvalds")
                        && attachAndRightClick(webView, cx, cy, ctx7cPrime, items7cPrime)
                        && ctx7cPrime.value(QStringLiteral("hasSelection")).toBool();
                    QMetaObject::invokeMethod(webContextMenu, "closeInternally");
                    waitUntil([&]() { return !webContextMenu->property("visible").toBool(); }, 1000);
                    bool selectionCleared = false;
                    if (rc7cPrime) {
                        webView->sendSyntheticClickForTesting(40.0, 40.0, Qt::LeftButton);
                        selectionCleared = waitUntil([&]() {
                            return evalJsSync(webView, QStringLiteral("window.getSelection().toString()"), 1000).isEmpty();
                        }, 2000);
                    }
                    QString heroCoords;
                    qreal heroCx = 0.0;
                    qreal heroCy = 0.0;
                    bool heroRectOk = false;
                    if (selectionCleared) {
                        heroRectOk = waitUntil([&]() {
                            heroCoords = evalJsSync(
                                webView,
                                QStringLiteral(
                                    "(() => {"
                                    "  var ce = document.getElementById('hero-link');"
                                    "  if (!ce) return '';"
                                    "  if (ce.scrollIntoView) ce.scrollIntoView({ block: 'center', inline: 'center' });"
                                    "  var rect = ce.getBoundingClientRect();"
                                    "  if (rect.width < 2 || rect.height < 2) return '';"
                                    "  return Math.round(rect.left + rect.width * 0.5) + ',' + Math.round(rect.top + rect.height * 0.5);"
                                    "})()"),
                                1500);
                            return heroCoords.contains(QLatin1Char(','));
                        }, 4000);
                        if (heroRectOk) {
                            QStringList const xy = heroCoords.split(QLatin1Char(','));
                            bool okX = false;
                            bool okY = false;
                            heroCx = xy.value(0).toDouble(&okX);
                            heroCy = xy.value(1).toDouble(&okY);
                            heroRectOk = (xy.size() == 2 && okX && okY);
                        }
                    }
                    QVariantMap ctx7cStale;
                    QVariantList items7cStale;
                    bool const rc7cStale = heroRectOk
                        && attachAndRightClick(webView, heroCx, heroCy, ctx7cStale, items7cStale);
                    QStringList const ids7cStale = nonSepIds(items7cStale);
                    bool const noStaleOk = rc7cStale
                        && verifyMenuStructure(items7cStale)
                        && ctx7cStale.value(QStringLiteral("kind")).toString() == QStringLiteral("link")
                        && !ctx7cStale.value(QStringLiteral("hasSelection")).toBool()
                        && ctx7cStale.value(QStringLiteral("selectedText")).toString().isEmpty()
                        && !ids7cStale.contains(QStringLiteral("web:search-selection"))
                        && !ids7cStale.contains(QStringLiteral("web:search-selection-peek"))
                        && !ids7cStale.contains(QStringLiteral("web:open-selection-url"));

                    // 7d. Image inside a link WITH selected text.
                    QVariantMap ctx7d;
                    QVariantList items7d;
                    bool const rc7d = selectElementAndCenter(webView, QStringLiteral("img-link"), QStringLiteral("linked-img"), cx, cy, domSel)
                        && domSel.contains(QStringLiteral("Penguin Portrait"))
                        && attachAndRightClick(webView, cx, cy, ctx7d, items7d);
                    QStringList const ids7d = nonSepIds(items7d);
                    int const idxSearch = ids7d.indexOf(QStringLiteral("web:search-selection"));
                    int const idxSearchPeek = ids7d.indexOf(QStringLiteral("web:search-selection-peek"));
                    int const idxOpenLink = ids7d.indexOf(QStringLiteral("web:open-link-new-tab"));
                    int const idxPeekLink = ids7d.indexOf(QStringLiteral("web:open-link-peek"));
                    int const idxCopyLink = ids7d.indexOf(QStringLiteral("web:copy-link"));
                    int const idxCopyImgAddr = ids7d.indexOf(QStringLiteral("web:copy-image-address"));
                    int const idxCopySel = ids7d.indexOf(QStringLiteral("web:copy-selection"));
                    bool hasSepBetweenSelAndLink = false;
                    bool hasSepBetweenLinkAndImg = false;
                    {
                        int posCopyLink = -1;
                        int posOpenLink = -1;
                        int posSearchPeek = -1;
                        int posCopyImgAddr = -1;
                        for (int i = 0; i < items7d.size(); ++i) {
                            QString const id = items7d.at(i).toMap().value(QStringLiteral("id")).toString();
                            if (id == QStringLiteral("web:search-selection-peek"))
                                posSearchPeek = i;
                            else if (id == QStringLiteral("web:open-link-new-tab"))
                                posOpenLink = i;
                            else if (id == QStringLiteral("web:copy-link"))
                                posCopyLink = i;
                            else if (id == QStringLiteral("web:copy-image-address"))
                                posCopyImgAddr = i;
                        }
                        if (posSearchPeek >= 0 && posOpenLink > posSearchPeek) {
                            for (int i = posSearchPeek + 1; i < posOpenLink; ++i) {
                                if (items7d.at(i).toMap().value(QStringLiteral("separator")).toBool())
                                    hasSepBetweenSelAndLink = true;
                            }
                        }
                        if (posCopyLink >= 0 && posCopyImgAddr > posCopyLink) {
                            for (int i = posCopyLink + 1; i < posCopyImgAddr; ++i) {
                                if (items7d.at(i).toMap().value(QStringLiteral("separator")).toBool())
                                    hasSepBetweenLinkAndImg = true;
                            }
                        }
                    }
                    bool const imgLinkOk = rc7d
                        && verifyMenuStructure(items7d)
                        && ctx7d.value(QStringLiteral("kind")).toString() == QStringLiteral("image")
                        && ctx7d.value(QStringLiteral("linkUrl")).toString() == linkedUrl
                        && !ctx7d.value(QStringLiteral("imageUrl")).toString().isEmpty()
                        && ctx7d.value(QStringLiteral("hasSelection")).toBool()
                        && ctx7d.value(QStringLiteral("selectedText")).toString().contains(QStringLiteral("Penguin Portrait"))
                        && idxSearch == 0
                        && idxSearchPeek == 1
                        && hasSepBetweenSelAndLink
                        && idxOpenLink > idxSearchPeek
                        && idxPeekLink == idxOpenLink + 1
                        && idxCopyLink == idxPeekLink + 1
                        && hasSepBetweenLinkAndImg
                        && idxCopyImgAddr > idxCopyLink
                        && idxCopySel > idxCopyImgAddr
                        && !ids7d.contains(QStringLiteral("web:back"))
                        && !ids7d.contains(QStringLiteral("web:forward"))
                        && !ids7d.contains(QStringLiteral("web:reload"))
                        && !ids7d.contains(QStringLiteral("web:open-fallback"));

                    // 7e. Sandboxed Space privacy on real selected-link right-click.
                    config->setSearchEngine(QStringLiteral("custom"));
                    config->setSearchCustomUrl(QStringLiteral("http://127.0.0.1:%1/context-actions?q=%s").arg(verifyPeekHttpServer.port()));
                    QString const sbWs = tabMgr->createWorkspace(QStringLiteral("RAV123 Link Sandbox"));
                    config->setSpaceLoginsMode(sbWs, QStringLiteral("sandboxed"));
                    tabMgr->switchWorkspace(sbWs);
                    int const sbSrc = tabMgr->createTab(pageUrl, true, -1, true);
                    waitUntil([&]() { return tabMgr->activeTabId() == sbSrc && tabMgr->activeWebView() != nullptr; }, 3000);
                    auto* sbView = tabMgr->activeWebView();
                    bool sbLoaded = false;
                    QObject sbLoadGuard;
                    if (sbView) {
                        QObject::connect(sbView, &Ravel::RavelWebViewItem::loadFinished, &sbLoadGuard, [&](QString const& u) {
                            if (u.contains(QStringLiteral("/context-actions")))
                                sbLoaded = true;
                        });
                        waitUntil([&]() { return sbLoaded && sbView->title().contains(QStringLiteral("Ravel Guide")); }, 8000);
                    }

                    QVariantMap sbCtx1;
                    QVariantList sbItems1;
                    bool const sbRc1 = sbLoaded
                        && selectElementAndCenter(sbView, QStringLiteral("linus-link"), QStringLiteral("linus-link"), cx, cy, domSel)
                        && domSel == QStringLiteral("Linus Torvalds")
                        && attachAndRightClick(sbView, cx, cy, sbCtx1, sbItems1)
                        && sbCtx1.value(QStringLiteral("hasSelection")).toBool()
                        && nonSepIds(sbItems1).contains(QStringLiteral("web:search-selection"));
                    bool sbTabPrivateOk = false;
                    if (sbRc1) {
                        QMetaObject::invokeMethod(webCanvas, "handleWebContextMenuAction",
                            Q_ARG(QVariant, QStringLiteral("web:search-selection")));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                        int const searchTabId = tabMgr->activeTabId();
                        auto const* searchTab = tabMgr->tabById(searchTabId);
                        sbTabPrivateOk = searchTab != nullptr
                            && searchTabId != sbSrc
                            && searchTab->workspaceId == sbWs
                            && tabMgr->isTabSandboxedSession(*searchTab)
                            && searchTab->url.contains(QStringLiteral("q=Linus%20Torvalds"));
                    }

                    tabMgr->activateTab(sbSrc);
                    waitUntil([&]() { return tabMgr->activeTabId() == sbSrc && tabMgr->activeWebView() == sbView; }, 3000);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QVariantMap sbCtx2;
                    QVariantList sbItems2;
                    bool const sbRc2 = sbLoaded
                        && selectElementAndCenter(sbView, QStringLiteral("linus-link"), QStringLiteral("linus-link"), cx, cy, domSel)
                        && domSel == QStringLiteral("Linus Torvalds")
                        && attachAndRightClick(sbView, cx, cy, sbCtx2, sbItems2)
                        && sbCtx2.value(QStringLiteral("hasSelection")).toBool()
                        && nonSepIds(sbItems2).contains(QStringLiteral("web:search-selection-peek"));
                    auto* peekWinObj = rootObj->findChild<QObject*>(QStringLiteral("peekWindow"));
                    bool sbPeekOpened = false;
                    bool sbPeekUrlOk = false;
                    bool sbPeekPrivOk = false;
                    bool sbPeekPrivateOk = false;
                    QString sbPeekUrl;
                    auto peekViewNow = [&]() -> Ravel::RavelWebViewItem* {
                        return peekWinObj ? peekWinObj->property("activeWebView").value<Ravel::RavelWebViewItem*>() : nullptr;
                    };
                    if (sbRc2) {
                        QMetaObject::invokeMethod(webCanvas, "handleWebContextMenuAction",
                            Q_ARG(QVariant, QStringLiteral("web:search-selection-peek")));
                        QMetaObject::invokeMethod(webContextMenu, "closeInternally");
                        sbPeekOpened = peekWinObj != nullptr
                            && waitUntil([&]() {
                                return peekWinObj->property("visible").toBool()
                                    && peekWinObj->property("peekPrivateSession").toBool()
                                    && peekWinObj->property("sourceWorkspaceId").toString() == sbWs;
                            }, 3000);
                        sbPeekUrlOk = sbPeekOpened
                            && waitUntil([&]() {
                                auto* pv = peekViewNow();
                                if (pv)
                                    sbPeekUrl = pv->url();
                                return pv != nullptr && pv->privateSession() && pv->url().contains(QStringLiteral("q=Linus%20Torvalds"));
                            }, 5000);
                        auto* pv = peekViewNow();
                        sbPeekPrivOk = pv != nullptr && pv->isPageViewPrivate();
                        sbPeekPrivateOk = sbPeekOpened && sbPeekUrlOk && sbPeekPrivOk;
                    }
                    if (peekWinObj) {
                        QMetaObject::invokeMethod(peekWinObj, "dismissPeek");
                        waitUntil([&]() {
                            return !peekWinObj->property("visible").toBool()
                                && !peekWinObj->property("peekActive").toBool();
                        }, 2000);
                    }
                    QMetaObject::invokeMethod(webContextMenu, "closeInternally");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    config->setSpaceLoginsMode(sbWs, QStringLiteral("shared"));
                    tabMgr->switchWorkspace(QStringLiteral("default"));
                    config->setSearchEngine(prevEngine);
                    config->setSearchCustomUrl(prevCustomUrl);
                    config->setPeekEnabled(prevPeekEnabled);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    bool const step7SelLinkOk = menu7aOk && copy7aOk && menu7bOk && plainLinkOk && noStaleOk && imgLinkOk && sbTabPrivateOk && sbPeekPrivateOk;
                    reportStep(
                        QStringLiteral("7.selected-link-and-image-context-menu"),
                        step7SelLinkOk,
                        QStringLiteral("linkSel=%1(kind=%2,has=%3,txt='%4') copy=%5 urlLink=%6 plain=%7 noStale=%8(clr=%9,has=%10) imgLink=%11(kind=%12,has=%13,link=%14) sbTab=%15 sbPeek=%16(rc=%17,open=%18,urlOk=%19,priv=%20,url='%21')")
                            .arg(menu7aOk ? "true" : "false",
                                 ctx7a.value(QStringLiteral("kind")).toString(),
                                 ctx7a.value(QStringLiteral("hasSelection")).toBool() ? "true" : "false",
                                 ctx7a.value(QStringLiteral("selectedText")).toString(),
                                 copy7aOk ? "true" : "false",
                                 menu7bOk ? "true" : "false",
                                 plainLinkOk ? "true" : "false",
                                 noStaleOk ? "true" : "false",
                                 selectionCleared ? "true" : "false",
                                 ctx7cStale.value(QStringLiteral("hasSelection")).toBool() ? "true" : "false",
                                 imgLinkOk ? "true" : "false",
                                 ctx7d.value(QStringLiteral("kind")).toString(),
                                 ctx7d.value(QStringLiteral("hasSelection")).toBool() ? "true" : "false",
                                 ctx7d.value(QStringLiteral("linkUrl")).toString().isEmpty() ? "empty" : "set",
                                 sbTabPrivateOk ? "true" : "false",
                                 sbPeekPrivateOk ? "true" : "false",
                                 sbRc2 ? "true" : "false",
                                 sbPeekOpened ? "true" : "false",
                                 sbPeekUrlOk ? "true" : "false",
                                 sbPeekPrivOk ? "true" : "false",
                                 sbPeekUrl));
                }

                // Step 8: Zero QML warnings & zero touches to live ~/.config/ravel or $XDG_RUNTIME_DIR/ravel
                QMetaObject::invokeMethod(webContextMenu, "closeInternally");
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                actionsMgr->clearTestingOverrides();
                QFileInfo const cfgAfter(realUserRavelConfigDir);
                bool const cfgUntouched = (cfgAfter.exists() == realUserRavelExistedBefore)
                    && ((!cfgAfter.exists()) || cfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);
                bool runtimeUntouched = true;
                if (!realUserRavelRuntimeDir.isEmpty()) {
                    QFileInfo const rtAfter(realUserRavelRuntimeDir);
                    runtimeUntouched = (rtAfter.exists() == realRuntimeExistedBefore)
                        && ((!rtAfter.exists()) || rtAfter.lastModified().toMSecsSinceEpoch() == realRuntimeMtimeBefore);
                }
                bool const step8Ok = qmlWarnings.isEmpty() && cfgUntouched && runtimeUntouched;
                reportStep(
                    QStringLiteral("8.warnings-and-isolation"),
                    step8Ok,
                    QStringLiteral("qmlWarnings=%1 configUntouched=%2 runtimeUntouched=%3")
                        .arg(QString::number(qmlWarnings.size()),
                             cfgUntouched ? QStringLiteral("true") : QStringLiteral("false"),
                             runtimeUntouched ? QStringLiteral("true") : QStringLiteral("false")));

                if (ctxFailures > 0) {
                    std::cerr << "ravel-shell: verify-context-actions FAILED (" << ctxFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-context-actions OK (8/8 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
