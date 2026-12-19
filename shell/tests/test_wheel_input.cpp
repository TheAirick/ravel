#include "engine/RavelWebApplication.h"
#include "engine/WheelInput.h"

#include <AK/Vector.h>
#include <LibMain/Main.h>
#include <LibWebCommon/CSS/PreferredMotion.h>
#include <LibWebCommon/UIEvents/KeyCode.h>

#include <QApplication>
#include <QPoint>
#include <QPointF>
#include <QWheelEvent>

#include <cmath>
#include <cstring>
#include <iostream>
#include <utility>

namespace {

int g_failed = 0;

bool approx(double a, double b, double eps = 1e-6)
{
    return std::fabs(a - b) <= eps;
}

bool approx_point(QPointF a, QPointF b, double eps = 1e-6)
{
    return approx(a.x(), b.x(), eps) && approx(a.y(), b.y(), eps);
}

void check(bool condition, char const* name, QString const& detail = {})
{
    if (condition) {
        std::cout << "PASS " << name << '\n';
        return;
    }
    ++g_failed;
    std::cerr << "FAIL " << name;
    if (!detail.isEmpty())
        std::cerr << " (" << detail.toStdString() << ')';
    std::cerr << '\n';
}

QWheelEvent make_wheel_event(
    QPoint pixel_delta,
    QPoint angle_delta,
    Qt::KeyboardModifiers modifiers = Qt::NoModifier,
    Qt::ScrollPhase phase = Qt::NoScrollPhase,
    Qt::MouseEventSource source = Qt::MouseEventNotSynthesized)
{
    return QWheelEvent(
        QPointF(100.0, 100.0),
        QPointF(100.0, 100.0),
        pixel_delta,
        angle_delta,
        Qt::NoButton,
        modifiers,
        phase,
        false,
        source);
}

void test_discrete_vertical_and_horizontal_signs()
{
    QApplication::setWheelScrollLines(3);

    auto const down = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, 0), QPoint(0, -120)),
        /*is_wayland=*/true);
    check(down.precision == Web::WheelDeltaPrecision::Discrete
            && approx_point(down.delta, QPointF(0.0, 120.0))
            && approx_point(down.tick_120ths, QPointF(0.0, 120.0)),
        "discrete vertical wheel down yields +120 px and +120 ticks");

    auto const up = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, 0), QPoint(0, 120)),
        /*is_wayland=*/true);
    check(up.precision == Web::WheelDeltaPrecision::Discrete
            && approx_point(up.delta, QPointF(0.0, -120.0))
            && approx_point(up.tick_120ths, QPointF(0.0, -120.0)),
        "discrete vertical wheel up yields -120 px and -120 ticks");

    // Regression: previously Ravel negated angleDelta.x() twice, inverting horizontal wheels.
    auto const horiz_left = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, 0), QPoint(120, 0)),
        /*is_wayland=*/true);
    check(horiz_left.precision == Web::WheelDeltaPrecision::Discrete
            && approx_point(horiz_left.delta, QPointF(-120.0, 0.0))
            && approx_point(horiz_left.tick_120ths, QPointF(-120.0, 0.0)),
        "discrete horizontal wheel (+120 angleDelta.x) scrolls left (-120 px, no double negation)",
        QStringLiteral("got delta=(%1,%2) tick=(%3,%4)")
            .arg(horiz_left.delta.x())
            .arg(horiz_left.delta.y())
            .arg(horiz_left.tick_120ths.x())
            .arg(horiz_left.tick_120ths.y()));

    auto const horiz_right = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, 0), QPoint(-120, 0)),
        /*is_wayland=*/false);
    check(horiz_right.precision == Web::WheelDeltaPrecision::Discrete
            && approx_point(horiz_right.delta, QPointF(120.0, 0.0))
            && approx_point(horiz_right.tick_120ths, QPointF(120.0, 0.0)),
        "discrete horizontal wheel (-120 angleDelta.x) scrolls right (+120 px, no double negation)");
}

