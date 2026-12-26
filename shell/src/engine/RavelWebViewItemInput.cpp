#include "RavelWebViewItem.h"

#include "RavelPageView.h"
#include "RavelWebViewItemInternal.h"
#include "StringUtils.h"
#include "WheelInput.h"
#include "config/RavelConfig.h"
#include "model/TabManager.h"
#include "vim/VimHintController.h"

#include <LibGfx/Cursor.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebCommon/UIEvents/KeyCode.h>
#include <LibWebCommon/UIEvents/MouseButton.h>

#include <QGuiApplication>
#include <QHoverEvent>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QQuickWindow>
#include <QStyleHints>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <iostream>
#ifdef RAVEL_SCROLL_BENCH
#include <iomanip>
#endif

namespace Ravel {

// Mouse, wheel, keyboard and text input, vim keys, and the mouse cursor.

using namespace RavelWebViewItemInternal;

namespace {

Web::UIEvents::MouseButton to_web_mouse_button(Qt::MouseButton button)
{
    switch (button) {
    case Qt::LeftButton:
        return Web::UIEvents::MouseButton::Primary;
    case Qt::RightButton:
        return Web::UIEvents::MouseButton::Secondary;
    case Qt::MiddleButton:
        return Web::UIEvents::MouseButton::Middle;
    case Qt::BackButton:
        return Web::UIEvents::MouseButton::Backward;
    case Qt::ForwardButton:
        return Web::UIEvents::MouseButton::Forward;
    default:
        return Web::UIEvents::MouseButton::None;
    }
}

Web::UIEvents::MouseButton to_web_mouse_buttons(Qt::MouseButtons buttons)
{
    auto result = Web::UIEvents::MouseButton::None;
    if (buttons.testFlag(Qt::LeftButton))
        result |= Web::UIEvents::MouseButton::Primary;
    if (buttons.testFlag(Qt::RightButton))
        result |= Web::UIEvents::MouseButton::Secondary;
    if (buttons.testFlag(Qt::MiddleButton))
        result |= Web::UIEvents::MouseButton::Middle;
    if (buttons.testFlag(Qt::BackButton))
        result |= Web::UIEvents::MouseButton::Backward;
    if (buttons.testFlag(Qt::ForwardButton))
        result |= Web::UIEvents::MouseButton::Forward;
    return result;
}

Web::UIEvents::KeyModifier to_web_modifiers(Qt::KeyboardModifiers modifiers)
{
    auto result = Web::UIEvents::KeyModifier::Mod_None;
    if (modifiers.testFlag(Qt::AltModifier))
        result |= Web::UIEvents::KeyModifier::Mod_Alt;
    if (modifiers.testFlag(Qt::ShiftModifier))
        result |= Web::UIEvents::KeyModifier::Mod_Shift;
    if (modifiers.testFlag(Qt::ControlModifier))
        result |= Web::UIEvents::KeyModifier::Mod_Ctrl;
    if (modifiers.testFlag(Qt::MetaModifier))
        result |= Web::UIEvents::KeyModifier::Mod_Super;
    if (modifiers.testFlag(Qt::KeypadModifier))
        result |= Web::UIEvents::KeyModifier::Mod_Keypad;
    return result;
}

Web::UIEvents::KeyCode to_web_keycode(QKeyEvent const& event)
{
    struct Mapping {
        Qt::Key qt_key;
        Web::UIEvents::KeyCode web_key;
    };

    static constexpr Mapping mappings[] = {
        { Qt::Key_0, Web::UIEvents::Key_0 },
        { Qt::Key_1, Web::UIEvents::Key_1 },
        { Qt::Key_2, Web::UIEvents::Key_2 },
        { Qt::Key_3, Web::UIEvents::Key_3 },
        { Qt::Key_4, Web::UIEvents::Key_4 },
        { Qt::Key_5, Web::UIEvents::Key_5 },
        { Qt::Key_6, Web::UIEvents::Key_6 },
        { Qt::Key_7, Web::UIEvents::Key_7 },
        { Qt::Key_8, Web::UIEvents::Key_8 },
        { Qt::Key_9, Web::UIEvents::Key_9 },
        { Qt::Key_A, Web::UIEvents::Key_A },
        { Qt::Key_Alt, Web::UIEvents::Key_LeftAlt },
        { Qt::Key_Ampersand, Web::UIEvents::Key_Ampersand },
        { Qt::Key_Apostrophe, Web::UIEvents::Key_Apostrophe },
        { Qt::Key_AsciiCircum, Web::UIEvents::Key_Circumflex },
        { Qt::Key_AsciiTilde, Web::UIEvents::Key_Tilde },
        { Qt::Key_Asterisk, Web::UIEvents::Key_Asterisk },
        { Qt::Key_At, Web::UIEvents::Key_AtSign },
        { Qt::Key_B, Web::UIEvents::Key_B },
        { Qt::Key_Backslash, Web::UIEvents::Key_Backslash },
        { Qt::Key_Backspace, Web::UIEvents::Key_Backspace },
        { Qt::Key_Bar, Web::UIEvents::Key_Pipe },
        { Qt::Key_BraceLeft, Web::UIEvents::Key_LeftBrace },
        { Qt::Key_BraceRight, Web::UIEvents::Key_RightBrace },
        { Qt::Key_BracketLeft, Web::UIEvents::Key_LeftBracket },
        { Qt::Key_BracketRight, Web::UIEvents::Key_RightBracket },
        { Qt::Key_C, Web::UIEvents::Key_C },
        { Qt::Key_CapsLock, Web::UIEvents::Key_CapsLock },
        { Qt::Key_Colon, Web::UIEvents::Key_Colon },
        { Qt::Key_Comma, Web::UIEvents::Key_Comma },
        { Qt::Key_Control, Web::UIEvents::Key_LeftControl },
        { Qt::Key_D, Web::UIEvents::Key_D },
        { Qt::Key_Delete, Web::UIEvents::Key_Delete },
        { Qt::Key_Dollar, Web::UIEvents::Key_Dollar },
        { Qt::Key_Down, Web::UIEvents::Key_Down },
        { Qt::Key_E, Web::UIEvents::Key_E },
        { Qt::Key_End, Web::UIEvents::Key_End },
        { Qt::Key_Equal, Web::UIEvents::Key_Equal },
        { Qt::Key_Enter, Web::UIEvents::Key_Return },
        { Qt::Key_Escape, Web::UIEvents::Key_Escape },
        { Qt::Key_Exclam, Web::UIEvents::Key_ExclamationPoint },
        { Qt::Key_F, Web::UIEvents::Key_F },
        { Qt::Key_F1, Web::UIEvents::Key_F1 },
        { Qt::Key_F2, Web::UIEvents::Key_F2 },
        { Qt::Key_F3, Web::UIEvents::Key_F3 },
        { Qt::Key_F4, Web::UIEvents::Key_F4 },
        { Qt::Key_F5, Web::UIEvents::Key_F5 },
        { Qt::Key_F6, Web::UIEvents::Key_F6 },
        { Qt::Key_F7, Web::UIEvents::Key_F7 },
        { Qt::Key_F8, Web::UIEvents::Key_F8 },
        { Qt::Key_F9, Web::UIEvents::Key_F9 },
        { Qt::Key_F10, Web::UIEvents::Key_F10 },
        { Qt::Key_F11, Web::UIEvents::Key_F11 },
        { Qt::Key_F12, Web::UIEvents::Key_F12 },
        { Qt::Key_G, Web::UIEvents::Key_G },
        { Qt::Key_Greater, Web::UIEvents::Key_GreaterThan },
        { Qt::Key_H, Web::UIEvents::Key_H },
        { Qt::Key_Home, Web::UIEvents::Key_Home },
        { Qt::Key_I, Web::UIEvents::Key_I },
        { Qt::Key_Insert, Web::UIEvents::Key_Insert },
        { Qt::Key_J, Web::UIEvents::Key_J },
        { Qt::Key_K, Web::UIEvents::Key_K },
        { Qt::Key_L, Web::UIEvents::Key_L },
        { Qt::Key_Left, Web::UIEvents::Key_Left },
        { Qt::Key_Less, Web::UIEvents::Key_LessThan },
        { Qt::Key_M, Web::UIEvents::Key_M },
        { Qt::Key_Menu, Web::UIEvents::Key_Menu },
        { Qt::Key_Meta, Web::UIEvents::Key_LeftSuper },
        { Qt::Key_Minus, Web::UIEvents::Key_Minus },
        { Qt::Key_N, Web::UIEvents::Key_N },
        { Qt::Key_NumberSign, Web::UIEvents::Key_Hashtag },
        { Qt::Key_NumLock, Web::UIEvents::Key_NumLock },
        { Qt::Key_O, Web::UIEvents::Key_O },
        { Qt::Key_P, Web::UIEvents::Key_P },
        { Qt::Key_PageDown, Web::UIEvents::Key_PageDown },
        { Qt::Key_PageUp, Web::UIEvents::Key_PageUp },
        { Qt::Key_ParenLeft, Web::UIEvents::Key_LeftParen },
        { Qt::Key_ParenRight, Web::UIEvents::Key_RightParen },
        { Qt::Key_Percent, Web::UIEvents::Key_Percent },
        { Qt::Key_Period, Web::UIEvents::Key_Period },
        { Qt::Key_Plus, Web::UIEvents::Key_Plus },
        { Qt::Key_Print, Web::UIEvents::Key_PrintScreen },
        { Qt::Key_Q, Web::UIEvents::Key_Q },
        { Qt::Key_Question, Web::UIEvents::Key_QuestionMark },
        { Qt::Key_QuoteDbl, Web::UIEvents::Key_DoubleQuote },
        { Qt::Key_QuoteLeft, Web::UIEvents::Key_Backtick },
        { Qt::Key_R, Web::UIEvents::Key_R },
        { Qt::Key_Return, Web::UIEvents::Key_Return },
        { Qt::Key_Right, Web::UIEvents::Key_Right },
        { Qt::Key_S, Web::UIEvents::Key_S },
        { Qt::Key_ScrollLock, Web::UIEvents::Key_ScrollLock },
        { Qt::Key_Semicolon, Web::UIEvents::Key_Semicolon },
        { Qt::Key_Shift, Web::UIEvents::Key_LeftShift },
        { Qt::Key_Slash, Web::UIEvents::Key_Slash },
        { Qt::Key_Space, Web::UIEvents::Key_Space },
        { Qt::Key_Super_L, Web::UIEvents::Key_LeftSuper },
        { Qt::Key_Super_R, Web::UIEvents::Key_RightSuper },
        { Qt::Key_SysReq, Web::UIEvents::Key_SysRq },
        { Qt::Key_T, Web::UIEvents::Key_T },
        { Qt::Key_Tab, Web::UIEvents::Key_Tab },
        { Qt::Key_U, Web::UIEvents::Key_U },
        { Qt::Key_Underscore, Web::UIEvents::Key_Underscore },
        { Qt::Key_Up, Web::UIEvents::Key_Up },
        { Qt::Key_V, Web::UIEvents::Key_V },
        { Qt::Key_W, Web::UIEvents::Key_W },
        { Qt::Key_X, Web::UIEvents::Key_X },
        { Qt::Key_Y, Web::UIEvents::Key_Y },
        { Qt::Key_Z, Web::UIEvents::Key_Z },
    };

    for (auto const& mapping : mappings) {
        if (event.key() == mapping.qt_key)
            return mapping.web_key;
    }
    return Web::UIEvents::Key_Invalid;
}

}

void RavelWebViewItem::sendAgentPointerClickCss(qreal cssX, qreal cssY)
{
    if (!m_pageView)
        return;
    m_lastLinkGestureTimer.invalidate(); // what follows isn't the person's doing
    notePagePress(Web::UIEvents::MouseButton::Primary, Qt::NoModifier);
    notePageRelease(Web::UIEvents::MouseButton::Primary, Qt::NoModifier);
    double const dpr = m_pageView->device_pixel_ratio() > 0.0 ? m_pageView->device_pixel_ratio() : 1.0;
    double const zoom = m_zoomLevel > 0.0 ? m_zoomLevel : 1.0;
    double const scale = dpr * zoom;
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(cssX * scale)),
        static_cast<int>(std::lround(cssY * scale)),
    };
    auto const webButton = to_web_mouse_button(Qt::LeftButton);
    auto const webModifiers = to_web_modifiers(Qt::NoModifier);
    // Omit a preceding MouseMove so a hostile page mousemove listener cannot slide a
    // cross-origin iframe under the target between move and press.
    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseDown,
        pos,
        pos,
        webButton,
        webButton,
        webModifiers,
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        1,
        nullptr,
    });
    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseUp,
        pos,
        pos,
        webButton,
        Web::UIEvents::MouseButton::None,
        webModifiers,
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        1,
        nullptr,
    });
}

