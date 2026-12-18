#include "media/MediaSpacesVerify.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "media/MediaController.h"
#include "model/TabManager.h"

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QThread>
#include <QUrl>

#include <cmath>
#include <functional>
#include <iostream>

namespace Ravel {

namespace {

struct Checks {
    int failures { 0 };
    void step(QString const& name, bool ok, QString const& detail = QString())
    {
        QString const line = QStringLiteral("%1 %2%3").arg(ok ? QStringLiteral("PASS") : QStringLiteral("FAIL"), name,
            detail.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(detail));
        if (ok) {
            std::cout << line.toStdString() << "\n" << std::flush;
        } else {
            ++failures;
            std::cerr << line.toStdString() << "\n" << std::flush;
        }
    }
};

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

void pumpMs(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
}

// The first item of that name that is shown (the hover-peek sidebar keeps a hidden twin).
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

QQuickItem* findAny(QQuickItem* root, QString const& name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name)
        return root;
    for (QQuickItem* child : root->childItems()) {
        if (auto* found = findAny(child, name))
            return found;
    }
    return nullptr;
}

void collectWithPrefix(QQuickItem* root, QString const& prefix, QList<QQuickItem*>& out)
{
    if (!root)
        return;
    if (root->objectName().startsWith(prefix))
        out.append(root);
    for (QQuickItem* child : root->childItems())
        collectWithPrefix(child, prefix, out);
}

QString dataUrl(QString const& title)
{
    return QStringLiteral("data:text/html;charset=utf-8,") + QString::fromUtf8(QUrl::toPercentEncoding(
        QStringLiteral("<title>%1</title><body style='background:#1a1b26;color:#c0caf5'><h1>%1</h1></body>").arg(title)));
}

double num(QObject* o, char const* prop)
{
    return o ? o->property(prop).toDouble() : std::nan("");
}

bool flag(QObject* o, char const* prop)
{
    return o && o->property(prop).toBool();
}

QColor colorOf(QObject* o, char const* prop = "color")
{
    return o ? o->property(prop).value<QColor>() : QColor();
}

bool near(double a, double b, double tol)
{
    return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= tol;
}

QString fmt(double v)
{
    return QString::number(v, 'f', 2);
}

struct Shooter {
    QQuickWindow* window { nullptr };
    QString dir;
    QStringList saved;

    void shot(QString const& name, QList<QQuickItem*> const& items, int margin = 12)
    {
        if (!window)
            return;
        QRectF rect;
        for (QQuickItem* it : items) {
            if (!it || !it->isVisible())
                continue;
            QRectF const r = it->mapRectToScene(QRectF(0, 0, it->width(), it->height()));
            rect = rect.isNull() ? r : rect.united(r);
        }
        // The offscreen run uses the software scene graph, which repaints only dirty regions and can
        // leave a moved shape's old pixels behind. Touching the root's opacity repaints everything.
        if (QQuickItem* root = window->contentItem()) {
            root->setOpacity(0.999);
            window->grabWindow();
            root->setOpacity(1.0);
        }
        QImage const img = window->grabWindow();
        if (img.isNull())
            return;
        qreal const dpr = img.devicePixelRatio() > 0 ? img.devicePixelRatio() : 1.0;
        QRectF const area = rect.adjusted(-margin, -margin, margin, margin);
        QRect const crop = rect.isNull() ? img.rect()
                                         : QRectF(area.topLeft() * dpr, area.size() * dpr).toAlignedRect().intersected(img.rect());
        QString const path = QDir(dir).filePath(name + QStringLiteral(".png"));
        if (img.copy(crop).save(path))
            saved.append(path);
        if (qEnvironmentVariableIsSet("RAVEL_MEDIA_SPACES_FULL")) {
            img.save(QDir(dir).filePath(QStringLiteral("window-") + name + QStringLiteral(".png")));
            img.copy(crop).scaled(crop.size() * 3, Qt::IgnoreAspectRatio, Qt::FastTransformation)
                .save(QDir(dir).filePath(QStringLiteral("zoom-") + name + QStringLiteral(".png")));
        }
    }
};

}

