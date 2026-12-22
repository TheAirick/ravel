#include "ribbon/RibbonTestScreen.h"

#include "motion/FixedStepAnimationDriver.h"
#include "ribbon/RibbonItem.h"
#include "ribbon/RibbonLayer.h"

#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QPainter>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickGraphicsDevice>
#include <QQuickRenderControl>
#include <QQuickRenderTarget>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QScreen>
#include <QThread>
#include <QTimer>
#include <QTransform>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <ctime>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>

namespace Ravel {

namespace {

struct Screen {
    std::unique_ptr<QObject> object;
    QQuickWindow* window { nullptr };
    QQuickItem* welcome { nullptr };
    RibbonItem* ribbon { nullptr };
    QStringList problems;
};

Screen open(QQmlEngine& engine, QVariantMap const& properties)
{
    Screen s;
    QQmlComponent component(&engine);
    component.loadFromModule("Ravel.Shell", "RibbonTestScreen");
    s.object.reset(component.createWithInitialProperties(properties));
    for (auto const& error : component.errors())
        s.problems << error.toString();
    if (!s.object)
        return s;
    s.window = qobject_cast<QQuickWindow*>(s.object.get());
    s.welcome = s.object->property("welcome").value<QQuickItem*>();
    s.ribbon = s.object->property("driver").value<RibbonItem*>();
    return s;
}

// Lets the program run until something is true, or gives up.
bool until(std::function<bool()> done, int timeoutMs = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > timeoutMs)
            return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    return true;
}
void wait(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

double threadMs()
{
    timespec t {};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

QSize readSize(QString const& text, QSize fallback)
{
    QStringList const parts = text.split(u'x');
    QSize const size = parts.size() == 2 ? QSize(parts[0].toInt(), parts[1].toInt()) : QSize();
    return size.isEmpty() ? fallback : size;
}

// ---- drawing without a window ----------------------------------------------------------------------

// The test screen drawn into a picture of any size on the real graphics driver; nothing is shown.
class Hidden {
public:
    bool start(QString& why)
    {
        m_surface.create();
        if (!m_context.create() || !m_context.makeCurrent(&m_surface)) {
            why = QStringLiteral("no OpenGL here");
            return false;
        }
        m_renderer = QString::fromLatin1(reinterpret_cast<char const*>(m_context.functions()->glGetString(GL_RENDERER)));
        return true;
    }
    // QQuickWindow takes its render control when it is made, so the screen's content moves over to one.
    bool show(QQmlEngine& engine, QVariantMap const& properties, QSize pixels, double scale, QString& why)
    {
        m_control = std::make_unique<QQuickRenderControl>();
        m_window = std::make_unique<QQuickWindow>(m_control.get());
        m_window->setGraphicsDevice(QQuickGraphicsDevice::fromOpenGLContext(&m_context));
        m_context.makeCurrent(&m_surface);
        if (!m_control->initialize()) {
            why = QStringLiteral("Qt Quick could not start on this OpenGL");
            return false;
        }
        auto* gl = m_context.functions();
        gl->glGenTextures(1, &m_texture);
        gl->glBindTexture(GL_TEXTURE_2D, m_texture);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, pixels.width(), pixels.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl->glBindTexture(GL_TEXTURE_2D, 0);
        QQuickRenderTarget target = QQuickRenderTarget::fromOpenGLTexture(m_texture, pixels);
        target.setDevicePixelRatio(scale);
        m_window->setRenderTarget(target);
        QSizeF const size = QSizeF(pixels) / scale;
        m_window->setGeometry(QRect(QPoint(), size.toSize()));

        screen = open(engine, properties);
        if (!screen.ribbon) {
            why = screen.problems.join(u'\n');
            return false;
        }
        m_window->setColor(screen.window->color());
        for (QQuickItem* item : screen.window->contentItem()->childItems())
            item->setParentItem(m_window->contentItem());
        screen.window->setWidth(int(size.width()));
        screen.window->setHeight(int(size.height()));
        m_window->contentItem()->setSize(size);
        screen.ribbon->setClockByHand(true);
        return true;
    }
    void draw()
    {
        QElapsedTimer timer;
        timer.start();
        m_context.makeCurrent(&m_surface);
        m_control->polishItems();
        m_control->beginFrame();
        m_control->sync();
        m_control->render();
        m_control->endFrame();
        slowest = std::max(slowest, timer.nsecsElapsed() / 1e6);
    }
    // Draws until what was asked for in the background has arrived.
    void drawUntilReady()
    {
        until([&] {
            draw();
            return screen.ribbon->track() && !screen.ribbon->isBusy();
        });
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::processEvents();
            draw();
        }
    }
    QImage grab()
    {
        draw();
        auto* gl = m_context.functions();
        QSize const size = m_window->renderTarget().isNull() ? QSize() : (QSizeF(m_window->size()) * m_window->effectiveDevicePixelRatio()).toSize();
        GLuint fbo = 0;
        gl->glGenFramebuffers(1, &fbo);
        gl->glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_texture, 0);
        QImage image(size, QImage::Format_RGBA8888_Premultiplied);
        gl->glReadPixels(0, 0, size.width(), size.height(), GL_RGBA, GL_UNSIGNED_BYTE, image.bits());
        gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
        gl->glDeleteFramebuffers(1, &fbo);
        return image.transformed(QTransform::fromScale(1, -1)); // OpenGL starts at the bottom
    }
    void close()
    {
        if (!m_window)
            return;
        m_context.makeCurrent(&m_surface);
        for (QQuickItem* item : m_window->contentItem()->childItems())
            item->setParentItem(nullptr);
        screen = {};
        m_window.reset();
        m_control.reset();
        m_context.functions()->glDeleteTextures(1, &m_texture);
    }
    ~Hidden() { close(); }

    QOpenGLContext& context() { return m_context; }
    QString renderer() const { return m_renderer; }
    Screen screen;
    double slowest { 0 }; // ms, the slowest draw() so far

private:
    QOpenGLContext m_context;
    QOffscreenSurface m_surface;
    QString m_renderer;
    std::unique_ptr<QQuickRenderControl> m_control;
    std::unique_ptr<QQuickWindow> m_window;
    GLuint m_texture { 0 };
};

// ---- pictures ---------------------------------------------------------------------------------------

struct Moment {
    int from, to; // from -1: the first way in
    int ms;
    bool light { false };
};

// Brings the ribbon to a moment, in the same 10 ms steps as the mockup's pictures.
void bringTo(RibbonItem& ribbon, Moment const& m, std::function<void()> ready)
{
    ribbon.showAt(std::max(0, m.from));
    ready();
    if (m.from == m.to)
        return;
    if (m.from < 0)
        ribbon.enter();
    else
        ribbon.goTo(m.to, m.to == RibbonTrack::Ending && m.from < 4);
    ready();
    for (int t = 0; t < m.ms; t += 10)
        ribbon.step(std::min(10, m.ms - t));
}

int shots(QQmlEngine& engine, QString const& spec)
{
    QStringList const parts = spec.split(u',');
    QDir dir(parts[0]);
    if (parts[0].isEmpty() || !dir.mkpath(QStringLiteral("."))) {
        std::cerr << "ribbon-shots: needs a folder\n";
        return 2;
    }
    QSize const size = readSize(parts.value(1), { 1280, 800 });
    double const scale = std::max(1.0, parts.value(2, QStringLiteral("1")).toDouble());

    Hidden hidden;
    QString why;
    QVariantMap const properties { { "plain", true }, { "startMoving", false }, { "visible", false }, { "width", size.width() }, { "height", size.height() } };
    if (!hidden.start(why) || !hidden.show(engine, properties, size * scale, scale, why)) {
        std::cerr << "ribbon-shots: " << why.toStdString() << '\n';
        return 1;
    }
    std::cout << "drawn by " << hidden.renderer().toStdString() << '\n';
    RibbonItem& ribbon = *hidden.screen.ribbon;
    hidden.drawUntilReady();
    ribbon.assumeGraphics(RibbonItem::Graphics::Card); // also on a computer that would show stills
    hidden.drawUntilReady();

    auto save = [&](QImage const& image, QString const& name) { image.save(dir.filePath(name + QStringLiteral(".png"))); };
    auto shot = [&](QString const& name, Moment const& m) {
        hidden.screen.object->setProperty("light", m.light);
        bringTo(ribbon, m, [&] { hidden.drawUntilReady(); });
        save(hidden.grab(), name);
    };
    for (int s = 0; s < 5; ++s)
        shot(QStringLiteral("rest-%1").arg(s), { s, s, 0 });
    for (int s = -1; s < 5; ++s)
        for (int const ms : { 300, 700, 1100, 1500, 1900 })
            shot(QStringLiteral("go-%1-%2-%3").arg(s).arg(s + 1).arg(ms), { s, s + 1, ms });
    for (int const ms : { 500, 900, 1300 }) {
        shot(QStringLiteral("go-3-2-%1").arg(ms), { 3, 2, ms });
        shot(QStringLiteral("go-1-5-%1").arg(ms), { 1, 5, ms });
    }
    shot(QStringLiteral("landed"), { 4, 5, 1600 });
    shot(QStringLiteral("light-0"), { 0, 0, 0, true });
    shot(QStringLiteral("light-2"), { 2, 2, 0, true });

    // The still pictures drawn by the processor, to compare with the ones above.
    hidden.screen.object->setProperty("light", false);
    for (int s = 0; s < 5; ++s) {
        ribbon.showAt(s);
        hidden.drawUntilReady();
        RibbonMesh mesh;
        mesh.build(*ribbon.track(), ribbon.motion(), true);
        save(ribbonStill(mesh, ribbon.look(), ribbon.size(), size * scale), QStringLiteral("still-%1").arg(s));
    }

    // The opening: the icon, then the browser out of it.
    FixedStepAnimationDriver driver;
    driver.setStepMs(10);
    driver.install();
    QMetaObject::invokeMethod(hidden.screen.welcome, "showAt", Q_ARG(int, 4));
    hidden.drawUntilReady();
    QMetaObject::invokeMethod(hidden.screen.welcome, "end", Q_ARG(bool, false));
    hidden.drawUntilReady();
    for (int t = 0; t < 1500; t += 10)
        ribbon.step(10);
    for (int i = 0; i < 20 && hidden.screen.welcome->property("iconIn").toDouble() == 0; ++i) { // the clock needs a step or two to start
        driver.step();
        QCoreApplication::processEvents();
    }
    for (int t = 10; t <= 940; t += 10) {
        bool const wanted = QList<int> { 10, 60, 120, 200, 400, 500, 620, 760, 940 }.contains(t);
        if (wanted)
            std::cout << "open " << t << " ms: icon " << hidden.screen.welcome->property("iconIn").toDouble() << ", browser " << hidden.screen.welcome->property("open").toDouble() << '\n';
        if (wanted)
            save(hidden.grab(), QStringLiteral("open-%1").arg(t, 3, 10, QLatin1Char('0')));
        driver.step();
        QCoreApplication::processEvents();
    }
    driver.uninstall();

    // The test screen as a person sees it, with its words and buttons.
    hidden.screen.object->setProperty("plain", false);
    QMetaObject::invokeMethod(hidden.screen.welcome, "showAt", Q_ARG(int, 1));
    hidden.drawUntilReady();
    save(hidden.grab(), QStringLiteral("screen"));
    hidden.close();
    return 0;
}

// ---- numbers -----------------------------------------------------------------------------------------

double memoryMb()
{
    QFile file(QStringLiteral("/proc/self/smaps_rollup"));
    if (!file.open(QIODevice::ReadOnly))
        return 0;
    for (QByteArray const& line : file.readAll().split('\n')) {
        if (line.startsWith("Pss:"))
            return line.mid(4).trimmed().split(' ').first().toDouble() / 1024;
    }
    return 0;
}

struct Spread {
    double middle { 0 }, high { 0 };
};
Spread spread(std::vector<double> v)
{
    if (v.empty())
        return {};
    std::ranges::sort(v);
    return { v[v.size() / 2], v[std::min(v.size() - 1, v.size() * 95 / 100)] };
}

// Timed graphics work, through the driver's own clock.
class GpuClock {
public:
    explicit GpuClock(QOpenGLContext& context)
        : m_gen(reinterpret_cast<Gen>(context.getProcAddress("glGenQueries")))
        , m_begin(reinterpret_cast<Begin>(context.getProcAddress("glBeginQuery")))
        , m_end(reinterpret_cast<End>(context.getProcAddress("glEndQuery")))
        , m_get(reinterpret_cast<Get>(context.getProcAddress("glGetQueryObjectui64v")))
    {
        if (works())
            m_gen(1, &m_query);
    }
    bool works() const { return m_gen && m_begin && m_end && m_get; }
    void begin() { m_begin(TimeElapsed, m_query); }
    double end()
    {
        m_end(TimeElapsed);
        quint64 ns = 0;
        m_get(m_query, QueryResult, &ns); // waits for the graphics card to finish
        return ns / 1e6;
    }

private:
    static constexpr GLenum TimeElapsed = 0x88BF, QueryResult = 0x8866;
    using Gen = void (*)(GLsizei, GLuint*);
    using Begin = void (*)(GLenum, GLuint);
    using End = void (*)(GLenum);
    using Get = void (*)(GLuint, GLenum, quint64*);
    Gen m_gen;
    Begin m_begin;
    End m_end;
    Get m_get;
    GLuint m_query { 0 };
};

int bench(QQmlEngine& engine, QString const& spec)
{
    QList<QSize> sizes;
    for (QString const& part : spec.split(u',', Qt::SkipEmptyParts)) {
        QSize const size = readSize(part, {});
        if (!size.isEmpty())
            sizes << size;
    }
    if (sizes.isEmpty())
        sizes = { { 1280, 800 }, { 2560, 1440 }, { 3440, 1440 } };

    std::cout << std::fixed;
    std::cout.precision(2);
    bool said = false;
    for (QSize const size : sizes) {
        Hidden hidden;
        QString why;
        if (!hidden.start(why)) {
            std::cerr << "ribbon-bench: " << why.toStdString() << '\n';
            return 1;
        }
        if (!std::exchange(said, true))
            std::cout << "Graphics: " << hidden.renderer().toStdString()
                      << "\nTimes are ms per frame, middle / slowest 5%. \"nothing\" is the same window without the ribbon."
                      << "\nsize        what                   processor      graphics\n";
        QVariantMap const properties { { "plain", true }, { "startMoving", false }, { "visible", false }, { "width", size.width() }, { "height", size.height() } };
        double const before = memoryMb();
        if (!hidden.show(engine, properties, size, 1, why)) {
            std::cerr << "ribbon-bench: " << why.toStdString() << '\n';
            return 1;
        }
        RibbonItem& ribbon = *hidden.screen.ribbon;
        GpuClock gpu(hidden.context());
        QString const name = QStringLiteral("%1x%2").arg(size.width()).arg(size.height()).leftJustified(12);
        auto row = [&](char const* what, int frames, std::function<void(int)> each) {
            std::vector<double> cpu, card;
            for (int i = -5; i < frames; ++i) { // the first few set things up
                each(std::max(0, i));
                double const c = threadMs();
                if (gpu.works())
                    gpu.begin();
                hidden.draw();
                double const used = threadMs() - c;
                double const graphics = gpu.works() ? gpu.end() : 0;
                if (i >= 0) {
                    cpu.push_back(used);
                    card.push_back(graphics);
                }
            }
            Spread const p = spread(cpu), g = spread(card);
            std::cout << name.toStdString() << QByteArray(what).leftJustified(22).constData() << ' ' << p.middle << " / " << p.high << "    ";
            if (gpu.works())
                std::cout << g.middle << " / " << g.high << '\n';
            else
                std::cout << "not available\n";
        };

        // The first frames, before anything of the ribbon exists, and then what it adds.
        double const c0 = threadMs();
        hidden.draw();
        double const firstFrame = threadMs() - c0;
        ribbon.setVisible(false);
        row("nothing", 40, [&](int) { ribbon.window()->update(); });
        ribbon.setVisible(true);
        QElapsedTimer ready;
        ready.start();
        hidden.slowest = 0;
        ribbon.assumeGraphics(RibbonItem::Graphics::Card);
        hidden.drawUntilReady();
        double const readyMs = ready.nsecsElapsed() / 1e6, slowest = hidden.slowest;

        auto run = [&](char const* what, int from, int to) {
            ribbon.showAt(std::max(0, from));
            hidden.drawUntilReady();
            from < 0 ? ribbon.enter() : ribbon.goTo(to);
            hidden.drawUntilReady();
            double const whole = to == RibbonTrack::Ending ? 1500 : from < 0 ? 2600 : 2300;
            row(what, 60, [&](int) { ribbon.step(whole / 66); });
        };
        run("way in", -1, 0);
        run("1 to 2", 1, 2);
        run("into the icon", 4, 5);
        std::vector<double> shape;
        ribbon.showAt(0);
        hidden.drawUntilReady();
        for (int i = 0; i < 60; ++i) {
            RibbonMesh mesh;
            double const c = threadMs();
            mesh.build(*ribbon.track(), ribbon.motion(), true);
            shape.push_back(threadMs() - c);
        }
        auto late = [&](int times) {
            for (int i = 0; i < times; ++i)
                ribbon.noteFrameTime(40);
        };
        ribbon.enter();
        hidden.drawUntilReady();
        late(8);
        run("no drift or shadows", -1, 0);
        late(8);
        run("simpler while moving", -1, 0);
        double const after = memoryMb();
        double const w = size.width(), h = size.height(), mark = ribbon.markImage().width();
        std::cout << name.toStdString() << "track made in " << ribbon.trackMs() << " ms on a worker thread; ribbon ready after " << readyMs
                  << " ms, slowest frame meanwhile " << slowest << " ms; window's first frame " << firstFrame << " ms\n"
                  << name.toStdString() << "of the processor time, the ribbon's shape is " << spread(shape).middle << " ms\n"
                  << name.toStdString() << "graphics memory " << (w * h * 4 * 2 + w * h / 6.25 * 4 * 2 + mark * mark * 4) / 1048576.0
                  << " MB (calculated); program memory " << before << " to " << after << " MB\n";
        hidden.close();
    }
    return 0;
}

// ---- the automated check -----------------------------------------------------------------------------

// How far a grabbed window is from a picture over the window's own colour.
struct Apart {
    double mean { 0 }, clearly { 0 }; // 0..255, and the share of pixels more than 24 apart, in %
};
Apart apart(QImage const& grabbed, QImage const& picture, QPointF at, QColor const& canvas, bool onlySolid)
{
    QImage expected(grabbed.size(), QImage::Format_RGB32);
    expected.fill(canvas);
    QPainter(&expected).drawImage(at, picture);
    QImage const got = grabbed.convertToFormat(QImage::Format_RGB32);
    double sum = 0, clearly = 0, all = 0;
    for (int y = 0; y < got.height(); ++y) {
        for (int x = 0; x < got.width(); ++x) {
            if (onlySolid && qAlpha(picture.pixel(std::clamp(x - int(at.x()), 0, picture.width() - 1), std::clamp(y - int(at.y()), 0, picture.height() - 1))) < 255)
                continue;
            QRgb const a = got.pixel(x, y), b = expected.pixel(x, y);
            int const d = std::max({ std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b)) });
            sum += d;
            clearly += d > 24;
            ++all;
        }
    }
    return { sum / std::max(1.0, all), 100 * clearly / std::max(1.0, all) };
}