void RavelWebViewItem::syncSystemFocus()
{
    if (!m_pageView)
        return;
    bool const winActive = !window() || window()->isActive();
    m_pageView->set_has_system_focus(hasActiveFocus() && winActive);
}

void RavelWebViewItem::sendSyntheticClickForTesting(
    qreal logicalX,
    qreal logicalY,
    Qt::MouseButton button,
    Qt::KeyboardModifiers modifiers)
{
    if (!m_pageView)
        return;
    m_lastMouseModifiers = modifiers;
    notePagePress(to_web_mouse_button(button), modifiers);
    notePageRelease(to_web_mouse_button(button), modifiers);
    m_lastMouseButton = button;
    m_lastMouseEventTimer.start();
    if (button == Qt::LeftButton && !(modifiers & (Qt::ControlModifier | Qt::ShiftModifier)))
        m_lastLinkGestureTimer.start();
    else
        m_lastLinkGestureTimer.invalidate();
    auto const webButton = to_web_mouse_button(button);
    auto const webModifiers = to_web_modifiers(modifiers);
    m_pageView->set_has_system_focus(true);
    double const dpr = m_pageView->device_pixel_ratio();
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(logicalX * dpr)),
        static_cast<int>(std::lround(logicalY * dpr)),
    };
    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseMove,
        pos,
        pos,
        Web::UIEvents::MouseButton::None,
        Web::UIEvents::MouseButton::None,
        webModifiers,
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        0,
        nullptr,
    });
    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseDown,
        pos,
        pos,
        webButton,
        webButton,
        webModifiers,
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        1,
        nullptr,
    });
    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseUp,
        pos,
        pos,
        webButton,
        Web::UIEvents::MouseButton::None,
        webModifiers,
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        1,
        nullptr,
    });
}

