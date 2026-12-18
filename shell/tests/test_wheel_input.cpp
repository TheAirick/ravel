#include "engine/RavelWebApplication.h"
#include "engine/WheelInput.h"

#include <AK/Vector.h>
#include <LibMain/Main.h>

#include <QApplication>
#include <QPoint>
#include <QPointF>
#include <QWheelEvent>

#include <cmath>
#include <cstring>
#include <iostream>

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
    test_platform_reports_scroll_momentum();

    if (g_failed != 0) {
        std::cerr << "ravel-wheel-input-tests: FAILED (" << g_failed << " check(s) failed)\n";
        return 1;
    }
    std::cout << "ravel-wheel-input-tests: PASS\n";
    return 0;
}
