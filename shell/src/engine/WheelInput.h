#pragma once

#include <LibWebCommon/Page/InputEvent.h>

#include <QPointF>
#include <QStringView>

class QWheelEvent;

namespace Ravel {

struct ComputedWheelDelta {
    QPointF delta;
    QPointF tick_120ths;
    Web::WheelDeltaPrecision precision { Web::WheelDeltaPrecision::Discrete };
};

bool wheel_scrolls_continuously(QWheelEvent const& event);
bool wheel_scrolls_continuously(QWheelEvent const& event, bool is_wayland);

struct ComputedWheelInput {
    QPointF delta;
    QPointF tick_120ths;
    Web::WheelDeltaPrecision precision { Web::WheelDeltaPrecision::Discrete };
    Web::ScrollGesturePhase phase { Web::ScrollGesturePhase::None };
    bool dispatch { true };
};

Web::ScrollGesturePhase to_scroll_gesture_phase(QWheelEvent const& event);
bool effective_smooth_scrolling(bool smooth_setting, QStringView effective_motion_mode);

// Mirrors upstream Ladybird UI/Qt/WheelInput.cpp::wheel_delta_from_qt_event().
ComputedWheelDelta compute_wheel_delta(QWheelEvent const& event);
ComputedWheelDelta compute_wheel_delta(QWheelEvent const& event, bool is_wayland);

// Applies the user's effective smooth scrolling setting without patching Ladybird.
ComputedWheelInput compute_wheel_input(QWheelEvent const& event, bool smooth_scrolling);
ComputedWheelInput compute_wheel_input(QWheelEvent const& event, bool is_wayland, bool smooth_scrolling);

}
