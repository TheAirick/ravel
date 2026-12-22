// RAV-201: the welcome ribbon's tracks, motion and still pictures, without a window or graphics.
//   ravel-welcome-ribbon-tests                      the checks
//   ravel-welcome-ribbon-tests --compare meta.json  tracks against numbers dumped from the mockup
//   ravel-welcome-ribbon-tests --time               how long the parts take

#include "ribbon/RibbonMesh.h"
#include "ribbon/RibbonMotion.h"
#include "ribbon/RibbonStill.h"
#include "ribbon/RibbonTrack.h"

#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QSvgRenderer>

#include <cmath>
#include <iostream>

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

// The same numbers Ribbon.qml hands over.
struct Tracks {
    QJSEngine engine;
    QJSValue make;
    Tracks()
    {
        QString source = QString::fromUtf8(read(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/components/WelcomeTracks.js")));
        source.replace(QStringLiteral(".pragma library"), QString());
        QJSValue const loaded = engine.evaluate(QStringLiteral("var Qt = { rect: (x, y, w, h) => ({ x, y, width: w, height: h }) };\n") + source
            + QStringLiteral("\n(W, H, x, y, w, h) => { const a = area(W, H, { x, y, width: w, height: h }); return { figures: figures(a), half: halfWidth(W), gap: gap(W), soft: endingSoft(a), mark: markRect(W, H) }; }"));
        if (loaded.isError())
            std::cerr << "WelcomeTracks.js: " << loaded.toString().toStdString() << '\n';
        make = loaded;
    }
    static QRectF words(QSize size) // the box the welcome's words need, as in RibbonTestScreen.qml
    {
        double const W = size.width(), H = size.height();
        return W < 1080 ? QRectF(std::max(14.0, W / 2 - 270), H - 500, std::min(W - 28, 540.0), 446) : QRectF(std::round(W / 2 - 234), std::round(H / 2 - 235), 468, 470);
    }
    RibbonLayout at(QSize size, QRectF const& words)
    {
        QVariantMap const map = make.call({ size.width(), size.height(), words.x(), words.y(), words.width(), words.height() }).toVariant().toMap();
        QVariantMap const mark = map[QStringLiteral("mark")].toMap();
        RibbonLayout layout { size, map[QStringLiteral("half")].toDouble(), map[QStringLiteral("gap")].toDouble(), map[QStringLiteral("soft")].toDouble(),
            QRectF(mark[QStringLiteral("x")].toDouble(), mark[QStringLiteral("y")].toDouble(), mark[QStringLiteral("width")].toDouble(), mark[QStringLiteral("height")].toDouble()), {} };
        for (QVariant const& f : map[QStringLiteral("figures")].toList()) {
            RibbonFigure figure;
            for (QVariant const& p : f.toMap()[QStringLiteral("pts")].toList())
                figure.points.append({ p.toList()[0].toDouble(), p.toList()[1].toDouble() });
            figure.rest = f.toMap()[QStringLiteral("rest")].toInt();
            figure.soft = f.toMap()[QStringLiteral("soft")].toDouble();
            layout.figures.append(figure);
        }
        return layout;
    }
    RibbonLayout at(QSize size) { return at(size, words(size)); }
};

std::string text(QSize s) { return std::to_string(s.width()) + "x" + std::to_string(s.height()); }

void checkTracks(Tracks& tracks)
{
    for (QSize const size : { QSize(1280, 800), QSize(1440, 900), QSize(1100, 760), QSize(1920, 1080), QSize(2560, 1440), QSize(3440, 1440), QSize(900, 760), QSize(700, 760) }) {
        RibbonLayout const layout = tracks.at(size);
        QRectF const words = Tracks::words(size);
        RibbonTrack const t = RibbonTrack::build(layout);
        std::string const at = "track." + text(size) + ".";
        if (t.isEmpty() || layout.figures.size() != 5) {
            check(false, at + "made");
            continue;
        }
        double nearest = 1e9, step = 0;
        int crossings = 0;
        bool outside = true, close = true;
        for (int k = 0; k < 5; ++k) {
            auto const p = *t.piece(k);
            crossings += p.crossings;
            for (double const end : { p.begin, p.end }) {
                auto const& s = t.samples()[size_t(end / 2)];
                outside = outside && !QRectF(-20, -20, size.width() + 40, size.height() + 40).contains(s.x, s.y);
            }
            QPointF const rest = layout.figures[k].points[layout.figures[k].rest];
            auto const& head = t.samples()[size_t(p.head / 2)];
            close = close && std::hypot(head.x - rest.x(), head.y - rest.y()) < 60;
            for (size_t i = size_t(p.begin / 2); i <= size_t(p.end / 2); ++i) {
                auto const& s = t.samples()[i];
                for (int const side : { -1, 1 }) {
                    double const x = s.x + side * s.wx, y = s.y + side * s.wy;
                    nearest = std::min(nearest, std::hypot(std::max({ words.left() - x, 0.0, x - words.right() }), std::max({ words.top() - y, 0.0, y - words.bottom() })));
                }
                if (i > size_t(p.begin / 2))
                    step = std::max(step, std::hypot(double(s.x - t.samples()[i - 1].x), double(s.y - t.samples()[i - 1].y)));
            }
        }
        check(nearest >= 8, at + "clear-of-the-words", std::to_string(nearest) + " px");
        check(outside, at + "figures-meet-outside-the-window");
        check(close, at + "rests-where-the-figure-says");
        check(crossings >= 5, at + "passes-over-itself", std::to_string(crossings) + " crossings");
        check(step < 2.3, at + "no-gaps", std::to_string(step) + " px");
    }
}

void checkMotion(Tracks& tracks)
{
    RibbonTrack const t = RibbonTrack::build(tracks.at({ 1280, 800 }));
    auto finish = [](RibbonMotion& m, RibbonTrack const& track) {
        int n = 0;
        while (m.advance(track, 16) && n < 5000)
            ++n;
        return n;
    };
    // Largest change of speed between two frames, relative to the frame time; a jump would show here.
    RibbonMotion m;
    m.placeAtStart();
    m.go(t, 0, 2600, true);
    double worst = 0, speed = 0;
    bool forward = true, tidy = true;
    double head = m.head();
    while (m.advance(t, 4)) {
        double const now = m.head() - head;
        forward = forward && now >= -1e-9;
        tidy = tidy && m.tail() <= m.head();
        worst = std::max(worst, std::abs(now - speed));
        speed = now;
        head = m.head();
    }
    check(forward && tidy, "motion.front-leads-tail-follows");
    check(worst < .6, "motion.smooth", std::to_string(worst) + " px between frames of 4 ms");
    check(m.head() == t.piece(0)->head && m.tail() == t.piece(0)->tail, "motion.arrives");

    // Changing its mind, over and over.
    worst = 0;
    int const order[] = { 1, 0, 2, 3, 1, 4, 2, 0 };
    for (int const step : order) {
        m.go(t, step, 2300, true);
        for (int i = 0; i < 55; ++i) {
            double const place = m.head(), v = m.headSpeed();
            m.advance(t, 4);
            worst = std::max(worst, std::abs(m.head() - place - v * 4));
        }
    }
    check(worst < .8, "motion.interrupted-anywhere", std::to_string(worst) + " px off its course");
    finish(m, t);

    // A new window size at every moment of a run.
    worst = 0;
    double off = 0;
    for (int at = 1; at < 580; at += 13) {
        RibbonTrack const other = RibbonTrack::build(tracks.at({ 1280 + at % 90 * 4, 800 + at % 70 * 3 }));
        RibbonMotion a;
        a.jump(t, 1);
        a.go(t, 2, 2300, true);
        for (int i = 0; i < at; ++i)
            a.advance(t, 16);
        double slope = 1;
        double const expected = t.mapTo(other, a.head(), &slope), v = a.headSpeed() * slope;
        a.moveTo(t, other);
        worst = std::max(worst, std::abs(a.head() - expected));
        double const place = a.head();
        a.advance(other, 1);
        worst = std::max(worst, std::abs(a.head() - place - v));
        finish(a, other);
        off = std::max(off, std::abs(a.head() - other.piece(2)->head) + std::abs(a.tail() - other.piece(2)->tail));
    }
    check(worst < .6, "resize.any-moment-no-jump", std::to_string(worst) + " px");
    check(off < 1e-6, "resize.still-arrives");
    RibbonMotion same;
    same.jump(t, 0);
    same.go(t, 1, 2300, true);
    RibbonMotion moved = same;
    for (int i = 0; i < 40; ++i) {
        same.advance(t, 16);
        moved.advance(t, 16);
        moved.moveTo(t, t);
    }
    check(std::abs(same.head() - moved.head()) < .01 && std::abs(same.tail() - moved.tail()) < .01, "resize.same-size-changes-nothing", std::to_string(same.head() - moved.head()) + " px");

    // Skipping: the short way to the R from every step.
    for (int k = 0; k < 4; ++k) {
        RibbonTrack const shorter = RibbonTrack::build(tracks.at({ 1280, 800 }), k);
        RibbonMotion s;
        s.jump(t, k);
        double const before = s.head();
        s.moveTo(t, shorter);
        s.go(shorter, RibbonTrack::Ending, 1300, false);
        check(std::abs(s.head() - before) < 1e-6 && shorter.length() < t.length(), "skip.from-" + std::to_string(k) + "-starts-in-place");
        finish(s, shorter);
        check(s.hasLanded() && s.landing(shorter) == 1, "skip.from-" + std::to_string(k) + "-lands");
    }

    // Giving up the drift keeps the ribbon moving without a jolt, and it still arrives.
    RibbonMotion d;
    d.jump(t, 0);
    d.go(t, 1, 2300, true);
    for (int i = 0; i < 60; ++i)
        d.advance(t, 16);
    double const place = d.head(), v = d.headSpeed();
    d.stopDrift(t);
    d.advance(t, 1);
    check(std::abs(d.head() - place - v) < .1, "weak.drift-ends-without-a-jump");
    int const left = finish(d, t);
    check(d.head() == t.piece(1)->head && left < 120, "weak.arrives-without-drift");
}

void checkEnding(Tracks& tracks)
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
    RibbonTrack const t = RibbonTrack::build(tracks.at({ 1280, 800 }));
    RibbonMotion m;
    m.jump(t, RibbonTrack::Ending);
    RibbonMesh mesh;
    mesh.build(t, m, false);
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

void checkStill(Tracks& tracks)
{
    RibbonTrack const t = RibbonTrack::build(tracks.at({ 1280, 800 }));
    RibbonLook const look { { "#24272E", "#4C4F57", "#7C8088", "#A3A7AF", "#C2C5CB", "#D9DBE0", "#ECEEF0", "#FAFAFB" }, Qt::black, .6, 1 };
    bool allDrawn = true;
    for (int k = 0; k < 5; ++k) {
        RibbonMotion m;
        m.jump(t, k);
        RibbonMesh mesh;
        mesh.build(t, m, true);
        QImage const image = ribbonStill(mesh, look, { 1280, 800 }, { 1280, 800 });
        int bright = 0, shade = 0;
        for (int y = 0; y < 800; y += 2) {
            for (int x = 0; x < 1280; x += 2) {
                QRgb const px = image.pixel(x, y);
                bright += qAlpha(px) == 255 && qGreen(px) > 200;
                shade += qAlpha(px) > 20 && qAlpha(px) < 200 && qGreen(px) < 10;
            }
        }
        allDrawn = allDrawn && bright > 1000 && shade > 2000;
    }
    check(allDrawn, "still.satin-and-shadow-on-every-step");
    // Far to near, so what passes over is drawn over.
    RibbonMotion m;
    m.jump(t, 0);
    RibbonMesh mesh;
    mesh.build(t, m, false);
    bool ordered = mesh.indices.size() > 3000;
    float z = -1e9f;
    for (size_t i = 0; i + 5 < mesh.indices.size(); i += 6) {
        if (mesh.indices[i] < RibbonMesh::CapSections * 2 || mesh.indices[i] >= (RibbonMesh::Sections - RibbonMesh::CapSections - 1) * 2)
            continue; // the two ends are cut at a slant
        auto mid = [&](int k) { return (mesh.vertices[mesh.indices[i + k]].z + mesh.vertices[mesh.indices[i + k + 1]].z) / 2; };
        float const now = mid(0) + (mesh.vertices[mesh.indices[i + 2]].z + mesh.vertices[mesh.indices[i + 5]].z) / 2;
        ordered = ordered && now >= z - .01f;
        z = now;
    }
    check(ordered, "still.far-to-near");

    // The simpler shape for slow computers: the same picture but for a few edge pixels.
    int apart = 0, all = 0;
    for (int step = 0; step < 5; ++step) {
        m.jump(t, step);
        mesh.build(t, m, false);
        QImage const full = ribbonStill(mesh, look, { 1280, 800 }, { 1280, 800 });
        mesh.build(t, m, false, RibbonMesh::SimpleSections);
        QImage const simple = ribbonStill(mesh, look, { 1280, 800 }, { 1280, 800 });
        for (int y = 0; y < 800; ++y) {
            for (int x = 0; x < 1280; ++x) {
                all += qAlpha(full.pixel(x, y)) > 128;
                apart += std::abs(qAlpha(full.pixel(x, y)) - qAlpha(simple.pixel(x, y))) > 96 || std::abs(qGreen(full.pixel(x, y)) - qGreen(simple.pixel(x, y))) > 96;
            }
        }
    }
    check(apart < all / 200, "still.simpler-shape-looks-the-same", std::to_string(apart) + " of " + std::to_string(all) + " pixels clearly apart");
}

int compare(Tracks& tracks, QString const& path)
{
    QJsonObject const meta = QJsonDocument::fromJson(read(path)).object();
    QJsonObject const first = meta[QStringLiteral("rest-0")].toObject(), free = first[QStringLiteral("free")].toObject(), place = first[QStringLiteral("place")].toObject();
    auto num = [](QJsonObject const& o, char const* k) { return o[QLatin1StringView(k)].toDouble(); };
    RibbonLayout layout = tracks.at(QSize(int(num(free, "W")), int(num(free, "H"))), QRectF(QPointF(num(free, "x0"), num(free, "y0")), QPointF(num(free, "x1"), num(free, "y1"))));
    double const d = num(place, "d");
    std::cout << "icon place differs by " << layout.mark.center().x() - num(place, "x") << ", " << layout.mark.center().y() - num(place, "y") << ", size " << layout.mark.width() - d << " px (ours sits on whole pixels)\n";
    layout.mark = QRectF(num(place, "x") - d / 2, num(place, "y") - d / 2, d, d);
    RibbonTrack const t = RibbonTrack::build(layout);
    QJsonObject const track = meta[QStringLiteral("track")].toObject();
    check(int(t.samples().size()) == track[QStringLiteral("n")].toInt(), "mockup.same-length", std::to_string(t.samples().size()));
    double worst[8] {};
    QJsonArray const rows = track[QStringLiteral("every50")].toArray();
    for (int r = 0; r < rows.size() && size_t(r * 50) < t.samples().size(); ++r) {
        auto const& s = t.samples()[size_t(r * 50)];
        double const ours[8] = { s.x, s.y, s.z, s.inMark, s.wx, s.wy, s.wz, s.piece };
        for (int k = 0; k < 8; ++k)
            worst[k] = std::max(worst[k], std::abs(ours[k] - rows[r].toArray()[k].toDouble()));
    }
    std::string detail = "largest differences";
    for (double const w : worst)
        detail += " " + std::to_string(w);
    check(*std::max_element(worst, worst + 8) < .1, "mockup.same-track", detail);
    QJsonArray const pieces = track[QStringLiteral("pieces")].toArray();
    bool same = true;
    for (int k = 0; k <= 5; ++k)
        same = same && std::abs(t.piece(k)->head - num(pieces[k].toObject(), "head")) < 3 && std::abs(t.piece(k)->begin - num(pieces[k].toObject(), "a")) < 3;
    check(same, "mockup.same-resting-places");
    return failed ? 1 : 0;
}

void times(Tracks& tracks)
{
    QElapsedTimer timer;
    auto best = [&](int rounds, auto work) {
        double least = 1e9;
        for (int i = 0; i < rounds; ++i) {
            timer.start();
            work();
            least = std::min(least, timer.nsecsElapsed() / 1e6);
        }
        return least;
    };
    for (QSize const size : { QSize(1280, 800), QSize(2560, 1440), QSize(3440, 1440) }) {
        RibbonLayout layout;
        RibbonTrack t;
        RibbonMotion m;
        RibbonMesh mesh;
        std::cout << text(size) << " ms: points " << best(20, [&] { layout = tracks.at(size); }) << ", track " << best(20, [&] { t = RibbonTrack::build(layout); });
        m.jump(t, 0);
        std::cout << ", shape " << best(200, [&] { mesh.build(t, m, true); }) << ", shape without shadow " << best(200, [&] { mesh.build(t, m, false); }) << ", simpler shape " << best(200, [&] { mesh.build(t, m, false, RibbonMesh::SimpleSections); });
        mesh.build(t, m, true);
        std::cout << ", still picture " << best(3, [&] { ribbonStill(mesh, { { Qt::black, Qt::white }, Qt::black, .6, 1 }, size, size); }) << "; " << mesh.indices.size() / 3 << " triangles\n";
    }
}

}

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    Tracks tracks;
    QStringList const args = app.arguments();
    if (args.value(1) == QStringLiteral("--compare"))
        return compare(tracks, args.value(2));
    if (args.value(1) == QStringLiteral("--time")) {
        times(tracks);
        return 0;
    }
    checkTracks(tracks);
    checkMotion(tracks);
    checkEnding(tracks);
    checkStill(tracks);
    std::cout << (failed ? "FAILED " : "OK ") << failed << " failing\n";
    return failed ? 1 : 0;
}
