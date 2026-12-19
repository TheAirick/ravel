#include "WheelInput.h"

#include <AK/Math.h>
#include <AK/Platform.h>

#include <QApplication>
#include <QGuiApplication>
#include <QInputDevice>
#include <QPointingDevice>
#include <QWheelEvent>

namespace Ravel {

namespace {

constexpr double kWheelScrollLineSize = 40.0;
constexpr double kWheelTick120thsPerTick = 120.0;

// Qt counts a wheel's angle delta in 120ths of a notch, as wheel input counts its ticks.
static_assert(static_cast<double>(QWheelEvent::DefaultDeltasPerStep) == kWheelTick120thsPerTick);

ComputedWheelDelta precise_wheel_delta(QPointF pixel_delta)
{
    auto precise_tick_120ths = [](double pixel_step) {
        return Web::wheel_tick_120ths_from_pixel_delta(pixel_step, Web::WheelDeltaPrecision::Precise);
    };
    return {
        pixel_delta,
        { precise_tick_120ths(pixel_delta.x()), precise_tick_120ths(pixel_delta.y()) },
        Web::WheelDeltaPrecision::Precise,
    };
}

ComputedWheelDelta wheel_delta_from_angle_delta(QPoint angle_delta)
{
    QPointF const notch_120ths { angle_delta };
    auto const pixels_per_notch = static_cast<double>(QApplication::wheelScrollLines()) * kWheelScrollLineSize;
    return {
        notch_120ths * (pixels_per_notch / kWheelTick120thsPerTick),
        notch_120ths,
        Web::WheelDeltaPrecision::Discrete,
    };
}

#if defined(AK_OS_MACOS)
constexpr double kQtMacosMouseWheelPixelDeltaPerLine = 20.0;

ComputedWheelDelta mouse_wheel_delta_with_macos_scroll_acceleration(QPoint angle_delta, QPoint qt_pixel_delta)
{
    auto const notch = wheel_delta_from_angle_delta(angle_delta);
    auto accelerated_line_count = [](double notch_step, int qt_pixel_step) -> double {
        if (notch_step == 0)
            return 0;
        auto const line_count = AK::max(AK::abs(qt_pixel_step) / kQtMacosMouseWheelPixelDeltaPerLine, 1.0);
        return notch_step < 0 ? -line_count : line_count;
    };
    QPointF const line_counts {
        accelerated_line_count(notch.tick_120ths.x(), qt_pixel_delta.x()),
        accelerated_line_count(notch.tick_120ths.y(), qt_pixel_delta.y()),
    };
    return {
        line_counts * kWheelScrollLineSize,
        line_counts * kWheelTick120thsPerTick,
        Web::WheelDeltaPrecision::Discrete,
    };
}
#endif

bool is_running_on_wayland()
{
    static bool const is_wayland = QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
    return is_wayland;
}

// Qt on Wayland gives touchpad scroll distances in axis units, at 1 pixel per unit. This scrolls
// too slowly, so we multiply the distance by this gain (matching upstream UI/Qt/WheelInput.cpp).
constexpr double kWaylandTouchpadScrollGain = 4.0;

QPointF wayland_touchpad_delta(QWheelEvent const& wheel_event)
{
    // Qt rounds each pixel delta to whole units. After the gain, this causes visible jumps. For a
    // touchpad, Qt's angle delta gives the same distance with 12 times more resolution.
    constexpr double kAngleDeltaUnitsPerAxisUnit = 12.0;
    auto const angle_delta = -wheel_event.angleDelta();
    if (!angle_delta.isNull())
        return QPointF { angle_delta } * (kWaylandTouchpadScrollGain / kAngleDeltaUnitsPerAxisUnit);
    return QPointF { -wheel_event.pixelDelta() } * kWaylandTouchpadScrollGain;
}

ComputedWheelDelta wheel_delta_along_qt_axes(QWheelEvent const& wheel_event, bool is_wayland)
{
    // A slow touchpad movement can have a pixel delta of zero. It is still precise input, not a wheel step.
    if (is_wayland && wheel_scrolls_continuously(wheel_event, is_wayland))
        return precise_wheel_delta(wayland_touchpad_delta(wheel_event));

    auto const pixel_delta = -wheel_event.pixelDelta();
    // macOS can report a tiny pixel delta for mouse-wheel ticks. Use it only for continuous
    // scrolling so physical wheels continue through the line-step conversion below.
    if (!pixel_delta.isNull() && wheel_scrolls_continuously(wheel_event, is_wayland))
        return precise_wheel_delta(pixel_delta);

    auto const angle_delta = -wheel_event.angleDelta();
    if (!angle_delta.isNull()) {
#if defined(AK_OS_MACOS)
        return mouse_wheel_delta_with_macos_scroll_acceleration(angle_delta, wheel_event.pixelDelta());
#else
        return wheel_delta_from_angle_delta(angle_delta);
#endif
    }

    return precise_wheel_delta(pixel_delta);
}

}

bool wheel_scrolls_continuously(QWheelEvent const& wheel_event, bool is_wayland)
{
    if (wheel_event.phase() != Qt::NoScrollPhase)
        return true;
    // Qt on Wayland reports every pointer device as a touchpad, but marks touchpad and continuous
    // scrolling as synthesized by the system.
    if (is_wayland)
        return wheel_event.source() != Qt::MouseEventNotSynthesized;
    // Some platforms deliver touchpad scrolling without scroll phases, so fall back to the device type.
    auto const* pointing_device = wheel_event.pointingDevice();
    return pointing_device && pointing_device->type() == QInputDevice::DeviceType::TouchPad;
}

bool wheel_scrolls_continuously(QWheelEvent const& wheel_event)
{
    return wheel_scrolls_continuously(wheel_event, is_running_on_wayland());
}

ComputedWheelDelta compute_wheel_delta(QWheelEvent const& wheel_event, bool is_wayland)
{
    auto wheel_delta = wheel_delta_along_qt_axes(wheel_event, is_wayland);
#if !defined(AK_OS_MACOS)
#    if defined(AK_OS_WINDOWS)
    // FIXME: Qt makes a vertical wheel step horizontal while Alt is held, which a horizontal step
    // of a tilting wheel can't be told apart from without the native message.
#    else
    // Qt swaps the axes of a wheel step while Alt is held, so swap them back: a page sees the
    // wheel as it turned, along with altKey.
    if (wheel_event.modifiers().testFlag(Qt::AltModifier)) {
        wheel_delta.delta = wheel_delta.delta.transposed();
        wheel_delta.tick_120ths = wheel_delta.tick_120ths.transposed();
    }
#    endif
    // macOS turns a vertical wheel sideways while Shift is held, before Qt sees it. Other platforms
    // leave that to us.
    if (wheel_event.modifiers().testFlag(Qt::ShiftModifier) && wheel_delta.delta.x() == 0) {
        wheel_delta.delta = wheel_delta.delta.transposed();
        wheel_delta.tick_120ths = wheel_delta.tick_120ths.transposed();
    }
#endif
    return wheel_delta;
}

ComputedWheelDelta compute_wheel_delta(QWheelEvent const& wheel_event)
{
    return compute_wheel_delta(wheel_event, is_running_on_wayland());
}

Web::ScrollGesturePhase to_scroll_gesture_phase(QWheelEvent const& event)
{
    switch (event.phase()) {
    case Qt::ScrollBegin:
    case Qt::ScrollUpdate:
        return Web::ScrollGesturePhase::Ongoing;
    case Qt::ScrollMomentum:
        return Web::ScrollGesturePhase::Momentum;
    case Qt::ScrollEnd:
        return Web::ScrollGesturePhase::Ended;
    case Qt::NoScrollPhase:
        break;
    }
    return Web::ScrollGesturePhase::None;
}

ComputedWheelInput compute_wheel_input(
    QWheelEvent const& wheel_event,
    bool is_wayland,
    bool smooth_scrolling,
    bool engine_wheel_steps_jump)
{
    auto const computed = compute_wheel_delta(wheel_event, is_wayland);
    auto const raw_phase = to_scroll_gesture_phase(wheel_event);
    if (smooth_scrolling) {
        return {
            computed.delta,
            computed.tick_120ths,
            computed.precision,
            raw_phase,
            /*dispatch=*/true,
        };
    }

    auto precision = computed.precision;
    if (precision == Web::WheelDeltaPrecision::Discrete && !engine_wheel_steps_jump) {
#if defined(AK_OS_MACOS)
        bool const platform_ctrl_held = wheel_event.modifiers().testFlag(Qt::MetaModifier);
#else
        bool const platform_ctrl_held = wheel_event.modifiers().testFlag(Qt::ControlModifier);
#endif
        // Keep Ctrl+wheel Discrete so Web::wheel_step_zooms_the_browser still zooms; otherwise
        // mark wheel steps Precise so Ladybird's compositor jumps straight to the target offset.
        // Under Reduced/Off motion, engine_wheel_steps_jump is true: Ladybird already jumps
        // Discrete wheel steps via PreferredMotion::Reduce -> user_scrolls_jump, so keeping
        // them Discrete preserves CSS scroll-snap direction snapping.
        if (!platform_ctrl_held)
            precision = Web::WheelDeltaPrecision::Precise;
    }

    if (raw_phase == Web::ScrollGesturePhase::Momentum) {
        return {
            computed.delta,
            computed.tick_120ths,
            precision,
            Web::ScrollGesturePhase::None,
            /*dispatch=*/false,
        };
    }
    if (raw_phase == Web::ScrollGesturePhase::Ended && computed.delta.isNull()) {
        return {
            computed.delta,
            computed.tick_120ths,
            precision,
            Web::ScrollGesturePhase::None,
            /*dispatch=*/false,
        };
    }

    // Clear the gesture phase so touchpad scrolling stays 1:1 without accumulating fling velocity.
    return {
        computed.delta,
        computed.tick_120ths,
        precision,
        Web::ScrollGesturePhase::None,
        /*dispatch=*/true,
    };
}

ComputedWheelInput compute_wheel_input(
    QWheelEvent const& wheel_event,
    bool smooth_scrolling,
    bool engine_wheel_steps_jump)
{
    return compute_wheel_input(wheel_event, is_running_on_wayland(), smooth_scrolling, engine_wheel_steps_jump);
}

}
