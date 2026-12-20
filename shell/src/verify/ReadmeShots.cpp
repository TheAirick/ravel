#include "verify/ReadmeShots.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "media/MediaController.h"
#include "model/TabManager.h"

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QThread>
#include <QUrl>

#include <functional>
#include <iostream>

namespace Ravel {

namespace {

void pumpMs(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
}

bool pumpUntil(std::function<bool()> const& pred, int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        if (pred())
            return true;
        QThread::msleep(5);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
    return pred();
}

QQuickItem* findVisible(QQuickItem* root, QString const& name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name && root->isVisible())
        return root;
    for (QQuickItem* child : root->childItems()) {
        if (auto* found = findVisible(child, name))
            return found;
    }
    return nullptr;
}

void say(QString const& line)
{
    std::cout << "readme-shots: " << line.toStdString() << "\n" << std::flush;
}

QJsonObject rectJson(QRectF const& r)
{
    return QJsonObject { { QStringLiteral("x"), r.x() }, { QStringLiteral("y"), r.y() },
        { QStringLiteral("w"), r.width() }, { QStringLiteral("h"), r.height() } };
}

QRectF sceneRect(QQuickItem* item)
{
    return item ? item->mapRectToScene(QRectF(0, 0, item->width(), item->height())) : QRectF();
}

// A plain, styled stand-in page for --offline runs and for a live site that did not load. Only the
// site's name is shown: never anything that pretends to be that site's content.
QString fallbackPage(QString const& title)
{
    return QStringLiteral("data:text/html;charset=utf-8,") + QString::fromUtf8(QUrl::toPercentEncoding(QStringLiteral(
        "<title>%1</title><body style='margin:0;height:100vh;display:grid;place-items:center;"
        "background:linear-gradient(160deg,#171A21,#060709);color:#E6E7E9;font:600 42px Inter,sans-serif'>"
        "<div>%1</div></body>").arg(title.toHtmlEscaped())));
}

struct Page {
    QString key;
    QString url;
    QString title; // only used for the offline stand-in
};

}