void test_wheel_scroll_lines_setting()
{
    int const saved = QApplication::wheelScrollLines();

    QApplication::setWheelScrollLines(5);
    auto const five_lines = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, 0), QPoint(0, -120)),
        /*is_wayland=*/true);
    check(five_lines.precision == Web::WheelDeltaPrecision::Discrete
            && approx_point(five_lines.delta, QPointF(0.0, 200.0))
            && approx_point(five_lines.tick_120ths, QPointF(0.0, 120.0)),
        "QApplication::wheelScrollLines(5) yields 200 px per notch while keeping 120 tick_120ths",
        QStringLiteral("got delta=(%1,%2)").arg(five_lines.delta.x()).arg(five_lines.delta.y()));

    QApplication::setWheelScrollLines(1);
    auto const one_line = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, 0), QPoint(0, -120)),
        /*is_wayland=*/false);
    check(one_line.precision == Web::WheelDeltaPrecision::Discrete
            && approx_point(one_line.delta, QPointF(0.0, 40.0))
            && approx_point(one_line.tick_120ths, QPointF(0.0, 120.0)),
        "QApplication::wheelScrollLines(1) yields 40 px per notch");

    QApplication::setWheelScrollLines(saved);
}

void test_alt_and_shift_modifiers_on_discrete_and_precise_deltas()
{
    QApplication::setWheelScrollLines(3);

    // Linux Qt swaps vertical wheel steps into x when Alt is held; compute_wheel_delta swaps back.
    auto const alt_discrete = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, 0), QPoint(-120, 0), Qt::AltModifier),
        /*is_wayland=*/true);
    check(alt_discrete.precision == Web::WheelDeltaPrecision::Discrete
            && approx_point(alt_discrete.delta, QPointF(0.0, 120.0))
            && approx_point(alt_discrete.tick_120ths, QPointF(0.0, 120.0)),
        "Alt swaps discrete wheel axes back (x->y)");

    // Upstream applies Alt swap-back to precise/touchpad deltas too, not only discrete notches.
    auto const alt_precise_wayland = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, 0), QPoint(-30, 0), Qt::AltModifier, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/true);
    double const expected_tick = Web::wheel_tick_120ths_from_pixel_delta(10.0, Web::WheelDeltaPrecision::Precise);
    check(alt_precise_wayland.precision == Web::WheelDeltaPrecision::Precise
            && approx_point(alt_precise_wayland.delta, QPointF(0.0, 10.0))
            && approx_point(alt_precise_wayland.tick_120ths, QPointF(0.0, expected_tick)),
        "Alt swaps Wayland precise touchpad delta axes back (x->y)",
        QStringLiteral("got delta=(%1,%2)").arg(alt_precise_wayland.delta.x()).arg(alt_precise_wayland.delta.y()));

    auto const alt_precise_non_wayland = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(-25, 0), QPoint(0, 0), Qt::AltModifier, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/false);
    double const expected_tick_25 = Web::wheel_tick_120ths_from_pixel_delta(25.0, Web::WheelDeltaPrecision::Precise);
    check(alt_precise_non_wayland.precision == Web::WheelDeltaPrecision::Precise
            && approx_point(alt_precise_non_wayland.delta, QPointF(0.0, 25.0))
            && approx_point(alt_precise_non_wayland.tick_120ths, QPointF(0.0, expected_tick_25)),
        "Alt swaps non-Wayland precise pixel delta axes back (x->y)");

    // Shift converts vertical wheel into horizontal when delta.x == 0.
    auto const shift_discrete = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, 0), QPoint(0, -120), Qt::ShiftModifier),
        /*is_wayland=*/true);
    check(shift_discrete.precision == Web::WheelDeltaPrecision::Discrete
            && approx_point(shift_discrete.delta, QPointF(120.0, 0.0))
            && approx_point(shift_discrete.tick_120ths, QPointF(120.0, 0.0)),
        "Shift converts discrete vertical wheel to horizontal");

    // Shift also converts vertical precise/touchpad deltas to horizontal when delta.x == 0.
    auto const shift_precise_wayland = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, 0), QPoint(0, -30), Qt::ShiftModifier, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/true);
    check(shift_precise_wayland.precision == Web::WheelDeltaPrecision::Precise
            && approx_point(shift_precise_wayland.delta, QPointF(10.0, 0.0))
            && approx_point(shift_precise_wayland.tick_120ths, QPointF(expected_tick, 0.0)),
        "Shift converts Wayland precise vertical delta to horizontal");

    auto const shift_precise_non_wayland = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, -25), QPoint(0, 0), Qt::ShiftModifier, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/false);
    check(shift_precise_non_wayland.precision == Web::WheelDeltaPrecision::Precise
            && approx_point(shift_precise_non_wayland.delta, QPointF(25.0, 0.0))
            && approx_point(shift_precise_non_wayland.tick_120ths, QPointF(expected_tick_25, 0.0)),
        "Shift converts non-Wayland precise vertical delta to horizontal");

    // Shift leaves deltas with non-zero x untouched (already horizontal or diagonal).
    auto const shift_already_horiz = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, 0), QPoint(-120, 0), Qt::ShiftModifier),
        /*is_wayland=*/true);
    check(approx_point(shift_already_horiz.delta, QPointF(120.0, 0.0))
            && approx_point(shift_already_horiz.tick_120ths, QPointF(120.0, 0.0)),
        "Shift does not transpose already-horizontal discrete wheel");

    auto const shift_diagonal_precise = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(-6, -12), QPoint(0, 0), Qt::ShiftModifier, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/false);
    check(approx_point(shift_diagonal_precise.delta, QPointF(6.0, 12.0)),
        "Shift does not transpose diagonal precise delta when delta.x != 0");

    // Alt + Shift: Alt undoes Qt's swap (-120, 0) -> (0, 120), then Shift turns it horizontal (120, 0).
    auto const alt_shift = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, 0), QPoint(-120, 0), Qt::AltModifier | Qt::ShiftModifier),
        /*is_wayland=*/true);
    check(approx_point(alt_shift.delta, QPointF(120.0, 0.0))
            && approx_point(alt_shift.tick_120ths, QPointF(120.0, 0.0)),
        "Alt+Shift restores Qt swap and then shifts vertical scroll sideways");
}

