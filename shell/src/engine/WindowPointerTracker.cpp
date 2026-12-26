#include "WindowPointerTracker.h"

#include <QCoreApplication>
#include <QEvent>
#include <QHoverEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QQuickItem>
#include <QQuickWindow>

namespace Ravel {

WindowPointerTracker::WindowPointerTracker(QObject* parent)
    : QObject(parent)
{
}

WindowPointerTracker::~WindowPointerTracker()
{
    if (m_appFilterInstalled) {
        if (auto* app = QCoreApplication::instance())
            app->removeEventFilter(this);
        m_appFilterInstalled = false;
    }
    if (m_targetWindow)
        m_targetWindow->removeEventFilter(this);
}

void WindowPointerTracker::syncAppFilter()
{
    bool const want = m_trackKeyRepeat && m_enabled && !m_targetWindow.isNull();
    if (want == m_appFilterInstalled)
        return;
    auto* app = QCoreApplication::instance();
    if (!app) {
        m_appFilterInstalled = false;
        return;
    }
    if (want)
        app->installEventFilter(this);
    else
        app->removeEventFilter(this);
    m_appFilterInstalled = want;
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
    m_lastKeyAutoRepeat = false;
    setHoveredInternal(false);
    syncAppFilter();
    emit targetWindowChanged();
}

void WindowPointerTracker::setEnabled(bool enabled)
{
    if (m_enabled == enabled)
        return;
    m_enabled = enabled;
    if (!m_enabled) {
        m_lastKeyAutoRepeat = false;
        setHoveredInternal(false);
    }
    syncAppFilter();
    emit enabledChanged();
}

void WindowPointerTracker::setTrackKeyRepeat(bool track)
{
    if (m_trackKeyRepeat == track)
        return;
    m_trackKeyRepeat = track;
    if (!m_trackKeyRepeat)
        m_lastKeyAutoRepeat = false;
    syncAppFilter();
    emit trackKeyRepeatChanged();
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
    if (!m_enabled || !event || !m_targetWindow)
        return false;

    if (m_trackKeyRepeat) {
        QEvent::Type const t = event->type();
        if (t == QEvent::KeyPress || t == QEvent::ShortcutOverride || t == QEvent::KeyRelease) {
            bool matchesWindow = (watched == m_targetWindow);
            if (!matchesWindow) {
                if (auto const* item = qobject_cast<QQuickItem const*>(watched))
                    matchesWindow = (item->window() == m_targetWindow);
            }
            if (matchesWindow) {
                auto const* ke = static_cast<QKeyEvent const*>(event);
                if (t == QEvent::KeyRelease) {
                    if (!ke->isAutoRepeat())
                        m_lastKeyAutoRepeat = false;
                } else {
                    m_lastKeyAutoRepeat = ke->isAutoRepeat();
                }
            }
        }
    }

    if (watched != m_targetWindow)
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
    case QEvent::KeyPress: {
        auto const* key = static_cast<QKeyEvent const*>(event);
        emit keyPressed(key->key(), key->modifiers().toInt());
        break;
    }
    default:
        break;
    }

    // Always return false: never consume or block events destined for QML / RavelWebViewItem.
    return false;
}

}