void RavelWebViewItem::mousePressEvent(QMouseEvent* event)
{
    // A click on the select whose box this same press just closed (SelectPopup closes on a press
    // outside it, then the press comes here) closes it, as in other browsers, instead of opening
    // it again.
    if (m_selectDropdownJustDismissed && event->button() == Qt::LeftButton
        && m_selectDropdownLastAnchor.contains(event->position())) {
        m_selectDropdownJustDismissed = false;
        m_swallowSelectAnchorRelease = true;
        forceActiveFocus(Qt::MouseFocusReason);
        event->accept();
        return;
    }
    cancelPendingVimProbe(/*replayKeys=*/false);
    clearPendingLateAutofillProbe();
    if (VimHintController::instance()->isActiveForView(this))
        VimHintController::instance()->dismiss();
    forceActiveFocus(Qt::MouseFocusReason);
    if (event->button() != Qt::NoButton) {
        disarmAgentFilePicker(0, AgentFilePickerDisarmReason::UserInput);
        m_userInteractedSinceLoadStart = true;
        emit pointerPressed();
        emit userInteracted();
        emit activateRequested();
        // RAV-57: only a left click lets the page start a download; a right or middle click could be
        // used to unlock one (a page sees those buttons too).
        if (event->button() == Qt::LeftButton)
            emit userGesture();
    }
    m_lastHoverMoveTimer.restart();
    resetHiddenCursor();
    if (!m_pageView) {
        event->ignore();
        return;
    }

    auto const button = to_web_mouse_button(event->button());
    if (button == Web::UIEvents::MouseButton::None) {
        event->ignore();
        return;
    }

    auto const* hints = QGuiApplication::styleHints();
    auto const dbl_ms = hints ? static_cast<quint64>(hints->mouseDoubleClickInterval()) : 400ull;
    auto const drag_dist = hints ? hints->startDragDistance() : 10;

    bool const sameButton = (event->button() == m_lastClickButton);
    bool const monotonic = (event->timestamp() >= m_lastClickTimestamp);
    auto const elapsed = monotonic ? (event->timestamp() - m_lastClickTimestamp) : dbl_ms;
    auto const distance = (event->position() - m_lastClickPosition).manhattanLength();
    if (m_clickCount > 0 && sameButton && elapsed < dbl_ms && distance < drag_dist) {
        ++m_clickCount;
        if (m_clickCount < 1)
            m_clickCount = 1;
    } else {
        m_clickCount = 1;
    }
    m_lastClickTimestamp = event->timestamp();
    m_lastClickPosition = event->position();
    m_lastClickButton = event->button();
    m_lastMouseModifiers = event->modifiers();
    notePagePress(button, event->modifiers());
    m_lastMouseButton = event->button();
    m_lastMouseEventTimer.start();
    if (event->button() == Qt::LeftButton && !(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)))
        m_lastLinkGestureTimer.start();
    else if (event->button() != Qt::NoButton)
        m_lastLinkGestureTimer.invalidate();
    m_mouseButtonsPressed = event->buttons() | event->button();
    setKeepMouseGrab(true);

    double const dpr = m_pageView->device_pixel_ratio();
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(event->position().x() * dpr)),
        static_cast<int>(std::lround(event->position().y() * dpr)),
    };
    Web::DevicePixelPoint const screen_pos {
        static_cast<int>(std::lround(event->globalPosition().x() * dpr)),
        static_cast<int>(std::lround(event->globalPosition().y() * dpr)),
    };

    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseDown,
        pos,
        screen_pos,
        button,
        to_web_mouse_buttons(event->buttons()),
        to_web_modifiers(event->modifiers()),
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        m_clickCount,
        nullptr,
    });
    event->accept();
}

