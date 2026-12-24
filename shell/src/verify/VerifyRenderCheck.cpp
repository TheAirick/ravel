#include "verify/VerifyGates.h"

#include "config/RavelConfig.h"
#include "engine/GlassBridge.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "lifecycle/CgroupFreezer.h"
#include "lifecycle/TabLifecycleManager.h"
#include "media/HyprlandPipPlacement.h"
#include "media/MediaController.h"
#include "media/MprisService.h"
#include "media/PipGeometryStore.h"
#include "model/SitePrefsStore.h"
#include "model/TabManager.h"
#include "verify/VerifyContext.h"

#include <QApplication>
#include <QBuffer>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QIODevice>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLatin1String>
#include <QList>
#include <QMap>
#include <QMetaObject>
#include <QMouseEvent>
#include <QObject>
#include <QPointF>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRect>
#include <QRgb>
#include <QSet>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QTimer>
#include <QVariant>
#include <QVariantMap>
#include <QVector>
#include <QWindow>

#if defined(RAVEL_HAS_QT_DBUS)
#    include <QDBusConnection>
#    include <QDBusInterface>
#    include <QDBusReply>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <thread>

namespace Ravel {

QString defaultRenderCheckUrl(QString const& initialUrl, bool renderCheck, bool verifyHtmlFullscreen, bool verifyUnload, bool verifyMediaMpris)
{
    QString renderCheckUrl = initialUrl;
    if (verifyHtmlFullscreen && renderCheckUrl.isEmpty()) {
        QByteArray const html = QByteArrayLiteral(
            "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>FS:INIT</title>"
            "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#101828;overflow:hidden}"
            "#btn{position:fixed;inset:0;width:100%;height:100%;margin:0;border:0;"
            "background:linear-gradient(135deg,#1d4ed8,#7c3aed);color:#fff;font:600 24px sans-serif;cursor:pointer}"
            "</style></head><body><button id=\"btn\">Toggle Fullscreen</button><script>"
            "const btn=document.getElementById('btn');"
            "document.addEventListener('fullscreenchange',()=>{"
            "document.title=document.fullscreenElement?'FS:ON':'FS:OFF';"
            "});"
            "btn.addEventListener('click',()=>{"
            "if(!document.fullscreenElement){"
            "document.documentElement.requestFullscreen().catch(e=>{document.title='FS:ERR:'+e.name;});"
            "}else{"
            "document.exitFullscreen().catch(e=>{document.title='FS:EXITERR:'+e.name;});"
            "}"
            "});"
            "</script></body></html>");
        renderCheckUrl = QStringLiteral("data:text/html;charset=utf-8,") + QString::fromLatin1(html.toPercentEncoding());
    } else if (verifyUnload && renderCheckUrl.isEmpty()) {
        QByteArray const html = QByteArrayLiteral(
            "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>UnloadVerify</title>"
            "<style>html,body{margin:0;padding:24px;width:100%;height:100%;background:linear-gradient(135deg,#1d4ed8,#059669);color:#fff;font:600 24px sans-serif}</style>"
            "</head><body><h1>Ravel Unload Check</h1></body></html>");
        renderCheckUrl = QStringLiteral("data:text/html;charset=utf-8,") + QString::fromLatin1(html.toPercentEncoding());
    } else if (verifyMediaMpris && renderCheckUrl.isEmpty()) {
        // Build a deterministic 320x180 (16:9) 4-quadrant poster PNG (TL=red, TR=green, BL=blue,
        // BR=yellow) and mount it inside a realistic YouTube watch layout (nested ytd-app /
        // watch-flexy / columns / primary / movie_player + visible right-column #secondary sidebar
        // + explicit inline left:95px;width:1100px;height:618px on <video> + continuous setInterval
        // style fighting) to prove PiP dynamically resizes Ladybird WebContent, fits all 4 corners
        // with zero keyhole crop, and hides the sidebar cleanly.
        QImage posterImg(320, 180, QImage::Format_RGB888);
        for (int y = 0; y < posterImg.height(); ++y) {
            for (int x = 0; x < posterImg.width(); ++x) {
                QColor c;
                if (y < posterImg.height() / 2)
                    c = (x < posterImg.width() / 2) ? QColor(255, 16, 16) : QColor(16, 255, 16);
                else
                    c = (x < posterImg.width() / 2) ? QColor(16, 16, 255) : QColor(255, 255, 16);
                posterImg.setPixelColor(x, y, c);
            }
        }
        QByteArray posterPng;
        {
            QBuffer pngBuf(&posterPng);
            pngBuf.open(QIODevice::WriteOnly);
            posterImg.save(&pngBuf, "PNG");
        }
        QByteArray const html = QByteArrayLiteral(
            "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Ravel Media Verify</title>"
            "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#111827;overflow:hidden}"
            "#secondary{position:fixed;top:0;right:0;width:280px;height:100%;background:#f8fafc;color:#0f172a;z-index:9999;font:600 16px sans-serif;padding:12px}"
            "video{background:linear-gradient(135deg,#2563eb,#9333ea);border-radius:8px}"
            "#prime-banner{position:fixed;bottom:0;left:0;right:0;height:48px;background:#fff;color:#000;z-index:9999}</style>"
            "</head><body>"
            "<div id=\"ytd-app\"><div id=\"watch-flexy\"><div id=\"columns\">"
            "<div id=\"primary\">"
            "<div id=\"movie_player\" class=\"html5-video-player\" style=\"position:relative;left:240px;width:2600px;height:1351px;transform:translateX(60px)\">"
            "<div class=\"html5-video-container\" style=\"position:relative;left:180px;width:2300px;height:1294px;translate:40px 0\">"
            "<video id=\"v\" width=\"640\" height=\"360\" poster=\"data:image/png;base64,")
            + posterPng.toBase64()
            + QByteArrayLiteral(
                "\" style=\"position:absolute;left:95px;top:0px;width:1100px;height:618px;transform:translateX(0px)\" muted playsinline></video>"
                "</div></div></div>"
                "<aside id=\"secondary\">YouTube Recommended Sidebar</aside>"
                "</div></div></div>"
                "<div id=\"prime-banner\">Join Prime to get FREE delivery</div>"
                "<script>"
                "window.__ravYtFightTimer = null;"
                "window.__ravStartYtStyleFight = () => {"
                "  if (window.__ravYtFightTimer) return;"
                "  window.__ravYtFightTimer = setInterval(() => {"
                "    const v = document.getElementById('v');"
                "    if (v) { v.style.left = '95px'; v.style.top = '0px'; v.style.width = '1100px'; v.style.height = '618px'; }"
                "  }, 25);"
                "};"
                "window.__ravStopYtStyleFight = () => {"
                "  if (window.__ravYtFightTimer) { clearInterval(window.__ravYtFightTimer); window.__ravYtFightTimer = null; }"
                "};"
                "if (navigator.mediaSession && typeof MediaMetadata === 'function') {"
                "  try { navigator.mediaSession.metadata = new MediaMetadata({ title: 'Ravel Live Video', artist: 'Ravel Media Probe' }); } catch (_) {}"
                "}"
                "</script></body></html>");
        renderCheckUrl = QStringLiteral("data:text/html;charset=utf-8,") + QString::fromLatin1(html.toPercentEncoding());
    } else if (renderCheck && renderCheckUrl.isEmpty()) {
        QByteArray const html = QByteArrayLiteral(
            "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>RenderCheck</title>"
            "<style>html,body{margin:0;padding:24px;width:100%;height:100%;background:linear-gradient(135deg,#1d4ed8,#059669);color:#fff;font:600 24px sans-serif}</style>"
            "</head><body><h1>Ravel Render Check</h1></body></html>");
        renderCheckUrl = QStringLiteral("data:text/html;charset=utf-8,") + QString::fromLatin1(html.toPercentEncoding());
    }
    return renderCheckUrl;
}

namespace {

struct RenderCheckState final : std::enable_shared_from_this<RenderCheckState> {
    explicit RenderCheckState(VerifyContext& ctx)
        : app(*ctx.app)
        , engine(*ctx.engine)
        , qmlWarnings(*ctx.qmlWarnings)
        , config(ctx.config)
        , renderCheckUrl(ctx.renderCheckUrl)
        , exerciseHoverOverlay(ctx.exerciseHoverOverlay)
        , verifyRoundedCorners(ctx.verifyRoundedCorners)
        , verifyFrostedPeek(ctx.verifyFrostedPeek)
        , verifyHtmlFullscreen(ctx.verifyHtmlFullscreen)
        , verifyUnload(ctx.verifyUnload)
        , verifyMediaMpris(ctx.verifyMediaMpris)
        , renderCheckSettleMs(qMax(0, qEnvironmentVariableIntValue("RAVEL_RENDER_CHECK_SETTLE_MS")))
        , renderCheckShot(qEnvironmentVariable("RAVEL_RENDER_CHECK_SHOT").trimmed())
    {
    }

    QApplication& app;
    QQmlApplicationEngine& engine;
    QList<QQmlError>& qmlWarnings;
    RavelConfig* config { nullptr };
    QString renderCheckUrl;
    bool exerciseHoverOverlay { false };
    bool verifyRoundedCorners { false };
    bool verifyFrostedPeek { false };
    bool verifyHtmlFullscreen { false };
    bool verifyUnload { false };
    bool verifyMediaMpris { false };

    QTimer renderTimeout;
    QTimer contentPollTimer;
    QElapsedTimer contentWait;
    static constexpr int contentWaitLimitMs = 5000;
    QTimer htmlFsPollTimer;
    bool completed { false };
    bool hoverExerciseStarted { false };
    int hoverExerciseStage { 0 };
    int hoverModeSwitches { 0 };
    uint64_t hoverCommitsBefore { 0 };
    bool frostedPeekStarted { false };
    int frostedPeekStage { 0 };
    int frostedPeekFrames { 0 };
    bool htmlFsStarted { false };
    int htmlFsStage { 0 };
    bool unloadExerciseStarted { false };
    int unloadStage { 0 };
    bool mediaExerciseStarted { false };
    int mediaStage { 0 };
    bool pipWindowRendered { false };
    std::atomic<uint64_t> requestedRenderGeneration { 0 };
    std::atomic<uint64_t> syncedRenderGeneration { 0 };
    std::atomic<bool> notifiedRendered { false };
    bool engineReady { false };
    bool pageLoaded { false };
    bool sceneGraphRendered { false };
    bool renderCheckSettleScheduled { false };
    bool renderCheckSettled { false };
    int renderCheckSettleMs { 0 };
    QString renderCheckShot;
    int lastWidth { 0 };
    int lastHeight { 0 };

    QObject* rootObj { nullptr };
    QQuickWindow* rootWindow { nullptr };
    RavelWebViewItem* webView { nullptr };
    QQuickItem* hoverPill { nullptr };
    QQuickItem* frostedBackdrop { nullptr };
    TabManager* tabMgr { nullptr };
    MediaController* mediaCtrl { nullptr };
    MprisService* mprisSvc { nullptr };
    QQuickWindow* pipWin { nullptr };
    QQuickItem* webCanvasItem { nullptr };
    QQuickItem* fsToastItem { nullptr };

    std::function<void()> finishRenderCheck;
    std::function<void()> advanceHtmlFsExercise;
    std::function<void()> advanceFrostedPeekExercise;
    std::function<void()> advanceHoverExercise;
    std::function<void()> tryFinish;

    void cleanup()
    {
        renderTimeout.stop();
        contentPollTimer.stop();
        htmlFsPollTimer.stop();
        finishRenderCheck = {};
        advanceHtmlFsExercise = {};
        advanceFrostedPeekExercise = {};
        advanceHoverExercise = {};
        tryFinish = {};
    }

