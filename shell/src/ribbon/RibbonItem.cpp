#include "ribbon/RibbonItem.h"

#include <QFile>
#include <QFuture>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QPromise>
#include <QQmlFile>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSGImageNode>
#include <QSGRendererInterface>
#include <QScreen>
#include <QThreadPool>

#include <algorithm>
#include <cmath>

namespace Ravel {

namespace {

// How long each run takes, as in the approved mockup.
constexpr double EnterMs = 2600, NextMs = 2300, BackMs = 1800, EndingMs = 1500, QuickEndingMs = 1300;

// A frame is late when it missed a refresh of the screen, but never when it still made 40 a second: 60
// on a 144 Hz screen is no reason to give anything up. When 8 of the last 12 were late, it is.
constexpr double LateMs = 25, LatePeriods = 1.5;
constexpr size_t LateWindow = 12;
constexpr int LateLimit = 8;
constexpr double ShadowFadeMs = 250;

// Runs `work` on a worker thread and hands the result back on `context`'s thread, if it still exists.
template<typename Result>
void inBackground(QObject* context, std::function<Result()> work, std::function<void(Result)> done)
{
    auto promise = std::make_shared<QPromise<Result>>();
    promise->future().then(context, std::move(done));
    promise->start();
    QThreadPool::globalInstance()->start([promise, work = std::move(work)] {
        promise->addResult(work());
        promise->finish();
    });
}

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

}

struct RibbonItem::Job {
    std::shared_ptr<RibbonTrack const> track;
    QImage mark;
    double ms { 0 };
};

RibbonItem::RibbonItem(QQuickItem* parent)
    : QQuickItem(parent)
{
    setFlag(ItemHasContents);
    connect(this, &RibbonItem::inputsChanged, this, &RibbonItem::inputsMayHaveChanged);
    connect(this, &RibbonItem::lookChanged, this, &RibbonItem::changed);
}

RibbonItem::~RibbonItem() = default;

// ---- the track, made on a worker thread ----------------------------------------------------------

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

RibbonLayout RibbonItem::readLayout() const
{
    RibbonLayout layout { size(), m_halfWidth, m_gap, m_endingSoft, m_mark, {} };
    for (QVariant const& entry : m_figures) {
        QVariantMap const map = entry.toMap();
        RibbonFigure figure;
        for (QVariant const& p : map.value(QStringLiteral("pts")).toList()) {
            QVariantList const xy = p.toList();
            if (xy.size() == 2)
                figure.points.append({ xy[0].toDouble(), xy[1].toDouble() });
        }
        figure.rest = map.value(QStringLiteral("rest")).toInt();
        figure.soft = map.value(QStringLiteral("soft")).toDouble();
        layout.figures.append(figure);
    }
    return layout;
}

void RibbonItem::startJob()
{
    if (m_jobRunning) {
        m_jobAgain = true; // only the newest window size matters
        return;
    }
    RibbonLayout layout = readLayout();
    if (layout.figures.isEmpty() || layout.window.isEmpty() || layout.mark.isEmpty())
        return;
    double const ratio = m_assumedScale > 0 ? m_assumedScale : m_window ? m_window->effectiveDevicePixelRatio() : 1;
    int const markSize = static_cast<int>(std::ceil(layout.mark.width() * ratio));
    bool const sameTrack = m_track && m_track->layout() == layout && m_track->skippedFrom() == m_from;
    bool const sameMark = m_markImage.width() == markSize;
    if (sameTrack && sameMark) {
        adopt(m_track, m_markImage, m_trackMs);
        return;
    }
    m_jobRunning = true;
    inBackground<Job>(
        this,
        [layout = std::move(layout), from = m_from, markSize, icon = QQmlFile::urlToLocalFileOrQrc(m_icon), old = sameTrack ? m_track : nullptr, mark = sameMark ? m_markImage : QImage()]() {
            QElapsedTimer timer;
            timer.start();
            Job job { old, mark };
            if (!job.track)
                job.track = std::make_shared<RibbonTrack const>(RibbonTrack::build(layout, from));
            job.ms = timer.nsecsElapsed() / 1e6;
            if (job.mark.isNull()) {
                QFile file(icon);
                if (file.open(QIODevice::ReadOnly))
                    job.mark = ribbonMarkImage(file.readAll(), markSize);
            }
            return job;
        },
        [this](Job job) {
            m_jobRunning = false;
            if (!std::exchange(m_jobAgain, false)) {
                adopt(job.track, job.mark, job.ms);
                return;
            }
            // The window changed again meanwhile. While it is being resized, show this one anyway.
            if (job.track->skippedFrom() == m_from)
                adopt(job.track, job.mark, job.ms);
            startJob();
        });
}

void RibbonItem::adopt(std::shared_ptr<RibbonTrack const> track, QImage mark, double ms)
{
    if (!track || track->isEmpty())
        return;
    std::shared_ptr<RibbonTrack const> const before = std::exchange(m_track, std::move(track));
    m_markImage = std::move(mark);
    m_trackMs = ms;
    if (before && before != m_track)
        m_motion.moveTo(*before, *m_track);
    if (m_show && m_track->skippedFrom() == m_from)
        place(*m_show);
    else if (!before && !m_enterWaiting && !m_waiting)
        place(0);

    if (std::exchange(m_enterWaiting, false)) {
        m_motion.placeAtStart();
        go(0, EnterMs);
    }
    if (m_waiting && m_track->skippedFrom() == m_from) {
        // It may have run on into another figure while the way to the R was being made.
        if (m_from && m_motion.head() > m_track->piece(*m_from)->end) {
            goTo(RibbonTrack::Ending, true);
        } else {
            auto const [step, runMs] = *std::exchange(m_waiting, std::nullopt);
            go(step, runMs);
        }
    }
    refresh();
    changed();
}

// ---- steps ---------------------------------------------------------------------------------------

void RibbonItem::enter()
{
    if (stillsOnly()) {
        showAt(0);
        return;
    }
    m_from.reset();
    m_waiting.reset();
    m_show.reset();
    m_enterWaiting = true;
    startJob();
}

void RibbonItem::goTo(int step, bool quick)
{
    step = std::clamp(step, 0, RibbonTrack::Ending);
    bool const ending = step == RibbonTrack::Ending;
    if (stillsOnly()) {
        showAt(step);
        if (ending)
            emit landed();
        return;
    }
    double const ms = ending ? (quick ? QuickEndingMs : EndingMs) : step < this->step() ? BackMs : NextMs;
    std::optional<int> from;
    if (ending && m_track) { // skipping ahead: the way to the R starts at the figure the ribbon is on
        int const at = m_show ? *m_show : std::max(std::min(m_motion.step(), RibbonTrack::Ending), m_track->pieceAt(m_motion.head()));
        if (at < RibbonTrack::MaxFigures - 1)
            from = at;
    }
    if (m_track && m_track->skippedFrom() == from && !m_jobRunning && !m_show) {
        m_from = from;
        go(step, ms);
        return;
    }
    m_enterWaiting = false;
    m_from = from;
    m_waiting = { step, ms };
    startJob();
}

void RibbonItem::go(int step, double ms)
{
    int const before = m_motion.step();
    bool const drift = step != RibbonTrack::Ending && m_detail == Detail::Full;
    m_motion.go(*m_track, step, ms, drift);
    m_real = m_shown = 0;
    m_lastFrame = 0;
    m_late.clear();
    if (before != step)
        emit stepChanged();
    refresh();
    changed();
}

void RibbonItem::place(int step)
{
    int const before = this->step();
    m_show.reset();
    m_motion.jump(*m_track, step);
    update(); // the processor-drawn picture goes away when the ribbon is the icon
    if (before != step)
        emit stepChanged();
    refresh();
    changed();
}

void RibbonItem::showAt(int step)
{
    step = std::clamp(step, 0, RibbonTrack::Ending);
    m_enterWaiting = false;
    m_waiting.reset();
    m_from.reset();
    if (m_track && !m_track->skippedFrom() && !m_jobRunning) {
        place(step);
        return;
    }
    // There is no track yet, or only the short one to the R, which lacks the later figures.
    bool const other = step != this->step();
    m_show = step;
    if (other)
        emit stepChanged();
    startJob();
}

void RibbonItem::settle()
{
    if (!m_track || !m_motion.isMoving() || m_show)
        return;
    place(m_motion.step());
    if (m_motion.hasLanded()) // whoever waits for the ending must hear of it, however it came
        emit landed();
}

// ---- time ----------------------------------------------------------------------------------------

void RibbonItem::itemChange(ItemChange change, ItemChangeData const& data)
{
    QQuickItem::itemChange(change, data);
    if (change == ItemSceneChange)
        watch(data.window);
    else if (change == ItemVisibleHasChanged)
        refresh();
    else if (change == ItemDevicePixelRatioHasChanged)
        inputsMayHaveChanged(); // the icon's drawing is made pixel for pixel
}

void RibbonItem::watch(QQuickWindow* window)
{
    if (m_window)
        m_window->removeEventFilter(this);
    m_window = window;
    if (m_window)
        m_window->installEventFilter(this);
    refresh();
}

bool RibbonItem::canBeSeen() const
{
    if (m_clockByHand)
        return true;
    return isVisible() && m_window && m_window->isVisible() && m_window->visibility() != QWindow::Minimized;
}

bool RibbonItem::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_window && (event->type() == QEvent::Hide || event->type() == QEvent::Show || event->type() == QEvent::WindowStateChange))
        QMetaObject::invokeMethod(this, &RibbonItem::refresh, Qt::QueuedConnection);
    // Out of sight (another workspace, fully covered): stop now, and be at rest when it comes back.
    if (watched == m_window && event->type() == QEvent::Expose && !m_window->isExposed())
        settle();
    return QQuickItem::eventFilter(watched, event);
}