void RavelWebViewItem::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_swallowSelectAnchorRelease && event->button() == Qt::LeftButton) {
        m_swallowSelectAnchorRelease = false;
        event->accept();
        return;
    }
    m_mouseButtonsPressed = event->buttons();
    m_lastMouseModifiers = event->modifiers();
    m_lastMouseButton = event->button();
    m_lastMouseEventTimer.start();
    if (event->button() == Qt::LeftButton && !(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)))
        m_lastLinkGestureTimer.start();
    else if (event->button() != Qt::NoButton)
        m_lastLinkGestureTimer.invalidate();
    if (m_mouseButtonsPressed == Qt::NoButton)
        setKeepMouseGrab(false);
    if (!m_pageView) {
        event->ignore();
        return;
    }

    auto const button = to_web_mouse_button(event->button());
    if (button == Web::UIEvents::MouseButton::None) {
        event->ignore();
        return;
    }

    double const dpr = m_pageView->device_pixel_ratio();
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(event->position().x() * dpr)),
        static_cast<int>(std::lround(event->position().y() * dpr)),
    };
    Web::DevicePixelPoint const screen_pos {
        static_cast<int>(std::lround(event->globalPosition().x() * dpr)),
        static_cast<int>(std::lround(event->globalPosition().y() * dpr)),
    };

    notePageRelease(button, event->modifiers());
    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseUp,
        pos,
        screen_pos,
        button,
        to_web_mouse_buttons(event->buttons()),
        to_web_modifiers(event->modifiers()),
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        m_clickCount,
        nullptr,
    });
    if (event->button() == Qt::LeftButton)
        scheduleAutofillFocusProbe();
    event->accept();
}

void RavelWebViewItem::mouseDoubleClickEvent(QMouseEvent* event)
{
    // Qt Quick already delivers mousePressEvent before mouseDoubleClickEvent,
    // so forwarding here would send a duplicate MouseDown (turning double-click into triple-click).
    event->accept();
}

void RavelWebViewItem::mouseMoveEvent(QMouseEvent* event)
{
    m_mouseButtonsPressed = event->buttons();
    if (m_mouseButtonsPressed == Qt::NoButton && keepMouseGrab())
        setKeepMouseGrab(false);
    if (!m_pageView) {
        event->ignore();
        return;
    }

    double const dpr = m_pageView->device_pixel_ratio();
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(event->position().x() * dpr)),
        static_cast<int>(std::lround(event->position().y() * dpr)),
    };
    Web::DevicePixelPoint const screen_pos {
        static_cast<int>(std::lround(event->globalPosition().x() * dpr)),
        static_cast<int>(std::lround(event->globalPosition().y() * dpr)),
    };

    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseMove,
        pos,
        screen_pos,
        Web::UIEvents::MouseButton::None,
        to_web_mouse_buttons(event->buttons()),
        to_web_modifiers(event->modifiers()),
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        event->buttons() != Qt::NoButton ? m_clickCount : 0,
        nullptr,
    });
    event->accept();
}

void RavelWebViewItem::mouseUngrabEvent()
{
    bool const hadButtons = (m_mouseButtonsPressed != Qt::NoButton);
    m_mouseButtonsPressed = Qt::NoButton;
    setKeepMouseGrab(false);
    if (hadButtons && m_pageView) {
        dropPressedPageClicks();
        m_pageView->enqueue_input_event(Web::MouseEvent {
            Web::MouseEvent::Type::MouseCancel,
            { 0, 0 },
            { 0, 0 },
            Web::UIEvents::MouseButton::None,
            Web::UIEvents::MouseButton::None,
            Web::UIEvents::KeyModifier::Mod_None,
            0,
            0,
            0,
            0,
            Web::WheelDeltaPrecision::Discrete,
            Web::ScrollGesturePhase::None,
            0,
            nullptr,
        });
    }
    QQuickItem::mouseUngrabEvent();
}

void RavelWebViewItem::hoverEnterEvent(QHoverEvent* event)
{
    m_pointerHovered = true;
    ++m_hoverEnterCountForTesting;
    m_lastHoverPosition = event->position();
    m_hasLastHoverPosition = true;
    m_lastHoverMoveTimer.restart();
    resetHiddenCursor();

    if (!m_pageView || m_mouseButtonsPressed != Qt::NoButton) {
        event->accept();
        return;
    }

    double const dpr = m_pageView->device_pixel_ratio();
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(event->position().x() * dpr)),
        static_cast<int>(std::lround(event->position().y() * dpr)),
    };
    Web::DevicePixelPoint const screen_pos {
        static_cast<int>(std::lround(event->globalPosition().x() * dpr)),
        static_cast<int>(std::lround(event->globalPosition().y() * dpr)),
    };

    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseMove,
        pos,
        screen_pos,
        Web::UIEvents::MouseButton::None,
        to_web_mouse_buttons(QGuiApplication::mouseButtons()),
        to_web_modifiers(event->modifiers()),
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        0,
        nullptr,
    });
    event->accept();
}

void RavelWebViewItem::hoverMoveEvent(QHoverEvent* event)
{
    m_pointerHovered = true;
    ++m_hoverMoveCountForTesting;
    QPointF const nextPos = event->position();
    bool const moved = !m_hasLastHoverPosition || (nextPos - m_lastHoverPosition).manhattanLength() >= 1.0;
    m_lastHoverPosition = nextPos;
    m_hasLastHoverPosition = true;
    if (moved) {
        m_lastHoverMoveTimer.restart();
        resetHiddenCursor();
    }

    if (!m_pageView || m_mouseButtonsPressed != Qt::NoButton) {
        event->accept();
        return;
    }

    double const dpr = m_pageView->device_pixel_ratio();
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(event->position().x() * dpr)),
        static_cast<int>(std::lround(event->position().y() * dpr)),
    };
    Web::DevicePixelPoint const screen_pos {
        static_cast<int>(std::lround(event->globalPosition().x() * dpr)),
        static_cast<int>(std::lround(event->globalPosition().y() * dpr)),
    };

    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseMove,
        pos,
        screen_pos,
        Web::UIEvents::MouseButton::None,
        to_web_mouse_buttons(QGuiApplication::mouseButtons()),
        to_web_modifiers(event->modifiers()),
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        0,
        nullptr,
    });
    event->accept();
}

void RavelWebViewItem::hoverLeaveEvent(QHoverEvent* event)
{
    m_pointerHovered = false;
    m_hasLastHoverPosition = false;
    ++m_hoverLeaveCountForTesting;
    resetHiddenCursor();

    if (!m_pageView) {
        event->accept();
        return;
    }

    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseLeave,
        { 0, 0 },
        { 0, 0 },
        Web::UIEvents::MouseButton::None,
        Web::UIEvents::MouseButton::None,
        to_web_modifiers(event->modifiers()),
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        0,
        nullptr,
    });
    event->accept();
}