void test_wayland_touchpad_scaling()
{
    // Wayland touchpad angle delta scales by 4 / 12 = 1/3.
    auto const by_angle = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, -10), QPoint(0, -30), Qt::NoModifier, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/true);
    check(by_angle.precision == Web::WheelDeltaPrecision::Precise
            && approx_point(by_angle.delta, QPointF(0.0, 10.0)),
        "Wayland touchpad prefers high-resolution angleDelta * (4/12)");

    // When angleDelta is zero, Wayland touchpad falls back to -pixelDelta * 4.
    auto const by_pixel = Ravel::compute_wheel_delta(
        make_wheel_event(QPoint(0, -5), QPoint(0, 0), Qt::NoModifier, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/true);
    check(by_pixel.precision == Web::WheelDeltaPrecision::Precise
            && approx_point(by_pixel.delta, QPointF(0.0, 20.0)),
        "Wayland touchpad falls back to -pixelDelta * 4 when angleDelta is zero");
}

void test_smooth_scroll_switch_wheel_and_touchpad()
{
    QApplication::setWheelScrollLines(3);

    // Mouse wheel down/up/horizontal with smooth scrolling on vs off (at full motion).
    auto const down_smooth = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, 0), QPoint(0, -120)),
        /*is_wayland=*/true,
        /*smooth_scrolling=*/true,
        /*engine_wheel_steps_jump=*/false);
    check(down_smooth.dispatch
            && down_smooth.precision == Web::WheelDeltaPrecision::Discrete
            && down_smooth.phase == Web::ScrollGesturePhase::None
            && approx_point(down_smooth.delta, QPointF(0.0, 120.0))
            && approx_point(down_smooth.tick_120ths, QPointF(0.0, 120.0)),
        "smooth on: discrete wheel down keeps Discrete precision, None phase, +120 delta/tick");

    auto const down_jump = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, 0), QPoint(0, -120)),
        /*is_wayland=*/true,
        /*smooth_scrolling=*/false,
        /*engine_wheel_steps_jump=*/false);
    check(down_jump.dispatch
            && down_jump.precision == Web::WheelDeltaPrecision::Precise
            && down_jump.phase == Web::ScrollGesturePhase::None
            && approx_point(down_jump.delta, QPointF(0.0, 120.0))
            && approx_point(down_jump.tick_120ths, QPointF(0.0, 120.0)),
        "smooth off (full motion): discrete wheel down switches to Precise while preserving +120 delta/tick");

    auto const up_jump = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, 0), QPoint(0, 120)),
        /*is_wayland=*/true,
        /*smooth_scrolling=*/false,
        /*engine_wheel_steps_jump=*/false);
    check(up_jump.dispatch
            && up_jump.precision == Web::WheelDeltaPrecision::Precise
            && up_jump.phase == Web::ScrollGesturePhase::None
            && approx_point(up_jump.delta, QPointF(0.0, -120.0))
            && approx_point(up_jump.tick_120ths, QPointF(0.0, -120.0)),
        "smooth off (full motion): discrete wheel up switches to Precise while preserving -120 delta/tick");

    auto const horiz_jump = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, 0), QPoint(120, 0)),
        /*is_wayland=*/false,
        /*smooth_scrolling=*/false,
        /*engine_wheel_steps_jump=*/false);
    check(horiz_jump.dispatch
            && horiz_jump.precision == Web::WheelDeltaPrecision::Precise
            && horiz_jump.phase == Web::ScrollGesturePhase::None
            && approx_point(horiz_jump.delta, QPointF(-120.0, 0.0))
            && approx_point(horiz_jump.tick_120ths, QPointF(-120.0, 0.0)),
        "smooth off (full motion): horizontal wheel switches to Precise while preserving -120 delta/tick");

    // Shift + wheel and Alt + wheel preserve transposed deltas when smooth scrolling is off at full motion.
    auto const shift_jump = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, 0), QPoint(0, -120), Qt::ShiftModifier),
        /*is_wayland=*/true,
        /*smooth_scrolling=*/false,
        /*engine_wheel_steps_jump=*/false);
    check(shift_jump.dispatch
            && shift_jump.precision == Web::WheelDeltaPrecision::Precise
            && approx_point(shift_jump.delta, QPointF(120.0, 0.0))
            && approx_point(shift_jump.tick_120ths, QPointF(120.0, 0.0)),
        "smooth off (full motion): Shift+wheel keeps horizontal delta and switches to Precise");

    auto const alt_jump = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, 0), QPoint(-120, 0), Qt::AltModifier),
        /*is_wayland=*/true,
        /*smooth_scrolling=*/false,
        /*engine_wheel_steps_jump=*/false);
    check(alt_jump.dispatch
            && alt_jump.precision == Web::WheelDeltaPrecision::Precise
            && approx_point(alt_jump.delta, QPointF(0.0, 120.0))
            && approx_point(alt_jump.tick_120ths, QPointF(0.0, 120.0)),
        "smooth off (full motion): Alt+wheel keeps swapped vertical delta and switches to Precise");

    // Ctrl + wheel must remain Discrete so browser zoom still triggers.
    auto const ctrl_zoom_jump = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, 0), QPoint(0, -120), Qt::ControlModifier),
        /*is_wayland=*/true,
        /*smooth_scrolling=*/false,
        /*engine_wheel_steps_jump=*/false);
    check(ctrl_zoom_jump.dispatch
            && ctrl_zoom_jump.precision == Web::WheelDeltaPrecision::Discrete
            && Web::wheel_step_zooms_the_browser(Web::UIEvents::Mod_PlatformCtrl, ctrl_zoom_jump.precision)
            && approx_point(ctrl_zoom_jump.delta, QPointF(0.0, 120.0))
            && approx_point(ctrl_zoom_jump.tick_120ths, QPointF(0.0, 120.0)),
        "smooth off (full motion): Ctrl+wheel stays Discrete so browser zoom still activates");

    // Reduced motion (engine_wheel_steps_jump=true): wheel clicks stay Discrete for scroll-snap
    // direction snapping whether the saved switch is on or off, while touchpad flicks still drop.
    bool const eff_reduced_switch_on = Ravel::effective_smooth_scrolling(true, u"reduced");
    bool const eff_reduced_switch_off = Ravel::effective_smooth_scrolling(false, u"reduced");
    bool const jump_reduced = Ravel::motion_mode_reduces_motion(u"reduced");
    for (auto const& [label, eff] : {
             std::pair { "reduced motion (switch on)", eff_reduced_switch_on },
             std::pair { "reduced motion (switch off)", eff_reduced_switch_off },
         }) {
        auto const r_down = Ravel::compute_wheel_input(
            make_wheel_event(QPoint(0, 0), QPoint(0, -120)),
            /*is_wayland=*/true,
            eff,
            jump_reduced);
        auto const r_up = Ravel::compute_wheel_input(
            make_wheel_event(QPoint(0, 0), QPoint(0, 120)),
            /*is_wayland=*/true,
            eff,
            jump_reduced);
        auto const r_horiz = Ravel::compute_wheel_input(
            make_wheel_event(QPoint(0, 0), QPoint(120, 0)),
            /*is_wayland=*/false,
            eff,
            jump_reduced);
        check(!eff && jump_reduced
                && r_down.dispatch && r_down.precision == Web::WheelDeltaPrecision::Discrete && r_down.phase == Web::ScrollGesturePhase::None
                && approx_point(r_down.delta, QPointF(0.0, 120.0)) && approx_point(r_down.tick_120ths, QPointF(0.0, 120.0))
                && r_up.dispatch && r_up.precision == Web::WheelDeltaPrecision::Discrete && r_up.phase == Web::ScrollGesturePhase::None
                && approx_point(r_up.delta, QPointF(0.0, -120.0)) && approx_point(r_up.tick_120ths, QPointF(0.0, -120.0))
                && r_horiz.dispatch && r_horiz.precision == Web::WheelDeltaPrecision::Discrete && r_horiz.phase == Web::ScrollGesturePhase::None
                && approx_point(r_horiz.delta, QPointF(-120.0, 0.0)) && approx_point(r_horiz.tick_120ths, QPointF(-120.0, 0.0)),
            QStringLiteral("%1: wheel clicks stay Discrete with None phase and unchanged delta/tick").arg(QLatin1String(label)).toUtf8().constData());
    }

    auto const r_tp_update = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, -10), QPoint(0, -30), Qt::NoModifier, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/true,
        eff_reduced_switch_on,
        jump_reduced);
    auto const r_tp_momentum = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, -8), QPoint(0, -24), Qt::NoModifier, Qt::ScrollMomentum, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/true,
        eff_reduced_switch_on,
        jump_reduced);
    auto const r_tp_end_zero = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, 0), QPoint(0, 0), Qt::NoModifier, Qt::ScrollEnd, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/true,
        eff_reduced_switch_on,
        jump_reduced);
    check(r_tp_update.dispatch && r_tp_update.precision == Web::WheelDeltaPrecision::Precise
            && r_tp_update.phase == Web::ScrollGesturePhase::None
            && approx_point(r_tp_update.delta, QPointF(0.0, 10.0)),
        "reduced motion: touchpad ScrollUpdate stays 1:1 Precise with None phase");
    check(!r_tp_momentum.dispatch && r_tp_momentum.phase == Web::ScrollGesturePhase::None,
        "reduced motion: touchpad ScrollMomentum is still dropped");
    check(!r_tp_end_zero.dispatch && r_tp_end_zero.phase == Web::ScrollGesturePhase::None,
        "reduced motion: zero-delta touchpad ScrollEnd is still dropped");

    // Touchpad ScrollBegin / ScrollUpdate stay 1:1 with phase cleared when smooth scrolling is off.
    auto const tp_wayland_smooth = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, -10), QPoint(0, -30), Qt::NoModifier, Qt::ScrollBegin, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/true,
        /*smooth_scrolling=*/true,
        /*engine_wheel_steps_jump=*/false);
    auto const tp_wayland_off = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, -10), QPoint(0, -30), Qt::NoModifier, Qt::ScrollBegin, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/true,
        /*smooth_scrolling=*/false,
        /*engine_wheel_steps_jump=*/false);
    check(tp_wayland_smooth.dispatch
            && tp_wayland_smooth.precision == Web::WheelDeltaPrecision::Precise
            && tp_wayland_smooth.phase == Web::ScrollGesturePhase::Ongoing
            && tp_wayland_off.dispatch
            && tp_wayland_off.precision == Web::WheelDeltaPrecision::Precise
            && tp_wayland_off.phase == Web::ScrollGesturePhase::None
            && approx_point(tp_wayland_off.delta, tp_wayland_smooth.delta)
            && approx_point(tp_wayland_off.tick_120ths, tp_wayland_smooth.tick_120ths),
        "smooth off: Wayland touchpad ScrollBegin keeps 1:1 delta/tick and clears phase");

    auto const tp_non_wayland_smooth = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, -12), QPoint(0, 0), Qt::NoModifier, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/false,
        /*smooth_scrolling=*/true,
        /*engine_wheel_steps_jump=*/false);
    auto const tp_non_wayland_off = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, -12), QPoint(0, 0), Qt::NoModifier, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/false,
        /*smooth_scrolling=*/false,
        /*engine_wheel_steps_jump=*/false);
    check(tp_non_wayland_smooth.dispatch
            && tp_non_wayland_smooth.phase == Web::ScrollGesturePhase::Ongoing
            && tp_non_wayland_off.dispatch
            && tp_non_wayland_off.precision == Web::WheelDeltaPrecision::Precise
            && tp_non_wayland_off.phase == Web::ScrollGesturePhase::None
            && approx_point(tp_non_wayland_off.delta, tp_non_wayland_smooth.delta)
            && approx_point(tp_non_wayland_off.tick_120ths, tp_non_wayland_smooth.tick_120ths),
        "smooth off: non-Wayland touchpad ScrollUpdate keeps 1:1 delta/tick and clears phase");

    // Touchpad ScrollEnd with zero delta: dispatched when smooth on (starts fling), dropped when off.
    auto const tp_end_zero_on = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, 0), QPoint(0, 0), Qt::NoModifier, Qt::ScrollEnd, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/true,
        /*smooth_scrolling=*/true,
        /*engine_wheel_steps_jump=*/false);
    auto const tp_end_zero_off = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, 0), QPoint(0, 0), Qt::NoModifier, Qt::ScrollEnd, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/true,
        /*smooth_scrolling=*/false,
        /*engine_wheel_steps_jump=*/false);
    check(tp_end_zero_on.dispatch && tp_end_zero_on.phase == Web::ScrollGesturePhase::Ended
            && !tp_end_zero_off.dispatch && tp_end_zero_off.phase == Web::ScrollGesturePhase::None,
        "smooth off: zero-delta ScrollEnd is dropped so touchpad flick glide does not start");

    // Touchpad ScrollEnd with non-zero delta still scrolls its final movement without starting a fling.
    auto const tp_end_move_off = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, -5), QPoint(0, -15), Qt::NoModifier, Qt::ScrollEnd, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/true,
        /*smooth_scrolling=*/false,
        /*engine_wheel_steps_jump=*/false);
    check(tp_end_move_off.dispatch
            && tp_end_move_off.precision == Web::WheelDeltaPrecision::Precise
            && approx_point(tp_end_move_off.delta, QPointF(0.0, 5.0))
            && tp_end_move_off.phase == Web::ScrollGesturePhase::None,
        "smooth off: non-zero ScrollEnd dispatches final delta with None phase");

    // Momentum events pass through when smooth on and are dropped when smooth off.
    auto const momentum_on = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, -8), QPoint(0, -24), Qt::NoModifier, Qt::ScrollMomentum, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/true,
        /*smooth_scrolling=*/true,
        /*engine_wheel_steps_jump=*/false);
    auto const momentum_off = Ravel::compute_wheel_input(
        make_wheel_event(QPoint(0, -8), QPoint(0, -24), Qt::NoModifier, Qt::ScrollMomentum, Qt::MouseEventSynthesizedBySystem),
        /*is_wayland=*/true,
        /*smooth_scrolling=*/false,
        /*engine_wheel_steps_jump=*/false);
    check(momentum_on.dispatch && momentum_on.phase == Web::ScrollGesturePhase::Momentum
            && !momentum_off.dispatch && momentum_off.phase == Web::ScrollGesturePhase::None,
        "smooth off: ScrollMomentum events are dropped");
}