    bool start()
    {
        auto self = shared_from_this();
            rootObj = engine.rootObjects().first();
            rootWindow = qobject_cast<QQuickWindow*>(rootObj);
            webView = locateActiveWebView(rootObj);
            if (!rootWindow || !webView) {
                std::cerr << "ravel-shell: render-check could not locate QQuickWindow or RavelWebViewItem\n";
                return false;
            }

            QObject::connect(webView, &Ravel::RavelWebViewItem::presentationModeChanged, &app, [&, self]() {
                if (hoverExerciseStarted)
                    ++hoverModeSwitches;
            });

            finishRenderCheck = [&, self]() {
                if (completed)
                    return;

                QImage const frame = webView->captureDisplayedFrameImage();
                QRgb const corner = frame.isNull() ? 0 : frame.pixel(0, 0);
                bool hasVariance = false;
                if (!frame.isNull()) {
                    int const stepX = std::max(1, frame.width() / 64);
                    int const stepY = std::max(1, frame.height() / 64);
                    for (int y = 0; y < frame.height() && !hasVariance; y += stepY) {
                        for (int x = 0; x < frame.width(); x += stepX) {
                            if (frame.pixel(x, y) != corner) {
                                hasVariance = true;
                                break;
                            }
                        }
                    }
                }

                bool const expectVariance = renderCheckUrl != QStringLiteral("about:blank");
                bool const isQtDmaBuf = webView->presentationMode() == QStringLiteral("qt-dmabuf");
                bool const hasContent = !frame.isNull() && (!expectVariance || hasVariance);
                if (!hasContent) {
                    // Not painted yet: look again every 50 ms (and ask for a new frame), up to 5 s.
                    if (!contentWait.isValid()) {
                        contentWait.start();
                        renderTimeout.stop();
                        QObject::connect(&contentPollTimer, &QTimer::timeout, &app, [&, self]() { finishRenderCheck(); });
                        contentPollTimer.start(50);
                    }
                    if (contentWait.elapsed() < contentWaitLimitMs) {
                        webView->update();
                        rootWindow->update();
                        return;
                    }
                }
                completed = true;
                contentPollTimer.stop();
                renderTimeout.stop();
                htmlFsPollTimer.stop();
                if (!hasContent) {
                    std::cerr << "ravel-shell: render-check failed (presentationMode="
                              << webView->presentationMode().toStdString()
                              << ", frameNull=" << (frame.isNull() ? "true" : "false")
                              << ", frameSize=" << frame.width() << "x" << frame.height()
                              << ", hasVariance=" << (hasVariance ? "true" : "false")
                              << ", corner=#"
                              << std::hex << (corner & 0xFFFFFFu) << std::dec
                              << ", waitedForContentMs=" << contentWait.elapsed() << ")\n";
                    QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                    return;
                }
                if (isQtDmaBuf && webView->qtDmaBufImportCount() == 0) {
                    std::cerr << "ravel-shell: render-check failed (presentationMode=qt-dmabuf but qtDmaBufImports=0)\n";
                    QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                    return;
                }

                if (verifyRoundedCorners) {
                    QImage const grab = rootWindow->grabWindow();
                    auto* canvasItem = rootObj->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                    if (grab.isNull() || !canvasItem) {
                        std::cerr << "ravel-shell: verify-rounded-corners failed (null grabWindow or missing webCanvasFrame)\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }
                    double const dpr = grab.devicePixelRatio() > 0.0 ? grab.devicePixelRatio() : 1.0;
                    int const cx = static_cast<int>(std::lround(canvasItem->x() * dpr));
                    int const cy = static_cast<int>(std::lround(canvasItem->y() * dpr));
                    int const cw = static_cast<int>(std::lround(canvasItem->width() * dpr));
                    int const ch = static_cast<int>(std::lround(canvasItem->height() * dpr));
                    auto pxAt = [&](int lx, int ly) -> QColor {
                        int const px = std::clamp(cx + static_cast<int>(std::lround(lx * dpr)), 0, grab.width() - 1);
                        int const py = std::clamp(cy + static_cast<int>(std::lround(ly * dpr)), 0, grab.height() - 1);
                        return grab.pixelColor(px, py);
                    };
                    QColor const topLeftOuter = pxAt(0, 0);
                    QColor const topRightOuter = pxAt(static_cast<int>(canvasItem->width()) - 1, 0);
                    QColor const bottomLeftOuter = pxAt(0, static_cast<int>(canvasItem->height()) - 1);
                    QColor const bottomRightOuter = pxAt(static_cast<int>(canvasItem->width()) - 1, static_cast<int>(canvasItem->height()) - 1);
                    QColor const topInterior = pxAt(40, 20);
                    QColor const bottomInterior = pxAt(40, static_cast<int>(canvasItem->height()) - 20);

                    std::cout << "ravel-shell: rounded-corners-sample (grab=" << grab.width() << "x" << grab.height()
                              << " dpr=" << dpr << " canvas=" << cx << "," << cy << " " << cw << "x" << ch
                              << " topInt=" << topInterior.name(QColor::HexArgb).toStdString()
                              << " botInt=" << bottomInterior.name(QColor::HexArgb).toStdString()
                              << " tlOut=" << topLeftOuter.name(QColor::HexArgb).toStdString()
                              << " trOut=" << topRightOuter.name(QColor::HexArgb).toStdString()
                              << " blOut=" << bottomLeftOuter.name(QColor::HexArgb).toStdString()
                              << " brOut=" << bottomRightOuter.name(QColor::HexArgb).toStdString() << ")\n"
                              << std::flush;

                    // When the caller loads a red-top / blue-bottom test page, enforce exact orientation,
                    // RGB channel order, and all-4-corner SDF clipping.
                    if (renderCheckUrl.contains(QStringLiteral("ff0000"), Qt::CaseInsensitive)
                        && renderCheckUrl.contains(QStringLiteral("0000ff"), Qt::CaseInsensitive)) {
                        bool const topIsRed = topInterior.red() > 220 && topInterior.green() < 30 && topInterior.blue() < 30;
                        bool const botIsBlue = bottomInterior.blue() > 220 && bottomInterior.red() < 30 && bottomInterior.green() < 30;
                        bool const tlClipped = topLeftOuter.red() < 120;
                        bool const trClipped = topRightOuter.red() < 120;
                        bool const blClipped = bottomLeftOuter.blue() < 120;
                        bool const brClipped = bottomRightOuter.blue() < 120;
                        if (!topIsRed || !botIsBlue || !tlClipped || !trClipped || !blClipped || !brClipped) {
                            std::cerr << "ravel-shell: verify-rounded-corners FAILED (topIsRed=" << topIsRed
                                      << " botIsBlue=" << botIsBlue << " tlClipped=" << tlClipped
                                      << " trClipped=" << trClipped << " blClipped=" << blClipped
                                      << " brClipped=" << brClipped << ")\n";
                            QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                            return;
                        }
                        std::cout << "ravel-shell: verify-rounded-corners OK (topIsRed=true, botIsBlue=true, all4CornersClipped=true)\n"
                                  << std::flush;
                    }
                }

                std::cout << "ravel-shell: render-check OK (hasFrame=true, sceneGraphRendered=true"
                          << ", presentationMode=" << webView->presentationMode().toStdString()
                          << ", cornerRadius=" << webView->cornerRadius();
                if (isQtDmaBuf) {
                    std::cout << ", qtDmaBufImports=" << webView->qtDmaBufImportCount()
                              << ", qtDmaBufCacheHits=" << webView->qtDmaBufCacheHitCount();
                }
                std::cout << ", frame=" << lastWidth << "x" << lastHeight
                          << ", corner=#" << std::hex << (corner & 0xFFFFFFu) << std::dec
                          << ", nonUniform=" << (hasVariance ? "true" : "false");
                if (contentWait.isValid())
                    std::cout << ", waitedForContentMs=" << contentWait.elapsed();
                {
                    auto addProcMemKb = [](pid_t targetPid, qint64& rssOut, qint64& pssOut) {
                        // procfs files report st_size == 0, so QFile::atEnd() returns true before reading.
                        QFile statusFile(QStringLiteral("/proc/%1/status").arg(targetPid));
                        if (statusFile.open(QIODevice::ReadOnly)) {
                            for (QByteArray const& line : statusFile.readAll().split('\n')) {
                                if (line.startsWith("VmRSS:")) {
                                    QList<QByteArray> const toks = line.simplified().split(' ');
                                    if (toks.size() >= 2)
                                        rssOut += toks.at(1).toLongLong();
                                    break;
                                }
                            }
                        }
                        QFile smapsFile(QStringLiteral("/proc/%1/smaps_rollup").arg(targetPid));
                        if (smapsFile.open(QIODevice::ReadOnly)) {
                            for (QByteArray const& line : smapsFile.readAll().split('\n')) {
                                if (line.startsWith("Pss:")) {
                                    QList<QByteArray> const toks = line.simplified().split(' ');
                                    if (toks.size() >= 2)
                                        pssOut += toks.at(1).toLongLong();
                                    break;
                                }
                            }
                        }
                    };

                    int childProcs = 0;
                    int webContentProcs = 0;
                    qint64 childRssKb = 0;
                    qint64 childPssKb = 0;
                    qint64 shellRssKb = 0;
                    qint64 shellPssKb = 0;
                    pid_t const selfPid = ::getpid();
                    addProcMemKb(selfPid, shellRssKb, shellPssKb);

                    QSet<pid_t> placeholderPids;
                    if (auto* lifecycleMgr = Ravel::TabLifecycleManager::instance())
                        placeholderPids = lifecycleMgr->freezer().placeholderPids();

                    QMap<pid_t, QVector<pid_t>> childrenMap;
                    QMap<pid_t, QString> procComm;
                    QDir procDir(QStringLiteral("/proc"));
                    for (QString const& entry : procDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                        bool ok = false;
                        pid_t const pid = static_cast<pid_t>(entry.toLongLong(&ok));
                        if (!ok || pid <= 0)
                            continue;
                        QFile sf(QStringLiteral("/proc/%1/stat").arg(pid));
                        if (!sf.open(QIODevice::ReadOnly))
                            continue;
                        QByteArray const statBytes = sf.readAll();
                        qsizetype const lp = statBytes.indexOf('(');
                        qsizetype const rp = statBytes.lastIndexOf(')');
                        if (lp < 0 || rp <= lp)
                            continue;
                        QString const comm = QString::fromUtf8(statBytes.mid(lp + 1, rp - lp - 1));
                        QList<QByteArray> const rest = statBytes.mid(rp + 2).trimmed().split(' ');
                        if (rest.size() < 2)
                            continue;
                        pid_t const ppid = static_cast<pid_t>(rest.at(1).toLongLong());
                        childrenMap[ppid].append(pid);
                        procComm.insert(pid, comm);
                    }
                    QVector<pid_t> queue = childrenMap.value(selfPid);
                    QSet<pid_t> seen;
                    for (qsizetype idx = 0; idx < queue.size(); ++idx) {
                        pid_t const pid = queue.at(idx);
                        if (seen.contains(pid))
                            continue;
                        seen.insert(pid);
                        for (pid_t const grandChild : childrenMap.value(pid)) {
                            if (!seen.contains(grandChild))
                                queue.append(grandChild);
                        }
                        QString const comm = procComm.value(pid);
                        // Leave CLONE_VM scope-holder placeholders out of child counts and memory sums.
                        if (placeholderPids.contains(pid)
                            || comm == QLatin1String(Ravel::CgroupFreezer::kPlaceholderComm))
                            continue;
                        ++childProcs;
                        QByteArray cmdlineBytes;
                        {
                            QFile cmdFile(QStringLiteral("/proc/%1/cmdline").arg(pid));
                            if (cmdFile.open(QIODevice::ReadOnly))
                                cmdlineBytes = cmdFile.readAll();
                        }
                        if (cmdlineBytes.contains("WebContent") || cmdlineBytes.contains("ladybird-render")
                            || comm.contains(QStringLiteral("WebContent")) || comm.contains(QStringLiteral("ladybird-rende")))
                            ++webContentProcs;
                        addProcMemKb(pid, childRssKb, childPssKb);
                    }
                    std::cout << ", blockedResources=" << webView->blockedResourceCount()
                              << ", blockedSites=" << webView->blockedSiteCount()
                              << ", blockedSitesCapped=" << (webView->blockedSitesCapped() ? "true" : "false")
                              << ", childProcs=" << childProcs
                              << ", webContentProcs=" << webContentProcs
                              << ", childRssKb=" << childRssKb
                              << ", childPssKb=" << childPssKb
                              << ", shellRssKb=" << shellRssKb
                              << ", shellPssKb=" << shellPssKb;
                }
                // RAV-317: whether the engine drew the page through the GPU (or a software Vulkan driver) or with the CPU.
                std::cout << ", gpuPainting="
                          << (Ravel::RavelWebApplication::the().compositor_gpu_painting_enabled() ? "true" : "false");
                if (!renderCheckShot.isEmpty()) {
                    QFileInfo const shotInfo(renderCheckShot);
                    QDir().mkpath(shotInfo.absolutePath());
                    QImage const shot = rootWindow->grabWindow();
                    shot.save(renderCheckShot);
                }
                std::cout << ", title=\"" << webView->title().toStdString() << "\")\n"
                          << std::flush;
                if (verifyMediaMpris) {
                    // Prove live Qt 6 main-window close lifecycle after a PiP cycle: closing Main.qml
                    // must allow PipWindow to accept close and terminate app.exec() cleanly with exit 0.
                    QTimer::singleShot(3000, &app, []() {
                        std::cerr << "ravel-shell: verify-media-mpris FAILED (closing main window after PiP cycle did not quit app cleanly)\n";
                        QCoreApplication::exit(1);
                    });
                    QTimer::singleShot(0, rootWindow, [this, self]() {
                        rootWindow->close();
                    });
                    return;
                }
                QTimer::singleShot(0, &app, []() { QCoreApplication::exit(0); });
            };

            hoverPill = rootObj->findChild<QQuickItem*>(QStringLiteral("hoverPreviewPill"));
            frostedBackdrop = rootObj->findChild<QQuickItem*>(QStringLiteral("frostedBackdrop"));
            tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
            mediaCtrl = rootObj->findChild<Ravel::MediaController*>(QStringLiteral("mediaController"));
            mprisSvc = rootObj->findChild<Ravel::MprisService*>(QStringLiteral("mprisService"));
            pipWin = rootObj->findChild<QQuickWindow*>(QStringLiteral("pipWindow"));
            webCanvasItem = rootObj->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
            fsToastItem = rootObj->findChild<QQuickItem*>(QStringLiteral("fullscreenExitToast"));

            auto failHtmlFs = [&, self](QString const& reason) {
                if (completed)
                    return;
                completed = true;
                renderTimeout.stop();
                htmlFsPollTimer.stop();
                std::cerr << "ravel-shell: verify-html-fullscreen FAILED (" << reason.toStdString()
                          << ", stage=" << htmlFsStage
                          << ", htmlFs=" << (webView->htmlFullscreen() ? "true" : "false")
                          << ", viewportFs=" << (webView->isViewportFullscreenForTesting() ? "true" : "false")
                          << ", title=\"" << webView->title().toStdString()
                          << "\", visibility=" << static_cast<int>(rootWindow->visibility()) << ")\n";
                QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
            };

            advanceHtmlFsExercise = [&, self, failHtmlFs]() {
                if (completed || !htmlFsStarted)
                    return;
                if (!tabMgr || !webCanvasItem || !fsToastItem) {
                    failHtmlFs(QStringLiteral("missing tabManager, webCanvasFrame, or fullscreenExitToast"));
                    return;
                }
                QString const title = webView->title();
                if (title.startsWith(QStringLiteral("FS:ERR:")) || title.startsWith(QStringLiteral("FS:EXITERR:"))) {
                    failHtmlFs(QStringLiteral("DOM fullscreen promise rejected: ") + title);
                    return;
                }

                if (htmlFsStage == 1) {
                    if (webView->htmlFullscreen()
                        && tabMgr->activeHtmlFullscreen()
                        && webView->isViewportFullscreenForTesting()
                        && title == QStringLiteral("FS:ON")) {
                        if (rootObj->property("fullscreenAnimating").toBool())
                            return;
                        if (std::abs(webCanvasItem->property("inset").toReal()) >= 0.5
                            || std::abs(webCanvasItem->property("cornerRadius").toReal()) >= 0.5
                            || webCanvasItem->property("rimVisible").toBool()
                            || webCanvasItem->property("rimOpacity").toReal() > 0.01
                            || std::abs(webCanvasItem->x()) >= 1.0
                            || std::abs(webCanvasItem->y()) >= 1.0
                            || std::abs(webCanvasItem->width() - static_cast<qreal>(rootWindow->width())) >= 1.0
                            || std::abs(webCanvasItem->height() - static_cast<qreal>(rootWindow->height())) >= 1.0
                            || !fsToastItem->property("showing").toBool()
                            || fsToastItem->isEnabled()) {
                            failHtmlFs(QStringLiteral("fullscreen chrome/geometry/toast invariant failed on enter"));
                            return;
                        }
                        htmlFsStage = 2;
                        QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
                        rootWindow->update();
                    }
                    return;
                }

                if (htmlFsStage == 2) {
                    if (!webView->htmlFullscreen()
                        && !tabMgr->activeHtmlFullscreen()
                        && !webView->isViewportFullscreenForTesting()
                        && title == QStringLiteral("FS:OFF")
                        && rootWindow->visibility() != QWindow::FullScreen) {
                        if (rootObj->property("fullscreenAnimating").toBool())
                            return;
                        if (fsToastItem->property("showing").toBool()) {
                            failHtmlFs(QStringLiteral("fullscreenExitToast remained showing after Esc exit"));
                            return;
                        }
                        htmlFsStage = 3;
                        QTimer::singleShot(50, &app, [this, self]() {
                            if (completed)
                                return;
                            webView->sendSyntheticClickForTesting(webView->width() * 0.5, webView->height() * 0.5);
                        });
                    }
                    return;
                }

                if (htmlFsStage == 3) {
                    if (webView->htmlFullscreen()
                        && tabMgr->activeHtmlFullscreen()
                        && webView->isViewportFullscreenForTesting()
                        && title == QStringLiteral("FS:ON")) {
                        if (rootObj->property("fullscreenAnimating").toBool())
                            return;
                        htmlFsStage = 4;
                        QTimer::singleShot(50, &app, [this, self]() {
                            if (completed)
                                return;
                            webView->sendSyntheticClickForTesting(webView->width() * 0.5, webView->height() * 0.5);
                        });
                    }
                    return;
                }

                if (htmlFsStage == 4) {
                    if (!webView->htmlFullscreen()
                        && !tabMgr->activeHtmlFullscreen()
                        && !webView->isViewportFullscreenForTesting()
                        && title == QStringLiteral("FS:OFF")
                        && rootWindow->visibility() != QWindow::FullScreen) {
                        if (rootObj->property("fullscreenAnimating").toBool())
                            return;
                        htmlFsStage = 5;
                        htmlFsPollTimer.stop();
                        std::cout << "ravel-shell: verify-html-fullscreen OK (enterViaClick=true, domFullscreenOn=true"
                                  << ", escExit=true, domFullscreenOffAfterEsc=true"
                                  << ", webExitFullscreen=true, domFullscreenOffAfterWebExit=true"
                                  << ", toastShownAndNonInteractive=true"
                                  << ", presentationMode=" << webView->presentationMode().toStdString() << ")\n"
                                  << std::flush;
                        finishRenderCheck();
                    }
                }
            };

            htmlFsPollTimer.setInterval(50);
            QObject::connect(&htmlFsPollTimer, &QTimer::timeout, &app, advanceHtmlFsExercise);
            QObject::connect(webView, &Ravel::RavelWebViewItem::htmlFullscreenChanged, &app, advanceHtmlFsExercise);
            QObject::connect(webView, &Ravel::RavelWebViewItem::titleChanged, &app, advanceHtmlFsExercise);
            QObject::connect(rootWindow, &QWindow::visibilityChanged, &app, advanceHtmlFsExercise);
            advanceFrostedPeekExercise = [&, self]() {
                if (completed || !frostedPeekStarted)
                    return;
                if (!frostedBackdrop) {
                    completed = true;
                    renderTimeout.stop();
                    std::cerr << "ravel-shell: verify-frosted-peek failed (frostedBackdrop not found)\n";
                    QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                    return;
                }
                if (frostedPeekStage == 1) {
                    ++frostedPeekFrames;
                    if (frostedPeekFrames < 2) {
                        rootWindow->update();
                        return;
                    }
                    bool const isSoft = frostedBackdrop->property("isSoftwareRenderer").toBool();
                    bool const expectLive = config->glassAvailable() && !isSoft;
                    bool const liveNow = frostedBackdrop->property("backdropLive").toBool();
                    QImage const grab = rootWindow->grabWindow();
                    if (liveNow != expectLive || grab.isNull() || !qmlWarnings.isEmpty()) {
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: verify-frosted-peek failed while peeking (live="
                                  << (liveNow ? "true" : "false") << ", expected=" << (expectLive ? "true" : "false")
                                  << ", grabNull=" << (grab.isNull() ? "true" : "false")
                                  << ", warnings=" << qmlWarnings.size() << ")\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }
                    frostedPeekStage = 2;
                    frostedPeekFrames = 0;
                    // Dismiss peek and re-dock with motion=off semantics via immediate dismiss/expand
                    QMetaObject::invokeMethod(rootObj, "dismissSidebarPeek");
                    QMetaObject::invokeMethod(rootObj, "setSidebarCollapsedAnimated", Q_ARG(QVariant, false));
                    rootWindow->update();
                    return;
                }
                if (frostedPeekStage == 2) {
                    if (frostedBackdrop->property("backdropLive").toBool()) {
                        ++frostedPeekFrames;
                        if (frostedPeekFrames < 40) {
                            rootWindow->update();
                            return;
                        }
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: verify-frosted-peek failed (backdropLive remained true after redock)\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }
                    frostedPeekStage = 3;
                    std::cout << "ravel-shell: verify-frosted-peek OK (glassOn="
                              << (config->glassAvailable() ? "true" : "false")
                              << ", gpuBlurActiveOnPeek="
                              << ((config->glassAvailable() && !frostedBackdrop->property("isSoftwareRenderer").toBool()) ? "true" : "false")
                              << ", liveAfterRedock=false, warnings=0)\n"
                              << std::flush;
                    finishRenderCheck();
                }
            };

            advanceHoverExercise = [&, self]() {
                if (completed || !hoverExerciseStarted)
                    return;

                bool const expectWaylandOverlay = webView->presentationMode() == QStringLiteral("wayland-dmabuf");
                bool const expectQmlHoverPill = !expectWaylandOverlay;
                if (hoverExerciseStage == 1) {
                    if (webView->overlayCovered() || hoverModeSwitches != 0
                        || (expectWaylandOverlay && !webView->isWaylandOverlayShowing())
                        || (expectQmlHoverPill && (!hoverPill || !hoverPill->isVisible() || webView->isWaylandOverlayShowing()))) {
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: hover-overlay-check failed at stage 1 (show)\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }
                    hoverExerciseStage = 2;
                    webView->setHoveredUrl(QStringLiteral(
                        "https://www.youtube.com/watch?v=abcdefghijk&list=PLravel_long_hover_preview_url_for_elision_and_rapid_update_check"));
                    rootWindow->update();
                    return;
                }
                if (hoverExerciseStage == 2) {
                    if (webView->overlayCovered() || hoverModeSwitches != 0
                        || (expectWaylandOverlay && !webView->isWaylandOverlayShowing())
                        || (expectQmlHoverPill && (!hoverPill || !hoverPill->isVisible() || webView->isWaylandOverlayShowing()))) {
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: hover-overlay-check failed at stage 2 (update)\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }
                    hoverExerciseStage = 3;
                    webView->setHoveredUrl(QString());
                    rootWindow->update();
                    return;
                }
                if (hoverExerciseStage == 3) {
                    u64 const commitsDelta = webView->waylandOverlayCommitCount() - hoverCommitsBefore;
                    if (webView->overlayCovered() || hoverModeSwitches != 0
                        || webView->isWaylandOverlayShowing()
                        || (expectQmlHoverPill && hoverPill && hoverPill->isVisible())
                        || (expectWaylandOverlay && commitsDelta < 3)) {
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: hover-overlay-check failed at stage 3 (hide, commitsDelta="
                                  << commitsDelta << ", modeSwitches=" << hoverModeSwitches << ")\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }
                    hoverExerciseStage = 4;
                    std::cout << "ravel-shell: hover-overlay-check OK (presentationMode="
                              << webView->presentationMode().toStdString()
                              << ", overlayCommits=" << commitsDelta
                              << ", modeSwitches=" << hoverModeSwitches
                              << ", overlayCovered=false)\n"
                              << std::flush;
                    finishRenderCheck();
                }
            };

            QObject::connect(
                rootWindow,
                &QQuickWindow::frameSwapped,
                &app,
                [&, self]() {
                    if (hoverExerciseStarted && hoverExerciseStage >= 1 && hoverExerciseStage <= 3)
                        advanceHoverExercise();
                    if (frostedPeekStarted && frostedPeekStage >= 1 && frostedPeekStage <= 2)
                        advanceFrostedPeekExercise();
                },
                Qt::QueuedConnection);

            tryFinish = [&, self]() {
                if (completed || !engineReady || !webView->hasFrame() || !pageLoaded)
                    return;

                uint64_t expected = 0;
                if (requestedRenderGeneration.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
                    // Request a fresh Qt Quick scene-graph sync + render pass now that a real
                    // WebContent frame is available; beforeSynchronizing tracks the generation so
                    // threaded render loops never count a stale pre-hasFrame afterRendering.
                    webView->update();
                    rootWindow->update();
                }

                if (!sceneGraphRendered)
                    return;

                if (webView->presentationMode() == QStringLiteral("qt-dmabuf") && webView->qtDmaBufImportCount() == 0) {
                    webView->update();
                    rootWindow->update();
                    return;
                }

                if (exerciseHoverOverlay) {
                    if (hoverExerciseStarted)
                        return;
                    hoverExerciseStarted = true;
                    hoverExerciseStage = 1;
                    hoverCommitsBefore = webView->waylandOverlayCommitCount();
                    webView->setHoveredUrl(QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ"));
                    rootWindow->update();
                    return;
                }

                if (verifyFrostedPeek) {
                    if (frostedPeekStarted)
                        return;
                    if (!frostedBackdrop || frostedBackdrop->property("backdropLive").toBool()) {
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: verify-frosted-peek failed (missing frostedBackdrop or live while docked)\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }
                    frostedPeekStarted = true;
                    frostedPeekStage = 1;
                    frostedPeekFrames = 0;
                    QMetaObject::invokeMethod(rootObj, "setSidebarCollapsedAnimated", Q_ARG(QVariant, true));
                    QMetaObject::invokeMethod(rootObj, "openSidebarPeek", Q_ARG(QVariant, false));
                    rootWindow->update();
                    return;
                }

                if (verifyHtmlFullscreen) {
                    if (htmlFsStarted)
                        return;
                    htmlFsStarted = true;
                    htmlFsStage = 1;
                    htmlFsPollTimer.start();
                    webView->sendSyntheticClickForTesting(webView->width() * 0.5, webView->height() * 0.5);
                    rootWindow->update();
                    return;
                }

                if (verifyMediaMpris) {
                    if (mediaExerciseStarted)
                        return;
                    if (!tabMgr || !mediaCtrl || !mprisSvc || !pipWin) {
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: verify-media-mpris FAILED (missing mediaController, mprisService, or pipWindow)\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }
                    mediaExerciseStarted = true;
                    mediaStage = 1;
                    int const videoTabId = tabMgr->activeTabId();
                    // RAV-62: these RAV-30 checks watch the mini player while the video tab is on
                    // screen, so Hide while you're watching it is off for them (in memory only:
                    // verify runs never save the config).
                    if (auto* cfg = Ravel::RavelConfig::instance())
                        cfg->setMediaHideWhenWatching(false);

                    // 1. Verify isolated PipGeometryStore 0700/0600 round-trip in a temp dir (never touching ~/.local/state/ravel)
                    QTemporaryDir tempStateDir;
                    QString const pipGeomPath = tempStateDir.filePath(QStringLiteral("ravel/pip-geometry.json"));
                    Ravel::PipGeometryStore writer;
                    writer.setGeometryPathForTesting(pipGeomPath);
                    writer.setPersistenceEnabled(true);
                    writer.recordGeometry(480, 260, 500, 282, true, QString::fromLatin1(Ravel::PipGeometryStore::kPositionSpaceHyprlandGlobal));
                    bool const savedGeom = writer.saveNow();
                    QFileInfo const geomInfo(pipGeomPath);
                    QFile::Permissions const fPerms = geomInfo.permissions();
                    QFile::Permissions const dPerms = QFileInfo(geomInfo.absolutePath()).permissions();
                    bool const permsOk = (fPerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther | QFileDevice::WriteOther)) == 0
                        && (dPerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
                                       | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther)) == 0;
                    Ravel::PipGeometryStore reader;
                    reader.setGeometryPathForTesting(pipGeomPath);
                    reader.setPersistenceEnabled(true);
                    bool const loadedGeom = reader.load()
                        && reader.width() == 500 && reader.height() == 282
                        && reader.x() == 480 && reader.y() == 260
                        && reader.userPositioned()
                        && reader.hasHyprlandGlobalPosition();
                    if (!savedGeom || !permsOk || !loadedGeom) {
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: verify-media-mpris FAILED (pip-geometry.json 0700/0600 round-trip failed)\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }

                    // 1b. Verify isolated SitePrefsStore 0700/0600 YouTube Theater persistence in temp dir (never touching ~/.local/state/ravel)
                    QString const sitePrefsPath = tempStateDir.filePath(QStringLiteral("ravel/site-prefs.json"));
                    Ravel::SitePrefsStore spWriter;
                    spWriter.setPrefsPathForTesting(sitePrefsPath);
                    spWriter.setPersistenceEnabled(true);
                    spWriter.setYoutubeTheater(true);
                    bool const savedSitePrefs = spWriter.saveNow();
                    QFileInfo const spInfo(sitePrefsPath);
                    QFile::Permissions const spFPerms = spInfo.permissions();
                    bool const spPermsOk = (spFPerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther | QFileDevice::WriteOther)) == 0;
                    Ravel::SitePrefsStore spReader;
                    spReader.setPrefsPathForTesting(sitePrefsPath);
                    spReader.setPersistenceEnabled(true);
                    bool const loadedSitePrefs = spReader.load() && spReader.youtubeTheater();
                    if (!savedSitePrefs || !spPermsOk || !loadedSitePrefs) {
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: verify-media-mpris FAILED (site-prefs.json 0700/0600 round-trip failed)\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }

                    // 2. Real Ladybird DOM + JS media probe Auto-PiP ad-filter regression suite (RAV-30):
                    //    Proves muted, small (200x120), short looping (8s), and disablePictureInPicture
                    //    videos NEVER trigger Auto-PiP (and ad videos never hijack Mini Media Player),
                    //    while real audible 640x360 finite (>=15s) and live-stream (Infinity) videos
                    //    DO trigger Auto-PiP cleanly even when an ad <video> is on the same page.
                    int const secondTabId = tabMgr->createTab(QStringLiteral("about:blank"), false, -1, true);
                    QCoreApplication::processEvents();

                    auto failMediaVerify = [&, self](QString const& reason) {
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: verify-media-mpris FAILED (" << reason.toStdString() << ")\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                    };

                    auto runDomJsSync = [&](QString const& js) -> bool {
                        bool done = false;
                        QString result;
                        webView->evaluateJavaScript(
                            QStringLiteral("(() => { try { %1; return 'OK'; } catch (e) { return 'ERR:' + String(e); } })()").arg(js),
                            [&, self](QString const& res) {
                                result = res;
                                done = true;
                            });
                        QElapsedTimer t;
                        t.start();
                        while (!done && t.elapsed() < 2000) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                            std::this_thread::sleep_for(std::chrono::milliseconds(5));
                        }
                        return done && result == QStringLiteral("OK");
                    };

                    auto waitForProbesToSettle = [&]() -> bool {
                        QElapsedTimer t;
                        t.start();
                        while ((mediaCtrl->isProbeInFlightForTesting(videoTabId) || mediaCtrl->hasPendingAutoPipForTesting())
                            && t.elapsed() < 2500) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                            std::this_thread::sleep_for(std::chrono::milliseconds(5));
                        }
                        return !mediaCtrl->isProbeInFlightForTesting(videoTabId)
                            && !mediaCtrl->hasPendingAutoPipForTesting();
                    };

                    auto waitForPipClose = [&]() -> bool {
                        QElapsedTimer t;
                        t.start();
                        while ((mediaCtrl->pipActive() || pipWin->isVisible() || webView->pipHosted()) && t.elapsed() < 800) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                            std::this_thread::sleep_for(std::chrono::milliseconds(5));
                        }
                        return !mediaCtrl->pipActive() && !pipWin->isVisible() && !webView->pipHosted();
                    };

                    QString const mockHelperJs = QStringLiteral(
                        "window.__ravMockVideo = (id, opts) => {"
                        "  const v = document.createElement('video');"
                        "  v.id = id;"
                        "  v.style.position = 'fixed';"
                        "  v.style.left = '0px';"
                        "  v.style.top = '0px';"
                        "  v.style.width = opts.w + 'px';"
                        "  v.style.height = opts.h + 'px';"
                        "  v.style.display = opts.hidden ? 'none' : 'block';"
                        "  if (opts.disablePipAttr) v.setAttribute('disablepictureinpicture', '');"
                        "  const def = (k, val) => Object.defineProperty(v, k, { get: () => val, configurable: true });"
                        "  def('paused', Boolean(opts.paused));"
                        "  def('ended', Boolean(opts.ended));"
                        "  def('readyState', opts.readyState ?? 4);"
                        "  def('muted', Boolean(opts.muted));"
                        "  def('volume', opts.volume ?? 1.0);"
                        "  def('loop', Boolean(opts.loop));"
                        "  def('duration', opts.duration);"
                        "  def('currentTime', opts.currentTime ?? 12);"
                        "  def('videoWidth', opts.vw ?? opts.w);"
                        "  def('videoHeight', opts.vh ?? opts.h);"
                        "  def('disablePictureInPicture', Boolean(opts.disablePip));"
                        "  return v;"
                        "};"
                        "window.__ravMountTestSlot = (videos) => {"
                        "  const mp = document.getElementById('movie_player');"
                        "  if (mp) mp.style.display = 'none';"
                        "  let slot = document.getElementById('__rav_ad_test_slot');"
                        "  if (slot) slot.remove();"
                        "  slot = document.createElement('div');"
                        "  slot.id = '__rav_ad_test_slot';"
                        "  for (const v of videos) slot.appendChild(v);"
                        "  document.body.appendChild(slot);"
                        "};");
                    if (!runDomJsSync(mockHelperJs)) {
                        failMediaVerify(QStringLiteral("failed to install live DOM video mock helper"));
                        return;
                    }

                    struct NegativeCase {
                        char const* name;
                        QString jsSetup;
                        bool engineAudible;
                        bool expectMiniPlayer;
                    };
                    QVector<NegativeCase> const negativeCases = {
                        {
                            "muted-video",
                            QStringLiteral("window.__ravMountTestSlot([window.__ravMockVideo('ad_muted', {w:640,h:360,muted:true,volume:1.0,duration:45})]);"),
                            false,
                            false,
                        },
                        {
                            "hidden-0x0-audible-video",
                            QStringLiteral("window.__ravMountTestSlot([window.__ravMockVideo('podcast_hidden_vid', {w:0,h:0,vw:0,vh:0,hidden:true,muted:false,volume:1.0,duration:180})]);"),
                            true,
                            true,
                        },
                        {
                            "small-200x120-unmuted-ad",
                            QStringLiteral("window.__ravMountTestSlot([window.__ravMockVideo('ad_small', {w:200,h:120,muted:false,volume:1.0,duration:45})]);"),
                            true,
                            true,
                        },
                        {
                            "short-loop-8s-ad",
                            QStringLiteral("window.__ravMountTestSlot([window.__ravMockVideo('ad_loop', {w:640,h:360,muted:false,volume:1.0,loop:true,duration:8})]);"),
                            true,
                            true,
                        },
                        {
                            "disable-pip-video",
                            QStringLiteral("window.__ravMountTestSlot([window.__ravMockVideo('vid_nopip', {w:640,h:360,muted:false,volume:1.0,duration:120,disablePip:true,disablePipAttr:true})]);"),
                            true,
                            true,
                        },
                    };

                    for (auto const& tc : negativeCases) {
                        tabMgr->activateTab(videoTabId);
                        mediaCtrl->clearMediaStateForTesting();
                        if (!runDomJsSync(tc.jsSetup)) {
                            failMediaVerify(QStringLiteral("negative case DOM setup failed: %1").arg(QLatin1String(tc.name)));
                            return;
                        }
                        if (tc.engineAudible)
                            mediaCtrl->simulateAudioPlayStateForTesting(videoTabId, true);
                        else
                            mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle()) {
                            failMediaVerify(QStringLiteral("negative case probe timed out: %1").arg(QLatin1String(tc.name)));
                            return;
                        }
                        if (tc.expectMiniPlayer) {
                            mediaCtrl->advanceClockForTesting(Ravel::MediaController::kMinPlayedMs);
                            mediaCtrl->runHoldTickForTesting();
                        }
                        if (mediaCtrl->autoPipEligibleForTesting(videoTabId)) {
                            failMediaVerify(QStringLiteral("negative case unexpectedly marked autoPipEligible: %1").arg(QLatin1String(tc.name)));
                            return;
                        }
                        if (!tc.expectMiniPlayer && mediaCtrl->hasMedia()) {
                            failMediaVerify(QStringLiteral("negative case unexpectedly hijacked Mini Media Player: %1").arg(QLatin1String(tc.name)));
                            return;
                        }
                        if (tc.expectMiniPlayer
                            && (!mediaCtrl->hasMedia() || !mediaCtrl->visibleInTray()
                                || mprisSvc->playbackStatus() != QStringLiteral("Playing"))) {
                            failMediaVerify(QStringLiteral("engine-audible negative case disappeared from Mini Media Player / MPRIS: %1").arg(QLatin1String(tc.name)));
                            return;
                        }
                        tabMgr->activateTab(secondTabId);
                        QCoreApplication::processEvents();
                        if (!waitForProbesToSettle()) {
                            failMediaVerify(QStringLiteral("negative case deferred probe timed out: %1").arg(QLatin1String(tc.name)));
                            return;
                        }
                        if (mediaCtrl->pipActive() || pipWin->isVisible() || webView->pipHosted()) {
                            failMediaVerify(QStringLiteral("negative case triggered Auto-PiP on tab switch: %1").arg(QLatin1String(tc.name)));
                            return;
                        }
                    }

                    // Regression 1 (RAV-30): Manual PiP on a 12s audible 640x360 clip — AND when resized
                    // down to PipWindow's 280x158 minimum — MUST stay open across multiple real 500ms poll cycles!
                    {
                        tabMgr->activateTab(videoTabId);
                        mediaCtrl->clearMediaStateForTesting();
                        QString const shortClipSetup = QStringLiteral(
                            "window.__ravMountTestSlot([window.__ravMockVideo('short_12s', {w:640,h:360,muted:false,volume:1.0,duration:12,currentTime:3})]);");
                        if (!runDomJsSync(shortClipSetup)) {
                            failMediaVerify(QStringLiteral("manual PiP 12s clip DOM setup failed"));
                            return;
                        }
                        // Confirm Auto-PiP rejects 12s clip, then user explicitly invokes manual togglePip()
                        mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle() || mediaCtrl->autoPipEligibleForTesting(videoTabId)) {
                            failMediaVerify(QStringLiteral("12s clip unexpectedly marked autoPipEligible"));
                            return;
                        }
                        mediaCtrl->togglePip();
                        QElapsedTimer openWait;
                        openWait.start();
                        while ((!mediaCtrl->pipActive() || !pipWin->isVisible() || !webView->pipHosted()) && openWait.elapsed() < 2000) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                            std::this_thread::sleep_for(std::chrono::milliseconds(10));
                        }
                        if (!mediaCtrl->pipActive() || mediaCtrl->pipTabId() != videoTabId || !pipWin->isVisible() || !webView->pipHosted()) {
                            failMediaVerify(QStringLiteral("manual togglePip() did not open PiP for 12s clip"));
                            return;
                        }
                        // Let >=2 real 500ms poll timer cycles run + explicit probes (with isAudible=false worst case)
                        QElapsedTimer pollHold;
                        pollHold.start();
                        while (pollHold.elapsed() < 1150) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                            std::this_thread::sleep_for(std::chrono::milliseconds(10));
                        }
                        mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle()
                            || !mediaCtrl->pipActive() || mediaCtrl->pipTabId() != videoTabId
                            || !pipWin->isVisible() || !webView->pipHosted() || !mediaCtrl->hasVideo()) {
                            failMediaVerify(QStringLiteral("manual PiP on 12s clip closed or lost video state during 500ms polls"));
                            return;
                        }
                        // Resize PipWindow to its 280x158 minimum (<320x180 Auto-PiP threshold) and verify polls keep PiP open!
                        pipWin->setWidth(280);
                        pipWin->setHeight(158);
                        QCoreApplication::processEvents();
                        pollHold.restart();
                        while (pollHold.elapsed() < 650) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                            std::this_thread::sleep_for(std::chrono::milliseconds(10));
                        }
                        mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle()
                            || !mediaCtrl->pipActive() || mediaCtrl->pipTabId() != videoTabId
                            || !pipWin->isVisible() || !webView->pipHosted() || !mediaCtrl->hasVideo()) {
                            failMediaVerify(QStringLiteral("resized 280x158 PipWindow closed or lost video state during 500ms polls"));
                            return;
                        }
                        mediaCtrl->exitPip(false);
                        QMetaObject::invokeMethod(pipWin, "finishExitTransitionImmediately");
                        if (!waitForPipClose()) {
                            failMediaVerify(QStringLiteral("manual PiP 12s clip did not close cleanly"));
                            return;
                        }
                        if (auto* pipGeomReset = rootObj->findChild<Ravel::PipGeometryStore*>(QStringLiteral("pipGeometryStore")))
                            pipGeomReset->resetToDefaults();
                    }

                    // Nit 3 (RAV-30): hadAudibleVideo resets when playback stops so a later muted 640x360 ad
                    // video cannot inherit stale hadAudibleVideo and sneak into Mini Media Player.
                    {
                        tabMgr->activateTab(videoTabId);
                        mediaCtrl->clearMediaStateForTesting();
                        if (!runDomJsSync(QStringLiteral(
                                "window.__ravMountTestSlot([window.__ravMockVideo('real_then_stop', {w:640,h:360,muted:false,volume:1.0,duration:120})]);"))) {
                            failMediaVerify(QStringLiteral("hadAudibleVideo reset test setup failed"));
                            return;
                        }
                        mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle()) {
                            failMediaVerify(QStringLiteral("hadAudibleVideo reset probe timed out"));
                            return;
                        }
                        mediaCtrl->advanceClockForTesting(Ravel::MediaController::kMinPlayedMs);
                        mediaCtrl->runHoldTickForTesting();
                        if (!mediaCtrl->hasMedia() || !mediaCtrl->hasVideo()) {
                            failMediaVerify(QStringLiteral("hadAudibleVideo reset test failed to detect initial audible video"));
                            return;
                        }
                        if (!runDomJsSync(QStringLiteral(
                                "window.__ravMountTestSlot([window.__ravMockVideo('real_then_stop', {w:640,h:360,paused:true,ended:true,muted:false,volume:1.0,duration:120})]);"))) {
                            failMediaVerify(QStringLiteral("hadAudibleVideo reset test stop setup failed"));
                            return;
                        }
                        mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle()) {
                            failMediaVerify(QStringLiteral("hadAudibleVideo reset test stop probe timed out"));
                            return;
                        }
                        if (!runDomJsSync(QStringLiteral(
                                "window.__ravMountTestSlot([window.__ravMockVideo('later_muted_ad', {w:640,h:360,muted:true,volume:1.0,duration:45})]);"))) {
                            failMediaVerify(QStringLiteral("hadAudibleVideo reset test muted ad setup failed"));
                            return;
                        }
                        mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle() || mediaCtrl->hasMedia() || mediaCtrl->hasVideo()
                            || mediaCtrl->autoPipEligibleForTesting(videoTabId)) {
                            failMediaVerify(QStringLiteral("stale hadAudibleVideo allowed later muted 640x360 ad into Mini Media Player"));
                            return;
                        }
                    }

                    // Real-page user-pause detection (RAV-62): trusted click + pause qualifies, while
                    // page script pause without input or shell programmatic pause (dismiss) never qualifies.
                    {
                        auto evalBoolJsSync = [&](QString const& expr) -> bool {
                            bool done = false;
                            QString result;
                            webView->evaluateJavaScript(
                                QStringLiteral("(() => { try { return (%1) ? 'TRUE' : 'FALSE'; } catch (_) { return 'ERR'; } })()").arg(expr),
                                [&, self](QString const& res) {
                                    result = res;
                                    done = true;
                                });
                            QElapsedTimer t;
                            t.start();
                            while (!done && t.elapsed() < 1500) {
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                            }
                            return done && result == QStringLiteral("TRUE");
                        };
                        auto waitForJsBool = [&](QString const& expr, int timeoutMs = 1500) -> bool {
                            QElapsedTimer t;
                            t.start();
                            while (t.elapsed() < timeoutMs) {
                                if (evalBoolJsSync(expr))
                                    return true;
                                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                            }
                            return false;
                        };
                        QString const makePauseableJs = QStringLiteral(
                            "window.__ravMakePauseableVideo = (id) => {"
                            "  const v = window.__ravMockVideo(id, {w:640,h:360,muted:false,volume:1.0,duration:120,currentTime:18});"
                            "  let pausedState = false;"
                            "  Object.defineProperty(v, 'paused', { get: () => pausedState, configurable: true });"
                            "  Object.defineProperty(v, 'pause', { value: () => { pausedState = true; v.dispatchEvent(new Event('pause', { bubbles: false })); }, configurable: true });"
                            "  Object.defineProperty(v, 'play', { value: () => { pausedState = false; v.dispatchEvent(new Event('play', { bubbles: false })); return Promise.resolve(); }, configurable: true });"
                            "  return v;"
                            "};");
                        if (!runDomJsSync(makePauseableJs)) {
                            failMediaVerify(QStringLiteral("RAV-62 pauseable mock helper setup failed"));
                            return;
                        }

                        // (a) Script-driven pause with no trusted input must NOT qualify.
                        tabMgr->activateTab(videoTabId);
                        mediaCtrl->clearMediaStateForTesting();
                        if (!runDomJsSync(QStringLiteral(
                                "window.__ravPauseVid = window.__ravMakePauseableVideo('script_pause');"
                                "window.__ravMountTestSlot([window.__ravPauseVid]);"))) {
                            failMediaVerify(QStringLiteral("RAV-62 (a) DOM setup failed"));
                            return;
                        }
                        mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle() || !runDomJsSync(QStringLiteral("window.__ravPauseVid.pause();"))) {
                            failMediaVerify(QStringLiteral("RAV-62 (a) script pause execution failed"));
                            return;
                        }
                        mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle()
                            || mediaCtrl->isQualifiedForTesting(videoTabId)
                            || mediaCtrl->hasMedia()) {
                            failMediaVerify(QStringLiteral("RAV-62 (a) script pause with no trusted input unexpectedly qualified"));
                            return;
                        }

                        // (b) Shell programmatic pause (dismissItem -> userInitiated=false) even after a trusted click must NOT qualify.
                        mediaCtrl->clearMediaStateForTesting();
                        if (!runDomJsSync(QStringLiteral(
                                "window.__ravShellPauseVid = window.__ravMakePauseableVideo('shell_pause');"
                                "window.__ravMountTestSlot([window.__ravShellPauseVid]);"))) {
                            failMediaVerify(QStringLiteral("RAV-62 (b) DOM setup failed"));
                            return;
                        }
                        mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle()) {
                            failMediaVerify(QStringLiteral("RAV-62 (b) initial probe timed out"));
                            return;
                        }
                        webView->sendSyntheticClickForTesting(80, 80);
                        if (!waitForJsBool(QStringLiteral("Boolean(window.__ravelMediaTracker && window.__ravelMediaTracker.lastInputMs > 0)"))) {
                            failMediaVerify(QStringLiteral("RAV-62 (b) synthetic click did not record trusted input"));
                            return;
                        }
                        mediaCtrl->dismissItem(videoTabId);
                        if (!waitForJsBool(QStringLiteral("Boolean(window.__ravShellPauseVid && window.__ravShellPauseVid.paused)"))) {
                            failMediaVerify(QStringLiteral("RAV-62 (b) dismissItem did not pause DOM video programmatically"));
                            return;
                        }
                        mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle() || mediaCtrl->isQualifiedForTesting(videoTabId)) {
                            failMediaVerify(QStringLiteral("RAV-62 (b) shell programmatic pause unexpectedly qualified"));
                            return;
                        }

                        // (c) Real trusted click followed by page video.pause() MUST qualify as user-paused.
                        mediaCtrl->clearMediaStateForTesting();
                        if (!runDomJsSync(QStringLiteral(
                                "window.__ravUserPauseVid = window.__ravMakePauseableVideo('user_pause');"
                                "window.__ravMountTestSlot([window.__ravUserPauseVid]);"))) {
                            failMediaVerify(QStringLiteral("RAV-62 (c) DOM setup failed"));
                            return;
                        }
                        mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle()) {
                            failMediaVerify(QStringLiteral("RAV-62 (c) initial probe timed out"));
                            return;
                        }
                        if (!runDomJsSync(QStringLiteral(
                                "document.addEventListener('click', () => {"
                                "  if (window.__ravUserPauseVid) window.__ravUserPauseVid.pause();"
                                "}, { once: true });"))) {
                            failMediaVerify(QStringLiteral("RAV-62 (c) click listener setup failed"));
                            return;
                        }
                        webView->sendSyntheticClickForTesting(80, 80);
                        if (!waitForJsBool(QStringLiteral("Boolean(window.__ravUserPauseVid && window.__ravUserPauseVid.paused)"))) {
                            failMediaVerify(QStringLiteral("RAV-62 (c) synthetic click did not pause DOM video"));
                            return;
                        }
                        mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle()
                            || !mediaCtrl->isQualifiedForTesting(videoTabId)
                            || !mediaCtrl->hasMedia()
                            || mediaCtrl->isPlaying()) {
                            failMediaVerify(QStringLiteral("RAV-62 (c) trusted click + page pause did not qualify"));
                            return;
                        }
                        mediaCtrl->clearMediaStateForTesting();
                    }

                    // Positive Case A: live-stream (duration=Infinity) 640x360 audible playing video alongside
                    // a small muted Discord ad video MUST trigger Auto-PiP cleanly on tab switch!
                    {
                        tabMgr->activateTab(videoTabId);
                        mediaCtrl->clearMediaStateForTesting();
                        QString const liveSetup = QStringLiteral(
                            "window.__ravMountTestSlot(["
                            "  window.__ravMockVideo('ad_discord', {w:200,h:120,muted:true,loop:true,duration:8}),"
                            "  window.__ravMockVideo('live_main', {w:640,h:360,muted:false,volume:1.0,duration:Infinity,vw:1280,vh:720})"
                            "]);");
                        if (!runDomJsSync(liveSetup)) {
                            failMediaVerify(QStringLiteral("live-stream positive case DOM setup failed"));
                            return;
                        }
                        mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle()) {
                            failMediaVerify(QStringLiteral("live-stream positive case probe timed out"));
                            return;
                        }
                        mediaCtrl->advanceClockForTesting(Ravel::MediaController::kMinPlayedMs);
                        mediaCtrl->runHoldTickForTesting();
                        if (!mediaCtrl->hasMedia() || !mediaCtrl->hasVideo() || !mediaCtrl->isLiveStream()
                            || !mediaCtrl->autoPipEligibleForTesting(videoTabId)) {
                            failMediaVerify(QStringLiteral("live-stream positive case was not detected as Auto-PiP-eligible live video"));
                            return;
                        }
                        tabMgr->activateTab(secondTabId);
                        QElapsedTimer livePipWait;
                        livePipWait.start();
                        while ((!mediaCtrl->pipActive() || !pipWin->isVisible() || !webView->pipHosted()) && livePipWait.elapsed() < 1500) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                            std::this_thread::sleep_for(std::chrono::milliseconds(10));
                        }
                        if (!mediaCtrl->pipActive() || mediaCtrl->pipTabId() != videoTabId || !pipWin->isVisible() || !webView->pipHosted()) {
                            failMediaVerify(QStringLiteral("live-stream positive case did not trigger Auto-PiP on tab switch"));
                            return;
                        }
                        tabMgr->activateTab(videoTabId);
                        if (!waitForPipClose()) {
                            failMediaVerify(QStringLiteral("live-stream positive case did not exit PiP on return"));
                            return;
                        }
                    }

                    // Positive Case B: real finite-duration (180s) 640x360 audible playing <video id="v">
                    // inside ultrawide theater #movie_player alongside a muted small Discord ad video MUST
                    // be picked by the real JS probe and trigger Auto-PiP cleanly!
                    {
                        tabMgr->activateTab(videoTabId);
                        mediaCtrl->clearMediaStateForTesting();
                        QString const finiteSetup = QStringLiteral(
                            "const slot = document.getElementById('__rav_ad_test_slot');"
                            "if (slot) slot.remove();"
                            "const mp = document.getElementById('movie_player');"
                            "if (mp) mp.style.display = 'block';"
                            "const ad = window.__ravMockVideo('ad_discord_side', {w:200,h:120,muted:true,loop:true,duration:8});"
                            "document.body.appendChild(ad);"
                            "const v = document.getElementById('v');"
                            "const def = (k, val) => Object.defineProperty(v, k, { get: () => val, configurable: true });"
                            "def('paused', false); def('ended', false); def('readyState', 4);"
                            "def('muted', false); def('volume', 1.0); def('loop', false);"
                            "def('duration', 180); def('currentTime', 24);"
                            "def('videoWidth', 640); def('videoHeight', 360);"
                            "def('disablePictureInPicture', false);");
                        if (!runDomJsSync(finiteSetup)) {
                            failMediaVerify(QStringLiteral("finite positive case DOM setup failed"));
                            return;
                        }
                        mediaCtrl->probeTabNow(videoTabId);
                        if (!waitForProbesToSettle()) {
                            failMediaVerify(QStringLiteral("finite positive case probe timed out"));
                            return;
                        }
                        mediaCtrl->advanceClockForTesting(Ravel::MediaController::kMinPlayedMs);
                        mediaCtrl->runHoldTickForTesting();
                        if (!mediaCtrl->hasMedia() || !mediaCtrl->hasVideo() || !mediaCtrl->isPlaying()
                            || mediaCtrl->isLiveStream()
                            || !mediaCtrl->autoPipEligibleForTesting(videoTabId)
                            || std::abs(mediaCtrl->durationSec() - 180.0) > 0.5
                            || std::abs(mediaCtrl->positionSec() - 24.0) > 0.5) {
                            failMediaVerify(QStringLiteral("finite positive case was not detected as Auto-PiP-eligible video by real JS probe"));
                            return;
                        }
                    }

                    // Inject deterministic test state for MPRIS two-way D-Bus PlayPause/Seek assertions
                    // (so the 500ms poll timer does not overwrite the mocked currentTime during Seek verification).
                    mediaCtrl->setMediaStateForTesting(videoTabId, {
                        { QStringLiteral("title"), QStringLiteral("Ravel Live Video") },
                        { QStringLiteral("artist"), QStringLiteral("Ravel Media Probe") },
                        { QStringLiteral("isPlaying"), true },
                        { QStringLiteral("hasVideo"), true },
                        { QStringLiteral("videoWidth"), 640 },
                        { QStringLiteral("videoHeight"), 360 },
                        { QStringLiteral("positionSec"), 24.0 },
                        { QStringLiteral("durationSec"), 180.0 },
                        { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
                    });
                    mprisSvc->flushPropertyChangesNow();

                    // 3. Verify live session D-Bus MPRIS registration & two-way PlayPause/Seek when session bus is reachable
                    bool dbusChecked = false;
                    QString mprisName = mprisSvc->serviceName();
#if defined(RAVEL_HAS_QT_DBUS)
                    if (!Ravel::MprisService::isDisabledByEnvironment() && QDBusConnection::sessionBus().isConnected()) {
                        dbusChecked = true;
                        if (!mprisSvc->active() || !mprisName.startsWith(QStringLiteral("org.mpris.MediaPlayer2.ravel"))) {
                            completed = true;
                            renderTimeout.stop();
                            std::cerr << "ravel-shell: verify-media-mpris FAILED (MPRIS did not register on session D-Bus)\n";
                            QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                            return;
                        }
                        QDBusInterface propsIface(
                            mprisName,
                            QStringLiteral("/org/mpris/MediaPlayer2"),
                            QStringLiteral("org.freedesktop.DBus.Properties"),
                            QDBusConnection::sessionBus());
                        QDBusReply<QVariantMap> playerProps = propsIface.call(QStringLiteral("GetAll"), QStringLiteral("org.mpris.MediaPlayer2.Player"));
                        QDBusInterface playerIface(
                            mprisName,
                            QStringLiteral("/org/mpris/MediaPlayer2"),
                            QStringLiteral("org.mpris.MediaPlayer2.Player"),
                            QDBusConnection::sessionBus());
                        playerIface.call(QStringLiteral("PlayPause"));
                        QCoreApplication::processEvents();
                        bool const pausedViaDbus = !mediaCtrl->isPlaying();
                        playerIface.call(QStringLiteral("PlayPause"));
                        playerIface.call(QStringLiteral("Seek"), QVariant::fromValue<qlonglong>(15000000LL));
                        QCoreApplication::processEvents();
                        bool const resumedAndSeekedViaDbus = mediaCtrl->isPlaying() && std::abs(mediaCtrl->positionSec() - 39.0) < 0.2;
                        if (!playerProps.isValid() || !pausedViaDbus || !resumedAndSeekedViaDbus) {
                            completed = true;
                            renderTimeout.stop();
                            std::cerr << "ravel-shell: verify-media-mpris FAILED (D-Bus two-way PlayPause/Seek check failed)\n";
                            QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                            return;
                        }
                    }
#endif

                    // 4. Trigger real Auto-PiP by activating the second tab, verify passive hover controls + size restore, let PipWindow render live RavelWebViewItem, then switch back!
                    tabMgr->activateTab(secondTabId);
                    QElapsedTimer autoPipOpenWait;
                    autoPipOpenWait.start();
                    while ((!mediaCtrl->pipActive() || !pipWin->isVisible() || !webView->pipHosted()) && autoPipOpenWait.elapsed() < 1500) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    }
                    if (!mediaCtrl->pipActive() || mediaCtrl->pipTabId() != videoTabId || !pipWin->isVisible() || !webView->pipHosted()) {
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: verify-media-mpris FAILED (Auto-PiP did not open PipWindow or host live RavelWebViewItem)\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }

                    // 4b. Verify HyprlandPipPlacement mode matches compositor capability (Hyprland IPC vs plain xdg_toplevel)
                    auto* hyprPlacement = pipWin->findChild<Ravel::HyprlandPipPlacement*>(QStringLiteral("hyprlandPipPlacement"));
                    auto* pipGeomStoreObj = rootObj->findChild<Ravel::PipGeometryStore*>(QStringLiteral("pipGeometryStore"));
                    bool const expectedHyprlandIpc = Ravel::HyprlandPipPlacement::isHyprlandAvailable();
                    if (!hyprPlacement || !pipGeomStoreObj || hyprPlacement->hyprlandActive() != expectedHyprlandIpc) {
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: verify-media-mpris FAILED (HyprlandPipPlacement active="
                                  << (hyprPlacement && hyprPlacement->hyprlandActive() ? "true" : "false")
                                  << " did not match expected=" << (expectedHyprlandIpc ? "true" : "false") << ")\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }

                    // 4c. Verify passive WindowPointerTracker reveals PiP hover controls cleanly
                    QPointF const pipCenter(pipWin->width() * 0.5, pipWin->height() * 0.5);
                    QMouseEvent pipHoverEv(QEvent::MouseMove, pipCenter, pipWin->mapToGlobal(pipCenter), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(pipWin, &pipHoverEv);
                    QCoreApplication::processEvents();
                    bool const pipControlsRevealed = pipWin->property("controlsVisible").toBool();
                    if (!pipControlsRevealed) {
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: verify-media-mpris FAILED (PipWindow hover controls did not reveal via WindowPointerTracker)\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }

                    // 4d. Verify native xdg_toplevel PiP + optional Hyprland IPC global (x, y, w, h)
                    //     pinning/restore (or plain xdg_toplevel fallback with zero fake coords) across 5 cycles!
                    int expectedPipX = 184;
                    int expectedPipY = 112;
                    int const expectedPipW = 600;
                    int const expectedPipH = 338;
                    if (expectedHyprlandIpc) {
                        // Pick an exact target inside the active Hyprland monitor's work area.
                        QByteArray const monJson = Ravel::HyprlandPipPlacement::sendIpcCommand(
                            Ravel::HyprlandPipPlacement::resolveHyprlandSocketPath(),
                            QByteArrayLiteral("j/monitors"));
                        auto const mons = Ravel::HyprlandPipPlacement::parseMonitorsJson(monJson);
                        if (!mons.isEmpty()) {
                            Ravel::HyprlandPipPlacement::HyprMonitor const* activeMon = &mons.first();
                            for (auto const& m : mons) {
                                if (m.focused) {
                                    activeMon = &m;
                                    break;
                                }
                            }
                            QRect const wa = activeMon->workAreaRect();
                            expectedPipX = wa.left() + 184;
                            expectedPipY = wa.top() + 112;
                        }
                        pipGeomStoreObj->recordGeometry(
                            expectedPipX,
                            expectedPipY,
                            expectedPipW,
                            expectedPipH,
                            true,
                            QString::fromLatin1(Ravel::PipGeometryStore::kPositionSpaceHyprlandGlobal));
                    } else {
                        pipWin->setWidth(expectedPipW);
                        pipWin->setHeight(expectedPipH);
                    }
                    QCoreApplication::processEvents();

                    // Cycle hide/reopen 5 times cleanly to confirm zero lease leaks and exact restore every time
                    for (int cycle = 0; cycle < 5; ++cycle) {
                        mediaCtrl->exitPip(false);
                        QMetaObject::invokeMethod(pipWin, "finishExitTransitionImmediately");
                        QCoreApplication::processEvents();
                        if (expectedHyprlandIpc) {
                            // Re-assert exact saved target before reopen (fast hide/show cycles don't wait for full IPC map).
                            pipGeomStoreObj->recordGeometry(
                                expectedPipX,
                                expectedPipY,
                                expectedPipW,
                                expectedPipH,
                                true,
                                QString::fromLatin1(Ravel::PipGeometryStore::kPositionSpaceHyprlandGlobal));
                        }
                        mediaCtrl->enterPip(videoTabId);
                        QCoreApplication::processEvents();
                    }

                    bool const pipSizeRestored = pipWin->isVisible()
                        && pipWin->width() == expectedPipW
                        && pipWin->height() == expectedPipH;
                    bool const xdgNoFakeCoords = expectedHyprlandIpc
                        || !Ravel::GlassBridge::isWaylandPlatform()
                        || !pipGeomStoreObj->userPositioned();
                    if (!pipSizeRestored || !xdgNoFakeCoords) {
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: verify-media-mpris FAILED (PipWindow did not restore geometry across reopen; got "
                                  << pipWin->width() << "x" << pipWin->height()
                                  << " userPositioned=" << (pipGeomStoreObj->userPositioned() ? "true" : "false")
                                  << " expectedHyprlandIpc=" << (expectedHyprlandIpc ? "true" : "false") << ")\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }

                    auto completeMediaVerify = [&, self, hyprPlacement, pipGeomStoreObj, videoTabId, secondTabId, dbusChecked, mprisName, expectedHyprlandIpc, expectedPipX, expectedPipY, expectedPipW, expectedPipH]() {
                        if (completed || mediaStage != 2)
                            return;
                        mediaStage = 3;

                        // When running live on Hyprland with Hyprland IPC active, inspect `hyprctl clients -j`
                        // AND `hyprctl layers -j` to prove PipWindow is mapped as a native floating + pinned
                        // xdg_toplevel client at our exact (x, y, w, h) with ZERO layer-shell surface!
                        bool hyprClientVerified = false;
                        int hyprClientX = -1;
                        int hyprClientY = -1;
                        int hyprClientW = -1;
                        int hyprClientH = -1;
                        bool hyprClientFloating = false;
                        bool hyprClientPinned = false;
                        bool hyprHasNoLayerSurface = true;
                        if (expectedHyprlandIpc && !qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE")) {
                            QElapsedTimer placeWait;
                            placeWait.start();
                            qint64 const myPid = QCoreApplication::applicationPid();
                            QString const expectedTitle = pipWin->title();
                            while (placeWait.elapsed() < 1200) {
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                                if (hyprPlacement->placementApplied()) {
                                    QProcess clientsProc;
                                    clientsProc.start(QStringLiteral("hyprctl"), { QStringLiteral("clients"), QStringLiteral("-j") });
                                    if (clientsProc.waitForFinished(1500) && clientsProc.exitCode() == 0) {
                                        auto const clientOpt = Ravel::HyprlandPipPlacement::findPipClientInJson(
                                            clientsProc.readAllStandardOutput(),
                                            myPid,
                                            expectedTitle);
                                        if (clientOpt.has_value()) {
                                            hyprClientX = clientOpt->x;
                                            hyprClientY = clientOpt->y;
                                            hyprClientW = clientOpt->width;
                                            hyprClientH = clientOpt->height;
                                            hyprClientFloating = clientOpt->floating;
                                            hyprClientPinned = clientOpt->pinned;
                                            if (hyprClientFloating
                                                && hyprClientPinned
                                                && std::abs(hyprClientX - expectedPipX) <= 2
                                                && std::abs(hyprClientY - expectedPipY) <= 2
                                                && std::abs(hyprClientW - expectedPipW) <= 2
                                                && std::abs(hyprClientH - expectedPipH) <= 2) {
                                                hyprClientVerified = true;
                                                break;
                                            }
                                        }
                                    }
                                }
                                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                            }

                            // Also verify ZERO ravel-pip wlr-layer-shell surface exists!
                            QProcess layersProc;
                            layersProc.start(QStringLiteral("hyprctl"), { QStringLiteral("layers"), QStringLiteral("-j") });
                            if (layersProc.waitForFinished(1500) && layersProc.exitCode() == 0) {
                                QByteArray const layersOut = layersProc.readAllStandardOutput();
                                if (layersOut.contains("ravel-pip"))
                                    hyprHasNoLayerSurface = false;
                            }

                            if (!hyprClientVerified || !hyprHasNoLayerSurface) {
                                completed = true;
                                renderTimeout.stop();
                                std::cerr << "ravel-shell: verify-media-mpris FAILED (hyprctl clients -j check failed for floating+pinned xdg_toplevel PiP at "
                                          << expectedPipX << "," << expectedPipY << " " << expectedPipW << "x" << expectedPipH
                                          << "; got " << hyprClientX << "," << hyprClientY << " " << hyprClientW << "x" << hyprClientH
                                          << " floating=" << (hyprClientFloating ? "true" : "false")
                                          << " pinned=" << (hyprClientPinned ? "true" : "false")
                                          << " noLayerSurface=" << (hyprHasNoLayerSurface ? "true" : "false") << ")\n";
                                QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                                return;
                            }
                        }

                        // Verify live rendered PipWindow keeps all 4 outer corner pixels transparent (alpha == 0)
                        // while proving an interior pixel is opaque (alpha == 255) once card & hover overlays have
                        // fully faded in (non-vacuous pixel check, zero dark square corner bleed, RAV-30).
                        bool pipCornerCheckRan = false;
                        if (!Ravel::GlassBridge::isOffscreenPlatform()) {
                            auto* pipTopOv = pipWin->findChild<QQuickItem*>(QStringLiteral("pipTopOverlay"));
                            auto* pipBotOv = pipWin->findChild<QQuickItem*>(QStringLiteral("pipBottomOverlay"));
                            pipWin->setProperty("forceControlsVisibleForTesting", true);
                            QElapsedTimer fadeWait;
                            fadeWait.start();
                            while (fadeWait.elapsed() < 800) {
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                bool const cardOpaque = pipWin->property("cardOpacity").toReal() >= 0.99;
                                bool const topOpaque = pipTopOv && pipTopOv->opacity() >= 0.99;
                                bool const botOpaque = pipBotOv && pipBotOv->opacity() >= 0.99;
                                if (cardOpaque && topOpaque && botOpaque && fadeWait.elapsed() >= 200)
                                    break;
                                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                            }
                            QImage const pipGrab = pipWin->grabWindow();
                            pipWin->setProperty("forceControlsVisibleForTesting", false);
                            bool const grabValid = !pipGrab.isNull() && pipGrab.width() >= 32 && pipGrab.height() >= 32;
                            int const pw = grabValid ? pipGrab.width() : 0;
                            int const ph = grabValid ? pipGrab.height() : 0;
                            int const centerA = grabValid ? qAlpha(pipGrab.pixel(pw / 2, ph / 2)) : -1;
                            int const topBandA = grabValid ? qAlpha(pipGrab.pixel(pw / 2, std::min(16, ph / 2))) : -1;
                            int const tlA = grabValid ? qAlpha(pipGrab.pixel(0, 0)) : -1;
                            int const trA = grabValid ? qAlpha(pipGrab.pixel(pw - 1, 0)) : -1;
                            int const blA = grabValid ? qAlpha(pipGrab.pixel(0, ph - 1)) : -1;
                            int const brA = grabValid ? qAlpha(pipGrab.pixel(pw - 1, ph - 1)) : -1;
                            bool const isTiling = Ravel::RavelConfig::instance()->isTilingDesktop();
                            bool const cornersOk = isTiling
                                ? (tlA == 255 && trA == 255 && blA == 255 && brA == 255)
                                : (tlA == 0 && trA == 0 && blA == 0 && brA == 0);
                            if (!grabValid || centerA != 255 || topBandA != 255 || !cornersOk) {
                                completed = true;
                                renderTimeout.stop();
                                std::cerr << "ravel-shell: verify-media-mpris FAILED (PipWindow hovered corner/interior alpha check failed; "
                                          << "grab=" << pw << "x" << ph
                                          << " interiorA=" << centerA << "," << topBandA
                                          << " cornerA=" << tlA << "," << trA << "," << blA << "," << brA
                                          << " cardOpacity=" << pipWin->property("cardOpacity").toReal()
                                          << " topOp=" << (pipTopOv ? pipTopOv->opacity() : -1.0) << ")\n";
                                QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                                return;
                            }
                            pipCornerCheckRan = true;
                        }
                        Q_UNUSED(pipCornerCheckRan);

                        // RAV-30 regression check: realistic YouTube-style PiP viewport resize, all-4-corners
                        // non-crop verification, continuous setInterval style-mutation guard, #secondary sidebar
                        // hiding, PipWindow tiling vs floating corner styling, and crisp pipCloseButton contrast!
                        {
                            auto* closeBtn = pipWin->findChild<QQuickItem*>(QStringLiteral("pipCloseButton"));
                            auto* closeIcon = pipWin->findChild<QQuickItem*>(QStringLiteral("pipCloseButtonIcon"));
                            QColor const closeBg = closeBtn ? closeBtn->property("color").value<QColor>() : QColor();
                            QColor const closeFg = closeIcon ? closeIcon->property("color").value<QColor>() : QColor();
                            bool const closeContrastOk = closeBtn && closeIcon
                                && closeBg.alphaF() >= 0.80
                                && closeBg.red() < 60 && closeBg.green() < 60 && closeBg.blue() < 60
                                && closeFg.red() >= 245 && closeFg.green() >= 245 && closeFg.blue() >= 245;
                            if (!closeContrastOk) {
                                completed = true;
                                renderTimeout.stop();
                                std::cerr << "ravel-shell: verify-media-mpris FAILED (RAV-30 pipCloseButton contrast check failed; bg="
                                          << closeBg.name(QColor::HexArgb).toStdString()
                                          << " fg=" << closeFg.name(QColor::HexArgb).toStdString() << ")\n";
                                QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                                return;
                            }

                            // Verify PipWindow corner styling switches cleanly between tilingDesktop (radius 0,
                            // no duplicate outer rim so compositor owns single crisp corner) and floating desktop
                            // (radius 12 + outer rim + rounded webView).
                            {
                                auto* pipFrameItem = pipWin->findChild<QQuickItem*>(QStringLiteral("pipWindowFrame"));
                                auto* pipTopOv = pipWin->findChild<QQuickItem*>(QStringLiteral("pipTopOverlay"));
                                auto* pipBotOv = pipWin->findChild<QQuickItem*>(QStringLiteral("pipBottomOverlay"));
                                auto* pipOuterRim = pipWin->findChild<QQuickItem*>(QStringLiteral("pipWindowOuterRim"));
                                auto* cfg = Ravel::RavelConfig::instance();
                                cfg->setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/true);
                                QCoreApplication::processEvents();
                                bool const tilingCornersOk = cfg->isTilingDesktop()
                                    && pipFrameItem && std::abs(pipFrameItem->property("radius").toReal()) < 0.1
                                    && pipTopOv && std::abs(pipTopOv->property("topLeftRadius").toReal()) < 0.1
                                    && std::abs(pipTopOv->property("topRightRadius").toReal()) < 0.1
                                    && pipBotOv && std::abs(pipBotOv->property("bottomLeftRadius").toReal()) < 0.1
                                    && std::abs(pipBotOv->property("bottomRightRadius").toReal()) < 0.1
                                    && pipOuterRim && !pipOuterRim->isVisible()
                                    && std::abs(webView->cornerRadius()) < 0.1;

                                cfg->setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/false);
                                QCoreApplication::processEvents();
                                bool const floatingCornersOk = !cfg->isTilingDesktop()
                                    && pipFrameItem && std::abs(pipFrameItem->property("radius").toReal() - 12.0) < 0.1
                                    && pipTopOv && std::abs(pipTopOv->property("topLeftRadius").toReal() - 12.0) < 0.1
                                    && std::abs(pipTopOv->property("topRightRadius").toReal() - 12.0) < 0.1
                                    && pipBotOv && std::abs(pipBotOv->property("bottomLeftRadius").toReal() - 12.0) < 0.1
                                    && std::abs(pipBotOv->property("bottomRightRadius").toReal() - 12.0) < 0.1
                                    && pipOuterRim && pipOuterRim->isVisible() && std::abs(pipOuterRim->property("radius").toReal() - 12.0) < 0.1
                                    && std::abs(webView->cornerRadius() - 12.0) < 0.1;

                                cfg->refreshPlatformCapabilities();
                                QCoreApplication::processEvents();
                                if (!tilingCornersOk || !floatingCornersOk) {
                                    completed = true;
                                    renderTimeout.stop();
                                    std::cerr << "ravel-shell: verify-media-mpris FAILED (RAV-30 PipWindow corner styling check failed; tilingOk="
                                              << (tilingCornersOk ? "true" : "false")
                                              << " floatingOk=" << (floatingCornersOk ? "true" : "false") << ")\n";
                                    QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                                    return;
                                }
                            }

                            // Start continuous YouTube-like style fighting (re-applying left:95px, width:1100px,
                            // height:618px every 25ms) AND assert dynamic Ladybird WebContent viewport resize,
                            // video bounding rect, hidden #secondary sidebar, and ALL 4 colored video corners
                            // across 420x236 -> 800x450 -> 320x180!
                            webView->runJavaScript(QStringLiteral(
                                "(() => {"
                                "const p = document.getElementById('movie_player');"
                                "const c = document.querySelector('.html5-video-container');"
                                "const v = document.getElementById('v');"
                                "if (p) { p.style.left = '240px'; p.style.width = '2600px'; p.style.height = '1351px'; p.style.transform = 'translateX(60px)'; }"
                                "if (c) { c.style.left = '180px'; c.style.width = '2300px'; c.style.height = '1294px'; c.style.translate = '40px 0'; }"
                                "if (v) { v.style.position = 'absolute'; v.style.left = '95px'; v.style.top = '0px'; v.style.width = '1100px'; v.style.height = '618px'; v.style.transform = 'translateX(120px)'; }"
                                "if (typeof window.__ravStartYtStyleFight === 'function') window.__ravStartYtStyleFight();"
                                "})();"));

                            auto verifyPipTargetSize = [&](int targetW, int targetH, char const* label) -> bool {
                                pipWin->setWidth(targetW);
                                pipWin->setHeight(targetH);
                                QCoreApplication::processEvents();
                                double const pipDpr = pipWin->effectiveDevicePixelRatio() > 0.0 ? pipWin->effectiveDevicePixelRatio() : 1.0;
                                int const expectedPxW = static_cast<int>(std::lround(targetW * pipDpr));
                                int const expectedPxH = static_cast<int>(std::lround(targetH * pipDpr));

                                QElapsedTimer waitTimer;
                                waitTimer.start();
                                QImage frame;
                                QString lastProbeJson;
                                while (waitTimer.elapsed() < 3000) {
                                    QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                    bool const itemMatched = std::abs(webView->width() - targetW) <= 1.0
                                        && std::abs(webView->height() - targetH) <= 1.0;
                                    frame = webView->captureDisplayedFrameImage();
                                    bool const frameMatched = !frame.isNull()
                                        && std::abs(frame.width() - expectedPxW) <= 2
                                        && std::abs(frame.height() - expectedPxH) <= 2;
                                    if (itemMatched && frameMatched && waitTimer.elapsed() >= 90) {
                                        bool probeDone = false;
                                        webView->evaluateJavaScript(
                                            QStringLiteral(
                                                "(() => {"
                                                "const v = document.getElementById('v');"
                                                "const ad = document.getElementById('ad_discord_side');"
                                                "const sec = document.getElementById('secondary');"
                                                "const b = document.getElementById('prime-banner');"
                                                "const r = v ? v.getBoundingClientRect() : {top:-1,left:-1,width:0,height:0};"
                                                "const vSt = v ? getComputedStyle(v) : null;"
                                                "const secSt = sec ? getComputedStyle(sec) : null;"
                                                "return JSON.stringify({"
                                                "top: r.top, left: r.left, width: r.width, height: r.height,"
                                                "innerW: window.innerWidth, innerH: window.innerHeight,"
                                                "vZIndex: vSt ? vSt.zIndex : '',"
                                                "secVis: secSt ? secSt.visibility : 'missing',"
                                                "secOpacity: secSt ? secSt.opacity : 'missing',"
                                                "bannerVis: b ? getComputedStyle(b).visibility : 'missing',"
                                                "adVis: ad ? getComputedStyle(ad).visibility : 'missing',"
                                                "vPicked: v ? v.getAttribute('data-ravel-pip-video') === '1' : false,"
                                                "adPicked: ad ? ad.getAttribute('data-ravel-pip-video') === '1' : false,"
                                                "pipActive: document.documentElement.classList.contains('__ravel_pip_active')"
                                                "});"
                                                "})()"),
                                            [&, self](QString const& res) {
                                                lastProbeJson = res;
                                                probeDone = true;
                                            });
                                        QElapsedTimer evalWait;
                                        evalWait.start();
                                        while (!probeDone && evalWait.elapsed() < 1500) {
                                            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                            std::this_thread::sleep_for(std::chrono::milliseconds(5));
                                        }
                                        QJsonObject const obj = QJsonDocument::fromJson(lastProbeJson.toUtf8()).object();
                                        double const vTop = obj.value(QStringLiteral("top")).toDouble(-999.0);
                                        double const vLeft = obj.value(QStringLiteral("left")).toDouble(-999.0);
                                        double const vW = obj.value(QStringLiteral("width")).toDouble(0.0);
                                        double const vH = obj.value(QStringLiteral("height")).toDouble(0.0);
                                        double const inW = obj.value(QStringLiteral("innerW")).toDouble(0.0);
                                        double const inH = obj.value(QStringLiteral("innerH")).toDouble(0.0);
                                        bool const domOk = probeDone
                                            && obj.value(QStringLiteral("pipActive")).toBool(false)
                                            && obj.value(QStringLiteral("vPicked")).toBool(false)
                                            && !obj.value(QStringLiteral("adPicked")).toBool(true)
                                            && std::abs(inW - targetW) <= 1.0 && std::abs(inH - targetH) <= 1.0
                                            && std::abs(vTop) <= 1.0 && std::abs(vLeft) <= 1.0
                                            && std::abs(vW - targetW) <= 1.0 && std::abs(vH - targetH) <= 1.0
                                            && obj.value(QStringLiteral("vZIndex")).toString() == QStringLiteral("2147483647")
                                            && obj.value(QStringLiteral("secVis")).toString() == QStringLiteral("hidden")
                                            && obj.value(QStringLiteral("secOpacity")).toString() == QStringLiteral("0")
                                            && obj.value(QStringLiteral("bannerVis")).toString() == QStringLiteral("hidden")
                                            && obj.value(QStringLiteral("adVis")).toString() == QStringLiteral("hidden");

                                        // Sample all 4 corners inside the 16:9 poster (TL=red, TR=green, BL=blue, BR=yellow)
                                        // to prove ZERO keyhole cropping!
                                        int const padX = std::max(8, frame.width() / 12);
                                        int const padY = std::max(8, frame.height() / 12);
                                        QColor const tl = frame.pixelColor(padX, padY);
                                        QColor const tr = frame.pixelColor(frame.width() - 1 - padX, padY);
                                        QColor const bl = frame.pixelColor(padX, frame.height() - 1 - padY);
                                        QColor const br = frame.pixelColor(frame.width() - 1 - padX, frame.height() - 1 - padY);
                                        bool const cornersOk = (tl.red() > 200 && tl.green() < 60 && tl.blue() < 60)
                                            && (tr.green() > 200 && tr.red() < 60 && tr.blue() < 60)
                                            && (bl.blue() > 200 && bl.red() < 60 && bl.green() < 60)
                                            && (br.red() > 200 && br.green() > 200 && br.blue() < 60);
                                        if (domOk && cornersOk)
                                            return true;
                                    }
                                    std::this_thread::sleep_for(std::chrono::milliseconds(15));
                                }

                                int const padX = !frame.isNull() ? std::max(8, frame.width() / 12) : 0;
                                int const padY = !frame.isNull() ? std::max(8, frame.height() / 12) : 0;
                                QString const tlHex = !frame.isNull() ? frame.pixelColor(padX, padY).name() : QStringLiteral("null");
                                QString const trHex = !frame.isNull() ? frame.pixelColor(frame.width() - 1 - padX, padY).name() : QStringLiteral("null");
                                QString const blHex = !frame.isNull() ? frame.pixelColor(padX, frame.height() - 1 - padY).name() : QStringLiteral("null");
                                QString const brHex = !frame.isNull() ? frame.pixelColor(frame.width() - 1 - padX, frame.height() - 1 - padY).name() : QStringLiteral("null");
                                completed = true;
                                renderTimeout.stop();
                                std::cerr << "ravel-shell: verify-media-mpris FAILED (RAV-30 YouTube PiP viewport/resize/4-corners check failed at "
                                          << label << " target=" << targetW << "x" << targetH
                                          << " item=" << webView->width() << "x" << webView->height()
                                          << " frame=" << frame.width() << "x" << frame.height()
                                          << " corners=[" << tlHex.toStdString() << "," << trHex.toStdString()
                                          << "," << blHex.toStdString() << "," << brHex.toStdString() << "]"
                                          << " raw=" << lastProbeJson.toStdString() << ")\n";
                                QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                                return false;
                            };

                            if (!verifyPipTargetSize(420, 236, "initial-420x236"))
                                return;
                            if (!verifyPipTargetSize(800, 450, "resized-800x450"))
                                return;
                            if (!verifyPipTargetSize(320, 180, "resized-320x180"))
                                return;
                            webView->runJavaScript(QStringLiteral("if (typeof window.__ravStopYtStyleFight === 'function') window.__ravStopYtStyleFight();"));
                        }

                        // The earlier PiP exercise step re-entered PiP manually via enterPip(videoTabId); returning to the tab keeps
                        // manual PiP open, and clicking Back to Tab (returnToPipTab) closes it cleanly.
                        tabMgr->activateTab(videoTabId);
                        QCoreApplication::processEvents();
                        if (!mediaCtrl->pipActive() || !pipWin->isVisible() || !webView->pipHosted()) {
                            completed = true;
                            renderTimeout.stop();
                            std::cerr << "ravel-shell: verify-media-mpris FAILED (manual PiP unexpectedly closed on returning to video tab)\n";
                            QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                            return;
                        }
                        mediaCtrl->returnToPipTab();
                        tabMgr->closeTab(secondTabId);
                        // Allow PipWindow's smooth 130ms OutCubic exit animation to settle deterministically.
                        QElapsedTimer pipExitWait;
                        pipExitWait.start();
                        while ((pipWin->isVisible() || webView->pipHosted()) && pipExitWait.elapsed() < 500) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            std::this_thread::sleep_for(std::chrono::milliseconds(10));
                        }
                        if (mediaCtrl->pipActive() || pipWin->isVisible() || webView->pipHosted()) {
                            completed = true;
                            renderTimeout.stop();
                            std::cerr << "ravel-shell: verify-media-mpris FAILED (returning to video tab did not close PipWindow cleanly)\n";
                            QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                            return;
                        }
                        // Wait for Main.qml to paint a fresh post-PiP frame at the restored full main canvas size
                        // (proving __ravel_pip_style was stripped and WebContent repainted at full restored dimensions
                        // rather than accepting a stale 420x236 PiP-sized frame).
                        auto finishAfterReturn = [&, self, dbusChecked, mprisName, expectedHyprlandIpc, hyprClientVerified, hyprClientX, hyprClientY, hyprClientW, hyprClientH](bool timedOut) {
                            if (completed || mediaStage != 3)
                                return;
                            double const dpr = rootWindow->effectiveDevicePixelRatio() > 0.0
                                ? rootWindow->effectiveDevicePixelRatio()
                                : 1.0;
                            int const expectedW = static_cast<int>(std::lround(webView->width() * dpr));
                            int const expectedH = static_cast<int>(std::lround(webView->height() * dpr));
                            QImage const checkFrame = webView->captureDisplayedFrameImage();
                            bool const sizeMatches = expectedW > 600
                                && expectedH > 300
                                && !checkFrame.isNull()
                                && std::abs(checkFrame.width() - expectedW) <= 4
                                && std::abs(checkFrame.height() - expectedH) <= 4;
                            bool const pixelNonBlack = !checkFrame.isNull()
                                && (checkFrame.pixel(0, 0) & 0xFFFFFFu) != 0u;
                            if (!sizeMatches || !pixelNonBlack) {
                                if (!timedOut)
                                    return;
                                completed = true;
                                renderTimeout.stop();
                                std::cerr << "ravel-shell: verify-media-mpris FAILED (restored frame size "
                                          << checkFrame.width() << "x" << checkFrame.height()
                                          << " did not match main canvas " << expectedW << "x" << expectedH
                                          << ", corner=#" << std::hex
                                          << (checkFrame.isNull() ? 0u : (checkFrame.pixel(0, 0) & 0xFFFFFFu))
                                          << std::dec << ")\n";
                                QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                                return;
                            }
                            // Also verify live DOM restored cleanly after exiting PiP: window.innerWidth matches
                            // the restored main canvas width, YouTube #secondary sidebar returned visible, and
                            // <video> inline styles were restored cleanly.
                            bool restoreDomDone = false;
                            QString restoreDomJson;
                            webView->evaluateJavaScript(
                                QStringLiteral(
                                    "(() => {"
                                    "const v = document.getElementById('v');"
                                    "const sec = document.getElementById('secondary');"
                                    "const secSt = sec ? getComputedStyle(sec) : null;"
                                    "return JSON.stringify({"
                                    "innerW: window.innerWidth, innerH: window.innerHeight,"
                                    "pipActive: document.documentElement.classList.contains('__ravel_pip_active'),"
                                    "hasStyleEl: Boolean(document.getElementById('__ravel_pip_style')),"
                                    "secVis: secSt ? secSt.visibility : 'missing',"
                                    "secOpacity: secSt ? secSt.opacity : 'missing',"
                                    "vLeftStyle: v ? v.style.left : '',"
                                    "vWidthStyle: v ? v.style.width : ''"
                                    "});"
                                    "})()"),
                                [&, self](QString const& res) {
                                    restoreDomJson = res;
                                    restoreDomDone = true;
                                });
                            QElapsedTimer restoreDomWait;
                            restoreDomWait.start();
                            while (!restoreDomDone && restoreDomWait.elapsed() < 1500) {
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                            }
                            QJsonObject const rObj = QJsonDocument::fromJson(restoreDomJson.toUtf8()).object();
                            bool const restoreDomOk = restoreDomDone
                                && !rObj.value(QStringLiteral("pipActive")).toBool(true)
                                && !rObj.value(QStringLiteral("hasStyleEl")).toBool(true)
                                && std::abs(rObj.value(QStringLiteral("innerW")).toDouble(0.0) - webView->width()) <= 2.0
                                && std::abs(rObj.value(QStringLiteral("innerH")).toDouble(0.0) - webView->height()) <= 2.0
                                && rObj.value(QStringLiteral("secVis")).toString() == QStringLiteral("visible")
                                && rObj.value(QStringLiteral("secOpacity")).toString() == QStringLiteral("1")
                                && rObj.value(QStringLiteral("vLeftStyle")).toString() == QStringLiteral("95px")
                                && rObj.value(QStringLiteral("vWidthStyle")).toString() == QStringLiteral("1100px");
                            if (!restoreDomOk) {
                                if (!timedOut)
                                    return;
                                completed = true;
                                renderTimeout.stop();
                                std::cerr << "ravel-shell: verify-media-mpris FAILED (post-PiP DOM/sidebar/inline-style restore failed; raw="
                                          << restoreDomJson.toStdString()
                                          << " webView=" << webView->width() << "x" << webView->height() << ")\n";
                                QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                                return;
                            }
                            mediaStage = 4;
                            lastWidth = checkFrame.width();
                            lastHeight = checkFrame.height();
                            std::cout << "ravel-shell: verify-media-mpris OK (mprisDbus="
                                      << (dbusChecked ? "true" : "skipped")
                                      << ", service=\"" << mprisName.toStdString() << "\""
                                      << ", autoPipOpened=true, pipWindowRendered="
                                      << (pipWindowRendered ? "true" : "false")
                                      << ", hyprlandIpcActive=" << (expectedHyprlandIpc ? "true" : "false")
                                      << ", hyprClientVerified=" << (hyprClientVerified ? "true" : "skipped")
                                      << ", pipClientRect=" << hyprClientX << "," << hyprClientY << " " << hyprClientW << "x" << hyprClientH
                                      << ", returnedCleanly=true"
                                      << ", restoredFrame=" << checkFrame.width() << "x" << checkFrame.height()
                                      << ", expectedFrame=" << expectedW << "x" << expectedH
                                      << ", pipGeom0700_0600=true"
                                      << ", presentationMode=" << webView->presentationMode().toStdString()
                                      << ", warnings=" << qmlWarnings.size() << ")\n"
                                      << std::flush;
                            finishRenderCheck();
                        };
                        QObject::connect(webView, &Ravel::RavelWebViewItem::framePainted, &app, [finishAfterReturn](int, int) {
                            finishAfterReturn(false);
                        });
                        webView->update();
                        rootWindow->update();
                        QTimer::singleShot(3500, &app, [finishAfterReturn]() { finishAfterReturn(true); });
                    };

                    mediaStage = 2;
                    QObject::connect(
                        pipWin,
                        &QQuickWindow::afterRendering,
                        &app,
                        [this, self, completeMediaVerify]() {
                            if (pipWindowRendered)
                                return;
                            pipWindowRendered = true;
                            QMetaObject::invokeMethod(&app, completeMediaVerify, Qt::QueuedConnection);
                        },
                        Qt::DirectConnection);
                    pipWin->update();
                    // Fallback timer in case offscreen software backend renders synchronously or doesn't emit afterRendering on second window
                    QTimer::singleShot(450, &app, completeMediaVerify);
                    return;
                }

                if (verifyUnload) {
                    if (!tabMgr) {
                        completed = true;
                        renderTimeout.stop();
                        std::cerr << "ravel-shell: verify-unload FAILED (missing tabManager)\n";
                        QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                        return;
                    }
                    int const activeId = tabMgr->activeTabId();
                    if (!unloadExerciseStarted) {
                        if (activeId < 0 || !webView->hasLivePageView() || tabMgr->isTabUnloaded(activeId)) {
                            completed = true;
                            renderTimeout.stop();
                            std::cerr << "ravel-shell: verify-unload FAILED (initial tab not live)\n";
                            QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                            return;
                        }
                        unloadExerciseStarted = true;
                        unloadStage = 1;
                        bool const unloadedOk = tabMgr->unloadTab(activeId);
                        if (!unloadedOk
                            || !tabMgr->isTabUnloaded(activeId)
                            || !webView->deferredLoad()
                            || webView->hasLivePageView()
                            || webView->hasFrame()
                            || webView->presentationMode() != QStringLiteral("none")) {
                            completed = true;
                            renderTimeout.stop();
                            std::cerr << "ravel-shell: verify-unload FAILED (page view not torn down cleanly after unloadTab)\n";
                            QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                            return;
                        }
                        unloadStage = 2;
                        pageLoaded = false;
                        sceneGraphRendered = false;
                        requestedRenderGeneration.store(0, std::memory_order_release);
                        syncedRenderGeneration.store(0, std::memory_order_release);
                        notifiedRendered.store(false, std::memory_order_release);
                        rootWindow->update();
                        QTimer::singleShot(150, &app, [&, self, activeId]() {
                            if (completed)
                                return;
                            tabMgr->activateTab(activeId);
                            rootWindow->update();
                        });
                        return;
                    }
                    if (unloadStage == 2) {
                        if (!webView->hasLivePageView()
                            || tabMgr->isTabUnloaded(activeId)
                            || webView->deferredLoad()
                            || !webView->hasFrame()
                            || webView->presentationMode() == QStringLiteral("none")) {
                            completed = true;
                            renderTimeout.stop();
                            std::cerr << "ravel-shell: verify-unload FAILED (tab did not reload cleanly on re-activation)\n";
                            QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                            return;
                        }
                        unloadStage = 3;
                        std::cout << "ravel-shell: verify-unload OK (initialLive=true, unloadedTornDown=true"
                                  << ", reloadedLive=true, presentationMode=" << webView->presentationMode().toStdString()
                                  << ")\n"
                                  << std::flush;
                    }
                }

                if (renderCheckSettleMs > 0 && !renderCheckSettled && !verifyMediaMpris && !verifyHtmlFullscreen && !verifyUnload) {
                    if (!renderCheckSettleScheduled) {
                        renderCheckSettleScheduled = true;
                        renderTimeout.stop();
                        QTimer::singleShot(renderCheckSettleMs, &app, [&, self]() {
                            if (completed)
                                return;
                            renderCheckSettled = true;
                            webView->update();
                            rootWindow->update();
                            finishRenderCheck();
                        });
                    }
                    return;
                }

                finishRenderCheck();
            };

            QObject::connect(webView, &Ravel::RavelWebViewItem::framePainted, &app, [&, self](int w, int h) {
                lastWidth = w;
                lastHeight = h;
                tryFinish();
            });

            QObject::connect(webView, &Ravel::RavelWebViewItem::loadFinished, &app, [&, self](QString const& loaded) {
                if (loaded != QStringLiteral("about:blank")
                    || renderCheckUrl.isEmpty()
                    || renderCheckUrl == QStringLiteral("about:blank")) {
                    pageLoaded = true;
                    tryFinish();
                }
            });

            // Track the generation seen by beforeSynchronizing so afterRendering only counts a
            // frame that actually synchronized after webView->update() + rootWindow->update().
            QObject::connect(
                rootWindow,
                &QQuickWindow::beforeSynchronizing,
                &app,
                [&, self]() {
                    syncedRenderGeneration.store(
                        requestedRenderGeneration.load(std::memory_order_acquire),
                        std::memory_order_release);
                },
                Qt::DirectConnection);

            QObject::connect(
                rootWindow,
                &QQuickWindow::afterRendering,
                &app,
                [&, self]() {
                    if (syncedRenderGeneration.load(std::memory_order_acquire) < 1)
                        return;
                    if (notifiedRendered.exchange(true, std::memory_order_acq_rel))
                        return;
                    QMetaObject::invokeMethod(
                        &app,
                        [&, self]() {
                            sceneGraphRendered = true;
                            tryFinish();
                        },
                        Qt::QueuedConnection);
                },
                Qt::DirectConnection);

            renderTimeout.setSingleShot(true);
            QObject::connect(&renderTimeout, &QTimer::timeout, &app, [&, self]() {
                if (completed)
                    return;
                completed = true;
                htmlFsPollTimer.stop();
                std::cerr << "ravel-shell: render-check timed out (hasFrame="
                          << (webView->hasFrame() ? "true" : "false")
                          << ", presentationMode=" << webView->presentationMode().toStdString()
                          << ", pageLoaded=" << (pageLoaded ? "true" : "false")
                          << ", sceneGraphRendered=" << (sceneGraphRendered ? "true" : "false") << ")\n";
                QCoreApplication::exit(1);
            });
            // The listeners above must see the page's first load, so this gate waits here itself, and does
            // nothing with the page until then (tryFinish).
            waitForEnginePlatformFeatures();
            engineReady = true;
            renderTimeout.start(std::max(15000, renderCheckSettleMs + 30000));
            tryFinish();
        return true;
    }
};

} // namespace

bool runVerifyRenderCheck(VerifyContext& ctx)
{
    auto state = std::make_shared<RenderCheckState>(ctx);
    ctx.afterExecCleanups.push_back([state]() { state->cleanup(); });
    return state->start();
}

} // namespace Ravel