void RavelWebViewItem::wheelEvent(QWheelEvent* event)
{
    // Scrolling the page moves the select away from its open list, so the list closes first.
    if (selectDropdownOpen())
        dismissSelectDropdown();
    if (VimHintController::instance()->isActiveForView(this))
        VimHintController::instance()->dismiss();
    if (!m_pageView) {
        event->ignore();
        return;
    }

    double const dpr = m_pageView->device_pixel_ratio();
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(event->position().x() * dpr)),
        static_cast<int>(std::lround(event->position().y() * dpr)),
    };
    Web::DevicePixelPoint const screen_pos {
        static_cast<int>(std::lround(event->globalPosition().x() * dpr)),
        static_cast<int>(std::lround(event->globalPosition().y() * dpr)),
    };

    auto* const cfg = RavelConfig::instance();
    bool const smoothScrolling = cfg ? cfg->effectiveSmoothScrolling() : true;
    bool const engineWheelStepsJump = cfg ? cfg->reducesMotion() : false;
    auto const input = compute_wheel_input(*event, smoothScrolling, engineWheelStepsJump);
    if (!input.dispatch) {
        event->accept();
        return;
    }
#ifdef RAVEL_SCROLL_BENCH
    std::cerr << "SCROLL_TRACE wheel_in " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms()
              << " dx=" << input.delta.x() << " dy=" << input.delta.y()
              << " ty=" << input.tick_120ths.y()
              << " prec=" << (input.precision == Web::WheelDeltaPrecision::Discrete ? "D" : "P")
              << " phase=" << static_cast<int>(input.phase) << '\n';
#endif
    auto const webModifiers = to_web_modifiers(event->modifiers());
    if (Web::wheel_step_zooms_the_browser(webModifiers, input.precision) && input.delta.y() != 0.0) {
        m_hasRecentCtrlWheel = true;
        m_lastCtrlWheelTimer.restart();
    }
    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseWheel,
        pos,
        screen_pos,
        Web::UIEvents::MouseButton::None,
        to_web_mouse_buttons(event->buttons()),
        webModifiers,
        input.delta.x(),
        input.delta.y(),
        input.tick_120ths.x(),
        input.tick_120ths.y(),
        input.precision,
        input.phase,
        0,
        nullptr,
    });
    event->accept();
}

namespace {

Web::KeyEvent build_web_key_event(QKeyEvent const& event, Web::KeyEvent::Type type)
{
    bool const isKeyDown = (type == Web::KeyEvent::Type::KeyDown);
    auto const modifiers = to_web_modifiers(event.modifiers());

    if (event.key() == Qt::Key_Backtab) {
        Web::KeyEvent keyEvent {};
        keyEvent.type = type;
        keyEvent.key = Web::UIEvents::KeyCode::Key_Tab;
        keyEvent.modifiers = modifiers | Web::UIEvents::Mod_Shift;
        keyEvent.code_point = '\t';
        keyEvent.repeat = event.isAutoRepeat();
        keyEvent.should_insert_text = false;
        keyEvent.physical_key = Web::UIEvents::KeyCode::Key_Tab;
        return keyEvent;
    }

    if (event.key() == Qt::Key_Return || event.key() == Qt::Key_Enter) {
        bool const hasShortcutMod = (modifiers & (Web::UIEvents::Mod_Ctrl | Web::UIEvents::Mod_Alt | Web::UIEvents::Mod_Super)) != 0;
        Web::KeyEvent keyEvent {};
        keyEvent.type = type;
        keyEvent.key = Web::UIEvents::KeyCode::Key_Return;
        keyEvent.modifiers = modifiers;
        keyEvent.code_point = '\n';
        keyEvent.repeat = event.isAutoRepeat();
        keyEvent.should_insert_text = isKeyDown && !hasShortcutMod;
        keyEvent.physical_key = Web::UIEvents::KeyCode::Key_Return;
        return keyEvent;
    }

    auto const keycode = to_web_keycode(event);
    auto const ucs4 = event.text().toUcs4();
    u32 code_point = ucs4.isEmpty() ? 0u : static_cast<u32>(ucs4.at(0));

    bool const isControlChar = (code_point < 0x20u || code_point == 0x7Fu);
    bool const hasCtrl = (modifiers & Web::UIEvents::Mod_Ctrl) != 0;
    bool const hasAlt = (modifiers & Web::UIEvents::Mod_Alt) != 0;
    bool const hasSuper = (modifiers & Web::UIEvents::Mod_Super) != 0;
    bool const hasShift = (modifiers & Web::UIEvents::Mod_Shift) != 0;
    // Allow AltGr (Ctrl+Alt producing a printable non-control character) while blocking Ctrl/Alt/Super shortcuts
    // and ASCII control characters (e.g. Qt's "\x03" for Ctrl+C, "\x16" for Ctrl+V) from inserting text.
    bool const hasShortcutMod = (hasCtrl != hasAlt) || hasSuper;
    bool const should_insert_text = isKeyDown && !isControlChar && !hasShortcutMod && code_point != 0u;

    if (isControlChar) {
        if (event.key() >= Qt::Key_A && event.key() <= Qt::Key_Z) {
            code_point = static_cast<u32>((hasShift ? 'A' : 'a') + (event.key() - Qt::Key_A));
        } else if (event.key() >= Qt::Key_0 && event.key() <= Qt::Key_9) {
            code_point = static_cast<u32>('0' + (event.key() - Qt::Key_0));
        } else if (event.key() == Qt::Key_Backspace) {
            code_point = '\b';
        } else if (event.key() == Qt::Key_Tab) {
            code_point = '\t';
        } else if (event.key() == Qt::Key_Escape) {
            code_point = 0x1Bu;
        } else {
            code_point = 0u;
        }
    }

    Web::KeyEvent keyEvent {};
    keyEvent.type = type;
    keyEvent.key = keycode;
    keyEvent.modifiers = modifiers;
    keyEvent.code_point = code_point;
    keyEvent.repeat = event.isAutoRepeat();
    keyEvent.should_insert_text = should_insert_text;
    keyEvent.physical_key = keycode;
    return keyEvent;
}

}

void RavelWebViewItem::setVimInputBlocked(bool blocked)
{
    if (m_vimInputBlocked == blocked)
        return;
    m_vimInputBlocked = blocked;
    if (blocked) {
        cancelPendingVimProbe(/*replayKeys=*/false);
        if (VimHintController::instance()->isActiveForView(this))
            VimHintController::instance()->dismiss();
    }
    emit vimInputBlockedChanged();
}