// Brings everything that follows from the motion up to date. Frames are asked for only while moving.
void RibbonItem::refresh()
{
    if (m_motion.isMoving() && !m_show && (!canBeSeen() || m_reducedMotion || m_graphics == Graphics::None)) {
        settle(); // and refreshes again, at rest
        return;
    }
    bool const moving = m_motion.isMoving();
    State const state = !m_track ? State::Waiting : !moving ? State::Still : m_motion.isDrifting() ? State::Drifting : State::Moving;
    if (moving && !m_frames && m_window) {
        m_clock.start();
        m_lastFrame = 0;
        m_frames = connect(m_window, &QQuickWindow::afterAnimating, this, &RibbonItem::tick);
        m_window->update();
    } else if (!moving && m_frames) {
        disconnect(m_frames);
        m_frames = {};
    }
    // A still is one frame, so it can afford the shadows whatever the computer.
    double const shadows = m_detail == Detail::Full || (m_detail == Detail::Stills && !moving) || m_reducedMotion ? 1 : moving ? m_shadows : 0;
    if (shadows != m_shadows) {
        m_shadows = shadows;
        changed();
        emit shadowsChanged();
    }
    bool const simpler = moving && m_detail >= Detail::SimplerWhileMoving;
    if (simpler != m_simpler) {
        m_simpler = simpler;
        changed();
    }
    if (state != m_state) {
        m_state = state;
        emit stateChanged();
    }
}

