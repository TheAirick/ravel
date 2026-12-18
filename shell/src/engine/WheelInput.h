#pragma once

#include <LibWebCommon/Page/InputEvent.h>

#include <QPointF>

class QWheelEvent;

namespace Ravel {

struct ComputedWheelDelta {
    QPointF delta;
    QPointF tick_120ths;
    Web::WheelDeltaPrecision precision { Web::WheelDeltaPrecision::Discrete };
};

bool wheel_scrolls_continuously(QWheelEvent const& event);
bool wheel_scrolls_continuously(QWheelEvent const& event, bool is_wayland);

// Mirrors upstream Ladybird UI/Qt/WheelInput.cpp::wheel_delta_from_qt_event().
ComputedWheelDelta compute_wheel_delta(QWheelEvent const& event);
ComputedWheelDelta compute_wheel_delta(QWheelEvent const& event, bool is_wayland);

}