void RavelWebViewItem::replayBufferedVimKeys()
{
    if (!m_pageView) {
        m_vimBufferedKeys.clear();
        return;
    }
    auto pending = std::move(m_vimBufferedKeys);
    m_vimBufferedKeys.clear();
    bool replayedTyping = false;
    for (BufferedVimKey const& k : pending) {
        QKeyEvent synthetic(
            k.isPress ? QEvent::KeyPress : QEvent::KeyRelease,
            k.key,
            k.modifiers,
            k.text,
            k.autoRepeat);
        auto webEvent = build_web_key_event(
            synthetic,
            k.isPress ? Web::KeyEvent::Type::KeyDown : Web::KeyEvent::Type::KeyUp);
        if (k.isPress && webEvent.should_insert_text)
            replayedTyping = true;
        m_pageView->enqueue_input_event(std::move(webEvent));
    }
    if (replayedTyping) {
        m_autofillFocusProbeTimer.stop();
        clearPendingLateAutofillProbe();
        ++m_inlineAutofillGeneration;
        emit inlineAutofillDismissRequested();
    }
}

void RavelWebViewItem::cancelPendingVimProbe(bool replayKeys)
{
    m_vimProbeTimeoutTimer.stop();
    if (!m_vimProbeInFlight) {
        m_vimBufferedKeys.clear();
        return;
    }
    m_vimProbeInFlight = false;
    ++m_vimProbeGeneration;
    if (replayKeys)
        replayBufferedVimKeys();
    else
        m_vimBufferedKeys.clear();
}

void RavelWebViewItem::keyPressEvent(QKeyEvent* event)
{
    noteOtherPageInput();
    if (!event->isAutoRepeat())
        disarmAgentFilePicker(0, AgentFilePickerDisarmReason::UserInput);
    // RAV-57 M6: only the keys that activate a focused link or button count as a user gesture for
    // downloads, and not while a text field has focus (each word typed would be a "click").
    switch (event->key()) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
        if (!event->isAutoRepeat() && !(m_pageView && m_pageView->input_method_state().is_enabled)) {
            emit userGesture();
            if (!(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier))
                && !recentAutomationInput()) {
                m_lastLinkGestureTimer.start();
            }
        }
        break;
    default:
        break;
    }
    // Never swallow Ravel's browser Settings (Ctrl+,) or Autofill (Ctrl+Shift+\ / Ctrl+Shift+| / Ctrl+|)
    // shortcuts into WebContent (RAV-33, RAV-9).
    auto const cleanMods = event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);
    if (!event->isAutoRepeat()
        && event->key() != Qt::Key_Escape
        && (cleanMods == Qt::NoModifier || cleanMods == Qt::ShiftModifier)
        && (!event->text().isEmpty()
            || event->key() == Qt::Key_Return
            || event->key() == Qt::Key_Enter
            || event->key() == Qt::Key_Space
            || event->key() == Qt::Key_Backspace
            || event->key() == Qt::Key_Delete
            || event->key() == Qt::Key_Tab
            || (event->key() >= Qt::Key_Left && event->key() <= Qt::Key_Down))) {
        m_userInteractedSinceLoadStart = true;
        emit userInteracted();
    }
    if (event->key() == Qt::Key_Comma && cleanMods == Qt::ControlModifier) {
        event->ignore();
        return;
    }
    // Never swallow browser zoom shortcuts (Ctrl+= / Ctrl++ / Ctrl+- / Ctrl+0) into WebContent (RAV-116).
    bool const isZoomShortcut = (cleanMods == Qt::ControlModifier
                                    && (event->key() == Qt::Key_0
                                        || event->key() == Qt::Key_Equal
                                        || event->key() == Qt::Key_Plus
                                        || event->key() == Qt::Key_Minus))
        || (cleanMods == (Qt::ControlModifier | Qt::ShiftModifier)
            && (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal));
    if (isZoomShortcut) {
        event->ignore();
        return;
    }
    if (RavelConfig::instance() && RavelConfig::instance()->credentialsEnabled()) {
        bool const isAutofillShortcut = ((event->key() == Qt::Key_Backslash || event->key() == Qt::Key_Bar)
                                            && cleanMods == (Qt::ControlModifier | Qt::ShiftModifier))
            || (event->key() == Qt::Key_Bar && cleanMods == Qt::ControlModifier);
        if (isAutofillShortcut) {
            event->ignore();
            return;
        }
    }

    if (!m_pageView) {
        event->ignore();
        return;
    }

    auto* vimCtrl = VimHintController::instance();
    if (vimCtrl && vimCtrl->isActiveForView(this)) {
        if (vimCtrl->handleKeyWhileActive(event->key(), event->modifiers(), event->text())) {
            m_swallowNextVimKeyUps.insert(event->key());
            event->accept();
            return;
        }
    }

    if (m_vimProbeInFlight) {
        m_vimBufferedKeys.push_back(BufferedVimKey {
            .isPress = true,
            .key = event->key(),
            .modifiers = event->modifiers(),
            .text = event->text(),
            .autoRepeat = event->isAutoRepeat(),
        });
        event->accept();
        return;
    }

    if (event->key() == Qt::Key_Escape && event->modifiers() == Qt::NoModifier) {
        if (m_htmlFullscreen) {
            m_swallowNextEscapeKeyUp = true;
            exitHtmlFullscreen();
            event->accept();
            return;
        }
        if (m_isLoading) {
            stopLoading();
            event->accept();
            return;
        }
    }

    bool const isVimLowerF = (event->key() == Qt::Key_F && event->modifiers() == Qt::NoModifier);
    bool const isVimUpperF = (event->key() == Qt::Key_F && event->modifiers() == Qt::ShiftModifier);
    if ((isVimLowerF || isVimUpperF)
        && !event->isAutoRepeat()
        && !m_vimInputBlocked
        && !m_editableFieldFocused
        && RavelConfig::instance()->vimEnabled()
        && !m_url.isEmpty()
        && !TabManager::isInternalUrl(m_url)) {
        m_vimBufferedKeys.push_back(BufferedVimKey {
            .isPress = true,
            .key = event->key(),
            .modifiers = event->modifiers(),
            .text = event->text(),
            .autoRepeat = false,
        });
        m_vimProbeInFlight = true;
        ++m_vimProbeCountForTesting;
        quint64 const probeGen = ++m_vimProbeGeneration;
        bool const bgMode = isVimUpperF;
        m_vimProbeTimeoutTimer.start();

        QPointer<RavelWebViewItem> self(this);
        evaluateJavaScript(
            VimHintController::buildCollectHintsScript(probeGen, bgMode),
            [self, probeGen, bgMode](QString const& rawJson) {
                if (!self || !self->m_vimProbeInFlight || self->m_vimProbeGeneration != probeGen)
                    return;
                self->m_vimProbeTimeoutTimer.stop();
                self->m_vimProbeInFlight = false;

                constexpr qsizetype kMaxVimProbePayloadBytes = 512 * 1024;
                if (rawJson.size() <= kMaxVimProbePayloadBytes) {
                    QJsonParseError parseErr {};
                    QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &parseErr);
                    if (parseErr.error == QJsonParseError::NoError && doc.isObject()) {
                        QJsonObject const obj = doc.object();
                        bool const editable = obj.value(QStringLiteral("editable")).toBool(true);
                        QJsonArray const targets = obj.value(QStringLiteral("targets")).toArray();
                        if (!editable && !targets.isEmpty() && !self->m_vimInputBlocked && RavelConfig::instance()->vimEnabled()) {
                            QJsonArray capped;
                            int const limit = std::min(static_cast<int>(targets.size()), VimHintController::kMaxRawTargetScan);
                            for (int i = 0; i < limit; ++i)
                                capped.append(targets.at(i));
                            VimHintController::instance()->startHintsForView(self.data(), bgMode, capped, probeGen);
                            if (VimHintController::instance()->isActiveForView(self.data())) {
                                self->m_vimBufferedKeys.clear();
                                self->m_swallowNextVimKeyUps.insert(Qt::Key_F);
                                return;
                            }
                        }
                    }
                }
                self->replayBufferedVimKeys();
            });
        event->accept();
        return;
    }

    auto webKeyEvent = build_web_key_event(*event, Web::KeyEvent::Type::KeyDown);
    bool const insertsText = webKeyEvent.should_insert_text;
    m_pageView->enqueue_input_event(std::move(webKeyEvent));

    bool const isTabKey = (event->key() == Qt::Key_Tab || event->key() == Qt::Key_Backtab);
    bool const isPasteShortcut = (event->key() == Qt::Key_V
        && (cleanMods == Qt::ControlModifier || cleanMods == (Qt::ControlModifier | Qt::ShiftModifier)));
    bool const isAutofillTypingDismissKey = insertsText
        || event->key() == Qt::Key_Backspace
        || event->key() == Qt::Key_Delete
        || isTabKey
        || isPasteShortcut;
    if (isAutofillTypingDismissKey) {
        if (!isTabKey) {
            m_autofillFocusProbeTimer.stop();
            clearPendingLateAutofillProbe();
            ++m_inlineAutofillGeneration;
        }
        emit inlineAutofillDismissRequested();
    }

    if (isTabKey)
        scheduleAutofillFocusProbe();

    event->accept();
}