void runReadmeShots(QQmlApplicationEngine& engine, QString const& outDir)
{
    QObject* rootObj = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
    auto* window = qobject_cast<QQuickWindow*>(rootObj);
    auto* tabs = rootObj ? rootObj->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    auto* media = rootObj ? rootObj->findChild<MediaController*>(QStringLiteral("mediaController")) : nullptr;
    auto* palette = rootObj ? rootObj->findChild<QObject*>(QStringLiteral("commandPalette")) : nullptr;
    auto* config = RavelConfig::instance();
    if (!window || !tabs || !media || !palette || !config || outDir.isEmpty()) {
        std::cerr << "readme-shots: missing window, tab manager, media controller, palette or output dir\n";
        QCoreApplication::exit(1);
        return;
    }
    if (!QDir().mkpath(outDir)) {
        std::cerr << "readme-shots: cannot create " << outDir.toStdString() << "\n";
        QCoreApplication::exit(1);
        return;
    }
    bool const offline = qEnvironmentVariable("RAVEL_README_SHOTS_OFFLINE") == QStringLiteral("1");
    QSet<QString> only;
    for (QString const& s : qEnvironmentVariable("RAVEL_README_SHOTS_ONLY").split(QLatin1Char(','), Qt::SkipEmptyParts))
        only.insert(s.trimmed());
    auto wanted = [&](QString const& name) { return only.isEmpty() || only.contains(name); };

    // ---- The look: Ravel's defaults, window buttons hidden (Erik's default), Automation off ----
    QSize const logicalSize(1440, 900);
    window->resize(logicalSize);
    config->setWindowControls(QStringLiteral("none"));
    config->setThemeMode(QStringLiteral("dark"));
    // Offscreen Ravel turns its glass off; pose as a tiling desktop with compositor blur (like
    // Hyprland), and the composer puts a blurred wallpaper behind the glass the way that desktop does.
    config->setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/true);
    // Glass opacity stays at Ravel's default (78% dark / 80% light), which already lets the wallpaper
    // read through. RAVEL_README_SHOTS_GLASS (0.35-1.0, Settings > Appearance > Glass opacity) overrides it.
    bool glassOk = false;
    double const glass = qEnvironmentVariable("RAVEL_README_SHOTS_GLASS").toDouble(&glassOk);
    if (glassOk)
        config->setThemeGlassOpacity(glass);
    config->setMotionMode(QStringLiteral("off"));
    config->setLifecycleEnabled(false);
    config->setLifecyclePsiDiscard(false);
    config->setMediaMiniPlayer(true);
    config->setMediaMpris(false); // never offer the staged player to a desktop
    config->setAutomationEnabled(false);
    config->flushPendingWrites();
    pumpMs(300);

    // ---- Spaces ----
    QColor const personalAccent(QStringLiteral("#7C7FF5"));
    QColor const workAccent(QStringLiteral("#4FB6A3"));
    QColor const readingAccent(QStringLiteral("#E3A857"));
    QString const personal = tabs->currentWorkspaceId();
    tabs->updateWorkspace(personal, QStringLiteral("Personal"), QString(), personalAccent);
    QString const work = tabs->createWorkspace(QStringLiteral("Work"), QString(), workAccent);
    QString const reading = tabs->createWorkspace(QStringLiteral("Reading"), QString(), readingAccent);
    tabs->switchWorkspace(personal);

    // Real public pages only: nothing personal, no logins.
    QList<Page> const essentials {
        { QStringLiteral("github"), QStringLiteral("https://github.com/"), QStringLiteral("GitHub") },
        { QStringLiteral("youtube"), QStringLiteral("https://www.youtube.com/"), QStringLiteral("YouTube") },
        { QStringLiteral("wikipedia"), QStringLiteral("https://www.wikipedia.org/"), QStringLiteral("Wikipedia") },
        { QStringLiteral("hn"), QStringLiteral("https://news.ycombinator.com/"), QStringLiteral("Hacker News") },
        { QStringLiteral("mastodon"), QStringLiteral("https://joinmastodon.org/"), QStringLiteral("Mastodon") },
        { QStringLiteral("codeberg"), QStringLiteral("https://codeberg.org/"), QStringLiteral("Codeberg") },
        { QStringLiteral("gitlab"), QStringLiteral("https://about.gitlab.com/"), QStringLiteral("GitLab") },
    };
    QList<Page> const folderPages {
        { QStringLiteral("archwiki"), QStringLiteral("https://wiki.archlinux.org/title/Wayland"), QStringLiteral("Wayland - ArchWiki") },
        { QStringLiteral("nixos"), QStringLiteral("https://nixos.org/"), QStringLiteral("NixOS") },
        { QStringLiteral("fedora"), QStringLiteral("https://fedoraproject.org/"), QStringLiteral("Fedora Linux") },
    };
    QList<Page> const pinnedPages {
        { QStringLiteral("ladybird"), QStringLiteral("https://ladybird.org/"), QStringLiteral("Ladybird") },
        { QStringLiteral("ravelrepo"), QStringLiteral("https://github.com/TheAirick/ravel"), QStringLiteral("TheAirick/ravel") },
    };
    QList<Page> const todayPages {
        { QStringLiteral("wiki-ladybird"), QStringLiteral("https://en.wikipedia.org/wiki/Ladybird_(web_browser)"), QStringLiteral("Ladybird (web browser) - Wikipedia") },
        { QStringLiteral("hyprland"), QStringLiteral("https://hyprland.org/"), QStringLiteral("Hyprland") },
        { QStringLiteral("rustblog"), QStringLiteral("https://blog.rust-lang.org/"), QStringLiteral("Rust Blog") },
        { QStringLiteral("kde"), QStringLiteral("https://kde.org/"), QStringLiteral("KDE") },
    };
    QList<Page> const workPages {
        { QStringLiteral("qtdocs"), QStringLiteral("https://doc.qt.io/qt-6/qtquick-index.html"), QStringLiteral("Qt Quick") },
        { QStringLiteral("rustbook"), QStringLiteral("https://doc.rust-lang.org/book/"), QStringLiteral("The Rust Programming Language") },
        { QStringLiteral("ladybird-repo"), QStringLiteral("https://github.com/LadybirdBrowser/ladybird"), QStringLiteral("LadybirdBrowser/ladybird") },
    };
    QList<Page> const readingPages {
        { QStringLiteral("wiki-wayland"), QStringLiteral("https://en.wikipedia.org/wiki/Wayland_(protocol)"), QStringLiteral("Wayland (protocol) - Wikipedia") },
        { QStringLiteral("bbb"), QStringLiteral("https://www.youtube.com/watch?v=aqz-KE-bpKQ"), QStringLiteral("Big Buck Bunny") },
        { QStringLiteral("wiki-unix"), QStringLiteral("https://en.wikipedia.org/wiki/Unix_philosophy"), QStringLiteral("Unix philosophy - Wikipedia") },
    };

    QHash<QString, int> tabOf;
    QHash<QString, Page> pageOf;
    auto urlFor = [&](Page const& p) { return offline ? fallbackPage(p.title) : p.url; };
    auto remember = [&](Page const& p, int id) {
        tabOf.insert(p.key, id);
        pageOf.insert(p.key, p);
        return id;
    };

    // Essentials (shared by every Space); Codeberg and GitLab share one stacked tile.
    for (Page const& p : essentials) {
        int const id = remember(p, tabs->createTabInWorkspace(personal, urlFor(p), false));
        tabs->setTabEssential(id, true);
    }
    QString const stack = tabs->stackTabs(tabOf.value(QStringLiteral("codeberg")), tabOf.value(QStringLiteral("gitlab")));
    if (!stack.isEmpty())
        tabs->renameStack(stack, QStringLiteral("Code"));

    // Pinned: a folder, then two pinned tabs.
    QString const folder = tabs->createGroup(QStringLiteral("Linux"), true, QColor());
    for (Page const& p : folderPages)
        remember(p, tabs->createTabInGroup(folder, urlFor(p), false));
    for (Page const& p : pinnedPages) {
        int const id = remember(p, tabs->createTabInWorkspace(personal, urlFor(p), false));
        tabs->setTabPinned(id, true);
    }
    // Today
    for (Page const& p : todayPages)
        remember(p, tabs->createTabInWorkspace(personal, urlFor(p), false));
    for (Page const& p : workPages)
        remember(p, tabs->createTabInWorkspace(work, urlFor(p), false));
    for (Page const& p : readingPages)
        remember(p, tabs->createTabInWorkspace(reading, urlFor(p), false));

    // Close whatever the sandbox started with (a blank first tab or a start page draft).
    QSet<int> ours;
    for (int id : tabOf)
        ours.insert(id);
    for (int i = tabs->rowCount() - 1; i >= 0; --i) {
        if (auto const* t = tabs->tabAt(i); t && !ours.contains(t->id))
            tabs->closeTab(t->id);
    }
    tabs->switchWorkspace(personal);
    tabs->activateTab(tabOf.value(QStringLiteral("ladybird")));
    pumpMs(300);

    // ---- Load every page, a few at a time, until it has a title and a favicon ----
    QJsonArray loadReport;
    auto loadBatch = [&](QStringList const& keys, int timeoutMs) {
        for (QString const& k : keys)
            tabs->setTabLoaded(tabOf.value(k), true);
        auto ready = [&](QString const& k) {
            auto const* t = tabs->tabById(tabOf.value(k));
            return t && t->webView && !t->webView->isLoading() && !t->title.isEmpty() && !t->faviconSource.isEmpty();
        };
        pumpUntil([&]() {
            for (QString const& k : keys) {
                if (!ready(k))
                    return false;
            }
            return true;
        }, timeoutMs);
        for (QString const& k : keys) {
            auto const* t = tabs->tabById(tabOf.value(k));
            QJsonObject row { { QStringLiteral("key"), k }, { QStringLiteral("url"), pageOf.value(k).url },
                { QStringLiteral("title"), t ? t->title : QString() },
                { QStringLiteral("favicon"), t && !t->faviconSource.isEmpty() },
                { QStringLiteral("loading"), t && t->webView && t->webView->isLoading() } };
            loadReport.append(row);
            say(QStringLiteral("%1 %2 title=\"%3\" favicon=%4")
                    .arg(ready(k) ? QStringLiteral("loaded") : QStringLiteral("SLOW  "), k, t ? t->title : QString())
                    .arg(t && !t->faviconSource.isEmpty() ? QStringLiteral("yes") : QStringLiteral("no")));
        }
    };
    QStringList allKeys;
    for (auto const* list : { &pinnedPages, &todayPages, &folderPages, &essentials, &readingPages, &workPages }) {
        for (Page const& p : *list)
            allKeys.append(p.key);
    }
    int const batchSize = 4;
    for (int i = 0; i < allKeys.size(); i += batchSize)
        loadBatch(allKeys.mid(i, batchSize), offline ? 4000 : 30000);

    // Pages in the other Spaces only had to fetch their favicon: unload them to save memory.
    for (auto const* list : { &workPages, &readingPages }) {
        for (Page const& p : *list)
            tabs->unloadTab(tabOf.value(p.key));
    }

    // The hero page must be the real site.
    {
        auto const* hero = tabs->tabById(tabOf.value(QStringLiteral("ladybird")));
        if (!offline && (!hero || hero->title.isEmpty())) {
            std::cerr << "readme-shots: the hero page (ladybird.org) did not load; try again later or check the network\n";
            QCoreApplication::exit(2);
            return;
        }
    }

    // ---- Shots ----
    QJsonObject shots;
    qreal dpr = 1.0;
    auto grabMain = [&](QString const& name, QString const& theme, QJsonObject extra = {}) {
        pumpMs(400);
        QImage const img = window->grabWindow();
        if (img.isNull()) {
            std::cerr << "readme-shots: empty grab for " << name.toStdString() << "\n";
            return;
        }
        dpr = img.devicePixelRatio() > 0 ? img.devicePixelRatio() : 1.0;
        QString const file = name + QStringLiteral(".png");
        img.save(QDir(outDir).filePath(file));
        extra.insert(QStringLiteral("file"), file);
        extra.insert(QStringLiteral("theme"), theme);
        extra.insert(QStringLiteral("width"), img.width());
        extra.insert(QStringLiteral("height"), img.height());
        extra.insert(QStringLiteral("hasAlpha"), img.hasAlphaChannel());
        shots.insert(name, extra);
        say(QStringLiteral("shot %1 (%2x%3, alpha=%4)").arg(name).arg(img.width()).arg(img.height()).arg(img.hasAlphaChannel()));
    };
    auto settle = [&](int tabId, int ms) {
        pumpUntil([&]() {
            auto const* t = tabs->tabById(tabId);
            return t && t->webView && !t->webView->isLoading();
        }, 15000);
        pumpMs(ms);
    };
    auto showTab = [&](QString const& key) {
        int const id = tabOf.value(key);
        tabs->activateTab(id);
        settle(id, 2500);
    };
    QQuickItem* const content = window->contentItem();

    auto takeSet = [&](QString const& theme) {
        QString const suffix = QStringLiteral("-") + theme;
        // Hero: the whole window on a real page.
        if (wanted(QStringLiteral("hero"))) {
            showTab(QStringLiteral("hyprland"));
            grabMain(QStringLiteral("hero") + suffix, theme,
                { { QStringLiteral("sidebar"), rootObj->property("sidebarWidth").toInt() } });
        }
        if (wanted(QStringLiteral("hero-alt"))) {
            showTab(QStringLiteral("ladybird"));
            grabMain(QStringLiteral("hero-alt") + suffix, theme);
        }
        // Command palette over a page (a dark one, so the frosted card reads).
        if (wanted(QStringLiteral("palette"))) {
            showTab(QStringLiteral("hyprland"));
            QMetaObject::invokeMethod(rootObj, "openCommandPalette");
            pumpMs(500);
            QMetaObject::invokeMethod(palette, "setQueryText", Q_ARG(QVariant, QStringLiteral("lady")));
            pumpMs(900);
            grabMain(QStringLiteral("palette") + suffix, theme);
            QMetaObject::invokeMethod(palette, "closePalette");
            pumpMs(300);
        }
        // Settings > Appearance.
        if (wanted(QStringLiteral("settings"))) {
            int const settingsTab = tabs->openSettings(QStringLiteral("appearance"));
            pumpMs(1500);
            grabMain(QStringLiteral("settings") + suffix, theme);
            if (settingsTab >= 0)
                tabs->closeTab(settingsTab);
            pumpMs(300);
        }
    };

    takeSet(QStringLiteral("dark"));

    // Reader Mode on a Wikipedia article.
    if (wanted(QStringLiteral("reader"))) {
        int const id = tabOf.value(QStringLiteral("wiki-ladybird"));
        showTab(QStringLiteral("wiki-ladybird"));
        tabs->enterReaderMode(id);
        pumpUntil([&]() {
            auto const* t = tabs->tabById(id);
            return t && t->readerState == QStringLiteral("on");
        }, 10000);
        pumpMs(1200);
        grabMain(QStringLiteral("reader-dark"), QStringLiteral("dark"));
        tabs->exitReaderMode(id);
        pumpMs(400);
    }

    // The Space organizer: Personal and Work side by side.
    if (wanted(QStringLiteral("organizer"))) {
        showTab(QStringLiteral("hyprland"));
        QMetaObject::invokeMethod(rootObj, "toggleOrganizer");
        pumpMs(1500);
        grabMain(QStringLiteral("organizer-dark"), QStringLiteral("dark"));
        QMetaObject::invokeMethod(rootObj, "toggleOrganizer");
        pumpMs(400);
    }

    // Start page (new tab).
    if (wanted(QStringLiteral("start"))) {
        showTab(QStringLiteral("hyprland"));
        tabs->beginDraft();
        pumpMs(1500);
        grabMain(QStringLiteral("start-dark"), QStringLiteral("dark"));
        tabs->cancelDraft();
        pumpMs(400);
    }

    // Sidebar player card, with the funnel to the Reading Space where the video plays.
    if (wanted(QStringLiteral("player"))) {
        showTab(QStringLiteral("hyprland"));
        int const bbb = tabOf.value(QStringLiteral("bbb"));
        tabs->setTabLoaded(bbb, true);
        settle(bbb, 1500);
        media->setMediaStateForTesting(bbb, {
            { QStringLiteral("title"), QStringLiteral("Big Buck Bunny") },
            { QStringLiteral("artist"), QStringLiteral("Blender Studio") },
            { QStringLiteral("artworkUrl"), QStringLiteral("https://upload.wikimedia.org/wikipedia/commons/thumb/c/c5/Big_buck_bunny_poster_big.jpg/330px-Big_buck_bunny_poster_big.jpg") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 214.0 },
            { QStringLiteral("durationSec"), 596.0 },
            { QStringLiteral("playedMs"), MediaController::kMinPlayedMs },
        });
        pumpMs(2500);
        QQuickItem* card = findVisible(content, QStringLiteral("miniMediaPlayer"));
        grabMain(QStringLiteral("player-dark"), QStringLiteral("dark"),
            { { QStringLiteral("player"), rectJson(sceneRect(card)) },
                { QStringLiteral("sidebar"), rootObj->property("sidebarWidth").toInt() } });
        media->setMediaStateForTesting(bbb, { { QStringLiteral("isPlaying"), false }, { QStringLiteral("hasMediaElement"), false } });
        pumpMs(400);
    }

    // Mini Ravel floating over the main window: the two windows are saved apart and composed later.
    if (wanted(QStringLiteral("mini"))) {
        showTab(QStringLiteral("nixos"));
        grabMain(QStringLiteral("mini-main-dark"), QStringLiteral("dark"));
        QMetaObject::invokeMethod(rootObj, "openPeekWindow", Q_ARG(QVariant, offline ? fallbackPage(QStringLiteral("Wayland")) : QStringLiteral("https://en.wikipedia.org/wiki/Wayland_(protocol)")),
            Q_ARG(QVariant, false));
        auto* peek = rootObj->findChild<QQuickWindow*>(QStringLiteral("peekWindow"));
        pumpMs(offline ? 2000 : 9000);
        if (peek && peek->isVisible()) {
            QImage const img = peek->grabWindow();
            QString const file = QStringLiteral("mini-peek-dark.png");
            img.save(QDir(outDir).filePath(file));
            shots.insert(QStringLiteral("mini-peek-dark"), QJsonObject { { QStringLiteral("file"), file },
                { QStringLiteral("theme"), QStringLiteral("dark") }, { QStringLiteral("width"), img.width() },
                { QStringLiteral("height"), img.height() }, { QStringLiteral("hasAlpha"), img.hasAlphaChannel() } });
            say(QStringLiteral("shot mini-peek-dark (%1x%2)").arg(img.width()).arg(img.height()));
            QMetaObject::invokeMethod(rootObj, "dismissPeekWindow");
            pumpMs(400);
        } else {
            std::cerr << "readme-shots: Mini Ravel did not open\n";
        }
    }

    config->setThemeMode(QStringLiteral("light"));
    pumpMs(800);
    // Sites pick their favicon by light or dark scheme (GitHub's is white in dark): reload those.
    for (QString const& k : { QStringLiteral("github"), QStringLiteral("ravelrepo") }) {
        if (auto* view = tabs->webViewForTab(tabOf.value(k)))
            view->reload();
    }
    pumpMs(offline ? 500 : 4000);
    takeSet(QStringLiteral("light"));
    config->setThemeMode(QStringLiteral("dark"));
    pumpMs(800);
    for (QString const& k : { QStringLiteral("github"), QStringLiteral("ravelrepo") }) {
        if (auto* view = tabs->webViewForTab(tabOf.value(k)))
            view->reload();
    }
    pumpMs(offline ? 500 : 4000);

    // Split View with two real sites (last: splitting moves the pinned tab into Today).
    if (wanted(QStringLiteral("split"))) {
        QString const group = tabs->splitTabs(tabOf.value(QStringLiteral("wiki-ladybird")), tabOf.value(QStringLiteral("ravelrepo")), false, true);
        settle(tabOf.value(QStringLiteral("ravelrepo")), 2500);
        settle(tabOf.value(QStringLiteral("wiki-ladybird")), 500);
        grabMain(QStringLiteral("split-dark"), QStringLiteral("dark"));
        if (!group.isEmpty())
            tabs->unsplitTab(tabOf.value(QStringLiteral("ravelrepo")));
        pumpMs(400);
    }


    QJsonObject manifest {
        { QStringLiteral("logicalWidth"), logicalSize.width() },
        { QStringLiteral("logicalHeight"), logicalSize.height() },
        { QStringLiteral("dpr"), dpr },
        { QStringLiteral("offline"), offline },
        { QStringLiteral("shots"), shots },
        { QStringLiteral("pages"), loadReport },
        { QStringLiteral("accents"), QJsonObject { { QStringLiteral("personal"), personalAccent.name() },
                                         { QStringLiteral("work"), workAccent.name() },
                                         { QStringLiteral("reading"), readingAccent.name() } } },
    };
    QFile f(QDir(outDir).filePath(QStringLiteral("manifest.json")));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QJsonDocument(manifest).toJson());
    say(QStringLiteral("done: %1 shots in %2").arg(shots.size()).arg(outDir));
    QCoreApplication::exit(shots.isEmpty() ? 1 : 0);
}

}
