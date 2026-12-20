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

#include <algorithm>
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

// The offscreen run uses the software scene graph, which repaints only dirty regions and can
// leave a moved shape's old pixels behind. Touching the root's opacity repaints everything.
QImage grabFresh(QQuickWindow* window)
{
    if (!window)
        return {};
    if (QQuickItem* root = window->contentItem()) {
        root->setOpacity(0.999);
        window->grabWindow();
        root->setOpacity(1.0);
    }
    return window->grabWindow();
}

double cornerRadius(QQuickItem* item, char const* prop)
{
    if (!item)
        return 0.0;
    double const specific = num(item, prop);
    if (std::isfinite(specific) && specific >= 0.0)
        return specific;
    double const base = num(item, "radius");
    return (std::isfinite(base) && base >= 0.0) ? base : 0.0;
}

int maxChannelDelta(QColor const& a, QColor const& b)
{
    return std::max({ std::abs(a.red() - b.red()), std::abs(a.green() - b.green()), std::abs(a.blue() - b.blue()) });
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
        QImage const img = grabFresh(window);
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
    double const peekH = num(theme, "mediaPeekH");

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

        // 11b: active playing video on screen hides older paused video (and pausing it never pops it back) while playing music shows.
        media->clearMediaStateForTesting();
        config->setMediaPausedElsewhere(QStringLiteral("follow"));
        config->setMediaLeftPaused(QStringLiteral("show"));
        pausedInPage(workTab, workTitle, QStringLiteral("Speaker"), 45.0, 600.0);
        tabs->activateTab(personalTab);
        play(personalTab, personalTitle, QStringLiteral("Ambient"), 30.0, 240.0);
        pumpMs(150);
        bool const hiddenWhileWatching = player() == nullptr && !media->visibleInTray()
            && media->visibleTabIds().isEmpty();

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
                && media->visibleTabIds() == (QVector<int> { testTab });
        }, 2000);
        media->dismissItem(testTab);
        pausedInPage(personalTab, personalTitle, QStringLiteral("Ambient"), 35.0, 240.0);
        media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
        media->runHoldTickForTesting();
        pumpMs(150);
        bool const hiddenAfterPause = player() == nullptr && !media->visibleInTray()
            && media->visibleTabIds().isEmpty();
        tabs->activateTab(personalHome);
        bool const stackedOnHome = media->visibleTabIds() == (QVector<int> { personalTab, workTab });
        c.step(QStringLiteral("11b.active-playing-hides-paused-shows-music"),
            hiddenWhileWatching && musicShownOnly && hiddenAfterPause && stackedOnHome,
            QStringLiteral("hiddenWatching=%1 musicOnly=%2 hiddenAfterPause=%3 home=%4 count=%5")
                .arg(hiddenWhileWatching).arg(musicShownOnly).arg(hiddenAfterPause).arg(stackedOnHome).arg(media->itemCount()));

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

        // 11e: First seconds (0.5 s / 3 s / 12 s), Zen stack order across 3x play/pause, and 2 s ding keeps A.
        {
            media->clearMediaStateForTesting();
            config->setMediaHideWhenWatching(false);
            config->setMediaLeftPaused(QStringLiteral("show"));
            config->setMediaPausedElsewhere(QStringLiteral("follow"));
            config->setMediaKeepPaused(QStringLiteral("dismissed"));
            tabs->switchWorkspace(test);
            tabs->activateTab(testTab);
            play(testTab, testTitle, QStringLiteral("Web Engines"), 10.0, 600.0);
            pausedInPage(testTab, testTitle, QStringLiteral("Web Engines"), 25.0, 600.0);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalTab);
            media->setMediaStateForTesting(personalTab, {
                { QStringLiteral("title"), personalTitle },
                { QStringLiteral("isPlaying"), true },
                { QStringLiteral("isAudible"), true },
                { QStringLiteral("hasVideo"), true },
                { QStringLiteral("durationSec"), 600.0 },
            });
            media->advanceClockForTesting(500);
            media->runHoldTickForTesting();
            bool const at05 = media->visibleTabIds() == (QVector<int> { testTab });
            media->advanceClockForTesting(2500);
            media->runHoldTickForTesting();
            bool const at3 = media->visibleTabIds() == (QVector<int> { testTab });
            media->advanceClockForTesting(9000);
            media->runHoldTickForTesting();
            bool const at12 = media->visibleTabIds() == (QVector<int> { personalTab, testTab });
            config->setMediaHideWhenWatching(true);
            bool stable3x = true;
            for (int i = 0; i < 3; ++i) {
                play(personalTab, personalTitle, QStringLiteral("Ambient"), 30.0 + i, 600.0);
                pausedInPage(personalTab, personalTitle, QStringLiteral("Ambient"), 31.0 + i, 600.0);
                media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
                media->runHoldTickForTesting();
                stable3x = stable3x && media->visibleTabIds().isEmpty() && !media->visibleInTray();
            }
            tabs->activateTab(personalHome);
            bool const bothOnHome = media->visibleTabIds() == (QVector<int> { personalTab, testTab });
            tabs->switchWorkspace(test);
            tabs->activateTab(testHome);
            bool const bothInTest = media->visibleTabIds() == (QVector<int> { testTab, personalTab });
            config->setMediaPausedElsewhere(QStringLiteral("stay"));

            media->clearMediaStateForTesting();
            tabs->switchWorkspace(work);
            tabs->activateTab(workHome);
            pausedInPage(workTab, workTitle, QStringLiteral("Speaker"), 45.0, 600.0);
            config->setMediaPausedElsewhere(QStringLiteral("follow"));
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalTab);
            media->setMediaStateForTesting(personalTab, {
                { QStringLiteral("title"), QStringLiteral("Ding") },
                { QStringLiteral("isPlaying"), true },
                { QStringLiteral("isAudible"), true },
                { QStringLiteral("hasVideo"), false },
                { QStringLiteral("durationSec"), 2.0 },
            });
            bool const dingKept = media->visibleTabIds() == (QVector<int> { workTab });
            c.step(QStringLiteral("11e.first-seconds-and-zen-stack"),
                at05 && at3 && at12 && stable3x && bothOnHome && bothInTest && dingKept,
                QStringLiteral("05=%1 3=%2 12=%3 3x=%4 home=%5 test=%6 ding=%7")
                    .arg(at05).arg(at3).arg(at12).arg(stable3x).arg(bothOnHome).arg(bothInTest).arg(dingKept));
        }

        // 11f: Q1 media.left_paused "show" vs "hide" (live toggle + pause-from-card).
        {
            media->clearMediaStateForTesting();
            config->setMediaLeftPaused(QStringLiteral("show"));
            config->setMediaPausedElsewhere(QStringLiteral("stay"));
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalTab);
            play(personalTab, personalTitle, QStringLiteral("Ambient"), 10.0, 600.0);
            pausedInPage(personalTab, personalTitle, QStringLiteral("Ambient"), 25.0, 600.0);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            tabs->activateTab(personalHome);
            bool const shownDefault = media->visibleTabIds().contains(personalTab);
            config->setMediaLeftPaused(QStringLiteral("hide"));
            config->flushPendingWrites();
            pumpMs(80);
            bool const hiddenLive = !media->visibleTabIds().contains(personalTab);
            config->setMediaLeftPaused(QStringLiteral("show"));
            config->flushPendingWrites();
            pumpMs(80);
            bool const restoredLive = media->visibleTabIds().contains(personalTab);
            // Card pause stays under "hide".
            config->setMediaLeftPaused(QStringLiteral("hide"));
            config->flushPendingWrites();
            play(personalTab, personalTitle, QStringLiteral("Ambient"), 25.0, 600.0);
            media->togglePlayPauseItem(personalTab);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            bool const cardPauseKept = media->visibleTabIds().contains(personalTab);
            config->setMediaLeftPaused(QStringLiteral("show"));
            config->flushPendingWrites();
            c.step(QStringLiteral("11f.left-paused-setting-show-and-hide"),
                shownDefault && hiddenLive && restoredLive && cardPauseKept,
                QStringLiteral("show=%1 liveHide=%2 liveShow=%3 card=%4")
                    .arg(shownDefault).arg(hiddenLive).arg(restoredLive).arg(cardPauseKept));
        }

        // 11g: Play from card & muted autoplay keep other paused cards; background music stays.
        {
            media->clearMediaStateForTesting();
            config->setMediaPausedElsewhere(QStringLiteral("follow"));
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalHome);
            pausedInPage(personalTab, personalTitle, QStringLiteral("Ambient"), 20.0, 600.0);
            pausedInPage(workTab, workTitle, QStringLiteral("Talk"), 30.0, 600.0);
            media->togglePlayPauseItem(personalTab);
            bool const cardPlayKept = media->visibleTabIds() == (QVector<int> { personalTab, workTab });
            media->togglePlayPauseItem(personalTab);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            media->setMediaStateForTesting(testTab, {
                { QStringLiteral("title"), QStringLiteral("Muted") },
                { QStringLiteral("isPlaying"), true },
                { QStringLiteral("isAudible"), false },
                { QStringLiteral("isMuted"), true },
                { QStringLiteral("hasVideo"), true },
                { QStringLiteral("durationSec"), 600.0 },
            });
            bool const mutedKept = media->visibleTabIds().contains(personalTab) && media->visibleTabIds().contains(workTab);
            c.step(QStringLiteral("11g.card-play-and-muted-keep-paused"), cardPlayKept && mutedKept,
                QStringLiteral("card=%1 muted=%2").arg(cardPlayKept).arg(mutedKept));
        }

        // 11h: Background playlist seek (< 300 ms), ended grace (2.5 s) & autoplay-next.
        {
            media->clearMediaStateForTesting();
            config->setMediaPausedElsewhere(QStringLiteral("stay"));
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalHome);
            play(workTab, workTitle, QStringLiteral("Mix"), 30.0, 180.0);
            play(testTab, testTitle, QStringLiteral("Other"), 20.0, 180.0);
            pausedInPage(personalTab, personalTitle, QStringLiteral("Ambient"), 40.0, 600.0);
            QVector<int> const before = media->visibleTabIds();
            pausedInPage(workTab, workTitle, QStringLiteral("Mix"), 30.0, 180.0);
            media->advanceClockForTesting(200);
            media->runHoldTickForTesting();
            play(workTab, workTitle, QStringLiteral("Mix"), 31.0, 180.0);
            bool const seekOk = media->visibleTabIds() == before && media->visibleTabIds().contains(personalTab);
            media->setMediaStateForTesting(workTab, {
                { QStringLiteral("title"), workTitle },
                { QStringLiteral("isPlaying"), false },
                { QStringLiteral("isAudible"), false },
                { QStringLiteral("hasVideo"), false },
                { QStringLiteral("ended"), true },
                { QStringLiteral("durationSec"), 180.0 },
                { QStringLiteral("playedMs"), MediaController::kMinPlayedMs },
            });
            media->advanceClockForTesting(1500);
            media->runHoldTickForTesting();
            bool const graceShown = media->visibleTabIds().contains(workTab);
            play(workTab, QStringLiteral("Mix 2"), QStringLiteral("Mix"), 0.0, 180.0);
            bool const autoplayKeptOrder = media->visibleTabIds() == before && media->visibleTabIds().contains(personalTab);
            // Ended without next item disappears after 2.5 s.
            media->setMediaStateForTesting(workTab, {
                { QStringLiteral("title"), QStringLiteral("Mix 2") },
                { QStringLiteral("isPlaying"), false },
                { QStringLiteral("isAudible"), false },
                { QStringLiteral("hasVideo"), false },
                { QStringLiteral("ended"), true },
                { QStringLiteral("durationSec"), 180.0 },
                { QStringLiteral("playedMs"), MediaController::kMinPlayedMs },
            });
            media->advanceClockForTesting(2600);
            media->runHoldTickForTesting();
            bool const endedCleared = !media->visibleTabIds().contains(workTab);
            c.step(QStringLiteral("11h.playlist-seek-and-ended-grace"), seekOk && graceShown && autoplayKeptOrder && endedCleared,
                QStringLiteral("seek=%1 grace=%2 next=%3 cleared=%4").arg(seekOk).arg(graceShown).arg(autoplayKeptOrder).arg(endedCleared));
        }

        // 11i: PiP paused from another Space keeps card + funnel when B starts on screen; close keeps card; tab hides it.
        {
            media->clearMediaStateForTesting();
            config->setMediaPausedElsewhere(QStringLiteral("stay"));
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalHome);
            play(testTab, testTitle, QStringLiteral("Web Engines"), 60.0, 600.0);
            pausedInPage(testTab, testTitle, QStringLiteral("Web Engines"), 60.0, 600.0);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            bool const entered = media->enterPip(testTab);
            tabs->activateTab(personalTab);
            play(personalTab, personalTitle, QStringLiteral("B"), 10.0, 600.0);
            media->advanceClockForTesting(15'000);
            media->runHoldTickForTesting();
            bool const funnelShownPausedPip = entered
                && pumpUntil([&]() { return funnelSettled(true) && flag(player(), "frontIsInPip"); }, 2500);
            media->dismissPipManually();
            bool const keptAfterClose = media->visibleTabIds().contains(testTab) && !media->pipActive();
            tabs->switchWorkspace(test);
            tabs->activateTab(testTab);
            bool const hiddenOnTab = !media->visibleTabIds().contains(testTab);
            c.step(QStringLiteral("11i.pip-paused-funnel-survives-new-video"),
                funnelShownPausedPip && keptAfterClose && hiddenOnTab,
                QStringLiteral("funnel=%1 close=%2 tab=%3").arg(funnelShownPausedPip).arg(keptAfterClose).arg(hiddenOnTab));
        }

        // 11j: Q2 other Space (stay vs follow, Sandboxed untouched and never in MPRIS) & playing elsewhere unaffected.
        {
            media->clearMediaStateForTesting();
            config->setMediaHideWhenWatching(false);
            config->setMediaPausedElsewhere(QStringLiteral("stay"));
            tabs->switchWorkspace(test);
            pausedInPage(testTab, testTitle, QStringLiteral("C"), 40.0, 600.0);
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalTab);
            play(personalTab, personalTitle, QStringLiteral("B"), 10.0, 600.0);
            media->advanceClockForTesting(15'000);
            media->runHoldTickForTesting();
            bool const onlyBWhenStay = media->visibleTabIds() == (QVector<int> { personalTab });
            tabs->switchWorkspace(test);
            tabs->activateTab(testHome);
            bool const stayedWhenStay = media->visibleTabIds() == (QVector<int> { personalTab, testTab });

            config->setMediaPausedElsewhere(QStringLiteral("follow"));
            tabs->switchWorkspace(sandboxed);
            pausedInPage(privateTab, QStringLiteral("Private"), QStringLiteral("S"), 40.0, 600.0);
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalTab);
            pausedInPage(personalTab, personalTitle, QStringLiteral("B"), 20.0, 600.0);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            play(personalTab, personalTitle, QStringLiteral("B"), 21.0, 600.0);
            media->advanceClockForTesting(15'000);
            media->runHoldTickForTesting();
            bool const followStackedNoSand = media->visibleTabIds() == (QVector<int> { personalTab, testTab })
                && media->mprisTabId() != privateTab;
            tabs->switchWorkspace(test);
            tabs->activateTab(testHome);
            bool const stackedInTest = media->visibleTabIds() == (QVector<int> { personalTab, testTab });
            tabs->switchWorkspace(sandboxed);
            bool const sandKept = media->visibleTabIds().contains(privateTab) && media->mprisTabId() != privateTab;
            config->setMediaHideWhenWatching(true);
            config->setMediaPausedElsewhere(QStringLiteral("stay"));
            c.step(QStringLiteral("11j.other-space-paused-stay-vs-follow-and-sandboxed"),
                onlyBWhenStay && stayedWhenStay && followStackedNoSand && stackedInTest && sandKept,
                QStringLiteral("onlyB=%1 stay=%2 follow=%3 test=%4 sand=%5")
                    .arg(onlyBWhenStay).arg(stayedWhenStay).arg(followStackedNoSand).arg(stackedInTest).arg(sandKept));
        }

        // 11k: Sleep (dismissed never shows), dismiss+replay, keep_paused=1h.
        {
            media->clearMediaStateForTesting();
            config->setMediaKeepPaused(QStringLiteral("1h"));
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalHome);
            play(workTab, workTitle, QStringLiteral("W"), 20.0, 600.0);
            pausedInPage(workTab, workTitle, QStringLiteral("W"), 20.0, 600.0);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            config->setMediaPausedElsewhere(QStringLiteral("follow"));
            media->dismissItem(workTab);
            bool const workDismissed = !media->visibleTabIds().contains(workTab);
            tabs->setTabLifecycleState(workTab, LifecycleState::Frozen);
            bool const dismissedFrozenHidden = !media->visibleTabIds().contains(workTab);
            tabs->setTabLifecycleState(workTab, LifecycleState::Awake);
            bool const dismissedThawedHidden = !media->visibleTabIds().contains(workTab);

            tabs->activateTab(personalTab);
            play(personalTab, personalTitle, QStringLiteral("P"), 20.0, 600.0);
            pausedInPage(personalTab, personalTitle, QStringLiteral("P"), 35.0, 600.0);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            tabs->activateTab(personalHome);
            media->advanceClockForTesting(59LL * 60 * 1000);
            media->runHoldTickForTesting();
            bool const at59 = media->visibleTabIds().contains(personalTab);
            media->advanceClockForTesting(2LL * 60 * 1000);
            media->runHoldTickForTesting();
            bool const at61 = !media->visibleTabIds().contains(personalTab);
            config->setMediaKeepPaused(QStringLiteral("dismissed"));
            config->setMediaPausedElsewhere(QStringLiteral("stay"));

            // Dismiss paused card -> gone; replay -> back.
            pausedInPage(personalTab, personalTitle, QStringLiteral("P"), 35.0, 600.0);
            media->dismissItem(personalTab);
            bool const dismissedOk = !media->visibleTabIds().contains(personalTab);
            play(personalTab, personalTitle, QStringLiteral("P"), 36.0, 600.0);
            bool const replayedOk = media->visibleTabIds().contains(personalTab);

            c.step(QStringLiteral("11k.sleep-expiry-dismiss-replay"),
                workDismissed && dismissedFrozenHidden && dismissedThawedHidden && at59 && at61 && dismissedOk && replayedOk,
                QStringLiteral("workDis=%1 frz=%2 thw=%3 59=%4 61=%5 dis=%6 rep=%7")
                    .arg(workDismissed).arg(dismissedFrozenHidden).arg(dismissedThawedHidden)
                    .arg(at59).arg(at61).arg(dismissedOk).arg(replayedOk));
        }

        // 11l: Full paused-media matrix (Hide them / Show a player x Stays / Follows x Keep Paused)
        // for both tab switch and Space switch, plus async in-page pause races and stale probes.
        {
            bool matrixOk = true;
            QString matrixDetail;
            for (QString const left : { QStringLiteral("hide"), QStringLiteral("show") }) {
                for (QString const pe : { QStringLiteral("stay"), QStringLiteral("follow") }) {
                    for (QString const kp : { QStringLiteral("dismissed"), QStringLiteral("1h"), QStringLiteral("1d"), QStringLiteral("off") }) {
                        // Play -> pause -> switch tab (Erik's hide_when_watching=false).
                        media->clearMediaStateForTesting();
                        config->setMediaHideWhenWatching(false);
                        config->setMediaLeftPaused(left);
                        config->setMediaPausedElsewhere(pe);
                        config->setMediaKeepPaused(kp);
                        tabs->switchWorkspace(personal);
                        tabs->activateTab(personalTab);
                        play(personalTab, personalTitle, QStringLiteral("M"), 20.0, 600.0);
                        pausedInPage(personalTab, personalTitle, QStringLiteral("M"), 20.0, 600.0);
                        media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
                        media->runHoldTickForTesting();
                        tabs->activateTab(personalHome);
                        bool const wantTab = (left == QStringLiteral("show")) && (kp != QStringLiteral("off"));
                        bool ok = (media->visibleTabIds().contains(personalTab) == wantTab);
                        // Also check hide_when_watching=true gives identical result after leaving.
                        config->setMediaHideWhenWatching(true);
                        ok = ok && (media->visibleTabIds().contains(personalTab) == wantTab);
                        if (!ok) {
                            matrixOk = false;
                            matrixDetail += QStringLiteral(" tab(%1,%2,%3)").arg(left, pe, kp);
                        }

                        // Play -> pause -> switch Space, then return to personal home.
                        media->clearMediaStateForTesting();
                        config->setMediaHideWhenWatching(false);
                        tabs->switchWorkspace(personal);
                        tabs->activateTab(personalTab);
                        play(personalTab, personalTitle, QStringLiteral("M"), 20.0, 600.0);
                        pausedInPage(personalTab, personalTitle, QStringLiteral("M"), 20.0, 600.0);
                        media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
                        media->runHoldTickForTesting();
                        tabs->switchWorkspace(work);
                        tabs->activateTab(workHome);
                        bool const wantOther = (left == QStringLiteral("show"))
                            && (pe == QStringLiteral("follow"))
                            && (kp != QStringLiteral("off"));
                        bool wsOk = (media->visibleTabIds().contains(personalTab) == wantOther);
                        tabs->switchWorkspace(personal);
                        tabs->activateTab(personalHome);
                        wsOk = wsOk && (media->visibleTabIds().contains(personalTab) == wantTab);
                        if (!wsOk) {
                            matrixOk = false;
                            matrixDetail += QStringLiteral(" ws(%1,%2,%3)").arg(left, pe, kp);
                        }
                    }
                }
            }

            // Live async probe repro with Erik's exact settings.
            struct ProbeReq {
                quint64 seq { 0 };
                std::function<void(QString const&)> cb;
            };
            auto probeJson = [](quint64 seq, bool playing, bool userPaused) {
                return QStringLiteral(
                    "{\"__ravelMediaProbe\":%1,\"found\":true,\"isPlaying\":%2,\"isMuted\":false,\"volume\":1.0,"
                    "\"positionSec\":20.0,\"durationSec\":600.0,\"hasVideo\":true,\"canSeek\":true,"
                    "\"videoWidth\":1280,\"videoHeight\":720,\"title\":\"Async\",\"userPaused\":%3,\"ended\":false}")
                    .arg(seq)
                    .arg(playing ? QStringLiteral("true") : QStringLiteral("false"))
                    .arg(userPaused ? QStringLiteral("true") : QStringLiteral("false"));
            };
            QVector<ProbeReq> probes;
            media->setPollTreatsTabsAsLiveForTesting(true);
            media->setProbeTransportForTesting([&probes](int, quint64 seq, std::function<void(QString const&)> cb) {
                probes.append(ProbeReq { seq, std::move(cb) });
            });
            auto drain = [&](bool playing, bool userPaused) {
                while (!probes.isEmpty()) {
                    auto req = probes.takeFirst();
                    req.cb(probeJson(req.seq, playing, userPaused));
                }
            };

            auto checkAsyncTab = [&](bool autoPip) {
                media->clearMediaStateForTesting();
                probes.clear();
                config->setMediaHideWhenWatching(false);
                config->setMediaPlayingElsewhere(QStringLiteral("follow"));
                config->setMediaPausedElsewhere(QStringLiteral("stay"));
                config->setMediaLeftPaused(QStringLiteral("hide"));
                config->setMediaKeepPaused(QStringLiteral("dismissed"));
                config->setMediaAutoPip(autoPip);
                tabs->switchWorkspace(personal);
                tabs->activateTab(personalTab);
                media->simulateAudioPlayStateForTesting(personalTab, true);
                drain(true, false);
                media->advanceClockForTesting(15'000);
                media->runHoldTickForTesting();
                media->simulateAudioPlayStateForTesting(personalTab, false);
                tabs->activateTab(personalHome);
                drain(false, true);
                media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
                media->runHoldTickForTesting();
                return !media->visibleTabIds().contains(personalTab) && !media->pipActive();
            };
            bool const asyncTabPip = checkAsyncTab(true);
            bool const asyncTabNoPip = checkAsyncTab(false);

            // Async in-page pause + Space switch under paused_elsewhere=follow + left_paused=hide.
            media->clearMediaStateForTesting();
            probes.clear();
            config->setMediaHideWhenWatching(false);
            config->setMediaPausedElsewhere(QStringLiteral("follow"));
            config->setMediaLeftPaused(QStringLiteral("hide"));
            config->setMediaKeepPaused(QStringLiteral("dismissed"));
            config->setMediaAutoPip(false);
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalTab);
            media->simulateAudioPlayStateForTesting(personalTab, true);
            drain(true, false);
            media->advanceClockForTesting(15'000);
            media->runHoldTickForTesting();
            media->simulateAudioPlayStateForTesting(personalTab, false);
            tabs->switchWorkspace(work);
            tabs->activateTab(workHome);
            drain(false, true);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            bool const asyncWsOther = !media->visibleTabIds().contains(personalTab);
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalHome);
            bool const asyncWsHome = !media->visibleTabIds().contains(personalTab);

            // Stale in-flight playing probe after card pause on-tab + tab switch.
            media->clearMediaStateForTesting();
            probes.clear();
            config->setMediaHideWhenWatching(false);
            config->setMediaLeftPaused(QStringLiteral("hide"));
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalTab);
            media->simulateAudioPlayStateForTesting(personalTab, true);
            drain(true, false);
            media->advanceClockForTesting(15'000);
            media->runHoldTickForTesting();
            media->probeTabNow(personalTab);
            ProbeReq stale = probes.takeFirst();
            media->pause();
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            tabs->activateTab(personalHome);
            stale.cb(probeJson(stale.seq, true, false));
            drain(false, true);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            bool const staleIgnored = !media->visibleTabIds().contains(personalTab) && !media->isTabPlaying(personalTab);

            // M1 regression (live probes): pause in page -> enter PiP -> leave -> close PiP -> poll keeps card under Hide them.
            media->clearMediaStateForTesting();
            probes.clear();
            config->setMediaHideWhenWatching(false);
            config->setMediaLeftPaused(QStringLiteral("hide"));
            config->setMediaKeepPaused(QStringLiteral("dismissed"));
            config->setMediaAutoPip(false);
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalTab);
            media->simulateAudioPlayStateForTesting(personalTab, true);
            drain(true, false);
            media->advanceClockForTesting(15'000);
            media->runHoldTickForTesting();
            media->simulateAudioPlayStateForTesting(personalTab, false);
            drain(false, true);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            bool const m1Entered = media->enterPip(personalTab);
            tabs->activateTab(personalHome);
            bool const m1InPip = m1Entered && media->visibleTabIds().contains(personalTab);
            media->dismissPipManually();
            bool const m1AfterClose = media->visibleTabIds().contains(personalTab);
            media->probeTabNow(personalTab);
            drain(false, true);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            bool const pipClosePollKept = m1InPip && m1AfterClose && media->visibleTabIds().contains(personalTab);

            // PiP stays visible under left_paused=hide.
            media->setProbeTransportForTesting(nullptr);
            media->setPollTreatsTabsAsLiveForTesting(false);
            media->clearMediaStateForTesting();
            config->setMediaHideWhenWatching(false);
            config->setMediaLeftPaused(QStringLiteral("hide"));
            config->setMediaKeepPaused(QStringLiteral("off"));
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalTab);
            play(personalTab, personalTitle, QStringLiteral("P"), 20.0, 600.0);
            bool const pipEntered = media->enterPip(personalTab);
            pausedInPage(personalTab, personalTitle, QStringLiteral("P"), 20.0, 600.0);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            tabs->activateTab(personalHome);
            bool const pipKept = pipEntered && media->visibleTabIds().contains(personalTab);
            media->exitPip(false);

            config->setMediaHideWhenWatching(true);
            config->setMediaPlayingElsewhere(QStringLiteral("follow"));
            config->setMediaPausedElsewhere(QStringLiteral("stay"));
            config->setMediaLeftPaused(QStringLiteral("show"));
            config->setMediaKeepPaused(QStringLiteral("dismissed"));
            config->setMediaAutoPip(true);
            config->flushPendingWrites();

            c.step(QStringLiteral("11l.left-paused-matrix-tab-and-space"),
                matrixOk && asyncTabPip && asyncTabNoPip && asyncWsOther && asyncWsHome && staleIgnored && pipClosePollKept && pipKept,
                QStringLiteral("matrix=%1 aPip=%2 aNoPip=%3 aWsO=%4 aWsH=%5 stale=%6 m1=%7 pip=%8%9")
                    .arg(matrixOk).arg(asyncTabPip).arg(asyncTabNoPip).arg(asyncWsOther)
                    .arg(asyncWsHome).arg(staleIgnored).arg(pipClosePollKept).arg(pipKept).arg(matrixDetail));
        }

        // 11m: Stack eligibility & live QML peek edges / fanned MediaStackCard rendering.
        {
            media->clearMediaStateForTesting();
            config->setMediaHideWhenWatching(true);
            config->setMediaPlayingElsewhere(QStringLiteral("follow"));
            config->setMediaPausedElsewhere(QStringLiteral("follow"));
            config->setMediaLeftPaused(QStringLiteral("show"));
            config->setMediaKeepPaused(QStringLiteral("dismissed"));
            config->flushPendingWrites();
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalHome);

            // Two playing videos -> 1 peek edge at rest, 1 visible upper MediaStackCard on hover.
            play(testTab, testTitle, QStringLiteral("Web Engines"), 40.0, 600.0);
            play(workTab, workTitle, QStringLiteral("Linux Plumbers"), 50.0, 600.0);
            bool const twoPlayReady = pumpUntil([&]() {
                QQuickItem* p = player();
                return p && media->itemCount() == 2 && num(p, "peekEdges") == 1
                    && near(num(p, "peekHeight"), peekH, 0.1) && near(num(p, "fanProgress"), 0.0, 0.001);
            }, 2000);
            pumpMs(150);
            QQuickItem* p = player();
            QQuickItem* cCard = card();
            QQuickItem* peek0 = findVisible(content, QStringLiteral("miniPlayerPeekEdge_0"));
            bool const twoPlayPeek = twoPlayReady && peek0 && cCard
                && peek0->width() > 0 && near(peek0->height(), peekH, 0.5) && peek0->y() < cCard->y();
            QMetaObject::invokeMethod(p, "setExpandedForTesting", Q_ARG(QVariant, true));
            bool const twoPlayFanned = pumpUntil([&]() { return near(num(p, "fanProgress"), 1.0, 0.001); }, 1500);
            pumpMs(100);
            QList<QQuickItem*> upperCards;
            collectWithPrefix(findVisible(content, QStringLiteral("miniPlayerUpperStack")), QStringLiteral("mediaStackCard_"), upperCards);
            int visUpper = 0;
            for (QQuickItem* uc : upperCards)
                visUpper += uc->isVisible() ? 1 : 0;
            bool const twoPlayCard = twoPlayFanned && visUpper == 1;
            QMetaObject::invokeMethod(p, "setExpandedForTesting", Q_ARG(QVariant, false));
            pumpUntil([&]() { return near(num(p, "fanProgress"), 0.0, 0.001); }, 1500);

            // Pause one and leave it: 1 playing + 1 paused-and-left -> 2 under "show", 1 under "hide".
            media->clearMediaStateForTesting();
            play(workTab, workTitle, QStringLiteral("Linux Plumbers"), 50.0, 600.0);
            play(personalTab, personalTitle, QStringLiteral("Ambient"), 30.0, 600.0);
            tabs->activateTab(personalTab);
            pausedInPage(personalTab, personalTitle, QStringLiteral("Ambient"), 30.0, 600.0);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            tabs->activateTab(personalHome);
            bool const mixShow = pumpUntil([&]() { return media->itemCount() == 2 && num(player(), "peekEdges") == 1; }, 1500);
            config->setMediaLeftPaused(QStringLiteral("hide"));
            bool const mixHide = pumpUntil([&]() {
                return media->itemCount() == 1 && num(player(), "peekEdges") == 0
                    && media->visibleTabIds() == (QVector<int> { workTab });
            }, 1500);

            // Two concurrently playing videos both paused and left -> 2 under "show" (peek edge + card), 0 under "hide".
            config->setMediaLeftPaused(QStringLiteral("show"));
            tabs->activateTab(workTab);
            pausedInPage(workTab, workTitle, QStringLiteral("Linux Plumbers"), 55.0, 600.0);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalHome);
            bool const twoPausedShow = pumpUntil([&]() {
                QQuickItem* pp = player();
                return pp && media->itemCount() == 2 && num(pp, "peekEdges") == 1
                    && near(num(pp, "peekHeight"), peekH, 0.1) && near(num(pp, "fanProgress"), 0.0, 0.001);
            }, 1500);
            pumpMs(150);
            peek0 = findVisible(content, QStringLiteral("miniPlayerPeekEdge_0"));
            cCard = card();
            bool const twoPausedPeek = twoPausedShow && peek0 && cCard
                && peek0->width() > 0 && near(peek0->height(), peekH, 0.5) && peek0->y() < cCard->y();
            QMetaObject::invokeMethod(player(), "setExpandedForTesting", Q_ARG(QVariant, true));
            bool const twoPausedFanned = pumpUntil([&]() { return near(num(player(), "fanProgress"), 1.0, 0.001); }, 1500);
            upperCards.clear();
            collectWithPrefix(findVisible(content, QStringLiteral("miniPlayerUpperStack")), QStringLiteral("mediaStackCard_"), upperCards);
            int visPausedUpper = 0;
            for (QQuickItem* uc : upperCards)
                visPausedUpper += uc->isVisible() ? 1 : 0;
            bool const twoPausedCard = twoPausedFanned && visPausedUpper == 1;
            QMetaObject::invokeMethod(player(), "setExpandedForTesting", Q_ARG(QVariant, false));
            pumpUntil([&]() { return near(num(player(), "fanProgress"), 0.0, 0.001); }, 1500);

            config->setMediaLeftPaused(QStringLiteral("hide"));
            bool const twoPausedHide = pumpUntil([&]() { return media->itemCount() == 0 && !media->visibleInTray(); }, 1500);

            // Sequential A -> pause -> B -> pause keeps both stacked under "show" and hides both under "hide".
            media->clearMediaStateForTesting();
            config->setMediaLeftPaused(QStringLiteral("show"));
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalTab);
            play(personalTab, personalTitle, QStringLiteral("A"), 20.0, 600.0);
            pausedInPage(personalTab, personalTitle, QStringLiteral("A"), 20.0, 600.0);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            tabs->switchWorkspace(work);
            tabs->activateTab(workTab);
            play(workTab, workTitle, QStringLiteral("B"), 20.0, 600.0);
            pausedInPage(workTab, workTitle, QStringLiteral("B"), 20.0, 600.0);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalHome);
            bool const seqShow = media->itemCount() == 2
                && media->visibleTabIds() == (QVector<int> { personalTab, workTab });
            config->setMediaLeftPaused(QStringLiteral("hide"));
            bool const seqHide = media->itemCount() == 0 && media->visibleTabIds().isEmpty();
            bool const seqStacks = seqShow && seqHide;

            config->setMediaPausedElsewhere(QStringLiteral("stay"));
            config->setMediaLeftPaused(QStringLiteral("show"));
            config->setMediaKeepPaused(QStringLiteral("dismissed"));
            config->flushPendingWrites();

            c.step(QStringLiteral("11m.stack-eligibility-and-peek-edges"),
                twoPlayPeek && twoPlayCard && mixShow && mixHide && twoPausedPeek && twoPausedCard && twoPausedHide && seqStacks,
                QStringLiteral("2pPeek=%1 2pCard=%2 mixS=%3 mixH=%4 2psPeek=%5 2psCard=%6 2psH=%7 seq=%8")
                    .arg(twoPlayPeek).arg(twoPlayCard).arg(mixShow).arg(mixHide)
                    .arg(twoPausedPeek).arg(twoPausedCard).arg(twoPausedHide).arg(seqStacks));
        }

        // 11n: Play A, pause A, play B (Zen-style): stack shows B in front and A behind.
        {
            media->clearMediaStateForTesting();
            int const personalTabB = tabs->createTabInWorkspace(personal, dataUrl(QStringLiteral("Zen B")), false);
            bool bLoaded = false;
            QList<QMetaObject::Connection> bConns;
            auto watchB = [&](int tabId, RavelWebViewItem* view) {
                if (!view || tabId != personalTabB || bLoaded)
                    return;
                if (!view->isLoading() && !view->title().isEmpty()) {
                    bLoaded = true;
                    return;
                }
                bConns.append(QObject::connect(view, &RavelWebViewItem::loadFinished, tabs, [&](QString const&) {
                    bLoaded = true;
                }));
            };
            bConns.append(QObject::connect(tabs, &TabManager::tabWebViewAttached, tabs, [&](int tabId, RavelWebViewItem* view) {
                watchB(tabId, view);
            }));
            tabs->setTabLoaded(personalTabB, true);
            if (auto const* t = tabs->tabById(personalTabB); t && t->webView)
                watchB(personalTabB, t->webView);
            pumpUntil([&]() { return bLoaded; }, 8000);
            for (auto const& conn : bConns)
                QObject::disconnect(conn);
            pumpMs(100);
            config->setMediaAutoPip(false);
            config->setMediaHideWhenWatching(true);
            config->setMediaPlayingElsewhere(QStringLiteral("follow"));
            config->setMediaPausedElsewhere(QStringLiteral("stay"));
            config->setMediaLeftPaused(QStringLiteral("show"));
            config->setMediaKeepPaused(QStringLiteral("dismissed"));
            config->flushPendingWrites();

            // Same Space with Hide while watching ON: play A (10 s+), pause A, switch to B, play B ->
            // whole stack hidden on B's tab at both 3 s and 11 s; leaving B reveals B in front and A behind.
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalTab);
            play(personalTab, personalTitle, QStringLiteral("A"), 20.0, 600.0);
            pausedInPage(personalTab, personalTitle, QStringLiteral("A"), 20.0, 600.0);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            tabs->activateTab(personalTabB);
            media->setMediaStateForTesting(personalTabB, {
                { QStringLiteral("title"), QStringLiteral("Zen B") },
                { QStringLiteral("artist"), QStringLiteral("B") },
                { QStringLiteral("isPlaying"), true },
                { QStringLiteral("isAudible"), true },
                { QStringLiteral("hasVideo"), true },
                { QStringLiteral("durationSec"), 600.0 },
            });
            media->advanceClockForTesting(3'000);
            media->runHoldTickForTesting();
            bool const hiddenWhileWatchingB3 = media->visibleTabIds().isEmpty() && !media->visibleInTray();
            media->advanceClockForTesting(8'000);
            media->runHoldTickForTesting();
            bool const hiddenWhileWatchingB11 = media->visibleTabIds().isEmpty() && !media->visibleInTray();

            // Leaving B's tab reveals B in front and A behind, with peek edge at rest and upper card A on fan.
            tabs->activateTab(personalHome);
            bool const bFrontReady = pumpUntil([&]() {
                QQuickItem* pp = player();
                return pp && media->itemCount() == 2
                    && media->visibleTabIds() == (QVector<int> { personalTabB, personalTab })
                    && media->mediaTabId() == personalTabB && media->isPlaying()
                    && num(pp, "peekEdges") == 1 && near(num(pp, "peekHeight"), peekH, 0.1)
                    && near(num(pp, "fanProgress"), 0.0, 0.001);
            }, 2000);
            pumpMs(150);
            QQuickItem* peek0 = findVisible(content, QStringLiteral("miniPlayerPeekEdge_0"));
            QQuickItem* cCard = card();
            bool const restPeekOk = bFrontReady && peek0 && cCard
                && peek0->width() > 0 && near(peek0->height(), peekH, 0.5) && peek0->y() < cCard->y();

            QMetaObject::invokeMethod(player(), "setExpandedForTesting", Q_ARG(QVariant, true));
            bool const fannedOk = pumpUntil([&]() { return near(num(player(), "fanProgress"), 1.0, 0.001); }, 1500);
            pumpMs(100);
            QList<QQuickItem*> upperCards;
            collectWithPrefix(findVisible(content, QStringLiteral("miniPlayerUpperStack")), QStringLiteral("mediaStackCard_"), upperCards);
            int visUpper = 0;
            bool upperIsA = false;
            int upperTab = -1;
            for (QQuickItem* uc : upperCards) {
                if (!uc->isVisible())
                    continue;
                ++visUpper;
                upperTab = uc->property("tabId").toInt();
                upperIsA = (upperTab == personalTab && !flag(uc, "playing"));
            }
            bool const fannedCardIsA = fannedOk && visUpper == 1 && upperIsA;
            QMetaObject::invokeMethod(player(), "setExpandedForTesting", Q_ARG(QVariant, false));
            pumpUntil([&]() { return near(num(player(), "fanProgress"), 0.0, 0.001); }, 1500);

            // Pause B on its own tab: whole stack stays hidden until leaving B; Hide while watching OFF shows { B, A } on B's tab too.
            tabs->activateTab(personalTabB);
            pausedInPage(personalTabB, QStringLiteral("Zen B"), QStringLiteral("B"), 31.0, 600.0);
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            bool const hiddenAfterPauseBOnTab = media->visibleTabIds().isEmpty() && !media->visibleInTray();
            config->setMediaHideWhenWatching(false);
            bool const watchOffStacksOnBTab = media->visibleTabIds() == (QVector<int> { personalTabB, personalTab });
            config->setMediaHideWhenWatching(true);
            tabs->activateTab(personalHome);
            bool const pausedOrderOk = media->visibleTabIds() == (QVector<int> { personalTabB, personalTab });

            // Hide them wins over keeping older paused A behind playing B.
            play(personalTabB, QStringLiteral("Zen B"), QStringLiteral("B"), 31.0, 600.0);
            config->setMediaHideWhenWatching(false);
            config->setMediaLeftPaused(QStringLiteral("hide"));
            bool const hideWins = pumpUntil([&]() {
                return media->visibleTabIds() == (QVector<int> { personalTabB })
                    && num(player(), "peekEdges") == 0;
            }, 1500);

            // Keep paused media limits still apply.
            config->setMediaLeftPaused(QStringLiteral("show"));
            config->setMediaKeepPaused(QStringLiteral("off"));
            bool const keepOffDropsA = media->visibleTabIds() == (QVector<int> { personalTabB });
            config->setMediaKeepPaused(QStringLiteral("1h"));
            media->advanceClockForTesting(59LL * 60 * 1000);
            media->runHoldTickForTesting();
            bool const keep1hAt59 = media->visibleTabIds() == (QVector<int> { personalTabB, personalTab });
            media->advanceClockForTesting(2LL * 60 * 1000);
            media->runHoldTickForTesting();
            bool const keep1hAt61 = media->visibleTabIds() == (QVector<int> { personalTabB });

            // Paused media: Stays in Its Space + Sandboxed stays out of MPRIS and other Spaces.
            media->clearMediaStateForTesting();
            config->setMediaKeepPaused(QStringLiteral("dismissed"));
            config->setMediaPausedElsewhere(QStringLiteral("stay"));
            config->setMediaLeftPaused(QStringLiteral("show"));
            config->setMediaHideWhenWatching(false);
            tabs->switchWorkspace(work);
            pausedInPage(workTab, workTitle, QStringLiteral("W"), 15.0, 600.0);
            tabs->switchWorkspace(sandboxed);
            pausedInPage(privateTab, QStringLiteral("Private"), QStringLiteral("S"), 15.0, 600.0);
            bool const sandNoMprisAlone = media->mprisTabId() != privateTab;
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalTab);
            play(personalTab, personalTitle, QStringLiteral("B"), 10.0, 600.0);
            bool const stayInSpaceOk = media->visibleTabIds() == (QVector<int> { personalTab })
                && media->mprisTabId() != privateTab;
            tabs->switchWorkspace(work);
            tabs->activateTab(workHome);
            bool const workShowsFollowAndPaused = media->visibleTabIds() == (QVector<int> { personalTab, workTab })
                && media->mprisTabId() != privateTab;
            tabs->switchWorkspace(sandboxed);
            bool const sandShownLocallyNoMpris = media->visibleTabIds().contains(privateTab)
                && media->mprisTabId() != privateTab;

            tabs->switchWorkspace(personal);
            tabs->activateTab(personalHome);
            tabs->closeTab(personalTabB);
            config->setMediaAutoPip(true);
            config->setMediaHideWhenWatching(true);
            config->setMediaPlayingElsewhere(QStringLiteral("follow"));
            config->setMediaPausedElsewhere(QStringLiteral("stay"));
            config->setMediaLeftPaused(QStringLiteral("show"));
            config->setMediaKeepPaused(QStringLiteral("dismissed"));
            config->flushPendingWrites();

            c.step(QStringLiteral("11n.play-a-pause-play-b-stacks"),
                hiddenWhileWatchingB3 && hiddenWhileWatchingB11 && restPeekOk && fannedCardIsA
                    && hiddenAfterPauseBOnTab && watchOffStacksOnBTab && pausedOrderOk
                    && hideWins && keepOffDropsA && keep1hAt59 && keep1hAt61
                    && sandNoMprisAlone && stayInSpaceOk && workShowsFollowAndPaused && sandShownLocallyNoMpris,
                QStringLiteral("hid3=%1 hid11=%2 peek=%3 fan=%4 pHid=%5 wOff=%6 pOrd=%7 hide=%8 off=%9 59=%10 61=%11 sbAlone=%12 stay=%13 work=%14 sbLoc=%15 u=%16/%17")
                    .arg(hiddenWhileWatchingB3).arg(hiddenWhileWatchingB11).arg(restPeekOk).arg(fannedCardIsA)
                    .arg(hiddenAfterPauseBOnTab).arg(watchOffStacksOnBTab).arg(pausedOrderOk)
                    .arg(hideWins).arg(keepOffDropsA).arg(keep1hAt59).arg(keep1hAt61)
                    .arg(sandNoMprisAlone).arg(stayInSpaceOk).arg(workShowsFollowAndPaused).arg(sandShownLocallyNoMpris)
                    .arg(visUpper).arg(upperTab));
        }

        // 11o: RAV-62 PiP and playing funnel across normal, Pinned, folder, and Essential tabs.
        {
            media->clearMediaStateForTesting();
            config->setMediaAutoPip(false);
            config->setMediaHideWhenWatching(true);
            config->setMediaPlayingElsewhere(QStringLiteral("follow"));
            config->setMediaPausedElsewhere(QStringLiteral("stay"));
            config->setMediaLeftPaused(QStringLiteral("show"));
            config->setMediaKeepPaused(QStringLiteral("dismissed"));
            config->flushPendingWrites();

            tabs->switchWorkspace(personal);
            tabs->activateTab(personalHome);
            int const pinnedTab = tabs->createTabInWorkspace(personal, dataUrl(QStringLiteral("Pinned video")), false);
            tabs->setTabPinned(pinnedTab, true);
            QString const folderId = tabs->createGroup(QStringLiteral("Watch"), false, QColor(QStringLiteral("#7AA2F7")));
            int const folderTab = tabs->createTabInWorkspace(personal, dataUrl(QStringLiteral("Folder video")), false);
            tabs->setTabGroup(folderTab, folderId);

            QSet<int> const extraTabs { pinnedTab, folderTab };
            QSet<int> extraLoaded;
            QList<QMetaObject::Connection> extraConns;
            auto trackExtra = [&](int tabId, RavelWebViewItem* view) {
                if (!view || !extraTabs.contains(tabId) || extraLoaded.contains(tabId))
                    return;
                if (!view->isLoading() && !view->title().isEmpty()) {
                    extraLoaded.insert(tabId);
                    return;
                }
                extraConns.append(QObject::connect(view, &RavelWebViewItem::loadFinished, tabs, [&, tabId](QString const&) {
                    extraLoaded.insert(tabId);
                }));
            };
            extraConns.append(QObject::connect(tabs, &TabManager::tabWebViewAttached, tabs, [&](int tabId, RavelWebViewItem* view) {
                trackExtra(tabId, view);
            }));
            for (int id : extraTabs) {
                tabs->setTabLoaded(id, true);
                if (auto const* t = tabs->tabById(id); t && t->webView)
                    trackExtra(id, t->webView);
            }
            pumpUntil([&]() { return extraLoaded.size() == extraTabs.size(); }, 8000);
            for (auto const& conn : extraConns)
                QObject::disconnect(conn);
            pumpMs(150);

            auto checkTabKind = [&](QString const& label, int tabId, QString const& title, bool collapseFolder) {
                media->clearMediaStateForTesting();
                tabs->switchWorkspace(personal);
                if (collapseFolder)
                    tabs->setGroupExpanded(folderId, true);
                tabs->activateTab(tabId);
                play(tabId, title, QStringLiteral("Channel"), 60.0, 600.0);
                if (collapseFolder)
                    tabs->setGroupExpanded(folderId, false);
                tabs->switchWorkspace(test);
                tabs->activateTab(testHome);
                bool const playingOk = pumpUntil([&]() {
                    QQuickItem* p = player();
                    return p && funnelSettled(true)
                        && p->property("funnelWorkspaceId").toString() == personal;
                }, 2500);
                pumpMs(200);
                checkFunnelGeometry(QStringLiteral("11o.%1-playing-geometry").arg(label), personal);

                bool const entered = media->enterPip(tabId);
                bool const pipOk = entered && pumpUntil([&]() {
                    QQuickItem* p = player();
                    return p && flag(p, "frontIsInPip") && funnelSettled(true)
                        && p->property("funnelWorkspaceId").toString() == personal;
                }, 2500);
                pumpMs(200);
                checkFunnelGeometry(QStringLiteral("11o.%1-pip-geometry").arg(label), personal);

                QMetaObject::invokeMethod(media, "togglePlayPause");
                media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
                media->runHoldTickForTesting();
                bool const pipPausedOk = pumpUntil([&]() {
                    QQuickItem* p = player();
                    return p && flag(p, "frontIsInPip") && funnelSettled(true)
                        && p->property("funnelWorkspaceId").toString() == personal;
                }, 2000);
                media->exitPip(false);
                media->clearMediaStateForTesting();
                if (collapseFolder)
                    tabs->setGroupExpanded(folderId, true);
                return playingOk && pipOk && pipPausedOk;
            };

            bool const normalOk = checkTabKind(QStringLiteral("normal"), personalTab, personalTitle, false);
            bool const pinnedOk = checkTabKind(QStringLiteral("pinned"), pinnedTab, QStringLiteral("Pinned clip"), false);
            bool const folderOk = checkTabKind(QStringLiteral("folder"), folderTab, QStringLiteral("Folder clip"), true);
            c.step(QStringLiteral("11o.tab-kinds-pip-funnel"),
                normalOk && pinnedOk && folderOk,
                QStringLiteral("normal=%1 pinned=%2 folder=%3").arg(normalOk).arg(pinnedOk).arg(folderOk));

            // Case D: Erik's exact scenario — YouTube Essential started while on Personal, viewed from Test.
            media->clearMediaStateForTesting();
            tabs->switchWorkspace(personal);
            tabs->activateTab(essentialTab);
            play(essentialTab, QStringLiteral("Ghillie Suit Hide & Seek"), QStringLiteral("YouTube"), 120.0, 1707.0);
            tabs->activateTab(personalHome);
            pumpMs(250);
            QQuickItem* pHome = player();
            bool const noFunnelAtOrigin = pHome && flag(pHome, "frontIsEssential")
                && !flag(pHome, "frontFromOtherSpace") && !flag(pHome, "funnelVisible")
                && !flag(pHome, "frontChipShown") && !flag(pHome, "lifted");

            tabs->activateTab(essentialTab);
            tabs->switchWorkspace(test);
            tabs->activateTab(testHome);
            bool const essPlayingOk = pumpUntil([&]() {
                QQuickItem* p = player();
                return p && flag(p, "frontIsEssential") && flag(p, "frontFromOtherSpace")
                    && flag(p, "frontHasSpace") && funnelSettled(true)
                    && p->property("funnelWorkspaceId").toString() == personal
                    && media->playingWorkspaceIds().contains(personal)
                    && !media->playingWorkspaceIds().contains(test);
            }, 2500);
            pumpMs(250);
            if (essPlayingOk)
                checkFunnelGeometry(QStringLiteral("11o.essential-playing-geometry"), personal);

            bool const essEnteredPip = media->enterPip(essentialTab);
            bool const essPipOk = essEnteredPip && pumpUntil([&]() {
                QQuickItem* p = player();
                return p && flag(p, "frontIsInPip") && flag(p, "frontIsEssential")
                    && funnelSettled(true)
                    && p->property("funnelWorkspaceId").toString() == personal
                    && near(trayGap(), stackGap + lift, 0.5);
            }, 2500);
            pumpMs(300);
            if (essPipOk) {
                checkFunnelGeometry(QStringLiteral("11o.essential-pip-geometry"), personal);
                shooter.shot(QStringLiteral("essential-pip-funnel-dark"), { player(), strip() });
            }

            // Pausing while in PiP keeps the funnel; resuming from the card on Test keeps Personal as origin.
            QMetaObject::invokeMethod(media, "togglePlayPause");
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            bool const essPipPausedOk = pumpUntil([&]() {
                QQuickItem* p = player();
                return p && flag(p, "frontIsInPip") && funnelSettled(true)
                    && p->property("funnelWorkspaceId").toString() == personal;
            }, 2000);
            QMetaObject::invokeMethod(media, "togglePlayPause");
            pumpMs(200);
            bool const essResumeKeepsOrigin = player()
                && player()->property("funnelWorkspaceId").toString() == personal
                && funnelSettled(true);

            // Pause + close PiP on Test: funnel retracts and Space chip shows "Personal".
            QMetaObject::invokeMethod(media, "togglePlayPause");
            media->dismissPipManually();
            media->advanceClockForTesting(MediaController::kPauseHoldMs + 50);
            media->runHoldTickForTesting();
            bool const essRetracted = pumpUntil([&]() { return funnelSettled(false); }, 2000);
            bool const essChipShown = pumpUntil([&]() {
                QQuickItem* fc = findVisible(content, QStringLiteral("miniPlayerFrontChip"));
                return fc && near(fc->opacity(), 1.0, 0.01);
            }, 2000);
            QQuickItem* pAfterClose = player();
            bool const essCloseChipOk = essRetracted && essChipShown && pAfterClose
                && flag(pAfterClose, "frontChipShown")
                && pAfterClose->property("frontSpaceName").toString() == QStringLiteral("Personal");

            // Re-enter PiP + play + Back to tab keeps existing Essential click behavior (stays on Test),
            // and now that the user played it on Test, switching to Work funnels to Test.
            media->enterPip(essentialTab);
            QMetaObject::invokeMethod(media, "togglePlayPause");
            pumpMs(150);
            media->returnToPipTab();
            bool const essReturnStaysTest = !media->pipActive()
                && tabs->activeTabId() == essentialTab
                && tabs->currentWorkspaceId() == test;
            tabs->switchWorkspace(work);
            tabs->activateTab(workHome);
            bool const essMovedOriginToTest = pumpUntil([&]() {
                QQuickItem* p = player();
                return p && flag(p, "frontIsEssential") && flag(p, "frontFromOtherSpace")
                    && funnelSettled(true)
                    && p->property("funnelWorkspaceId").toString() == test;
            }, 2500);
            QQuickItem* pEss = player();
            c.step(QStringLiteral("11o.essential-pip-funnel"),
                noFunnelAtOrigin && essPlayingOk && essPipOk && essPipPausedOk
                    && essResumeKeepsOrigin && essCloseChipOk && essReturnStaysTest && essMovedOriginToTest,
                QStringLiteral("origin=%1 play=%2 pip=%3 pipPaused=%4 resume=%5 closeChip=%6 ret=%7 moved=%8 ws=%9 ess=%10 other=%11")
                    .arg(noFunnelAtOrigin).arg(essPlayingOk).arg(essPipOk).arg(essPipPausedOk)
                    .arg(essResumeKeepsOrigin).arg(essCloseChipOk).arg(essReturnStaysTest).arg(essMovedOriginToTest)
                    .arg(pEss ? pEss->property("funnelWorkspaceId").toString() : QString())
                    .arg(flag(pEss, "frontIsEssential")).arg(flag(pEss, "frontFromOtherSpace")));

            // Case E: Essential with unknown Space or started in Sandboxed Space shows no funnel or chip.
            media->clearMediaStateForTesting();
            tabs->switchWorkspace(test);
            tabs->activateTab(testHome);
            media->setMediaStateForTesting(essentialTab, {
                { QStringLiteral("title"), QStringLiteral("Unknown origin") },
                { QStringLiteral("artist"), QStringLiteral("Radio") },
                { QStringLiteral("isPlaying"), true },
                { QStringLiteral("hasVideo"), true },
                { QStringLiteral("positionSec"), 20.0 },
                { QStringLiteral("durationSec"), 300.0 },
                { QStringLiteral("playedMs"), MediaController::kMinPlayedMs },
                { QStringLiteral("startedWorkspaceId"), QString() },
            });
            pumpMs(250);
            QQuickItem* pUnknown = player();
            bool const unknownNoFunnel = pUnknown && flag(pUnknown, "frontIsEssential")
                && !flag(pUnknown, "frontFromOtherSpace") && !flag(pUnknown, "funnelVisible")
                && !flag(pUnknown, "frontChipShown") && !flag(pUnknown, "lifted");

            media->clearMediaStateForTesting();
            tabs->switchWorkspace(sandboxed);
            tabs->activateTab(essentialTab);
            play(essentialTab, QStringLiteral("Sandboxed Essential"), QStringLiteral("Radio"), 20.0, 300.0);
            tabs->switchWorkspace(test);
            tabs->activateTab(testHome);
            pumpMs(250);
            QQuickItem* pSand = player();
            bool const sandboxedNoFunnel = pSand && flag(pSand, "frontIsEssential")
                && !flag(pSand, "frontFromOtherSpace") && !flag(pSand, "funnelVisible")
                && !flag(pSand, "frontChipShown") && !flag(pSand, "lifted")
                && !media->playingWorkspaceIds().contains(sandboxed);
            c.step(QStringLiteral("11o.essential-unknown-and-sandboxed-no-funnel"),
                unknownNoFunnel && sandboxedNoFunnel,
                QStringLiteral("unknown=%1 sandboxed=%2").arg(unknownNoFunnel).arg(sandboxedNoFunnel));

            media->clearMediaStateForTesting();
            tabs->closeTab(pinnedTab);
            tabs->closeTab(folderTab);
            tabs->switchWorkspace(personal);
            tabs->activateTab(personalHome);
            config->setMediaAutoPip(true);
            config->flushPendingWrites();
        }

        media->clearMediaStateForTesting();
        tabs->switchWorkspace(personal);
        tabs->activateTab(personalHome);
        pumpMs(200);
    }

    // ---- 12. RAV-62 polish: stacked peek cards are full-height rounded cards clipped cleanly ----
    {
        double const insetStepRaw = num(theme, "mediaPeekInsetStep");
        double const insetStep = (std::isfinite(insetStepRaw) && insetStepRaw > 0.0) ? insetStepRaw : 8.0;

        auto checkPeekLevel = [&](QImage const& img, QQuickItem* cCard, QQuickItem* belowItem, int idx, QString& detail) -> bool {
            QQuickItem* peekEdge = findVisible(content, QStringLiteral("miniPlayerPeekEdge_%1").arg(idx));
            QQuickItem* peekCard = peekEdge ? findVisible(peekEdge, QStringLiteral("miniPlayerPeekCard_%1").arg(idx)) : nullptr;
            QQuickItem* radiusSource = peekCard ? peekCard : peekEdge;

            bool const tokenOk = peekH >= 6.0;
            bool const edgeH = peekEdge && near(peekEdge->height(), peekH, 0.5);
            bool const clipped = peekEdge && peekEdge->clip();
            bool const geomX = peekEdge && cCard && near(peekEdge->x(), insetStep * (idx + 1), 0.5)
                && near(peekEdge->width(), cCard->width() - 2.0 * insetStep * (idx + 1), 0.5);
            bool const geomY = peekEdge && belowItem && near(peekEdge->y() + peekEdge->height(), belowItem->y(), 0.5);
            bool const fullCardH = peekCard && cCard && near(peekCard->height(), cCard->height(), 0.5);

            double const tl = cornerRadius(radiusSource, "topLeftRadius");
            double const tr = cornerRadius(radiusSource, "topRightRadius");
            double const bl = cornerRadius(radiusSource, "bottomLeftRadius");
            double const br = cornerRadius(radiusSource, "bottomRightRadius");
            double const maxAllowed = radiusSource ? (0.5 * std::min(radiusSource->width(), radiusSource->height())) : 0.0;
            double const effTL = std::min(tl, maxAllowed);
            double const effTR = std::min(tr, maxAllowed);
            bool const radiusOk = effTL >= 6.0 && effTR >= 6.0 && bl >= 6.0 && br >= 6.0;

            bool pixelOk = false;
            int topIndentL = -1;
            int topIndentR = -1;
            int botIndentL = -1;
            int botIndentR = -1;
            bool midPainted = false;
            if (peekEdge && !img.isNull()) {
                qreal const dpr = img.devicePixelRatio() > 0 ? img.devicePixelRatio() : 1.0;
                QRectF const sr = peekEdge->mapRectToScene(QRectF(0, 0, peekEdge->width(), peekEdge->height()));
                QRect const pr = QRectF(sr.topLeft() * dpr, sr.size() * dpr).toAlignedRect().intersected(img.rect());
                if (pr.width() >= 32 && pr.height() >= 2) {
                    int const bgX = std::clamp(pr.left() - 4, 0, img.width() - 1);
                    int const bgY = std::clamp(pr.top() + 1, 0, img.height() - 1);
                    QColor const bg = img.pixelColor(bgX, bgY);
                    auto painted = [&](int x, int y) {
                        if (!img.rect().contains(x, y))
                            return false;
                        return maxChannelDelta(img.pixelColor(x, y), bg) >= 4;
                    };
                    int const midX = pr.left() + pr.width() / 2;
                    midPainted = painted(midX, pr.top()) || painted(midX, std::min(pr.bottom(), pr.top() + 1));
                    for (int dx = 0; dx <= 14; ++dx) {
                        if (topIndentL < 0 && painted(pr.left() + dx, pr.top()))
                            topIndentL = dx;
                        if (topIndentR < 0 && painted(pr.right() - dx, pr.top()))
                            topIndentR = dx;
                        if (botIndentL < 0 && painted(pr.left() + dx, pr.bottom()))
                            botIndentL = dx;
                        if (botIndentR < 0 && painted(pr.right() - dx, pr.bottom()))
                            botIndentR = dx;
                    }
                    pixelOk = midPainted && topIndentL >= 3 && topIndentR >= 3
                        && botIndentL >= 0 && botIndentR >= 0
                        && topIndentL > botIndentL + 2 && topIndentR > botIndentR + 2;
                }
            }

            detail = QStringLiteral("lvl%1 tok=%2 h=%3(want %4) clip=%5 x=%6 y=%7 fullH=%8 effR=%9/%10 bl=%11 br=%12 px=%13 mid=%14 indentT=%15/%16 indentB=%17/%18")
                         .arg(idx)
                         .arg(tokenOk)
                         .arg(peekEdge ? fmt(peekEdge->height()) : QStringLiteral("none"))
                         .arg(fmt(peekH))
                         .arg(clipped)
                         .arg(geomX)
                         .arg(geomY)
                         .arg(fullCardH)
                         .arg(fmt(effTL), fmt(effTR), fmt(bl), fmt(br))
                         .arg(pixelOk)
                         .arg(midPainted)
                         .arg(topIndentL).arg(topIndentR).arg(botIndentL).arg(botIndentR);
            return tokenOk && edgeH && clipped && geomX && geomY && fullCardH && radiusOk && pixelOk;
        };

        auto maxCardInteriorDiff = [&](QImage const& a, QImage const& b, QRect const& cardPxRect, QString& where) -> int {
            if (a.isNull() || b.isNull() || a.size() != b.size()) {
                where = QStringLiteral("size-mismatch");
                return 255;
            }
            QRect const inner = cardPxRect.adjusted(2, 2, -2, -2).intersected(a.rect());
            int worst = 0;
            int wx = -1;
            int wy = -1;
            for (int y = inner.top(); y <= inner.bottom(); ++y) {
                for (int x = inner.left(); x <= inner.right(); ++x) {
                    int const d = maxChannelDelta(a.pixelColor(x, y), b.pixelColor(x, y));
                    if (d > worst) {
                        worst = d;
                        wx = x;
                        wy = y;
                    }
                }
            }
            where = QStringLiteral("%1,%2").arg(wx).arg(wy);
            return worst;
        };

        auto cardPxRect = [&](QImage const& img, QQuickItem* cCard) -> QRect {
            if (!cCard || img.isNull())
                return {};
            qreal const dpr = img.devicePixelRatio() > 0 ? img.devicePixelRatio() : 1.0;
            QRectF const sr = cCard->mapRectToScene(QRectF(0, 0, cCard->width(), cCard->height()));
            return QRectF(sr.topLeft() * dpr, sr.size() * dpr).toAlignedRect().intersected(img.rect());
        };

        media->clearMediaStateForTesting();
        config->setThemeMode(QStringLiteral("dark"));
        config->setDensity(QStringLiteral("default"));
        config->setMotionMode(QStringLiteral("full"));
        config->setMediaHideWhenWatching(true);
        config->setMediaLeftPaused(QStringLiteral("show"));
        config->setMediaPausedElsewhere(QStringLiteral("stay"));
        config->setMediaPlayingElsewhere(QStringLiteral("follow"));
        config->flushPendingWrites();
        tabs->switchWorkspace(personal);
        tabs->activateTab(personalHome);
        pumpUntil([&]() { return flag(theme, "dark"); }, 1500);
        pumpMs(250);

        // Baseline: 1 media (dark)
        play(testTab, testTitle, QStringLiteral("Web Engines Weekly"), 842, 2290);
        pumpUntil([&]() {
            QQuickItem* p = player();
            QQuickItem* cd = card();
            return p && cd && funnelSettled(true) && near(num(p, "peekHeight"), 0.0, 0.1) && near(cd->height(), 40.0, 0.5);
        }, 2500);
        pumpMs(150);
        QQuickItem* listItem = findVisible(content, QStringLiteral("sidebarList"));
        double const cardSceneY1 = card() ? card()->mapToScene(QPointF(0, 0)).y() : std::nan("");
        double const listTopY1 = listItem ? listItem->mapToScene(QPointF(0, 0)).y() : std::nan("");
        double const listH1 = listItem ? listItem->height() : std::nan("");
        double const playerH1 = player() ? player()->height() : std::nan("");
        QImage const imgDark1 = grabFresh(window);
        QRect const cardPxDark = cardPxRect(imgDark1, card());

        // 2 media (dark)
        play(workTab, workTitle, QStringLiteral("Linux Plumbers"), 611, 3105);
        media->bringForward(testTab);
        bool const dark2Ready = pumpUntil([&]() {
            QQuickItem* p = player();
            return p && media->itemCount() == 2 && num(p, "peekEdges") == 1
                && near(num(p, "peekHeight"), peekH, 0.1) && near(num(p, "fanProgress"), 0.0, 0.001);
        }, 2500);
        pumpMs(150);
        shooter.shot(QStringLiteral("stack-2-dark"), { player(), strip() });
        QImage const imgDark2 = grabFresh(window);
        QString d2;
        bool const lvl0Dark2 = checkPeekLevel(imgDark2, card(), card(), 0, d2);
        QString diffWhereDark;
        int const diffDark = maxCardInteriorDiff(imgDark1, imgDark2, cardPxDark, diffWhereDark);
        c.step(QStringLiteral("12a.peek-2-media-dark"), dark2Ready && lvl0Dark2 && diffDark <= 1,
            QStringLiteral("ready=%1 %2 interiorDiff=%3@%4").arg(dark2Ready).arg(d2).arg(diffDark).arg(diffWhereDark));

        listItem = findVisible(content, QStringLiteral("sidebarList"));
        bool const layout2Ok = card() && player() && listItem
            && near(card()->mapToScene(QPointF(0, 0)).y(), cardSceneY1, 0.5)
            && near(listItem->mapToScene(QPointF(0, 0)).y(), listTopY1, 0.5)
            && near(player()->height(), 40.0 + peekH, 0.5)
            && near(listItem->height(), listH1 - peekH, 0.5);

        // 3 media (dark)
        pausedInPage(personalTab, personalTitle, QStringLiteral("Neon Coast"), 96, 241);
        media->bringForward(testTab);
        bool const dark3Ready = pumpUntil([&]() {
            QQuickItem* p = player();
            return p && media->itemCount() == 3 && num(p, "peekEdges") == 2
                && near(num(p, "peekHeight"), 2.0 * peekH, 0.1) && near(num(p, "fanProgress"), 0.0, 0.001);
        }, 2500);
        pumpMs(150);
        shooter.shot(QStringLiteral("stack-3-dark"), { player(), strip() });
        QImage const imgDark3 = grabFresh(window);
        QString d3a, d3b;
        QQuickItem* peek0Dark3 = findVisible(content, QStringLiteral("miniPlayerPeekEdge_0"));
        bool const lvl0Dark3 = checkPeekLevel(imgDark3, card(), card(), 0, d3a);
        bool const lvl1Dark3 = checkPeekLevel(imgDark3, card(), peek0Dark3, 1, d3b);

        bool fanToggleOk = false;
        if (QQuickItem* p = player()) {
            QMetaObject::invokeMethod(p, "setExpandedForTesting", Q_ARG(QVariant, true));
            bool const fanned = pumpUntil([&]() { return near(num(p, "fanProgress"), 1.0, 0.001); }, 1500);
            bool const hiddenWhileFanned = findVisible(content, QStringLiteral("miniPlayerPeekEdge_0")) == nullptr
                && findVisible(content, QStringLiteral("miniPlayerPeekEdge_1")) == nullptr;
            QMetaObject::invokeMethod(p, "setExpandedForTesting", Q_ARG(QVariant, false));
            bool const collapsed = pumpUntil([&]() { return near(num(p, "fanProgress"), 0.0, 0.001); }, 1500);
            pumpMs(100);
            bool const restoredAfterFan = findVisible(content, QStringLiteral("miniPlayerPeekEdge_0")) != nullptr
                && findVisible(content, QStringLiteral("miniPlayerPeekEdge_1")) != nullptr;
            fanToggleOk = fanned && hiddenWhileFanned && collapsed && restoredAfterFan;
        }
        c.step(QStringLiteral("12b.peek-3-media-dark"), dark3Ready && lvl0Dark3 && lvl1Dark3 && fanToggleOk,
            QStringLiteral("ready=%1 %2 | %3 | fanToggle=%4").arg(dark3Ready).arg(d3a, d3b).arg(fanToggleOk));

        // Layout stability across 1 -> 2 -> 3 -> 2 -> 1
        listItem = findVisible(content, QStringLiteral("sidebarList"));
        bool const layout3Ok = card() && player() && listItem
            && near(card()->mapToScene(QPointF(0, 0)).y(), cardSceneY1, 0.5)
            && near(listItem->mapToScene(QPointF(0, 0)).y(), listTopY1, 0.5)
            && near(player()->height(), 40.0 + 2.0 * peekH, 0.5)
            && near(listItem->height(), listH1 - 2.0 * peekH, 0.5);

        media->dismissItem(personalTab);
        bool const back2Ready = pumpUntil([&]() {
            QQuickItem* p = player();
            return p && media->itemCount() == 2 && near(num(p, "peekHeight"), peekH, 0.1);
        }, 2000);
        pumpMs(100);
        listItem = findVisible(content, QStringLiteral("sidebarList"));
        bool const layoutBack2Ok = back2Ready && card() && player() && listItem
            && near(card()->mapToScene(QPointF(0, 0)).y(), cardSceneY1, 0.5)
            && near(listItem->mapToScene(QPointF(0, 0)).y(), listTopY1, 0.5)
            && near(player()->height(), 40.0 + peekH, 0.5)
            && near(listItem->height(), listH1 - peekH, 0.5);

        media->dismissItem(workTab);
        bool const back1Ready = pumpUntil([&]() {
            QQuickItem* p = player();
            return p && media->itemCount() == 1 && near(num(p, "peekHeight"), 0.0, 0.1);
        }, 2000);
        pumpMs(100);
        listItem = findVisible(content, QStringLiteral("sidebarList"));
        bool const layoutBack1Ok = back1Ready && card() && player() && listItem
            && near(card()->mapToScene(QPointF(0, 0)).y(), cardSceneY1, 0.5)
            && near(listItem->mapToScene(QPointF(0, 0)).y(), listTopY1, 0.5)
            && near(player()->height(), 40.0, 0.5)
            && near(listItem->height(), listH1, 0.5)
            && near(playerH1, 40.0, 0.5);
        c.step(QStringLiteral("12c.peek-layout-no-jump"),
            layout2Ok && layout3Ok && layoutBack2Ok && layoutBack1Ok,
            QStringLiteral("l2=%1 l3=%2 back2=%3 back1=%4 cardY=%5 listY=%6 listH=%7")
                .arg(layout2Ok).arg(layout3Ok).arg(layoutBack2Ok).arg(layoutBack1Ok)
                .arg(fmt(cardSceneY1), fmt(listTopY1), fmt(listH1)));

        // Light theme (1 -> 2 -> 3 media)
        media->clearMediaStateForTesting();
        config->setThemeMode(QStringLiteral("light"));
        config->flushPendingWrites();
        pumpUntil([&]() { return !flag(theme, "dark"); }, 1500);
        pumpMs(300);

        play(testTab, testTitle, QStringLiteral("Web Engines Weekly"), 842, 2290);
        pumpUntil([&]() {
            QQuickItem* p = player();
            QQuickItem* cd = card();
            return p && cd && funnelSettled(true) && near(num(p, "peekHeight"), 0.0, 0.1) && near(cd->height(), 40.0, 0.5);
        }, 2500);
        pumpMs(150);
        QImage const imgLight1 = grabFresh(window);
        QRect const cardPxLight = cardPxRect(imgLight1, card());

        play(workTab, workTitle, QStringLiteral("Linux Plumbers"), 611, 3105);
        media->bringForward(testTab);
        bool const light2Ready = pumpUntil([&]() {
            QQuickItem* p = player();
            return p && media->itemCount() == 2 && num(p, "peekEdges") == 1
                && near(num(p, "peekHeight"), peekH, 0.1) && near(num(p, "fanProgress"), 0.0, 0.001);
        }, 2500);
        pumpMs(150);
        shooter.shot(QStringLiteral("stack-2-light"), { player(), strip() });
        QImage const imgLight2 = grabFresh(window);
        QString l2;
        bool const lvl0Light2 = checkPeekLevel(imgLight2, card(), card(), 0, l2);
        QString diffWhereLight;
        int const diffLight = maxCardInteriorDiff(imgLight1, imgLight2, cardPxLight, diffWhereLight);
        c.step(QStringLiteral("12d.peek-2-media-light"), light2Ready && lvl0Light2 && diffLight <= 1,
            QStringLiteral("ready=%1 %2 interiorDiff=%3@%4").arg(light2Ready).arg(l2).arg(diffLight).arg(diffWhereLight));

        pausedInPage(personalTab, personalTitle, QStringLiteral("Neon Coast"), 96, 241);
        media->bringForward(testTab);
        bool const light3Ready = pumpUntil([&]() {
            QQuickItem* p = player();
            return p && media->itemCount() == 3 && num(p, "peekEdges") == 2
                && near(num(p, "peekHeight"), 2.0 * peekH, 0.1) && near(num(p, "fanProgress"), 0.0, 0.001);
        }, 2500);
        pumpMs(150);
        shooter.shot(QStringLiteral("stack-3-light"), { player(), strip() });
        QImage const imgLight3 = grabFresh(window);
        QString l3a, l3b;
        QQuickItem* peek0Light3 = findVisible(content, QStringLiteral("miniPlayerPeekEdge_0"));
        bool const lvl0Light3 = checkPeekLevel(imgLight3, card(), card(), 0, l3a);
        bool const lvl1Light3 = checkPeekLevel(imgLight3, card(), peek0Light3, 1, l3b);
        c.step(QStringLiteral("12e.peek-3-media-light"), light3Ready && lvl0Light3 && lvl1Light3,
            QStringLiteral("ready=%1 %2 | %3").arg(light3Ready).arg(l3a, l3b));

        config->setThemeMode(QStringLiteral("dark"));
        config->flushPendingWrites();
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