void RavelWebViewItem::keyReleaseEvent(QKeyEvent* event)
{
    auto const cleanMods = event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);
    if (!event->isAutoRepeat()
        && event->key() != Qt::Key_Escape
        && (cleanMods == Qt::NoModifier || cleanMods == Qt::ShiftModifier)
        && (!event->text().isEmpty()
            || event->key() == Qt::Key_Return
            || event->key() == Qt::Key_Enter
            || event->key() == Qt::Key_Space
            || event->key() == Qt::Key_Backspace
            || event->key() == Qt::Key_Delete
            || event->key() == Qt::Key_Tab
            || (event->key() >= Qt::Key_Left && event->key() <= Qt::Key_Down))) {
        m_userInteractedSinceLoadStart = true;
        emit userInteracted();
    }
    if (event->key() == Qt::Key_Comma && cleanMods == Qt::ControlModifier) {
        event->ignore();
        return;
    }
    // Never swallow browser zoom shortcuts (Ctrl+= / Ctrl++ / Ctrl+- / Ctrl+0) into WebContent (RAV-116).
    bool const isZoomShortcut = (cleanMods == Qt::ControlModifier
                                    && (event->key() == Qt::Key_0
                                        || event->key() == Qt::Key_Equal
                                        || event->key() == Qt::Key_Plus
                                        || event->key() == Qt::Key_Minus))
        || (cleanMods == (Qt::ControlModifier | Qt::ShiftModifier)
            && (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal));
    if (isZoomShortcut) {
        event->ignore();
        return;
    }
    if (RavelConfig::instance() && RavelConfig::instance()->credentialsEnabled()) {
        bool const isAutofillShortcut = ((event->key() == Qt::Key_Backslash || event->key() == Qt::Key_Bar)
                                            && cleanMods == (Qt::ControlModifier | Qt::ShiftModifier))
            || (event->key() == Qt::Key_Bar && cleanMods == Qt::ControlModifier);
        if (isAutofillShortcut) {
            event->ignore();
            return;
        }
    }

    if (event->key() == Qt::Key_Escape && m_swallowNextEscapeKeyUp) {
        m_swallowNextEscapeKeyUp = false;
        event->accept();
        return;
    }

    if (m_swallowNextVimKeyUps.remove(event->key())) {
        event->accept();
        return;
    }

    if (m_vimProbeInFlight) {
        m_vimBufferedKeys.push_back(BufferedVimKey {
            .isPress = false,
            .key = event->key(),
            .modifiers = event->modifiers(),
            .text = event->text(),
            .autoRepeat = event->isAutoRepeat(),
        });
        event->accept();
        return;
    }

    if (!m_pageView) {
        event->ignore();
        return;
    }

    m_pageView->enqueue_input_event(build_web_key_event(*event, Web::KeyEvent::Type::KeyUp));

    event->accept();
}

