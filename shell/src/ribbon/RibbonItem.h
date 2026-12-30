#pragma once

#include <atomic>

#include "ribbon/RibbonLook.h"
#include "ribbon/RibbonMesh.h"

#include <QElapsedTimer>
#include <QImage>
#include <QPointer>
#include <QQuickItem>
#include <QUrl>
#include <QtQml/qqmlregistration.h>

#include <deque>
#include <memory>

class QQuickWindow;

namespace Ravel {

// RAV-182, RAV-201: the ribbon of the welcome's ending. Holds the road and the run, keeps time, and says
// when this computer can't show it. It knows nothing about the welcome. RibbonLayer draws it; Ribbon.qml
// puts the two together.
class RibbonItem : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QRectF mark MEMBER m_mark NOTIFY inputsChanged) // where it lands
    Q_PROPERTY(QUrl icon MEMBER m_icon NOTIFY inputsChanged)
    Q_PROPERTY(QList<QColor> greys READ greys WRITE setGreys NOTIFY lookChanged)
    Q_PROPERTY(QColor shadowColor READ shadowColor WRITE setShadowColor NOTIFY lookChanged)
    Q_PROPERTY(double markDim READ markDim WRITE setMarkDim NOTIFY lookChanged)
    Q_PROPERTY(bool ready READ isReady NOTIFY readyChanged)
    Q_PROPERTY(bool running READ isRunning NOTIFY runningChanged)
    Q_PROPERTY(Graphics graphics READ graphics NOTIFY graphicsChanged)

public:
    enum class Graphics { Unknown, Card, None }; // None: the processor would have to draw every frame
    Q_ENUM(Graphics)

    explicit RibbonItem(QQuickItem* parent = nullptr);
    ~RibbonItem() override;

    // Sets off. When the road isn't there yet, as soon as it is.
    Q_INVOKABLE void run();
    // Back to waiting outside the window, at any moment.
    Q_INVOKABLE void stop();

    QList<QColor> greys() const { return m_look.greys; }
    void setGreys(QList<QColor> const& greys);
    QColor shadowColor() const { return m_look.shadow; }
    void setShadowColor(QColor const& color);
    double markDim() const { return m_look.markDim; }
    void setMarkDim(double dim);

    bool isReady() const { return m_track && graphics() != Graphics::Unknown; }
    bool isRunning() const { return m_running; }
    Graphics graphics() const { return m_graphics.load(std::memory_order_acquire); }

    // For RibbonLayer, on the render thread while the GUI thread waits.
    std::shared_ptr<RibbonTrack const> const& track() const { return m_track; }
    RibbonMesh const& mesh();
    RibbonLook const& look() const { return m_look; }
    QImage const& markImage() const { return m_markImage; }

    // For tests only.
    RibbonMotion const& motion() const { return m_motion; }
    void setClockByHand(bool byHand) { m_clockByHand = byHand; }
    void step(double ms) { advance(ms); }
    void noteFrameTime(double ms);
    void assumeGraphics(Graphics graphics);
    void assumeRefresh(double hz) { m_assumedRefresh = hz; }

signals:
    void inputsChanged();
    void lookChanged();
    void readyChanged();
    void runningChanged();
    void graphicsChanged();
    void moved();      // there is a new frame to draw
    void landed();     // the ribbon has become the icon
    void tooSlow();    // this computer can't keep up; whoever asked for the run ends it another way
    void outOfSight(); // the window was covered, hidden or put away during the run

protected:
    void componentComplete() override;
    void itemChange(ItemChange change, ItemChangeData const& data) override;
    void geometryChange(QRectF const& now, QRectF const& before) override;
    QSGNode* updatePaintNode(QSGNode* old, UpdatePaintNodeData*) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void watch(QQuickWindow* window);
    void inputsMayHaveChanged();
    void startJob();
    void setOff();
    void setRunning(bool running);
    void tick();
    void advance(double ms);
    void changed();
    double framePeriod() const;

    QRectF m_mark;
    QUrl m_icon;
    RibbonLook m_look;

    std::shared_ptr<RibbonTrack const> m_track;
    QImage m_markImage;
    RibbonMotion m_motion;
    RibbonMesh m_mesh;
    quint64 m_revision { 1 }, m_meshRevision { 0 };
    bool m_inputsQueued { false }, m_jobRunning { false }, m_jobAgain { false };

    QPointer<QQuickWindow> m_window;
    QMetaObject::Connection m_frames;
    std::atomic<Graphics> m_graphics { Graphics::Unknown };
    bool m_running { false }, m_waiting { false }, m_clockByHand { false };

    QElapsedTimer m_clock;
    qint64 m_lastFrame { 0 };
    double m_real { 0 }, m_shown { 0 }, m_assumedRefresh { 0 };
    std::deque<bool> m_late;
};

}
