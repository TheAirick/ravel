#pragma once

#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QWindow>
#include <QtQmlIntegration/qqmlintegration.h>

namespace Ravel {

// Whether a window can be seen, as far as the desktop tells (RAV-305). Most desktops stop drawing a window
// on another workspace, which Qt reports as not exposed; none of them says that a window is only covered
// by others. Niri still draws it about once a second, so Qt says exposed again in between. So a window is
// out of sight once it was not exposed for a moment, and back in sight once a frame it draws is shown at
// once. Qt only notices any of this while the window draws, so one that stands still draws now and then.
class WindowSight : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QWindow* window READ window WRITE setWindow NOTIFY windowChanged)
    Q_PROPERTY(bool inSight READ inSight NOTIFY inSightChanged)

public:
    static constexpr int kAwayMs = 600; // longer than a window takes to be put away and opened again
    static constexpr int kBackMs = 400;
    static constexpr int kDrawMs = 15000;

    explicit WindowSight(QObject* parent = nullptr);

    QWindow* window() const { return m_window; }
    void setWindow(QWindow* window);
    bool inSight() const { return m_inSight; }

    bool eventFilter(QObject* watched, QEvent* event) override;

signals:
    void windowChanged();
    void inSightChanged();

private:
    void check();
    void draw();
    void setInSight(bool inSight);

    QPointer<QWindow> m_window;
    QTimer m_timer;
    QTimer m_drawTimer;
    bool m_inSight { true };
};

}