// What really happens to the window: the frames that reach the screen, and being covered. The checks
// wait for these, not for a time that is too short on a busy computer.
class Watch : public QObject {
public:
    explicit Watch(QQuickWindow* window)
        : m_window(window)
    {
        // Straight from the render thread, in the order it works in.
        connect(window, &QQuickWindow::afterSynchronizing, this, [this] { m_taken = m_asked.load(); }, Qt::DirectConnection);
        connect(window, &QQuickWindow::frameSwapped, this, [this] { m_drawn = m_taken.load(); ++frames; }, Qt::DirectConnection);
        window->installEventFilter(this); // before the ribbon and Qt Quick hear of it
    }
    // Asks for one frame and waits for it. Every frame asked for earlier is on the screen by then.
    bool drawOne()
    {
        int const mine = ++m_asked;
        m_window->update();
        return until([&] { return m_drawn >= mine; });
    }
    // Draws until frames bring no others with them. After a change there is always a second one: the
    // soft shadow is a picture of its own, and Qt draws the window again once that has changed.
    void drawAll()
    {
        for (int i = 0, alone = 0; i < 20 && alone < 2; ++i) {
            int const before = frames;
            if (!drawOne())
                return;
            alone = frames == before + 1 ? alone + 1 : 0;
        }
    }
    std::atomic<int> frames { 0 };
    int exposes { 0 }, covered { 0 };
    std::function<void()> whenCovered;

private:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Expose) {
            ++exposes;
            if (!m_window->isExposed()) {
                ++covered;
                if (whenCovered)
                    whenCovered();
            }
        }
        return QObject::eventFilter(watched, event);
    }
    QQuickWindow* m_window;
    std::atomic<int> m_asked { 0 }, m_taken { 0 }, m_drawn { 0 };
};

