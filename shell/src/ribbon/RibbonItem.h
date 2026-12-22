#pragma once

#include "ribbon/RibbonMesh.h"
#include "ribbon/RibbonStill.h"

#include <QElapsedTimer>
#include <QImage>
#include <QPointer>
#include <QQuickItem>
#include <QUrl>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include <deque>
#include <memory>
#include <optional>

namespace Ravel {

// RAV-201: the welcome ribbon. Holds the track and the motion, keeps time, and decides how much this
// computer can draw. It knows nothing about the welcome's words or steps beyond their number, and the
// tracks come in as data (WelcomeTracks.js). RibbonLayer draws it; Ribbon.qml puts the two together.
class RibbonItem : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT
    // Where it travels.
    Q_PROPERTY(QVariantList figures MEMBER m_figures NOTIFY inputsChanged)
    Q_PROPERTY(double halfWidth MEMBER m_halfWidth NOTIFY inputsChanged)
    Q_PROPERTY(double gap MEMBER m_gap NOTIFY inputsChanged)
    Q_PROPERTY(double endingSoft MEMBER m_endingSoft NOTIFY inputsChanged)
    Q_PROPERTY(QRectF mark MEMBER m_mark NOTIFY inputsChanged)
    // What it looks like.
    Q_PROPERTY(QList<QColor> greys READ greys WRITE setGreys NOTIFY lookChanged)
    Q_PROPERTY(QColor shadowColor READ shadowColor WRITE setShadowColor NOTIFY lookChanged)
    Q_PROPERTY(double shadowStrength READ shadowStrength WRITE setShadowStrength NOTIFY lookChanged)
    Q_PROPERTY(double markDim READ markDim WRITE setMarkDim NOTIFY lookChanged)
    Q_PROPERTY(QUrl icon MEMBER m_icon NOTIFY inputsChanged)
    Q_PROPERTY(bool reducedMotion READ reducedMotion WRITE setReducedMotion NOTIFY reducedMotionChanged)
    // How it is doing.
    Q_PROPERTY(int step READ step NOTIFY stepChanged)
    Q_PROPERTY(State state READ state NOTIFY stateChanged)
    Q_PROPERTY(Graphics graphics READ graphics NOTIFY graphicsChanged)
    Q_PROPERTY(Detail detail READ detail NOTIFY detailChanged)
    Q_PROPERTY(bool stillsOnly READ stillsOnly NOTIFY detailChanged)
    Q_PROPERTY(double shadows READ shadows NOTIFY shadowsChanged)

public:
    enum class State { Waiting, Still, Moving, Drifting };
    Q_ENUM(State)
    enum class Graphics { Unknown, Card, None }; // None: the processor would have to draw every frame
    Q_ENUM(Graphics)
    // What is given up when frames run late, in this order.
    enum class Detail { Full, NoDriftOrShadows, SimplerWhileMoving, Stills };
    Q_ENUM(Detail)

    explicit RibbonItem(QQuickItem* parent = nullptr);
    ~RibbonItem() override;

    // Travels in from outside the window to the first step.
    Q_INVOKABLE void enter();
    // Travels to a step, from wherever it is; the last one (5) is the run into the icon.
    Q_INVOKABLE void goTo(int step, bool quick = false);
    // At rest on a step at once.
    Q_INVOKABLE void showAt(int step);
    // Stops where the present step rests.
    Q_INVOKABLE void settle();

    QList<QColor> greys() const { return m_look.greys; }
    void setGreys(QList<QColor> const& greys);
    QColor shadowColor() const { return m_look.shadow; }
    void setShadowColor(QColor const& color);
    double shadowStrength() const { return m_look.shadowStrength; }
    void setShadowStrength(double strength);
    double markDim() const { return m_look.markDim; }
    void setMarkDim(double dim);
    bool reducedMotion() const { return m_reducedMotion; }
    void setReducedMotion(bool reduced);

    int step() const { return m_show.value_or(m_motion.step()); }
    State state() const { return m_state; }
    Graphics graphics() const { return m_graphics; }
    Detail detail() const { return m_detail; }
    bool stillsOnly() const { return m_reducedMotion || m_graphics == Graphics::None || m_detail == Detail::Stills; }
    double shadows() const { return m_shadows; }
    bool simpler() const { return m_simpler; } // fewer pieces, so bends are a little less exact