void test_effective_smooth_scrolling_modes()
{
    check(!Ravel::motion_mode_reduces_motion(u"full"), "motion_mode_reduces_motion(full) is false");
    check(Ravel::motion_mode_reduces_motion(u"reduced"), "motion_mode_reduces_motion(reduced) is true");
    check(Ravel::motion_mode_reduces_motion(u"off"), "motion_mode_reduces_motion(off) is true");
    check(Ravel::effective_smooth_scrolling(true, u"full"), "effective_smooth_scrolling(true, full) is true");
    check(!Ravel::effective_smooth_scrolling(false, u"full"), "effective_smooth_scrolling(false, full) is false");
    check(!Ravel::effective_smooth_scrolling(true, u"reduced"), "effective_smooth_scrolling(true, reduced) is false");
    check(!Ravel::effective_smooth_scrolling(true, u"off"), "effective_smooth_scrolling(true, off) is false");
    check(!Ravel::effective_smooth_scrolling(false, u"reduced"), "effective_smooth_scrolling(false, reduced) is false");
}

void test_platform_reports_scroll_momentum()
{
    check(Ravel::RavelWebApplication::platform_reports_scroll_momentum_for_qt_platform(u"cocoa"),
        "platform_reports_scroll_momentum is true on cocoa");
    check(!Ravel::RavelWebApplication::platform_reports_scroll_momentum_for_qt_platform(u"wayland"),
        "platform_reports_scroll_momentum is false on wayland");
    check(!Ravel::RavelWebApplication::platform_reports_scroll_momentum_for_qt_platform(u"wayland-egl"),
        "platform_reports_scroll_momentum is false on wayland-egl");
    check(!Ravel::RavelWebApplication::platform_reports_scroll_momentum_for_qt_platform(u"xcb"),
        "platform_reports_scroll_momentum is false on xcb");
    check(!Ravel::RavelWebApplication::platform_reports_scroll_momentum_for_qt_platform(u"offscreen"),
        "platform_reports_scroll_momentum is false on offscreen");
    check(!Ravel::RavelWebApplication::platform_reports_scroll_momentum_for_qt_platform(u""),
        "platform_reports_scroll_momentum is false for empty platform name");

    auto libexec_or_error = Ravel::RavelWebApplication::resolve_ladybird_libexec_dir();
    check(!libexec_or_error.is_error(),
        "RavelWebApplication::resolve_ladybird_libexec_dir succeeds for momentum check");
    if (libexec_or_error.is_error())
        return;

    char arg0[] = "ravel-wheel-input-tests";
    char temp_profile[] = "--temporary-profile";
    char headless_flag[] = "--headless";
    char* argv[3] = { arg0, temp_profile, headless_flag };
    Vector<AK::StringView> views;
    for (auto* arg : argv)
        views.append(AK::StringView(arg, std::strlen(arg)));
    Main::Arguments args {
        .argc = 3,
        .argv = argv,
        .strings = views.span(),
    };

    auto app_or_error = Ravel::RavelWebApplication::create(
        args,
        libexec_or_error.release_value(),
        Ravel::RavelWebApplication::EventLoopMode::QtGui,
        Ravel::RavelWebApplication::ProcessCoordination::Isolated);
    check(!app_or_error.is_error(), "RavelWebApplication creates cleanly in QtGui mode");
    if (app_or_error.is_error())
        return;

    auto web_app = app_or_error.release_value();
    WebView::Application const& base_app = *web_app;
    check(!base_app.platform_reports_scroll_momentum(),
        "RavelWebApplication::platform_reports_scroll_momentum() returns false on Linux/offscreen so compositor fling activates");

    web_app->sync_preferred_motion(true);
    check(web_app->synced_preferred_motion() == Web::CSS::PreferredMotion::Reduce,
        "RavelWebApplication::sync_preferred_motion(true) sets PreferredMotion::Reduce");
    web_app->sync_preferred_motion(false);
    check(web_app->synced_preferred_motion() == Web::CSS::PreferredMotion::NoPreference,
        "RavelWebApplication::sync_preferred_motion(false) sets PreferredMotion::NoPreference");
}

}

int main(int argc, char* argv[])
{
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QApplication app(argc, argv);

    test_discrete_vertical_and_horizontal_signs();
    test_wheel_scroll_lines_setting();
    test_alt_and_shift_modifiers_on_discrete_and_precise_deltas();
    test_wayland_touchpad_scaling();
    test_smooth_scroll_switch_wheel_and_touchpad();
    test_effective_smooth_scrolling_modes();
    test_platform_reports_scroll_momentum();

    if (g_failed != 0) {
        std::cerr << "ravel-wheel-input-tests: FAILED (" << g_failed << " check(s) failed)\n";
        return 1;
    }
    std::cout << "ravel-wheel-input-tests: PASS\n";
    return 0;
}