// ms from one refresh of the screen to the next.
double RibbonItem::framePeriod() const
{
    double const hz = m_assumedRefresh > 0 ? m_assumedRefresh : m_window && m_window->screen() ? m_window->screen()->refreshRate() : 0;
    return 1000.0 / (hz >= 10 ? hz : 60); // some screens don't say
}

void RibbonItem::tick()
{
    ++m_ticks;
    if (m_clockByHand) {
        m_window->update();
        return;
    }
    qint64 const now = m_clock.nsecsElapsed();
    double const passed = m_lastFrame ? (now - m_lastFrame) / 1e6 : 0;
    bool const first = m_lastFrame == 0;
    m_lastFrame = now;
    double const period = framePeriod();
    if (first) {
        advance(period);
        return;
    }
    if (m_real > m_judgedFrom || m_judgedFrom == 0)
        noteFrameTime(passed);
    // Whole screen refreshes, not the moment this happened to run, or the ribbon would shiver.
    m_real += std::min(passed, 100.0);
    double const step = std::max(0.0, std::round((m_real - m_shown) / period) * period);
    m_shown += step;
    if (step > 0)
        advance(step);
    else
        m_window->update();
    if (m_real > 500)
        m_judgedFrom = 0;
}

void RibbonItem::advance(double ms)
{
    if (!m_track || !m_motion.isMoving() || m_show)
        return;
    m_motion.advance(*m_track, ms);
    if (m_detail != Detail::Full && m_shadows > 0 && m_motion.isMoving()) {
        m_shadows = std::max(0.0, m_shadows - ms / ShadowFadeMs);
        emit shadowsChanged();
    }
    changed();
    if (m_window)
        m_window->update();
    refresh();
    if (m_motion.hasLanded())
        emit landed();
}