    // For RibbonLayer, on the render thread while the GUI thread waits.
    std::shared_ptr<RibbonTrack const> const& track() const { return m_track; }
    RibbonMesh const& mesh();
    RibbonLook const& look() const { return m_look; }
    QImage const& markImage() const { return m_markImage; }
    QRectF markRect() const { return m_track ? m_track->layout().mark : QRectF(); }

    // For tests and the test screen only.
    RibbonMotion const& motion() const { return m_motion; }
    void setClockByHand(bool byHand) { m_clockByHand = byHand; }
    void step(double ms) { advance(ms); }
    void noteFrameTime(double ms);
    void assumeGraphics(Graphics graphics);
    void assumeDetail(Detail detail) { m_late.clear(); setDetail(detail); }
    void assumeRefresh(double hz) { m_assumedRefresh = hz; }
    void assumeScale(double scale) { m_assumedScale = scale; inputsMayHaveChanged(); }
    bool isBusy() const { return m_jobRunning || m_stillRunning; }
    bool hasStillPicture() const { return !m_still.isNull(); }
    double trackMs() const { return m_trackMs; }
    quint64 ticks() const { return m_ticks; }

signals:
    void inputsChanged();
    void lookChanged();
    void reducedMotionChanged();
    void stepChanged();
    void stateChanged();
    void graphicsChanged();
    void detailChanged();
    void shadowsChanged();
    void moved();  // there is a new frame to draw
    void landed(); // the ribbon has become the icon

protected:
    void componentComplete() override;
    void itemChange(ItemChange change, ItemChangeData const& data) override;
    void geometryChange(QRectF const& now, QRectF const& before) override;
    QSGNode* updatePaintNode(QSGNode* old, UpdatePaintNodeData*) override;
    void releaseResources() override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct Job;
    void watch(QQuickWindow* window);
    void inputsMayHaveChanged();
    void startJob();
    void adopt(std::shared_ptr<RibbonTrack const> track, QImage mark, double ms);
    void go(int step, double ms);
    void place(int step);
    void requestStill();
    void tick();
    void advance(double ms);
    void changed();
    void setDetail(Detail detail);
    void refresh();
    RibbonLayout readLayout() const;
    bool canBeSeen() const;
    double framePeriod() const;

    QVariantList m_figures;
    double m_halfWidth { 24 }, m_gap { 52 }, m_endingSoft { 30 };
    QRectF m_mark;
    QUrl m_icon;
    RibbonLook m_look;
    bool m_reducedMotion { false };

    std::shared_ptr<RibbonTrack const> m_track;
    RibbonMotion m_motion;
    RibbonMesh m_mesh;
    quint64 m_revision { 1 }, m_meshRevision { 0 }, m_ticks { 0 };
    QImage m_markImage;

    QPointer<QQuickWindow> m_window;
    QMetaObject::Connection m_frames;
    State m_state { State::Waiting };
    Graphics m_graphics { Graphics::Unknown };
    Detail m_detail { Detail::Full };
    double m_shadows { 1 };
    bool m_simpler { false };

    bool m_inputsQueued { false }, m_jobRunning { false }, m_jobAgain { false };
    std::optional<int> m_from;                       // the short way to the R, when setup is skipped
    std::optional<std::pair<int, double>> m_waiting; // where to go once the track is ready
    std::optional<int> m_show;                       // the step to be at rest on once the track is ready
    bool m_enterWaiting { false };
    double m_trackMs { 0 }, m_assumedScale { 0 }, m_assumedRefresh { 0 };

    QImage m_still;
    bool m_stillRunning { false }, m_stillAgain { false }, m_stillDirty { false };

    QElapsedTimer m_clock;
    qint64 m_lastFrame { 0 };
    double m_real { 0 }, m_shown { 0 };
    bool m_clockByHand { false };
    std::deque<bool> m_late;
    double m_judgedFrom { 500 }; // ms of motion before late frames count: starting up is slow anywhere
};

}