// Stops the check's own compositor for as long as this lives, or until goOn(). A thread of its own
// lets it go on after 5 s whatever happens: this thread or Qt's render thread may be waiting for it.
class StoppedCompositor {
public:
    explicit StoppedCompositor(pid_t pid)
    {
        ::kill(pid, SIGSTOP);
        m_thread = std::thread([this, pid] {
            std::unique_lock lock(m_mutex);
            m_wake.wait_for(lock, std::chrono::seconds(5), [this] { return m_goOn; });
            ::kill(pid, SIGCONT);
        });
    }
    ~StoppedCompositor()
    {
        goOn();
        m_thread.join();
    }
    void goOn()
    {
        {
            std::lock_guard const lock(m_mutex);
            m_goOn = true;
        }
        m_wake.notify_one();
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_wake;
    bool m_goOn { false };
    std::thread m_thread;
};

// `drawing`: the shaders must run too, so a computer without OpenGL or Vulkan fails.
int verify(QGuiApplication& app, QQmlEngine& engine, bool drawing)
{
    int failed = 0;
    struct Result {
        bool ok;
        std::string name, detail;
    };
    std::vector<Result> results;
    bool inPart = false;
    auto report = [&] {
        for (auto const& [ok, name, detail] : std::exchange(results, {})) {
            (ok ? std::cout : std::cerr) << (ok ? "PASS " : "FAIL ") << name << (detail.empty() ? "" : " (" + detail + ")") << std::endl;
            failed += !ok;
        }
    };
    auto check = [&](bool ok, std::string const& name, QString const& detail = {}) {
        results.push_back({ ok, name, detail.toStdString() });
        if (!inPart)
            report();
    };
    int qmlProblems = 0;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&](QList<QQmlError> const& list) {
        for (auto const& e : list)
            std::cerr << e.toString().toStdString() << '\n';
        qmlProblems += static_cast<int>(list.size());
    });

    Screen s = open(engine, { { "startMoving", false }, { "visible", true } });
    if (!s.ribbon) {
        std::cerr << "FAIL the test screen opens: " << s.problems.join(u'\n').toStdString() << '\n';
        return 1;
    }
    RibbonItem& ribbon = *s.ribbon;
    Watch watch(s.window);
    auto& frames = watch.frames;
    auto call = [&](char const* name, auto... args) {
        if (!QMetaObject::invokeMethod(s.welcome, name, args...))
            check(false, "the-screen-has-this-function", QString::fromLatin1(name));
    };
    auto phase = [&] { return s.welcome->property("phase").toString(); };
    // Whether ribbon and window are ready: the track is for this window, and nothing is on its way.
    auto ready = [&] { return ribbon.track() && !ribbon.isBusy() && ribbon.track()->layout().window == ribbon.size() && ribbon.size() == QSizeF(s.window->size()); };
    // A slow or paused window system covers the window for a moment, even at rest. The ribbon then ends
    // its run and Qt draws a frame afterwards, both as they should. So what was being watched is watched
    // again, from its start.
    auto const again = [] { std::cout << "again: the window was covered for a moment" << std::endl; };
    int const tries = 20;
    auto part = [&](auto const& run) {
        inPart = true;
        for (int i = 1;; ++i) {
            results.clear();
            until([&] { return s.window->isExposed(); });
            int const covered = watch.covered;
            run();
            if (watch.covered == covered || i == tries)
                break;
            again();
        }
        inPart = false;
        report();
    };
    // At rest on a step, as on a computer that keeps up.
    auto begin = [&](int step, bool byHand) {
        ribbon.setClockByHand(byHand);
        ribbon.assumeRefresh(0);
        ribbon.assumeScale(0);
        ribbon.assumeDetail(RibbonItem::Detail::Full);
        s.window->resize(1280, 800);
        call("showAt", Q_ARG(int, step));
        until(ready);
    };
    auto quiet = [&](int ms) { // frames drawn in this time, once everything asked for is on the screen
        for (int i = 1;; ++i) {
            until([&] { return !ribbon.isBusy(); });
            if (s.window->isVisible())
                until([&] { return s.window->isExposed(); });
            int const exposes = watch.exposes; // from here on: being covered brings frames of its own
            if (s.window->isVisible())
                watch.drawAll();
            frames = 0;
            wait(ms);
            if (watch.exposes == exposes || i == tries)
                return frames.load();
            again();
        }
    };
    // Frames drawn after this, which must draw something. More than a few would be movement.
    auto framesAfter = [&](auto const& change) {
        watch.drawAll();
        frames = 0;
        change();
        until([&] { return !ribbon.isBusy(); });
        until([&] { return frames > 0; });
        wait(100);
        return frames.load();
    };
    // Real time while a run is watched; the clock is moved on by hand where only the end matters.
    auto finishRun = [&] {
        until([&] { return ribbon.state() == RibbonItem::State::Moving; }, 2000);
        for (int i = 0; i < 2000 && ribbon.motion().isMoving(); ++i)
            ribbon.step(16);
    };

    // 1. Opening. The window's first frame comes before the ribbon is ready, never the other way round.
    check(until([&] { return frames > 0; }), "opening.first-frame");
    check(until([&] { return ribbon.graphics() != RibbonItem::Graphics::Unknown; }), "opening.graphics-known");
    bool const noCard = ribbon.graphics() == RibbonItem::Graphics::None;

    // 2. No graphics card: still pictures from the start, one per step.
    if (noCard) {
        check(until([&] { return ribbon.hasStillPicture() && !ribbon.isBusy(); }), "no-card.still-picture");
        check(ribbon.stillsOnly(), "no-card.stills-only");
        part([&] {
            QImage before;
            bool allThere = true, allDiffer = true;
            int most = 0, fewest = 99;
            call("showAt", Q_ARG(int, 4));
            until([&] { return !ribbon.isBusy(); });
            for (int step = 0; step < 5; ++step) {
                int const drawnFrames = framesAfter([&] { call("goTo", Q_ARG(int, step)); });
                most = std::max(most, drawnFrames);
                fewest = std::min(fewest, drawnFrames);
                QImage const now = s.window->grabWindow();
                QColor const corner = now.pixelColor(2, now.height() / 2);
                bool drawn = false;
                for (int y = 0; y < now.height() && !drawn; y += 4)
                    for (int x = 0; x < now.width() && !drawn; x += 4)
                        drawn = (x < 380 || x > 900) && now.pixelColor(x, y).lightness() > corner.lightness() + 120;
                allThere = allThere && drawn;
                allDiffer = allDiffer && now != before;
                before = now;
            }
            check(allThere && allDiffer, "no-card.a-picture-per-step");
            check(fewest >= 1 && most <= 4, "no-card.no-movement", QStringLiteral("%1 to %2 frames per step").arg(fewest).arg(most));
        });
        int const idle = quiet(400);
        check(idle == 0, "no-card.nothing-drawn", QStringLiteral("%1 frames in 400 ms").arg(idle));
        call("end", Q_ARG(bool, false));
        check(phase() == QStringLiteral("done"), "no-card.browser-simply-appears");
        call("reset");
        call("showAt", Q_ARG(int, 0));
    } else {
        std::cout << "SKIP no-card: this computer has a graphics card; run with QT_QPA_PLATFORM=offscreen\n";
    }

    // From here on as on a graphics card. (Offscreen the shaders themselves don't run; frames, timing
    // and decisions are the same.)
    ribbon.assumeGraphics(RibbonItem::Graphics::Card);
    until([&] { return ribbon.track() && !ribbon.isBusy(); });

    // 3. Movement: many frames, always forward, then rest and nothing drawn.
    part([&] {
        begin(0, false);
        call("enter");
        check(until([&] { return ribbon.state() == RibbonItem::State::Moving; }), "motion.starts");
        frames = 0;
        double last = ribbon.motion().head(), biggest = 0;
        bool forward = true;
        QMetaObject::Connection const watching = QObject::connect(&ribbon, &RibbonItem::moved, &ribbon, [&] {
            double const now = ribbon.motion().head();
            forward = forward && now >= last - 1e-6;
            biggest = std::max(biggest, now - last);
            last = now;
        });
        wait(700);
        until([&] { return frames >= 10 || !ribbon.motion().isMoving(); });
        QObject::disconnect(watching);
        check(frames >= 10 && ribbon.motion().isMoving(), "motion.draws-while-moving", QStringLiteral("%1 frames").arg(frames.load()));
        check(forward && last > 200, "motion.only-forward", QStringLiteral("front at %1 px, biggest step %2 px").arg(last, 0, 'f', 0).arg(biggest, 0, 'f', 0));
        finishRun();
        check(ribbon.state() == RibbonItem::State::Still && !ribbon.motion().isMoving(), "rest.arrives");
        check(std::abs(ribbon.motion().head() - ribbon.track()->piece(0)->head) < .01, "rest.exact-place");
    });
    int const resting = quiet(1000);
    check(resting == 0, "rest.nothing-drawn", QStringLiteral("%1 frames in 1000 ms").arg(resting));

    // 4. Next, Back and a change of mind in the middle: place and speed run on.
    auto jumpAt = [&](int nextStep) {
        double const place = ribbon.motion().head(), speed = ribbon.motion().headSpeed();
        ribbon.goTo(nextStep);
        ribbon.step(1);
        double const moved = ribbon.motion().head() - place;
        return std::abs(moved - speed) + std::abs(ribbon.motion().headSpeed() - speed);
    };
    part([&] {
        begin(0, true);
        ribbon.goTo(1);
        for (int i = 0; i < 60; ++i)
            ribbon.step(16);
        double const turn = jumpAt(0), again = jumpAt(2);
        check(turn < .2 && again < .2, "interrupt.no-jump", QStringLiteral("%1 and %2 px").arg(turn, 0, 'f', 3).arg(again, 0, 'f', 3));
        for (int i = 0; i < 2000 && ribbon.motion().isMoving(); ++i)
            ribbon.step(16);
        double const at2 = ribbon.motion().head();
        ribbon.goTo(1);
        bool backwards = true;
        double spot = at2;
        while (ribbon.motion().isMoving()) {
            ribbon.step(16);
            backwards = backwards && ribbon.motion().head() <= spot + 1e-6;
            spot = ribbon.motion().head();
        }
        check(backwards && ribbon.step() == 1, "back.same-track-in-reverse");
    });

    // 5. A resize in the middle of a run: the same part of the way, at the same speed.
    part([&] {
        begin(1, true);
        ribbon.goTo(2);
        for (int i = 0; i < 50; ++i)
            ribbon.step(16);
        auto old = ribbon.track();
        double const oldHead = ribbon.motion().head(), oldSpeed = ribbon.motion().headSpeed();
        s.window->resize(1440, 860);
        check(until([&] { return ribbon.track() != old && !ribbon.isBusy(); }), "resize.new-track");
        double slope = 1;
        double const expected = old->mapTo(*ribbon.track(), oldHead, &slope);
        check(std::abs(ribbon.motion().head() - expected) < .5 && std::abs(ribbon.motion().headSpeed() - oldSpeed * slope) < .01 && ribbon.motion().isMoving(),
            "resize.no-jump", QStringLiteral("off by %1 px").arg(ribbon.motion().head() - expected, 0, 'f', 3));
        // The same window on a 1.5x and then a 2x screen: a sharper icon drawing, and the ribbon doesn't notice.
        double const headThen = ribbon.motion().head(), speedThen = ribbon.motion().headSpeed();
        int const markThen = ribbon.markImage().width();
        bool sharper = true;
        for (double const scale : { 1.5, 2.0 }) {
            ribbon.assumeScale(scale);
            sharper = sharper && until([&] { return std::abs(ribbon.markImage().width() - markThen * scale) < 2; });
        }
        check(sharper && ribbon.motion().head() == headThen && ribbon.motion().headSpeed() == speedThen && ribbon.motion().isMoving(), "scale.no-jump");
        for (int i = 0; i < 2000 && ribbon.motion().isMoving(); ++i)
            ribbon.step(16);
        check(std::abs(ribbon.motion().head() - ribbon.track()->piece(2)->head) < .01, "resize.still-arrives");
        ribbon.assumeScale(0);
        until(ready);
        s.window->resize(1280, 800); // and at rest
        old = ribbon.track();
        check(until([&] { return ribbon.track() != old && !ribbon.isBusy(); }) && std::abs(ribbon.motion().head() - ribbon.track()->piece(2)->head) < .01, "resize.at-rest");
    });

    // 6. The ending: lands exactly on the icon, the real icon takes over, the browser opens.
    part([&] {
        begin(2, false);
        call("end", Q_ARG(bool, true));
        check(until([&] { return phase() == QStringLiteral("opening"); }, 6000), "ending.lands");
        check(ribbon.motion().hasLanded(), "ending.is-the-icon");
        check(until([&] { return phase() == QStringLiteral("done"); }, 4000), "ending.browser-opens");
    });
    int const done = quiet(500);
    check(done == 0, "ending.nothing-drawn-after", QStringLiteral("%1 frames in 500 ms").arg(done));
    part([&] {
        begin(3, true);
        call("end", Q_ARG(bool, false));
        until([&] { return ribbon.motion().isMoving(); });
        ribbon.step(200);
        call("finish");
        check(phase() == QStringLiteral("done") && !ribbon.motion().isMoving(), "ending.any-key-ends-it");
    });

    // The short way to the R lacks the later figures: the full track must be back before they are shown.
    auto restsOn = [&](int step) {
        auto const piece = ribbon.track()->piece(step);
        return ribbon.step() == step && !ribbon.motion().isMoving() && piece && std::abs(ribbon.motion().head() - piece->head) < .01;
    };
    part([&] {
        begin(1, true);
        bool shown = true;
        for (int const later : { 3, 4, 2 }) {
            call("showAt", Q_ARG(int, 1));
            until([&] { return !ribbon.isBusy(); });
            call("end", Q_ARG(bool, true));
            shown = shown && until([&] { return ribbon.track()->skippedFrom() == 1; });
            call("showAt", Q_ARG(int, later));
            shown = shown && ribbon.step() == later;
            until([&] { return !ribbon.isBusy(); });
            shown = shown && !ribbon.track()->skippedFrom() && restsOn(later);
        }
        check(shown, "ending.a-step-shown-after-skipping");
    });
    part([&] {
        begin(1, true);
        call("end", Q_ARG(bool, true));
        until([&] { return ribbon.track()->skippedFrom() == 1; });
        call("showAt", Q_ARG(int, 3));
        call("goTo", Q_ARG(int, 2)); // at once, before the track is back
        bool travels = until([&] { return ribbon.motion().isMoving() && !ribbon.track()->skippedFrom(); });
        travels = travels && ribbon.motion().head() > ribbon.track()->piece(2)->head + 100;
        finishRun();
        check(travels && restsOn(2), "ending.on-from-a-step-shown-after-skipping");
    });

    // Covered in the middle of the run into the icon (settle() is what a covered window calls): the
    // ending goes on by itself, or the browser would stay hidden until a key or click.
    part([&] {
        for (int const ms : { 50, 400, 1000 }) {
            begin(4, true);
            call("end", Q_ARG(bool, false));
            until([&] { return ribbon.motion().isMoving(); });
            for (int t = 0; t < ms; t += 10)
                ribbon.step(10);
            bool const landing = phase() == QStringLiteral("landing");
            ribbon.settle();
            bool const done = until([&] { return phase() == QStringLiteral("done"); }, 3000);
            check(landing && done, "ending.goes-on-when-covered", QStringLiteral("after %1 ms: %2").arg(ms).arg(phase()));
        }
    });
    if (int const compositor = qEnvironmentVariableIntValue("RAVEL_TEST_COMPOSITOR_PID")) {
        // The same for real: with the compositor stopped, Qt is told the window can't be seen. The
        // compositor goes on at that very moment, before Qt waits for a frame that may still need it.
        bool landing = false;
        for (int i = 0; i < tries && !landing; ++i) { // or it was covered before the run, by itself
            begin(4, false);
            call("end", Q_ARG(bool, false));
            until([&] { return ribbon.motion().isMoving(); });
            frames = 0;
            until([&] { return frames >= 3 || !ribbon.motion().isMoving(); });
            StoppedCompositor stopped(compositor);
            int const covered = watch.covered;
            watch.whenCovered = [&] {
                landing = phase() == QStringLiteral("landing") && ribbon.motion().isMoving();
                stopped.goOn();
            };
            until([&] { return watch.covered > covered; });
            watch.whenCovered = {};
        }
        bool const done = until([&] { return phase() == QStringLiteral("done"); });
        check(landing && done, "ending.goes-on-when-really-covered", QStringLiteral("%1, %2").arg(landing ? "covered" : "never covered on the way", phase()));
    }

    // 7. Out of sight.
    part([&] {
        begin(0, false);
        frames = 0;
        call("goTo", Q_ARG(int, 1));
        until([&] { return ribbon.motion().isMoving(); });
        until([&] { return frames >= 3 || !ribbon.motion().isMoving(); });
        check(ribbon.motion().isMoving(), "hidden.was-moving");
    });
    s.window->hide();
    until([&] { return !ribbon.motion().isMoving(); });
    quint64 const ticks = ribbon.ticks();
    int const hiddenFrames = quiet(500);
    check(hiddenFrames == 0 && ribbon.ticks() == ticks && !ribbon.motion().isMoving(), "hidden.nothing-drawn", QStringLiteral("%1 frames in 500 ms").arg(hiddenFrames));
    s.window->show();
    until([&] { return s.window->isExposed(); });
    watch.drawOne();
    check(ribbon.step() == 1 && ribbon.state() == RibbonItem::State::Still, "hidden.at-rest-when-back");

    // 8. Reduced motion: one still picture per step.
    part([&] {
        s.object->setProperty("calm", false);
        begin(4, false);
        s.object->setProperty("calm", true);
        int most = 0, fewest = 99;
        bool moved = false;
        for (int step = 0; step < 5; ++step) {
            int const drawnFrames = framesAfter([&] {
                call("goTo", Q_ARG(int, step));
                moved = moved || ribbon.motion().isMoving();
            });
            most = std::max(most, drawnFrames);
            fewest = std::min(fewest, drawnFrames);
        }
        check(!moved && fewest >= 1 && most <= 3, "reduced-motion.still-pictures", QStringLiteral("%1 to %2 frames per step").arg(fewest).arg(most));
    });
    int const calm = quiet(500);
    check(calm == 0, "reduced-motion.nothing-drawn", QStringLiteral("%1 frames in 500 ms").arg(calm));
    s.object->setProperty("calm", false);

    // 9. Slow is judged by the screen: its own pace is never slow, and frames that miss it are.
    auto runWith = [&](double hz, double ms) {
        begin(0, true);
        ribbon.assumeRefresh(hz);
        call("goTo", Q_ARG(int, 1));
        until([&] { return ribbon.motion().isMoving(); });
        for (int i = 0; i < 60; ++i)
            ribbon.noteFrameTime(ms * (i % 2 ? 1.05 : .95)); // never exactly even
        return ribbon.detail();
    };
    part([&] {
        for (double const hz : { 30.0, 60.0, 120.0, 144.0 }) {
            double const own = 1000 / hz;
            bool const steady = runWith(hz, own) == RibbonItem::Detail::Full && (hz <= 60 || runWith(hz, 1000 / 60.0) == RibbonItem::Detail::Full);
            check(steady, "weak.not-at-the-screens-own-pace", QStringLiteral("%1 Hz").arg(hz));
            double const slow = std::max(2 * own, 33.3);
            check(runWith(hz, slow) == RibbonItem::Detail::Stills, "weak.slow-for-the-screen", QStringLiteral("%1 Hz, a frame every %2 ms").arg(hz).arg(slow, 0, 'f', 1));
        }
    });
    // And the frames that are really drawn are the ones that count.
    part([&] {
        begin(0, false);
        call("goTo", Q_ARG(int, 1));
        until([&] { return ribbon.motion().isMoving(); });
        QMetaObject::Connection const drag = QObject::connect(s.window, &QQuickWindow::afterAnimating, &ribbon, [] { QThread::msleep(60); });
        until([&] { return ribbon.detail() != RibbonItem::Detail::Full || !ribbon.motion().isMoving(); });
        QObject::disconnect(drag);
        check(ribbon.detail() != RibbonItem::Detail::Full, "weak.counts-real-frames");
    });

    // 10. Late frames: drift and shadows go first, then sharpness while moving, then movement.
    part([&] {
        begin(0, true); // only the frame times given here count
        call("goTo", Q_ARG(int, 1));
        until([&] { return ribbon.motion().isMoving(); });
        for (int i = 0; i < 40; ++i)
            ribbon.noteFrameTime(i % 6 ? 16.7 : 60);
        check(ribbon.detail() == RibbonItem::Detail::Full && ribbon.mesh().vertices.size() == RibbonMesh::Sections * 2, "weak.a-hiccup-is-fine");
        auto late = [&] {
            for (int i = 0; i < 8; ++i)
                ribbon.noteFrameTime(40);
        };
        late();
        for (int i = 0; i < 30; ++i)
            ribbon.step(16);
        check(ribbon.detail() == RibbonItem::Detail::NoDriftOrShadows && ribbon.shadows() == 0 && !ribbon.simpler() && ribbon.motion().isMoving(), "weak.first-drift-and-shadows");
        late();
        check(ribbon.detail() == RibbonItem::Detail::SimplerWhileMoving && ribbon.simpler() && ribbon.motion().isMoving(), "weak.then-sharpness", QStringLiteral("%1 points instead of %2").arg(ribbon.mesh().vertices.size()).arg(RibbonMesh::Sections * 2));
        for (int i = 0; i < 400 && ribbon.motion().isMoving(); ++i)
            ribbon.step(16);
        check(!ribbon.motion().isMoving() && !ribbon.simpler(), "weak.sharp-at-rest-no-drift");
        late();
        ribbon.goTo(2);
        check(ribbon.detail() == RibbonItem::Detail::Stills && !ribbon.motion().isMoving() && ribbon.shadows() == 1, "weak.then-still-pictures");
    });

    // 11. What the graphics path really draws, next to the pictures the processor draws.
    if (QSGRendererInterface::isApiRhiBased(s.window->rendererInterface()->graphicsApi())) {
        s.object->setProperty("plain", true);
        double const scale = s.window->effectiveDevicePixelRatio();
        auto compare = [&](std::string const& name) {
            watch.drawAll();
            RibbonMesh mesh;
            mesh.build(*ribbon.track(), ribbon.motion(), true);
            QImage const grabbed = s.window->grabWindow();
            QImage still = ribbonStill(mesh, ribbon.look(), ribbon.size(), (ribbon.size() * scale).toSize());
            still.setDevicePixelRatio(1);
            Apart const d = apart(grabbed, still, {}, s.window->color(), false);
            check(grabbed.size() == still.size() && d.mean < .5 && d.clearly < .1, name, QStringLiteral("%1 of 255 apart, %2% clearly").arg(d.mean, 0, 'f', 2).arg(d.clearly, 0, 'f', 2));
        };
        for (int step = 0; step < 5; ++step) {
            part([&] {
                begin(step, true);
                compare("drawing.step-" + std::to_string(step));
            });
        }
        part([&] {
            begin(1, true);
            ribbon.goTo(2);
            until([&] { return ribbon.motion().isMoving(); });
            for (int t = 0; t < 700; t += 10)
                ribbon.step(10);
            compare("drawing.on-the-way");
        });
        part([&] {
            begin(RibbonTrack::Ending, true);
            watch.drawAll();
            QImage const grabbed = s.window->grabWindow();
            Apart const d = apart(grabbed, ribbon.markImage(), ribbon.markRect().topLeft() * scale, s.window->color(), true);
            check(!grabbed.isNull() && d.mean < 2, "drawing.lands-as-the-icon", QStringLiteral("%1 of 255 apart").arg(d.mean, 0, 'f', 2));
        });
    } else if (drawing) {
        check(false, "drawing.shaders-run", QStringLiteral("no OpenGL or Vulkan here"));
    } else {
        std::cout << "SKIP drawing: no OpenGL or Vulkan here; scripts/ribbon-drawing-check.sh runs it\n";
    }

    check(qmlProblems == 0, "no-qml-warnings");
    if (failed)
        std::cerr << "ravel-shell: verify-ribbon FAILED (" << failed << " check(s) failed)\n";
    else
        std::cout << "ravel-shell: verify-ribbon OK\n";
    Q_UNUSED(app)
    return failed ? 1 : 0;
}

}

std::optional<int> runRibbonTestScreen(QGuiApplication& app, int argc, char** argv)
{
    QString mode, value;
    for (int i = 1; i < argc; ++i) {
        QString const arg = QString::fromLocal8Bit(argv[i]);
        QString const name = arg.section(u'=', 0, 0);
        if (name == u"--ribbon-test" || name == u"--ribbon-bench" || name == u"--ribbon-shots" || name == u"--verify-ribbon") {
            mode = name;
            value = arg.section(u'=', 1);
        }
    }
    if (mode.isEmpty())
        return {};
    QQmlEngine engine;
    if (mode == u"--ribbon-bench")
        return bench(engine, value);
    if (mode == u"--ribbon-shots") {
        qputenv("QSG_RENDER_LOOP", "basic"); // the threaded one keeps its own animation clock
        return shots(engine, value);
    }
    if (mode == u"--verify-ribbon")
        return verify(app, engine, value == u"drawing");
    Screen s = open(engine, { { "visible", true } });
    if (!s.window) {
        std::cerr << "ribbon-test: " << s.problems.join(u'\n').toStdString() << '\n';
        return 1;
    }
    return app.exec();
}

}
