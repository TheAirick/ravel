#include "WindowPointerTracker.h"

#include <QEvent>
#include <QHoverEvent>
#include <QMouseEvent>

namespace Ravel {

WindowPointerTracker::WindowPointerTracker(QObject* parent)
    : QObject(parent)
{
}

WindowPointerTracker::~WindowPointerTracker()
{
    if (m_targetWindow)
        m_targetWindow->removeEventFilter(this);
}

void WindowPointerTracker::setTargetWindow(QWindow* window)
{
    if (m_targetWindow == window)
        return;
    if (m_targetWindow)
        m_targetWindow->removeEventFilter(this);
    m_targetWindow = window;
    if (m_targetWindow)
        m_targetWindow->installEventFilter(this);
    setHoveredInternal(false);
    emit targetWindowChanged();
}

void WindowPointerTracker::setEnabled(bool enabled)
{
    if (m_enabled == enabled)
        return;
    m_enabled = enabled;
    if (!m_enabled)
        setHoveredInternal(false);
    emit enabledChanged();
}

void WindowPointerTracker::updatePosition(qreal x, qreal y)
{
    bool const changed = (m_pointerX != x || m_pointerY != y);
    m_pointerX = x;
    m_pointerY = y;
    setHoveredInternal(true);
    if (changed)
        emit pointerChanged();
    emit pointerMoved(x, y);
}

void WindowPointerTracker::setHoveredInternal(bool hovered)
{
    if (m_hovered == hovered)
        return;
    m_hovered = hovered;
    emit hoveredChanged();
}

bool WindowPointerTracker::eventFilter(QObject* watched, QEvent* event)
{
    if (!m_enabled || watched != m_targetWindow || !event)
        return false;

    switch (event->type()) {
    case QEvent::MouseMove: {
        auto const* me = static_cast<QMouseEvent const*>(event);
        updatePosition(me->position().x(), me->position().y());
        break;
    }
    case QEvent::HoverEnter:
    case QEvent::HoverMove: {
        auto const* he = static_cast<QHoverEvent const*>(event);
        updatePosition(he->position().x(), he->position().y());
        break;
    }
    case QEvent::Leave:
    case QEvent::HoverLeave:
        setHoveredInternal(false);
        break;
    case QEvent::KeyPress:
        emit keyPressed();
        break;
    default:
        break;
    }

    // Always return false: never consume or block events destined for QML / RavelWebViewItem.
    return false;
}

}
