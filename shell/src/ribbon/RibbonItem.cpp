#include "ribbon/RibbonItem.h"

#include <QFile>
#include <QFuture>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QPromise>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSGRendererInterface>
#include <QScreen>
#include <QThreadPool>

#include <algorithm>
#include <cmath>
#include <utility>

namespace Ravel {

namespace {

// A frame is late when it missed a refresh of the screen, but never when it still made 40 a second: 60
// on a 144 Hz screen is no reason to give anything up. When 8 of the last 12 were late, it is. The first
// moments don't count: starting up is slow anywhere.
constexpr double LateMs = 25, LatePeriods = 1.5, GraceMs = 200;
constexpr size_t LateWindow = 12;
constexpr int LateLimit = 8;

RibbonItem::Graphics readGraphics(QQuickWindow* window)
{
    auto const* renderer = window->rendererInterface();
    if (!renderer || renderer->graphicsApi() == QSGRendererInterface::Software || !QSGRendererInterface::isApiRhiBased(renderer->graphicsApi()))
        return RibbonItem::Graphics::None;
    if (renderer->graphicsApi() == QSGRendererInterface::OpenGL) {
        if (auto* gl = QOpenGLContext::currentContext()) {
            if (gl->isOpenGLES() && gl->format().majorVersion() < 3)
                return RibbonItem::Graphics::None; // the shaders need 3
            static QRegularExpression const processor(QStringLiteral("llvmpipe|softpipe|lavapipe|software rasterizer|swrast|swiftshader"), QRegularExpression::CaseInsensitiveOption);
            if (QString::fromLatin1(reinterpret_cast<char const*>(gl->functions()->glGetString(GL_RENDERER))).contains(processor))
                return RibbonItem::Graphics::None;
        }
    }
    return RibbonItem::Graphics::Card;
}

struct Made {
    std::shared_ptr<RibbonTrack const> track;
    QImage mark;
};

}

RibbonItem::RibbonItem(QQuickItem* parent)
    : QQuickItem(parent)
{
    setFlag(ItemHasContents);
    connect(this, &RibbonItem::inputsChanged, this, &RibbonItem::inputsMayHaveChanged);
    connect(this, &RibbonItem::lookChanged, this, &RibbonItem::changed);
}

RibbonItem::~RibbonItem() = default;

// ---- the road and the icon's drawing, made on a worker thread ---------------------------------------

void RibbonItem::componentComplete()
{
    QQuickItem::componentComplete();
    inputsMayHaveChanged();
}

void RibbonItem::geometryChange(QRectF const& now, QRectF const& before)
{
    QQuickItem::geometryChange(now, before);
    if (now.size() != before.size())
        inputsMayHaveChanged();
}

void RibbonItem::inputsMayHaveChanged()
{
    if (m_inputsQueued || !isComponentComplete())
        return;
    m_inputsQueued = true; // several inputs change together; look once
    QMetaObject::invokeMethod(this, [this] {
        m_inputsQueued = false;
        startJob();
    }, Qt::QueuedConnection);
}

QByteArray readRibbonIcon(QUrl const& url)
{
    constexpr qint64 maxBytes = 1024 * 1024;
    if (!url.scheme().isEmpty() && url.scheme() != QLatin1String("qrc"))
        return {};
    if (!url.authority().isEmpty())
        return {};
    QString const path = url.path();
    QString const resource = url.scheme().isEmpty() ? path : QLatin1Char(':') + path;
    if (!resource.startsWith(QStringLiteral(":/")))
        return {};
    QFile file(resource);
    if (!file.open(QIODevice::ReadOnly) || file.size() > maxBytes)
        return {};
    return file.read(maxBytes);
}

void RibbonItem::startJob()
{
    if (m_running) // the run goes on as it is; whoever watches the window's size ends it
        return;
    if (m_jobRunning) {
        m_jobAgain = true; // only the newest window size matters
        return;
    }
    RibbonLayout const layout { size(), m_mark };
    if (layout.window.isEmpty() || layout.mark.isEmpty())
        return;
    int const markSize = static_cast<int>(std::ceil(layout.mark.width() * (m_window ? m_window->effectiveDevicePixelRatio() : 1)));
    if (m_track && m_track->layout() == layout && m_markImage.width() == markSize)
        return;
    m_jobRunning = true;
    auto promise = std::make_shared<QPromise<Made>>();
    promise->future().then(this, [this](Made made) {
        m_jobRunning = false;
        if (std::exchange(m_jobAgain, false)) {
            startJob();
            if (m_jobRunning)
                return;
        }
        bool const wasReady = isReady();
        m_track = std::move(made.track);
        m_markImage = std::move(made.mark);
        if (isReady() != wasReady)
            emit readyChanged();
        changed();
        if (std::exchange(m_waiting, false))
            setOff();
    });
    promise->start();
    QThreadPool::globalInstance()->start([promise, layout, markSize, icon = m_icon] {
        promise->addResult(Made { std::make_shared<RibbonTrack const>(RibbonTrack::build(layout)),
            ribbonMarkImage(readRibbonIcon(icon), markSize) });
        promise->finish();
    });
}

// ---- the run -----------------------------------------------------------------------------------------

void RibbonItem::run()
{
    if (m_track && !m_jobRunning && !m_inputsQueued)
        setOff();
    else
        m_waiting = true;
}

void RibbonItem::setOff()
{
    if (m_track->isEmpty()) {
        emit tooSlow(); // nothing to travel on; end it the other way
        return;
    }
    m_motion = RibbonMotion(*m_track);
    m_real = m_shown = 0;
    m_lastFrame = 0;
    m_late.clear();
    setRunning(true);
    changed();
}

void RibbonItem::stop()
{
    m_waiting = false;
    m_motion = {};
    setRunning(false);
    changed();
    inputsMayHaveChanged();
}

// Frames are asked for only while it runs.
void RibbonItem::setRunning(bool running)
{
    if (m_running == running)
        return;
    m_running = running;
    if (running && m_window) {
        m_clock.start();
        m_frames = connect(m_window, &QQuickWindow::afterAnimating, this, &RibbonItem::tick);
        m_window->update();
    } else {
        disconnect(m_frames);
        m_frames = {};
        if (!running)
            m_clock.invalidate();
    }
    emit runningChanged();
}

void RibbonItem::itemChange(ItemChange change, ItemChangeData const& data)
{
    QQuickItem::itemChange(change, data);
    if (change == ItemSceneChange)
        watch(data.window);
    else if (change == ItemDevicePixelRatioHasChanged)
        inputsMayHaveChanged(); // the icon's drawing is made pixel for pixel
}

void RibbonItem::watch(QQuickWindow* window)
{
    disconnect(m_frames);
    m_frames = {};
    if (m_window)
        m_window->removeEventFilter(this);
    m_window = window;
    if (m_window) {
        m_window->installEventFilter(this);
        if (m_running) {
            if (!m_clock.isValid())
                m_clock.start();
            m_frames = connect(m_window, &QQuickWindow::afterAnimating, this, &RibbonItem::tick);
            m_window->update();
        }
    }
}

bool RibbonItem::eventFilter(QObject* watched, QEvent* event)
{
    if (m_running && watched == m_window && ((event->type() == QEvent::Expose && !m_window->isExposed()) || event->type() == QEvent::Hide))
        QMetaObject::invokeMethod(this, &RibbonItem::outOfSight, Qt::QueuedConnection);
    return QQuickItem::eventFilter(watched, event);
}

// ms from one refresh of the screen to the next.
double RibbonItem::framePeriod() const
{
    double const hz = m_assumedRefresh > 0 ? m_assumedRefresh : m_window && m_window->screen() ? m_window->screen()->refreshRate() : 0;
    return 1000.0 / (hz >= 10 ? hz : 60); // some screens don't say
}

void RibbonItem::tick()
{
    if (!m_window)
        return;
    m_window->update();
    if (m_clockByHand)
        return;
    qint64 const now = m_clock.nsecsElapsed();
    double const passed = m_lastFrame ? (now - m_lastFrame) / 1e6 : 0;
    bool const first = m_lastFrame == 0;
    m_lastFrame = now;
    double const period = framePeriod();
    if (first) {
        advance(period);
        return;
    }
    if (m_real > GraceMs)
        noteFrameTime(passed);
    if (!m_running)
        return;
    // Whole screen refreshes, not the moment this happened to run, or the ribbon would shiver.
    m_real += std::min(passed, 100.0);
    double const step = std::max(0.0, std::round((m_real - m_shown) / period) * period);
    m_shown += step;
    if (step > 0)
        advance(step);
}

void RibbonItem::advance(double ms)
{
    if (!m_running)
        return;
    bool const more = m_motion.advance(ms);
    changed();
    if (more)
        return;
    setRunning(false);
    emit landed();
}

void RibbonItem::noteFrameTime(double ms)
{
    m_late.push_back(ms > std::max(LateMs, LatePeriods * framePeriod()));
    if (m_late.size() > LateWindow)
        m_late.pop_front();
    if (!m_running || std::ranges::count(m_late, true) < LateLimit)
        return;
    setRunning(false);
    emit tooSlow();
}

// ---- looks -------------------------------------------------------------------------------------------

void RibbonItem::changed()
{
    ++m_revision;
    emit moved();
}

void RibbonItem::setGreys(QList<QColor> const& greys)
{
    if (std::exchange(m_look.greys, greys) != greys)
        emit lookChanged();
}
void RibbonItem::setShadowColor(QColor const& color)
{
    if (std::exchange(m_look.shadow, color) != color)
        emit lookChanged();
}
void RibbonItem::setMarkDim(double dim)
{
    if (std::exchange(m_look.markDim, dim) != dim)
        emit lookChanged();
}

RibbonMesh const& RibbonItem::mesh()
{
    if (m_meshRevision != m_revision && m_track) {
        m_mesh.build(*m_track, m_motion);
        m_meshRevision = m_revision;
    }
    return m_mesh;
}

void RibbonItem::assumeGraphics(Graphics graphics)
{
    if (this->graphics() == graphics)
        return;
    bool const wasReady = isReady();
    m_graphics.store(graphics, std::memory_order_release);
    emit graphicsChanged();
    if (isReady() != wasReady)
        emit readyChanged();
}

QSGNode* RibbonItem::updatePaintNode(QSGNode* old, UpdatePaintNodeData*)
{
    // The first frame tells what draws this window. Nothing is drawn here.
    if (graphics() == Graphics::Unknown && window()) {
        QMetaObject::invokeMethod(this, [this, found = readGraphics(window())] {
            if (graphics() == Graphics::Unknown)
                assumeGraphics(found);
        }, Qt::QueuedConnection);
    }
    return old;
}

}
