// RAV-182, RAV-201: the road and the run of the welcome's ribbon, without a window or graphics.

#include "ribbon/RibbonItem.h"
#include "ribbon/RibbonLook.h"
#include "ribbon/RibbonMesh.h"
#include "ribbon/RibbonMotion.h"
#include "ribbon/RibbonTrack.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QPainter>
#include <QQuickWindow>
#include <QSvgRenderer>
#include <QThread>
#include <QUrl>

#include <cmath>
#include <iostream>

namespace Ravel {
QByteArray readRibbonIcon(QUrl const&);
}

using namespace Ravel;

namespace {

int failed = 0;
void check(bool ok, std::string const& name, std::string const& detail = {})
{
    (ok ? std::cout : std::cerr) << (ok ? "PASS " : "FAIL ") << name << (detail.empty() ? "" : " (" + detail + ")") << '\n';
    failed += !ok;
}

QByteArray read(QString const& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// Where WelcomeEnding.qml puts the icon.
RibbonLayout at(QSizeF size)
{
    double const W = size.width(), H = size.height();
    bool const narrow = W < 1080;
    double const d = narrow ? W * .5 : H * .52;
    return { size, QRectF((narrow ? W / 2 : 314 + (W - 320) / 2) - d / 2, H * .47 - d / 2, d, d) };
}

QSize const sizes[] = { { 1280, 800 }, { 1440, 900 }, { 1100, 760 }, { 1920, 1080 }, { 2560, 1440 }, { 3440, 1440 }, { 1920, 700 }, { 900, 760 }, { 720, 480 }, { 720, 1300 } };

void checkRoadAndRun(QSize size)
{
    std::string const name = std::to_string(size.width()) + "x" + std::to_string(size.height()) + ".";
    RibbonTrack const t = RibbonTrack::build(at(size));
    if (t.isEmpty()) {
        check(false, name + "made");
        return;
    }
    auto const& s = t.samples();
    double gap = 0, turn = 0;
    bool finite = true;
    for (size_t i = 1; i < s.size(); ++i) {
        gap = std::max(gap, std::hypot(double(s[i].x - s[i - 1].x), double(s[i].y - s[i - 1].y)));
        finite = finite && std::isfinite(s[i].x + s[i].y + s[i].z + s[i].wx + s[i].wy + s[i].wz);
        if (i > 1 && i * RibbonTrack::Step < t.arm()) { // no kinks on the way in; the R has its own corners
            double const a = std::atan2(s[i].y - s[i - 1].y, s[i].x - s[i - 1].x), b = std::atan2(s[i - 1].y - s[i - 2].y, s[i - 1].x - s[i - 2].x);
            turn = std::max(turn, std::abs(std::remainder(a - b, 2 * M_PI)));
        }
    }
    check(finite && gap < 2.6, name + "road-without-gaps", std::to_string(gap) + " px");
    check(turn < .06, name + "road-without-kinks", std::to_string(turn) + " rad");

    // The run: starts out of sight, gathers speed without hesitating until the sweep runs into the ending, never stops short,
    // and lands.
    RibbonMotion m(t);
    auto const& front = s[size_t(std::clamp(m.head() / RibbonTrack::Step, 0.0, double(s.size() - 1)))];
    check(!QRectF({}, QSizeF(size)).contains(front.x, front.y), name + "starts-out-of-sight");
    double head = m.head(), tail = m.tail(), speed = 0, fastest = 0, steady = 1, jerk = 0;
    bool forward = true;
    int n = 0;
    while (m.advance(4) && n < 5000) {
        double const now = m.head() - head;
        forward = forward && now >= -1e-6 && m.tail() >= tail - 1e-6 && m.tail() <= m.head();
        if (n > 1) {
            jerk = std::max(jerk, std::abs(now - speed));
            fastest = std::max(fastest, now);
            if (m.head() < t.join() - 30)
                steady = std::min(steady, now / fastest);
        }
        speed = now;
        head = m.head();
        tail = m.tail();
        ++n;
    }
    check(forward, name + "only-forward");
    check(steady > .95, name + "sweep-never-hesitates", std::to_string(steady) + " of its best speed so far");
    check(jerk < size.width() * .0006 + .6, name + "no-jolt", std::to_string(jerk) + " px between frames of 4 ms");
    check(m.hasLanded() && m.landing() == 1, name + "lands", std::to_string(m.runMs()) + " ms");
    check(m.runMs() > 1000 && m.runMs() < 5000, name + "takes-a-few-seconds");
}

void checkIcon()
{
    // What the ribbon becomes is the icon's own drawing: put back on the icon it changes nothing.
    QByteArray const svg = read(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/icons/ravel.svg"));
    QImage const mark = ribbonMarkImage(svg, 416);
    QImage icon(416, 416, QImage::Format_RGBA8888_Premultiplied);
    icon.fill(Qt::transparent);
    QPainter p(&icon);
    p.setRenderHint(QPainter::Antialiasing);
    QSvgRenderer(svg).render(&p, QRectF(0, 0, 416, 416));
    p.end();
    int solid = 0, worst = 0;
    for (int y = 0; y < 416; ++y) {
        for (int x = 0; x < 416; ++x) {
            QColor const a = mark.pixelColor(x, y), b = icon.pixelColor(x, y);
            if (a.alpha() < 255)
                continue;
            ++solid;
            worst = std::max({ worst, std::abs(a.red() - b.red()), std::abs(a.green() - b.green()), std::abs(a.blue() - b.blue()) });
        }
    }
    check(solid > 25000 && worst <= 1, "ending.is-the-real-icon", std::to_string(solid) + " pixels, at most " + std::to_string(worst) + "/255 apart");
    check(mark.pixelColor(208, 20).alpha() == 0 && mark.pixelColor(30, 208).alpha() == 0, "ending.without-the-plate");

    // The landed ribbon covers all of it: no part of the R is missing.
    RibbonTrack const t = RibbonTrack::build(at({ 1280, 800 }));
    RibbonMotion m(t);
    while (m.advance(16)) { }
    RibbonMesh mesh;
    mesh.build(t, m);
    QImage covered(416, 416, QImage::Format_Grayscale8);
    covered.fill(0);
    QPainter c(&covered);
    c.setPen(Qt::NoPen);
    c.setBrush(Qt::white);
    QPointF const corner = t.layout().mark.topLeft();
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        QPolygonF shape;
        for (int k = 0; k < 3; ++k) {
            auto const& v = mesh.vertices[mesh.indices[i + k]];
            shape << QPointF(v.x, v.y) - corner;
        }
        c.drawPolygon(shape);
    }
    c.end();
    int missing = 0;
    for (int y = 0; y < 416; ++y)
        for (int x = 0; x < 416; ++x)
            missing += mark.pixelColor(x, y).alpha() > 128 && covered.pixelColor(x, y).value() == 0;
    check(missing < 40, "ending.ribbon-covers-the-R", std::to_string(missing) + " of " + std::to_string(solid) + " pixels not covered");
}

// What passes over is drawn over, at any moment.
void checkOrder()
{
    RibbonTrack const t = RibbonTrack::build(at({ 1280, 800 }));
    RibbonMotion m(t);
    RibbonMesh mesh;
    bool ordered = true;
    size_t most = 0;
    do {
        mesh.build(t, m);
        most = std::max(most, mesh.indices.size());
        float z = -1e9f;
        for (size_t i = 0; i + 5 < mesh.indices.size(); i += 6) {
            if (mesh.indices[i] < RibbonMesh::CapSections * 2 || mesh.indices[i] >= (RibbonMesh::Sections - RibbonMesh::CapSections - 1) * 2)
                continue; // the two ends are cut at a slant
            auto mid = [&](int k) { return (mesh.vertices[mesh.indices[i + k]].z + mesh.vertices[mesh.indices[i + k + 1]].z) / 2; };
            float const now = mid(0) + (mesh.vertices[mesh.indices[i + 2]].z + mesh.vertices[mesh.indices[i + 5]].z) / 2;
            ordered = ordered && now >= z - .01f;
            z = now;
        }
    } while (m.advance(48));
    check(ordered && most > 3000, "mesh.far-to-near");

    mesh.build(t, RibbonMotion());
    QRectF const window(0, 0, 1280, 800);
    bool out = true;
    for (auto const index : mesh.indices)
        out = out && !window.contains(mesh.vertices[index].x, mesh.vertices[index].y);
    check(out && !mesh.indices.empty(), "mesh.nothing-in-sight-while-waiting");
}

// RAV-464: detaching a running RibbonItem from its QQuickWindow must disconnect afterAnimating
// and survive signals from the old window without null-dereferencing m_window in tick().
void checkWindowDetachWhileRunning()
{
    QQuickWindow window1;
    QQuickWindow window2;
    RibbonItem item;
    item.setParentItem(window1.contentItem());
    item.setSize(QSizeF(1280, 800));
    item.setProperty("mark", at({ 1280, 800 }).mark);
    QString const localIcon = QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/icons/ravel.svg");
    check(!read(localIcon).isEmpty() && readRibbonIcon(QUrl::fromLocalFile(localIcon)).isEmpty()
            && readRibbonIcon(QUrl(localIcon)).isEmpty(), "RAV-506 rejects local ribbon icons");
    QUrl const resource(QStringLiteral("qrc:/icons/ravel.svg"));
    check(readRibbonIcon(resource) == read(localIcon), "RAV-506 accepts the embedded ribbon icon");
    item.setProperty("icon", resource);
    item.assumeGraphics(RibbonItem::Graphics::Card);
    item.assumeRefresh(60.0);
    item.run();

    QElapsedTimer waitTimer;
    waitTimer.start();
    while (!item.isRunning() && waitTimer.elapsed() < 5000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    check(item.isRunning() && item.window() == &window1, "item.starts-running-attached");
    if (!item.isRunning()) {
        item.setParentItem(nullptr);
        return;
    }

    int movedCount = 0;
    QObject::connect(&item, &RibbonItem::moved, [&]() { ++movedCount; });

    emit window1.afterAnimating();
    check(movedCount == 1, "item.ticks-while-attached", std::to_string(movedCount));

    // Detach while running: old window's afterAnimating must neither crash nor advance the ribbon.
    item.setParentItem(nullptr);
    check(item.window() == nullptr && item.isRunning(), "item.detached-while-running");
    emit window1.afterAnimating();
    check(movedCount == 1, "item.old-window-disconnected-on-detach", std::to_string(movedCount));

    // Reattach to a new window while still running: new window drives frames, old window stays disconnected.
    item.setParentItem(window2.contentItem());
    QThread::msleep(25);
    emit window1.afterAnimating();
    check(movedCount == 1, "item.old-window-stays-disconnected-after-reattach", std::to_string(movedCount));
    emit window2.afterAnimating();
    check(movedCount == 2, "item.reattached-window-drives-ticks", std::to_string(movedCount));

    // Detach again before destruction: window2's afterAnimating must not crash either.
    item.setParentItem(nullptr);
    emit window2.afterAnimating();
    check(movedCount == 2, "item.reattached-window-disconnected-on-detach", std::to_string(movedCount));
}

}

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    for (QSize const size : sizes)
        checkRoadAndRun(size);
    checkIcon();
    checkOrder();
    checkWindowDetachWhileRunning();
    std::cout << (failed ? "FAILED " : "OK ") << failed << " failing\n";
    return failed ? 1 : 0;
}