void RibbonItem::noteFrameTime(double ms)
{
    m_late.push_back(ms > std::max(LateMs, LatePeriods * framePeriod()));
    if (m_late.size() > LateWindow)
        m_late.pop_front();
    if (m_detail == Detail::Stills || std::ranges::count(m_late, true) < LateLimit)
        return;
    m_late.clear();
    setDetail(static_cast<Detail>(static_cast<int>(m_detail) + 1));
}

void RibbonItem::setDetail(Detail detail)
{
    if (detail == m_detail)
        return;
    m_detail = detail;
    if (m_track)
        m_motion.stopDrift(*m_track); // the run itself is finished, even when the next steps will be stills
    refresh();
    emit detailChanged();
}

// ---- looks ---------------------------------------------------------------------------------------

void RibbonItem::changed()
{
    ++m_revision;
    emit moved();
    if (m_graphics == Graphics::None)
        requestStill();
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
void RibbonItem::setShadowStrength(double strength)
{
    if (std::exchange(m_look.shadowStrength, strength) != strength)
        emit lookChanged();
}
void RibbonItem::setMarkDim(double dim)
{
    if (std::exchange(m_look.markDim, dim) != dim)
        emit lookChanged();
}
void RibbonItem::setReducedMotion(bool reduced)
{
    if (m_reducedMotion == reduced)
        return;
    m_reducedMotion = reduced;
    emit reducedMotionChanged();
    emit detailChanged();
    refresh();
}

void RibbonItem::assumeGraphics(Graphics graphics)
{
    if (m_graphics == graphics)
        return;
    m_graphics = graphics;
    update(); // take the still picture away, or show it
    emit graphicsChanged();
    emit detailChanged();
    refresh();
    changed();
}

RibbonMesh const& RibbonItem::mesh()
{
    if (m_meshRevision != m_revision && m_track) {
        m_mesh.build(*m_track, m_motion, m_shadows > 0, m_simpler ? RibbonMesh::SimpleSections : RibbonMesh::Sections);
        m_meshRevision = m_revision;
    }
    return m_mesh;
}

// ---- without a graphics card: one picture per step, drawn on a worker thread -----------------------

void RibbonItem::requestStill()
{
    if (!m_track || m_motion.step() == RibbonTrack::Ending || size().isEmpty())
        return;
    if (m_stillRunning) {
        m_stillAgain = true;
        return;
    }
    m_stillRunning = true;
    double const ratio = std::min(2.0, m_window ? m_window->effectiveDevicePixelRatio() : 1.0);
    inBackground<QImage>(
        this,
        [track = m_track, step = m_motion.step(), look = m_look, ratio] {
            RibbonMotion motion;
            motion.jump(*track, step);
            RibbonMesh mesh;
            mesh.build(*track, motion, true);
            QSizeF const window = track->layout().window;
            return ribbonStill(mesh, look, window, (window * ratio).toSize());
        },
        [this](QImage image) {
            m_stillRunning = false;
            m_still = std::move(image);
            m_stillDirty = true;
            update();
            if (std::exchange(m_stillAgain, false))
                requestStill();
        });
}

QSGNode* RibbonItem::updatePaintNode(QSGNode* old, UpdatePaintNodeData*)
{
    if (m_graphics == Graphics::Unknown && window()) {
        Graphics const found = readGraphics(window());
        QMetaObject::invokeMethod(this, [this, found] {
            if (m_graphics == Graphics::Unknown)
                assumeGraphics(found);
        }, Qt::QueuedConnection);
    }
    if (m_graphics != Graphics::None || m_still.isNull() || m_motion.step() == RibbonTrack::Ending || !window()) {
        delete old;
        m_stillDirty = true;
        return nullptr;
    }
    auto* node = static_cast<QSGImageNode*>(old);
    if (!node) {
        node = window()->createImageNode();
        node->setOwnsTexture(true);
        m_stillDirty = true;
    }
    if (std::exchange(m_stillDirty, false))
        node->setTexture(window()->createTextureFromImage(m_still, QQuickWindow::TextureHasAlphaChannel));
    node->setFiltering(QSGTexture::Linear);
    node->setRect(boundingRect());
    return node;
}

void RibbonItem::releaseResources()
{
    m_stillDirty = true;
}

}