bool RavelWebViewItem::dispatchAutomationKey(QString const& keyName)
{
    if (!m_pageView)
        return false;

    Qt::Key qtKey = Qt::Key_unknown;
    QString text;
    if (keyName == QStringLiteral("Enter")) {
        qtKey = Qt::Key_Return;
        text = QStringLiteral("\r");
    } else if (keyName == QStringLiteral("Tab")) {
        qtKey = Qt::Key_Tab;
        text = QStringLiteral("\t");
    } else if (keyName == QStringLiteral("Escape")) {
        qtKey = Qt::Key_Escape;
    } else if (keyName == QStringLiteral("Backspace")) {
        qtKey = Qt::Key_Backspace;
    } else if (keyName == QStringLiteral("ArrowUp")) {
        qtKey = Qt::Key_Up;
    } else if (keyName == QStringLiteral("ArrowDown")) {
        qtKey = Qt::Key_Down;
    } else if (keyName == QStringLiteral("ArrowLeft")) {
        qtKey = Qt::Key_Left;
    } else if (keyName == QStringLiteral("ArrowRight")) {
        qtKey = Qt::Key_Right;
    } else if (keyName == QStringLiteral("Space")) {
        qtKey = Qt::Key_Space;
        text = QStringLiteral(" ");
    } else {
        return false;
    }

    m_lastAutomationKeyTimer.start();
    QKeyEvent pressEvt(QEvent::KeyPress, qtKey, Qt::NoModifier, text);
    QKeyEvent releaseEvt(QEvent::KeyRelease, qtKey, Qt::NoModifier, text);
    m_pageView->enqueue_input_event(build_web_key_event(pressEvt, Web::KeyEvent::Type::KeyDown));
    m_pageView->enqueue_input_event(build_web_key_event(releaseEvt, Web::KeyEvent::Type::KeyUp));
    return true;
}

void RavelWebViewItem::inputMethodEvent(QInputMethodEvent* event)
{
    if (!m_pageView) {
        event->ignore();
        return;
    }

    bool const hasTextInput = !event->commitString().isEmpty()
        || !event->preeditString().isEmpty()
        || event->replacementLength() != 0;
    if (!event->commitString().isEmpty() || event->replacementLength() != 0) {
        m_pageView->commit_text_from_input_method(
            utf16_string_from_qstring(event->commitString()),
            event->replacementStart(),
            event->replacementLength());
    }
    m_pageView->set_marked_text_from_input_method(utf16_string_from_qstring(event->preeditString()));
    if (hasTextInput) {
        m_autofillFocusProbeTimer.stop();
        clearPendingLateAutofillProbe();
        ++m_inlineAutofillGeneration;
        emit inlineAutofillDismissRequested();
    }
    event->accept();
}

void RavelWebViewItem::applyWebCursor(Qt::CursorShape shape)
{
    if (shape == Qt::BlankCursor) {
        bool const recentlyMoved = m_lastHoverMoveTimer.isValid() && m_lastHoverMoveTimer.elapsed() < 250;
        if (!m_pointerHovered || recentlyMoved)
            shape = Qt::ArrowCursor;
    }

    if (cursor().shape() != shape)
        setCursor(shape);

    // On Wayland, QQuickItem::setCursor falls back to QCursor::pos() (unavailable on Wayland)
    // whenever windowPrivate->cursorItem != this. Only RavelWebViewItem ever requests BlankCursor,
    // so when clearing BlankCursor, ensure the window cursor itself is never left stuck blank.
    if (shape != Qt::BlankCursor) {
        if (auto* win = window(); win && win->cursor().shape() == Qt::BlankCursor)
            win->setCursor(shape);
    }
}

void RavelWebViewItem::resetHiddenCursor()
{
    if (cursor().shape() == Qt::BlankCursor)
        applyWebCursor(Qt::ArrowCursor);
    else if (auto* win = window(); win && win->cursor().shape() == Qt::BlankCursor)
        win->setCursor(Qt::ArrowCursor);
}

void RavelWebViewItem::updateCursorFromLadybirdForTesting(int standardCursor)
{
    updateCursorFromLadybird(standardCursor);
}

void RavelWebViewItem::simulatePointerIdleForTesting()
{
    m_lastHoverMoveTimer.invalidate();
}

void RavelWebViewItem::updateCursorFromLadybird(int standardCursor)
{
    Qt::CursorShape shape = Qt::ArrowCursor;
    switch (static_cast<Gfx::StandardCursor>(standardCursor)) {
    case Gfx::StandardCursor::Hand:
        shape = Qt::PointingHandCursor;
        break;
    case Gfx::StandardCursor::IBeam:
        shape = Qt::IBeamCursor;
        break;
    case Gfx::StandardCursor::Crosshair:
        shape = Qt::CrossCursor;
        break;
    case Gfx::StandardCursor::Wait:
        shape = Qt::WaitCursor;
        break;
    case Gfx::StandardCursor::Progress:
        shape = Qt::BusyCursor;
        break;
    case Gfx::StandardCursor::Help:
        shape = Qt::WhatsThisCursor;
        break;
    case Gfx::StandardCursor::OpenHand:
        shape = Qt::OpenHandCursor;
        break;
    case Gfx::StandardCursor::Drag:
        shape = Qt::ClosedHandCursor;
        break;
    case Gfx::StandardCursor::DragCopy:
        shape = Qt::DragCopyCursor;
        break;
    case Gfx::StandardCursor::DragLink:
        shape = Qt::DragLinkCursor;
        break;
    case Gfx::StandardCursor::ResizeHorizontal:
        shape = Qt::SizeHorCursor;
        break;
    case Gfx::StandardCursor::ResizeVertical:
        shape = Qt::SizeVerCursor;
        break;
    case Gfx::StandardCursor::ResizeDiagonalTLBR:
        shape = Qt::SizeFDiagCursor;
        break;
    case Gfx::StandardCursor::ResizeDiagonalBLTR:
        shape = Qt::SizeBDiagCursor;
        break;
    case Gfx::StandardCursor::ResizeColumn:
        shape = Qt::SplitHCursor;
        break;
    case Gfx::StandardCursor::ResizeRow:
        shape = Qt::SplitVCursor;
        break;
    case Gfx::StandardCursor::Move:
        shape = Qt::SizeAllCursor;
        break;
    case Gfx::StandardCursor::Disallowed:
        shape = Qt::ForbiddenCursor;
        break;
    case Gfx::StandardCursor::Hidden:
        shape = Qt::BlankCursor;
        break;
    default:
        shape = Qt::ArrowCursor;
        break;
    }
    applyWebCursor(shape);
}

} // namespace Ravel
