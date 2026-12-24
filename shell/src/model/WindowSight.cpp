#include "model/WindowSight.h"

#include <QEvent>
#include <QQuickWindow>

namespace Ravel {

WindowSight::WindowSight(QObject* parent)
    : QObject(parent)
{
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, [this]() { setInSight(m_window && m_window->isExposed()); });
    m_drawTimer.setInterval(kDrawMs);
    connect(&m_drawTimer, &QTimer::timeout, this, [this]() {
        if (m_inSight && m_window && m_window->isExposed() && !m_window->isActive())
            draw();
    });
}

void WindowSight::draw()
{
    if (auto* window = qobject_cast<QQuickWindow*>(m_window.data()))
        window->update();
}

void WindowSight::setWindow(QWindow* window)
{
    if (m_window == window)
        return;
    if (m_window)
        m_window->removeEventFilter(this);
    m_window = window;
    if (m_window)
        m_window->installEventFilter(this);
    check();
    emit windowChanged();
}

bool WindowSight::eventFilter(QObject* watched, QEvent* event)
{
    // The window itself learns about an expose before its filters do, and about show and hide after.
    if (watched == m_window && (event->type() == QEvent::Expose || event->type() == QEvent::Show || event->type() == QEvent::Hide
            || event->type() == QEvent::FocusIn))
        QMetaObject::invokeMethod(this, &WindowSight::check, Qt::QueuedConnection);
    return false;
}

void WindowSight::check()
{
    if (!m_window || !m_window->isVisible())
        m_drawTimer.stop();
    else if (!m_drawTimer.isActive())
        m_drawTimer.start();
    if (!m_window || !m_window->isExposed()) {
        if (m_inSight && !m_timer.isActive())
            m_timer.start(kAwayMs);
    } else if (m_inSight || m_window->isActive()) {
        m_timer.stop();
        setInSight(true);
    } else {
        draw();
        m_timer.start(kBackMs);
    }
}

void WindowSight::setInSight(bool inSight)
{
    if (m_inSight == inSight)
        return;
    m_inSight = inSight;
    emit inSightChanged();
}

}