void runMediaSpacesVerify(QQmlApplicationEngine& engine)
{
    Checks c;
    QObject* rootObj = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
    auto* window = qobject_cast<QQuickWindow*>(rootObj);
    auto* tabs = rootObj ? rootObj->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    auto* media = rootObj ? rootObj->findChild<MediaController*>(QStringLiteral("mediaController")) : nullptr;
    auto* config = RavelConfig::instance();
    QObject* theme = engine.singletonInstance<QObject*>(QStringLiteral("Ravel.Shell"), QStringLiteral("Theme"));
    if (!window || !tabs || !media || !config || !theme) {
        c.step(QStringLiteral("0.bootstrap"), false, QStringLiteral("missing window, tab manager, media controller or Theme"));
        QCoreApplication::exit(1);
        return;
    }
    window->resize(1440, 980);
    config->setLifecycleEnabled(false);
    config->setMediaMiniPlayer(true);
    config->setMotionMode(QStringLiteral("full"));
    config->setThemeMode(QStringLiteral("dark"));
    config->setDensity(QStringLiteral("default"));
    config->flushPendingWrites();
    pumpMs(200);

    Shooter shooter;
    shooter.window = window;
    shooter.dir = qEnvironmentVariable("RAVEL_MEDIA_SPACES_SHOT_DIR", QStringLiteral("/tmp/ravel-verify-media-spaces"));
    QDir().mkpath(shooter.dir);

    QQuickItem* const content = window->contentItem();
    auto player = [&]() { return findVisible(content, QStringLiteral("miniMediaPlayer")); };
    auto anyPlayer = [&]() { return findAny(content, QStringLiteral("miniMediaPlayer")); };
    auto strip = [&]() { return findVisible(content, QStringLiteral("bottomStrip")); };
    auto tray = [&]() { return findVisible(content, QStringLiteral("sidebarTray")); };
    auto switcher = [&]() { return findVisible(content, QStringLiteral("spaceSwitcher")); };

    // ---- 1. Spaces and tabs: Personal (here), Test and Work with media, a Sandboxed Space ----
    QString const personal = tabs->currentWorkspaceId();
    int personalHome = tabs->activeTabId();
    if (personalHome < 0)
        personalHome = tabs->createTabInWorkspace(personal, dataUrl(QStringLiteral("Personal home")), true);
    QString const test = tabs->createWorkspace(QStringLiteral("Test"), QString(), QColor(QStringLiteral("#BB9AF7")));
    QString const work = tabs->createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#9ECE6A")));
    QString const sandboxed = tabs->createWorkspace(QStringLiteral("Private"), QString(), QColor(QStringLiteral("#F7768E")));
    config->setSpaceLoginsMode(sandboxed, QStringLiteral("sandboxed"));
    int const testHome = tabs->createTabInWorkspace(test, dataUrl(QStringLiteral("Test home")), false);
    int const testTab = tabs->createTabInWorkspace(test, dataUrl(QStringLiteral("Ladybird engine deep dive")), false);
    int const workHome = tabs->createTabInWorkspace(work, dataUrl(QStringLiteral("Work home")), false);
    int const workTab = tabs->createTabInWorkspace(work, dataUrl(QStringLiteral("Wayland compositor talk")), false);
    int const essentialTab = tabs->createTabInWorkspace(test, dataUrl(QStringLiteral("Radio")), false);
    int const personalTab = tabs->createTabInWorkspace(personal, dataUrl(QStringLiteral("Slow Tides")), false);
    int const privateTab = tabs->createTabInWorkspace(sandboxed, dataUrl(QStringLiteral("Private video")), false);
    tabs->setTabEssential(essentialTab, true);
    QSet<int> const mediaTabs { testTab, workTab, personalTab, privateTab, essentialTab };
    QSet<int> initialLoaded;
    QList<QMetaObject::Connection> loadConns;
    auto trackView = [&](int tabId, RavelWebViewItem* view) {
        if (!view || !mediaTabs.contains(tabId) || initialLoaded.contains(tabId))
            return;
        if (!view->isLoading() && !view->title().isEmpty()) {
            initialLoaded.insert(tabId);
            return;
        }
        loadConns.append(QObject::connect(view, &RavelWebViewItem::loadFinished, tabs, [&, tabId](QString const&) {
            initialLoaded.insert(tabId);
        }));
    };
    loadConns.append(QObject::connect(tabs, &TabManager::tabWebViewAttached, tabs, [&](int tabId, RavelWebViewItem* view) {
        trackView(tabId, view);
    }));
    for (int id : mediaTabs) {
        tabs->setTabLoaded(id, true);
        if (auto const* t = tabs->tabById(id); t && t->webView)
            trackView(id, t->webView);
    }
    tabs->switchWorkspace(personal);
    tabs->activateTab(personalHome);
    pumpUntil([&]() { return initialLoaded.size() == mediaTabs.size(); }, 8000);
    for (auto const& conn : loadConns)
        QObject::disconnect(conn);
    pumpMs(150);

    auto play = [&](int tabId, QString const& title, QString const& artist, double pos, double dur) {
        media->setMediaStateForTesting(tabId, {
            { QStringLiteral("title"), title },
            { QStringLiteral("artist"), artist },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), pos },
            { QStringLiteral("durationSec"), dur },
            { QStringLiteral("playedMs"), MediaController::kMinPlayedMs },
        });
    };
    auto pausedInPage = [&](int tabId, QString const& title, QString const& artist, double pos, double dur) {
        media->setMediaStateForTesting(tabId, {
            { QStringLiteral("title"), title },
            { QStringLiteral("artist"), artist },
            { QStringLiteral("isPlaying"), false },
            { QStringLiteral("isAudible"), false },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), pos },
            { QStringLiteral("durationSec"), dur },
            { QStringLiteral("playedMs"), MediaController::kMinPlayedMs },
        });
    };
    QString const testTitle = QStringLiteral("Ladybird engine deep dive: how LibWeb paints");
    QString const workTitle = QStringLiteral("Shipping a Wayland compositor in Rust");
    QString const personalTitle = QStringLiteral("Slow Tides");

    auto dotFor = [&](QString const& wsId) -> QQuickItem* {
        QList<QQuickItem*> items;
        collectWithPrefix(switcher(), QStringLiteral("spaceItem_"), items);
        for (QQuickItem* it : items) {
            if (it->property("workspaceId").toString() == wsId)
                return it;
        }
        return nullptr;
    };
    auto dotRectFor = [&](QString const& wsId) -> QQuickItem* {
        QQuickItem* item = dotFor(wsId);
        return item ? findAny(item, QStringLiteral("spaceDot_") + item->property("index").toString()) : nullptr;
    };
    auto dotCenterScene = [&](QString const& wsId) -> QPointF {
        QQuickItem* item = dotFor(wsId);
        return item ? item->mapToScene(QPointF(item->width() / 2, item->height() / 2)) : QPointF(std::nan(""), std::nan(""));
    };
    auto funnelShape = [&]() { return findVisible(content, QStringLiteral("miniPlayerFunnelShape")); };
    auto card = [&]() { return findVisible(content, QStringLiteral("miniMediaPlayerCard")); };
    auto tipScene = [&]() -> QPointF {
        QQuickItem* f = funnelShape();
        return f ? f->mapToScene(QPointF(num(f, "tipBottomX"), num(f, "tipBottomY"))) : QPointF(std::nan(""), std::nan(""));
    };
    auto funnelSettled = [&](bool shown) {
        QQuickItem* p = player();
        if (!p)
            return false;
        double const target = shown ? 1.0 : 0.0;
        return flag(p, "funnelVisible") == shown && near(num(p, "funnelMouth"), target, 0.001)
            && near(num(p, "funnelNeck"), target, 0.001) && near(num(p, "funnelExtOpacity"), 1.0, 0.001);
    };
    auto trayGap = [&]() -> double {
        QQuickItem* t = tray();
        QQuickItem* s = strip();
        if (!t || !s)
            return std::nan("");
        QPointF const tb = t->mapToScene(QPointF(0, t->height()));
        QPointF const st = s->mapToScene(QPointF(0, 0));
        return st.y() - tb.y();
    };
    double const stackGap = num(theme, "stackGap");
    double const lift = num(theme, "mediaFunnelLift");
    double const restGap = num(theme, "mediaFunnelRestGap");
    double const cardRadius = num(theme, "radiusMediaCard");

    // Strip state at rest, without colours: every named item's geometry, visibility and opacity.
    auto stripLayout = [&]() {
        QStringList out;
        std::function<void(QQuickItem*)> walk = [&](QQuickItem* it) {
            if (!it)
                return;
            QString const n = it->objectName();
            if (!n.isEmpty() && !n.startsWith(QStringLiteral("spaceMediaGlow_"))) {
                QPointF const p = it->mapToScene(QPointF(0, 0));
                out << QStringLiteral("%1 %2,%3 %4x%5 v%6 o%7").arg(n, fmt(p.x()), fmt(p.y()), fmt(it->width()), fmt(it->height()))
                           .arg(it->isVisible())
                           .arg(fmt(it->opacity()));
            }
            for (QQuickItem* ch : it->childItems())
                walk(ch);
        };
        walk(strip());
        return out;
    };
    auto dotColours = [&]() {
        QMap<QString, QColor> out;
        for (QString const& ws : { personal, test, work, sandboxed }) {
            if (QQuickItem* d = dotRectFor(ws))
                out.insert(ws, colorOf(d));
        }
        return out;
    };

    bool const darkNow = flag(theme, "dark");
    c.step(QStringLiteral("1.setup"), player() == nullptr && anyPlayer() != nullptr && switcher() && dotFor(test) && dotFor(work)
            && dotFor(sandboxed) && darkNow,
        QStringLiteral("Spaces personal/test/work/private, dark=%1").arg(darkNow));

    shooter.shot(QStringLiteral("strip-no-media-dark"), { strip() });
    QStringList const layoutNoMedia = stripLayout();
    QMap<QString, QColor> const coloursNoMedia = dotColours();

    // ---- 2. One card from another Space, playing: the funnel ----
    auto checkFunnelGeometry = [&](QString const& label, QString const& wsId) {
        QPointF const tip = tipScene();
        QPointF const dot = dotCenterScene(wsId);
        QQuickItem* f = funnelShape();
        QQuickItem* cd = card();
        double const dotTop = dot.y() - 3.0;
        bool const xOk = near(tip.x(), dot.x(), 1.0);
        bool const gapOk = near(dotTop - tip.y(), restGap, 1.0);
        bool const radiusOk = f && cd && near(num(f, "filletRadius"), num(cd, "radius"), 0.01) && near(num(cd, "radius"), cardRadius, 0.01);
        c.step(label, xOk && gapOk && radiusOk,
            QStringLiteral("tip x %1 vs dot %2; tip %3 px above the dot (want %4); fillet %5 = card %6")
                .arg(fmt(tip.x()), fmt(dot.x()), fmt(dotTop - tip.y()), fmt(restGap), fmt(num(f, "filletRadius")), fmt(num(cd, "radius"))));
    };

    play(testTab, testTitle, QStringLiteral("Web Engines Weekly"), 842, 2290);
    bool const funnelUp = pumpUntil([&]() { return funnelSettled(true); }, 3000);
    pumpUntil([&]() { return near(trayGap(), stackGap + lift, 0.5); }, 1500);
    pumpMs(300); // the dot's colour (240 ms)
    {
        QQuickItem* p = player();
        c.step(QStringLiteral("2a.funnel-shows-for-other-space-playing"),
            funnelUp && p && flag(p, "frontFromOtherSpace") && !flag(p, "frontChipShown")
                && p->property("funnelWorkspaceId").toString() == test,
            QStringLiteral("funnelVisible=%1 mouth=%2 neck=%3").arg(flag(p, "funnelVisible")).arg(fmt(num(p, "funnelMouth")), fmt(num(p, "funnelNeck"))));
        checkFunnelGeometry(QStringLiteral("2b.tip-on-dot-default-density"), test);
        c.step(QStringLiteral("2c.lift-only-while-other-space"), near(trayGap(), stackGap + lift, 0.5),
            QStringLiteral("tray-to-strip gap %1, want %2").arg(fmt(trayGap()), fmt(stackGap + lift)));
        QColor const tc = colorOf(dotRectFor(test));
        QColor const accent(QStringLiteral("#BB9AF7"));
        c.step(QStringLiteral("2d.dot-wears-space-colour"),
            near(tc.alphaF(), num(theme, "mediaDotTint"), 0.02) && std::abs(tc.red() - accent.red()) <= 2
                && std::abs(tc.green() - accent.green()) <= 2 && std::abs(tc.blue() - accent.blue()) <= 2,
            QStringLiteral("Test dot %1 a=%2").arg(tc.name(), fmt(tc.alphaF())));
    }
    shooter.shot(QStringLiteral("funnel-dark"), { player(), strip() });

    // ---- 3. The strip at rest changes only by its media colour ----
    {
        QStringList const layoutPlaying = stripLayout();
        QMap<QString, QColor> const coloursPlaying = dotColours();
        bool sameLayout = layoutPlaying == layoutNoMedia;
        QString firstDiff;
        for (int i = 0; i < std::min(layoutPlaying.size(), layoutNoMedia.size()); ++i) {
            if (layoutPlaying[i] != layoutNoMedia[i]) {
                firstDiff = layoutNoMedia[i] + QStringLiteral(" -> ") + layoutPlaying[i];
                break;
            }
        }
        bool onlyTest = true;
        for (auto it = coloursNoMedia.constBegin(); it != coloursNoMedia.constEnd(); ++it) {
            bool const changed = coloursPlaying.value(it.key()) != it.value();
            if (changed != (it.key() == test))
                onlyTest = false;
        }
        c.step(QStringLiteral("3.strip-unchanged-but-media-colour"), sameLayout && onlyTest,
            sameLayout ? QStringLiteral("%1 strip items unchanged, only Test's dot recoloured=%2").arg(layoutPlaying.size()).arg(onlyTest)
                       : QStringLiteral("moved: %1").arg(firstDiff));
    }

    // ---- 4. Every density: the tip still lands on the dot ----
    for (QString const& density : { QStringLiteral("compact"), QStringLiteral("comfortable"), QStringLiteral("default") }) {
        config->setDensity(density);
        config->flushPendingWrites();
        pumpMs(450);
        pumpUntil([&]() { return funnelSettled(true); }, 1500);
        checkFunnelGeometry(QStringLiteral("4.tip-on-dot-%1").arg(density), test);
    }

    // ---- 5. A pause shorter than the hold never retracts; a longer one does, and the chip shows ----
    {
        QQuickItem* p = player();
        // Paused from the player (it stays here, §5.2), then playing again before the hold ends.
        // No events run in between, so this doesn't depend on the machine's speed.
        QMetaObject::invokeMethod(media, "pause");
        bool const heldAtPause = media->frontPlayingHeld() && flag(p, "funnelVisible");
        play(testTab, testTitle, QStringLiteral("Web Engines Weekly"), 843, 2290);
        bool const stillUp = flag(p, "funnelVisible") && near(num(p, "funnelNeck"), 1.0, 0.001);
        pumpMs(120);
        c.step(QStringLiteral("5a.short-pause-keeps-funnel"), heldAtPause && stillUp && funnelSettled(true),
            QStringLiteral("held=%1 after-replay=%2").arg(heldAtPause).arg(stillUp));

        QMetaObject::invokeMethod(media, "pause");
        media->advanceClockForTesting(MediaController::kPauseHoldMs + 1);
        media->runHoldTickForTesting();
        bool const down = pumpUntil([&]() { return funnelSettled(false); }, 2000);
        bool const chip = pumpUntil([&]() {
            QQuickItem* fc = findVisible(content, QStringLiteral("miniPlayerFrontChip"));
            return fc && near(fc->opacity(), 1.0, 0.01);
        }, 2000);
        pumpMs(300);
        QQuickItem* fc = findVisible(content, QStringLiteral("miniPlayerFrontChip"));
        c.step(QStringLiteral("5b.paused-retracts-and-shows-chip"),
            down && chip && flag(p, "frontChipShown") && !flag(fc, "compact")
                && p->property("frontSpaceName").toString() == QStringLiteral("Test"),
            QStringLiteral("funnelVisible=%1 chip=%2 compact=%3").arg(flag(p, "funnelVisible")).arg(chip).arg(flag(fc, "compact")));
        QColor const tc = colorOf(dotRectFor(test));
        c.step(QStringLiteral("5c.paused-dot-goes-plain-lift-stays"),
            tc == coloursNoMedia.value(test) && near(trayGap(), stackGap + lift, 0.5),
            QStringLiteral("Test dot %1 (plain %2), gap %3").arg(tc.name(QColor::HexArgb), coloursNoMedia.value(test).name(QColor::HexArgb), fmt(trayGap())));
        shooter.shot(QStringLiteral("paused-chip-dark"), { player(), strip() });
    }

    // ---- 6. A stack of three: chips on every upper card, only the front card funnels ----
    play(testTab, testTitle, QStringLiteral("Web Engines Weekly"), 844, 2290);
    play(workTab, workTitle, QStringLiteral("Linux Plumbers"), 611, 3105);
    pausedInPage(personalTab, personalTitle, QStringLiteral("Neon Coast"), 96, 241);
    media->bringForward(testTab);
    pumpUntil([&]() { return funnelSettled(true) && media->itemCount() == 3; }, 3000);
    pumpMs(350);
    {
        QQuickItem* p = player();
        QQuickItem* count = findVisible(content, QStringLiteral("miniPlayerCount"));
        QStringList const playingIds = media->playingWorkspaceIds();
        c.step(QStringLiteral("6a.stack-rest"),
            p && media->itemCount() == 3 && count && num(p, "peekEdges") == 2 && flag(p, "funnelVisible")
                && p->property("funnelWorkspaceId").toString() == test
                && playingIds.contains(test) && playingIds.contains(work) && !playingIds.contains(personal),
            QStringLiteral("items=%1 count=%2 peek=%3 playing=%4").arg(media->itemCount()).arg(count != nullptr).arg(num(p, "peekEdges")).arg(playingIds.join(',')));
        shooter.shot(QStringLiteral("stack-rest-dark"), { player(), strip() });

        QMetaObject::invokeMethod(p, "setExpandedForTesting", Q_ARG(QVariant, true));
        pumpUntil([&]() { return near(num(p, "fanProgress"), 1.0, 0.001); }, 1500);
        pumpMs(250);
        QList<QQuickItem*> chips;
        collectWithPrefix(findVisible(content, QStringLiteral("miniPlayerUpperStack")), QStringLiteral("mediaStackCardChip"), chips);
        int visibleChips = 0;
        for (QQuickItem* ch : chips)
            visibleChips += ch->isVisible() ? 1 : 0;
        QList<QQuickItem*> cards;
        collectWithPrefix(findVisible(content, QStringLiteral("miniPlayerUpperStack")), QStringLiteral("mediaStackCard_"), cards);
        int visibleCards = 0;
        for (QQuickItem* cd : cards)
            visibleCards += cd->isVisible() ? 1 : 0;
        c.step(QStringLiteral("6b.fanned-upper-cards-carry-chips"),
            visibleCards == 2 && visibleChips == 2 && media->orderFrozen() && !flag(p, "frontChipShown"),
            QStringLiteral("upper cards %1, chips %2 (also the current Space's), order frozen=%3").arg(visibleCards).arg(visibleChips).arg(media->orderFrozen()));
        shooter.shot(QStringLiteral("stack-fanned-dark"), { player(), strip() });

        // Pointing at the Work card lights Work's dot (8 px) and steps the front funnel back to rest.
        p->setProperty("pointedUpperWorkspaceId", work);
        pumpMs(250);
        QQuickItem* workDot = dotRectFor(work);
        c.step(QStringLiteral("6c.pointing-lights-its-dot"),
            workDot && near(workDot->width(), num(theme, "mediaDotLit"), 0.01) && near(num(p, "funnelReach"), 0.0, 0.001)
                && p->property("pointedWorkspaceId").toString() == work,
            QStringLiteral("Work dot %1 px").arg(fmt(workDot ? workDot->width() : -1)));
        shooter.shot(QStringLiteral("stack-pointing-dark"), { player(), strip() });
        p->setProperty("pointedUpperWorkspaceId", QString());

        // Clicking it swaps it to the front; the funnel now runs to Work.
        QMetaObject::invokeMethod(p, "bringToFront", Q_ARG(QVariant, workTab));
        bool const swapped = pumpUntil([&]() {
            return media->mediaTabId() == workTab && p->property("swapTabId").toInt() == -1 && funnelSettled(true);
        }, 2000);
        pumpMs(200);
        c.step(QStringLiteral("6d.swap-brings-work-forward"),
            swapped && p->property("funnelWorkspaceId").toString() == work && p->property("pointedWorkspaceId").toString().isEmpty(),
            QStringLiteral("front tab %1 (want %2)").arg(media->mediaTabId()).arg(workTab));
        checkFunnelGeometry(QStringLiteral("6e.tip-on-work-dot-after-swap"), work);
        QMetaObject::invokeMethod(p, "setExpandedForTesting", Q_ARG(QVariant, false));
        pumpUntil([&]() { return near(num(p, "fanProgress"), 0.0, 0.001); }, 1500);
    }

    // ---- 7. No funnel or chip for the current Space or an Essential ----
    {
        // On Work's own page (not the talk's tab, which Hide while you're watching it would tuck away).
        tabs->switchWorkspace(work);
        pumpUntil([&]() { return tabs->currentWorkspaceId() == work; }, 1000);
        tabs->activateTab(workHome);
        bool const settled = pumpUntil([&]() {
            QQuickItem* p = player();
            return p && !flag(p, "frontFromOtherSpace") && funnelSettled(false);
        }, 2500);
        pumpMs(300);
        QQuickItem* p = player();
        c.step(QStringLiteral("7a.current-space-media-no-funnel-no-chip"),
            settled && !flag(p, "frontChipShown") && !flag(p, "lifted") && near(trayGap(), stackGap, 0.5),
            QStringLiteral("front=%1 funnel=%2 chip=%3 gap=%4").arg(media->mediaTabId()).arg(flag(p, "funnelVisible")).arg(flag(p, "frontChipShown")).arg(fmt(trayGap())));
        tabs->switchWorkspace(personal);
        tabs->activateTab(personalHome);
        pumpMs(300);

        media->clearMediaStateForTesting();
        play(essentialTab, QStringLiteral("Radio Paradise"), QStringLiteral("Main mix"), 845, 0);
        pumpUntil([&]() { QQuickItem* pp = player(); return pp && flag(pp, "frontIsEssential"); }, 1500);
        pumpMs(300);
        p = player();
        c.step(QStringLiteral("7b.essential-media-no-funnel-no-chip"),
            p && flag(p, "frontIsEssential") && !flag(p, "funnelVisible") && !flag(p, "frontChipShown") && !flag(p, "lifted")
                && !media->playingWorkspaceIds().contains(test),
            QStringLiteral("essential=%1 funnel=%2 chip=%3").arg(flag(p, "frontIsEssential")).arg(flag(p, "funnelVisible")).arg(flag(p, "frontChipShown")));
        media->clearMediaStateForTesting();
        pumpMs(200);
    }

    // ---- 8. The media colour never lands on a Sandboxed (or Automation) Space's dot ----
    {
        play(privateTab, QStringLiteral("Private video"), QString(), 10, 300);
        pumpMs(350);
        bool const notListed = !media->playingWorkspaceIds().contains(sandboxed);
        // Even if a Sandboxed or Automation id reached the strip, its dot keeps its own colour.
        QQuickItem* sw = switcher();
        QStringList forced { sandboxed };
        QList<QQuickItem*> items;
        collectWithPrefix(sw, QStringLiteral("spaceItem_"), items);
        for (QQuickItem* it : items) {
            if (it->property("isAutomation").toBool())
                forced << it->property("workspaceId").toString();
        }
        sw->setProperty("mediaPlayingWorkspaceIds", forced);
        pumpMs(350);
        bool untouched = true;
        QStringList detail;
        for (QQuickItem* it : items) {
            QString const ws = it->property("workspaceId").toString();
            if (!forced.contains(ws))
                continue;
            QQuickItem* d = findAny(it, QStringLiteral("spaceDot_") + it->property("index").toString());
            bool const plain = d && !it->property("mediaPlaying").toBool() && colorOf(d) == coloursNoMedia.value(ws, colorOf(d));
            untouched = untouched && plain;
            detail << QStringLiteral("%1:%2").arg(it->property("name").toString()).arg(plain ? QStringLiteral("plain") : QStringLiteral("tinted"));
        }
        c.step(QStringLiteral("8.no-media-colour-on-sandboxed-or-automation"), notListed && untouched,
            QStringLiteral("listed=%1 %2").arg(!notListed).arg(detail.join(' ')));
        // Give the strip its binding back.
        QQuickItem* bs = strip();
        sw->setProperty("mediaPlayingWorkspaceIds", bs ? bs->property("mediaPlayingWorkspaceIds") : QVariant::fromValue(QStringList()));
        media->clearMediaStateForTesting();
        pumpMs(200);
    }

    // ---- 9. Reduced motion: the funnel fades in at full length, never grows ----
    {
        config->setMotionMode(QStringLiteral("reduced"));
        config->flushPendingWrites();
        pumpMs(100);
        play(testTab, testTitle, QStringLiteral("Web Engines Weekly"), 846, 2290);
        QQuickItem* p = player();
        bool const fullAtOnce = p && near(num(p, "funnelMouth"), 1.0, 0.001) && near(num(p, "funnelNeck"), 1.0, 0.001);
        bool const faded = pumpUntil([&]() { return funnelSettled(true); }, 1500);
        c.step(QStringLiteral("9.reduced-motion-fades"), fullAtOnce && faded,
            QStringLiteral("full length at once=%1 faded in=%2 (visible=%3 mouth=%4 neck=%5 ext=%6)")
                .arg(fullAtOnce).arg(faded).arg(flag(p, "funnelVisible"))
                .arg(fmt(num(p, "funnelMouth")), fmt(num(p, "funnelNeck")), fmt(num(p, "funnelExtOpacity"))));
        config->setMotionMode(QStringLiteral("full"));
        config->flushPendingWrites();
        media->clearMediaStateForTesting();
        pumpMs(200);
    }

    // ---- 10. Screens: light theme, and the Media settings card in both themes ----
    auto settingsShot = [&](QString const& name) {
        int const settingsTab = tabs->createTab(QStringLiteral("ravel://settings/media"), true);
        QQuickItem* category = nullptr;
        pumpUntil([&]() {
            category = findVisible(content, QStringLiteral("settingsCategory_media"));
            return category != nullptr;
        }, 3000);
        pumpMs(500);
        shooter.shot(name, { category }, 4);
        tabs->closeTab(settingsTab);
        tabs->activateTab(personalHome);
        pumpMs(250);
        return category != nullptr;
    };
    bool const settingsDark = settingsShot(QStringLiteral("settings-media-dark"));

    config->setThemeMode(QStringLiteral("light"));
    config->flushPendingWrites();
    pumpUntil([&]() { return !flag(theme, "dark"); }, 1500);
    pumpMs(300);
    play(testTab, testTitle, QStringLiteral("Web Engines Weekly"), 842, 2290);
    pumpUntil([&]() { return funnelSettled(true); }, 3000);
    pumpMs(350);
    shooter.shot(QStringLiteral("funnel-light"), { player(), strip() });
    {
        QMetaObject::invokeMethod(media, "pause");
        media->advanceClockForTesting(MediaController::kPauseHoldMs + 1);
        media->runHoldTickForTesting();
        pumpUntil([&]() { return funnelSettled(false); }, 2000);
        pumpMs(700);
        shooter.shot(QStringLiteral("paused-chip-light"), { player(), strip() });
    }
    play(testTab, testTitle, QStringLiteral("Web Engines Weekly"), 844, 2290);
    play(workTab, workTitle, QStringLiteral("Linux Plumbers"), 611, 3105);
    pausedInPage(personalTab, personalTitle, QStringLiteral("Neon Coast"), 96, 241);
    media->bringForward(testTab);
    pumpUntil([&]() { return funnelSettled(true) && media->itemCount() == 3; }, 3000);
    pumpMs(350);
    shooter.shot(QStringLiteral("stack-rest-light"), { player(), strip() });
    if (QQuickItem* p = player()) {
        QMetaObject::invokeMethod(p, "setExpandedForTesting", Q_ARG(QVariant, true));
        pumpUntil([&]() { return near(num(p, "fanProgress"), 1.0, 0.001); }, 1500);
        pumpMs(250);
        shooter.shot(QStringLiteral("stack-fanned-light"), { player(), strip() });
        QMetaObject::invokeMethod(p, "setExpandedForTesting", Q_ARG(QVariant, false));
        pumpMs(250);
    }
    media->clearMediaStateForTesting();
    pumpMs(200);
    bool const settingsLight = settingsShot(QStringLiteral("settings-media-light"));
    c.step(QStringLiteral("10.screenshots"), settingsDark && settingsLight && shooter.saved.size() >= 12,
        QStringLiteral("%1 saved to %2").arg(shooter.saved.size()).arg(shooter.dir));

    config->setThemeMode(QStringLiteral("dark"));
    config->flushPendingWrites();
    pumpUntil([&]() { return flag(theme, "dark"); }, 1500);
    pumpMs(250);

    // ---- 11. RAV-62: Played-only gating + PiP funnel card, controls & return-to-tab ----
    {
        media->clearMediaStateForTesting();
        config->setMediaHideWhenWatching(true);
        config->setMediaPlayingElsewhere(QStringLiteral("follow"));
        config->setMediaPausedElsewhere(QStringLiteral("stay"));
        tabs->switchWorkspace(personal);
        tabs->activateTab(personalHome);
        pumpMs(200);

        // 11a: page loaded paused and <10s autoplay preview stay hidden; >=10s qualifies.
        media->setMediaStateForTesting(testTab, {
            { QStringLiteral("title"), testTitle },
            { QStringLiteral("artist"), QStringLiteral("Web Engines Weekly") },
            { QStringLiteral("isPlaying"), false },
            { QStringLiteral("isAudible"), false },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 0.0 },
            { QStringLiteral("durationSec"), 300.0 },
        });
        pumpMs(100);
        bool const hiddenPaused = player() == nullptr && !media->visibleInTray();

        media->clearMediaStateForTesting();
        media->setMediaStateForTesting(testTab, {
            { QStringLiteral("title"), testTitle },
            { QStringLiteral("artist"), QStringLiteral("Web Engines Weekly") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isAudible"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 4.0 },
            { QStringLiteral("durationSec"), 30.0 },
        });
        pumpMs(80);
        bool const hiddenShort = player() == nullptr && !media->visibleInTray();

        media->advanceClockForTesting(MediaController::kMinPlayedMs);
        media->runHoldTickForTesting();
        bool const shown10s = pumpUntil([&]() { return funnelSettled(true) && media->mediaTabId() == testTab; }, 2500);
        c.step(QStringLiteral("11a.played-only-gating"), hiddenPaused && hiddenShort && shown10s,
            QStringLiteral("paused=%1 short=%2 tenSec=%3").arg(hiddenPaused).arg(hiddenShort).arg(shown10s));

        // 11b: active playing video on screen hides other paused videos while playing music shows.
        media->clearMediaStateForTesting();
        config->setMediaPausedElsewhere(QStringLiteral("follow"));
        tabs->activateTab(personalTab);
        play(personalTab, personalTitle, QStringLiteral("Ambient"), 30.0, 240.0);
        pausedInPage(workTab, workTitle, QStringLiteral("Speaker"), 45.0, 600.0);
        pumpMs(150);
        bool const hiddenWhileWatching = player() == nullptr && !media->visibleInTray();

        media->setMediaStateForTesting(testTab, {
            { QStringLiteral("title"), QStringLiteral("Background Synth") },
            { QStringLiteral("artist"), QStringLiteral("Mod") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isAudible"), true },
            { QStringLiteral("hasVideo"), false },
            { QStringLiteral("positionSec"), 20.0 },
            { QStringLiteral("durationSec"), 180.0 },
            { QStringLiteral("playedMs"), MediaController::kMinPlayedMs },
        });
        bool const musicShownOnly = pumpUntil([&]() {
            return player() != nullptr && media->visibleInTray() && media->mediaTabId() == testTab
                && media->itemCount() == 1 && !media->visibleTabIds().contains(workTab);
        }, 2000);
        c.step(QStringLiteral("11b.active-playing-hides-paused-shows-music"), hiddenWhileWatching && musicShownOnly,
            QStringLiteral("hiddenWatching=%1 musicShown=%2 count=%3").arg(hiddenWhileWatching).arg(musicShownOnly).arg(media->itemCount()));

        // 11c: PiP shows card with Space funnel, dark + light screenshots, card controls & return button.
        config->setMediaPausedElsewhere(QStringLiteral("stay"));
        media->clearMediaStateForTesting();
        tabs->switchWorkspace(personal);
        tabs->activateTab(personalHome);
        pumpMs(200);
        play(testTab, testTitle, QStringLiteral("Web Engines Weekly"), 842, 2290);
        bool const enteredPip = media->enterPip(testTab);
        bool const pipFunnelDark = enteredPip
            && pumpUntil([&]() { return funnelSettled(true) && flag(player(), "frontIsInPip"); }, 3000);
        pumpMs(350);
        QQuickItem* pipBtn = findVisible(content, QStringLiteral("miniPlayerPipReturnButton"));
        checkFunnelGeometry(QStringLiteral("11c.pip-funnel-geometry-dark"), test);
        shooter.shot(QStringLiteral("pip-funnel-dark"), { player(), strip() });

        config->setThemeMode(QStringLiteral("light"));
        config->flushPendingWrites();
        pumpUntil([&]() { return !flag(theme, "dark"); }, 1500);
        pumpMs(350);
        bool const pipFunnelLight = pumpUntil([&]() { return funnelSettled(true) && flag(player(), "frontIsInPip"); }, 2000);
        pumpMs(300);
        checkFunnelGeometry(QStringLiteral("11c.pip-funnel-geometry-light"), test);
        shooter.shot(QStringLiteral("pip-funnel-light"), { player(), strip() });

        config->setThemeMode(QStringLiteral("dark"));
        config->flushPendingWrites();
        pumpUntil([&]() { return flag(theme, "dark"); }, 1500);
        pumpMs(300);

        QMetaObject::invokeMethod(media, "togglePlayPause");
        bool const pipPaused = !media->pipIsPlaying();
        QMetaObject::invokeMethod(media, "togglePlayPause");
        bool const pipResumed = media->pipIsPlaying();
        double const posBefore = media->pipPositionSec();
        QMetaObject::invokeMethod(media, "seekBy", Q_ARG(double, 15.0));
        bool const pipSeeked = std::abs(media->pipPositionSec() - (posBefore + 15.0)) < 0.01;
        QMetaObject::invokeMethod(media, "toggleMute");
        bool const pipMuted = media->pipIsMuted();
        QMetaObject::invokeMethod(media, "toggleMute");
        bool const pipUnmuted = !media->pipIsMuted();

        pipBtn = findVisible(content, QStringLiteral("miniPlayerPipReturnButton"));
        bool singleButtonWhenExpanded = false;
        bool clickedReturnExpanded = false;
        QQuickItem* ctrlPipBtn = nullptr;
        if (QQuickItem* p = player()) {
            QMetaObject::invokeMethod(p, "setExpandedForTesting", Q_ARG(QVariant, true));
            pumpMs(300);
            QQuickItem* headerPipWhenExpanded = findVisible(content, QStringLiteral("miniPlayerPipReturnButton"));
            ctrlPipBtn = findVisible(content, QStringLiteral("miniPlayerPipButton"));
            singleButtonWhenExpanded = (headerPipWhenExpanded == nullptr && ctrlPipBtn != nullptr);
            if (ctrlPipBtn) {
                QPointF const pt = ctrlPipBtn->mapToScene(QPointF(ctrlPipBtn->width() * 0.5, ctrlPipBtn->height() * 0.5));
                QPointF const globalPt = window->mapToGlobal(pt);
                QMouseEvent press(QEvent::MouseButtonPress, pt, globalPt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QMouseEvent release(QEvent::MouseButtonRelease, pt, globalPt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &press);
                QCoreApplication::sendEvent(window, &release);
                clickedReturnExpanded = true;
            }
        }
        bool const returnedToTab = clickedReturnExpanded
            && pumpUntil([&]() { return !media->pipActive() && tabs->activeTabId() == testTab && player() == nullptr; }, 2000);
        c.step(QStringLiteral("11c.pip-funnel-controls-and-return"),
            pipFunnelDark && pipFunnelLight && pipBtn != nullptr && singleButtonWhenExpanded
                && pipPaused && pipResumed && pipSeeked && pipMuted && pipUnmuted && returnedToTab,
            QStringLiteral("dark=%1 light=%2 btn=%3 singleExp=%4 play=%5/%6 seek=%7 mute=%8/%9 ret=%10")
                .arg(pipFunnelDark).arg(pipFunnelLight).arg(pipBtn != nullptr).arg(singleButtonWhenExpanded)
                .arg(pipPaused).arg(pipResumed).arg(pipSeeked).arg(pipMuted).arg(pipUnmuted).arg(returnedToTab));

        // 11d: entering PiP while its tab is active shows compact return button; clicking it returns, and closing PiP restores normal rules.
        bool const enteredOnActive = media->enterPip(testTab);
        bool const shownOnActivePip = enteredOnActive
            && pumpUntil([&]() { return player() != nullptr && media->pipActive() && media->visibleInTray() && flag(player(), "frontIsInPip"); }, 2500);
        QQuickItem* compactBtn = findVisible(content, QStringLiteral("miniPlayerPipReturnButton"));
        bool clickedCompactReturn = false;
        if (compactBtn) {
            QPointF const pt = compactBtn->mapToScene(QPointF(compactBtn->width() * 0.5, compactBtn->height() * 0.5));
            QPointF const globalPt = window->mapToGlobal(pt);
            QMouseEvent press(QEvent::MouseButtonPress, pt, globalPt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, pt, globalPt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(window, &press);
            QCoreApplication::sendEvent(window, &release);
            clickedCompactReturn = true;
        }
        bool const returnedCompact = clickedCompactReturn
            && pumpUntil([&]() { return !media->pipActive() && tabs->activeTabId() == testTab && player() == nullptr; }, 2000);
        bool const reEnteredPip = media->enterPip(testTab)
            && pumpUntil([&]() { return player() != nullptr && media->pipActive() && media->visibleInTray(); }, 2000);
        media->dismissPipManually();
        bool const hiddenAfterClose = pumpUntil([&]() { return !media->pipActive() && !media->visibleInTray() && player() == nullptr; }, 2000);
        c.step(QStringLiteral("11d.pip-on-active-tab-and-close-restores-normal"),
            shownOnActivePip && compactBtn != nullptr && returnedCompact && reEnteredPip && hiddenAfterClose,
            QStringLiteral("shown=%1 compactBtn=%2 retCompact=%3 reEnt=%4 closedHidden=%5")
                .arg(shownOnActivePip).arg(compactBtn != nullptr).arg(returnedCompact).arg(reEnteredPip).arg(hiddenAfterClose));

        media->clearMediaStateForTesting();
        tabs->switchWorkspace(personal);
        tabs->activateTab(personalHome);
        pumpMs(200);
    }

    if (c.failures == 0)
        std::cout << "verify-media-spaces: all checks passed\n" << std::flush;
    else
        std::cerr << "verify-media-spaces: " << c.failures << " check(s) failed\n" << std::flush;
    QCoreApplication::exit(c.failures == 0 ? 0 : 1);
}

}
