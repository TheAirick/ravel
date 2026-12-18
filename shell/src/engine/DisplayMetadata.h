#pragma once

#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/Types.h>

#include <QGuiApplication>
#include <QObject>
#include <QScreen>
#include <QWindow>

#include <cmath>
#include <memory>

namespace Ravel {

struct DisplayMetadataSnapshot {
    Optional<u64> display_id;
    double refresh_rate { 60.0 };
    double device_pixel_ratio { 1.0 };
    Optional<float> high_dynamic_range_headroom;

    bool operator==(DisplayMetadataSnapshot const&) const = default;
};

// Maps Qt screens/windows to Ladybird display metadata (per-screen grouping ID,
// sanitized refresh rate preserving fractional Hz such as 164.9 / 59.94, and
// effective device pixel ratio). Supports per-window simulated screens in tests.
class DisplayMetadataRegistry {
public:
    static constexpr double kDefaultRefreshRate = 60.0;
    static constexpr double kMinValidRefreshRate = 1.0;
    static constexpr double kMaxValidRefreshRate = 1000.0;

    static double sanitize_refresh_rate(double hz)
    {
        if (!std::isfinite(hz) || hz < kMinValidRefreshRate || hz > kMaxValidRefreshRate)
            return kDefaultRefreshRate;
        return hz;
    }

    static double sanitize_device_pixel_ratio(double dpr)
    {
        if (!std::isfinite(dpr) || dpr <= 0.0)
            return 1.0;
        return dpr;
    }

    static DisplayMetadataRegistry& instance()
    {
        static DisplayMetadataRegistry registry;
        return registry;
    }

    // Stable per-process grouping key for Qt screens (mirrors upstream Ladybird
    // WindowScreenObserver on Linux/Wayland, and removes destroyed QScreen entries
    // so a future QScreen allocated at the same address gets a fresh display_id).
    Optional<u64> display_id_for_screen(QScreen* screen)
    {
        if (!screen)
            return {};
        if (auto existing = m_state->screen_ids.get(screen); existing.has_value())
            return existing.value();

        u64 const assigned = m_state->next_display_id++;
        m_state->screen_ids.set(screen, assigned);
        std::weak_ptr<State> weak_state = m_state;
        QObject::connect(screen, &QObject::destroyed, screen, [weak_state, screen]() {
            if (auto state = weak_state.lock())
                state->screen_ids.remove(screen);
        });
        return assigned;
    }

    // Test-only per-window simulated screen override (empty in production).
    void set_simulated_screen_for_window(QWindow const* window, DisplayMetadataSnapshot snapshot)
    {
        if (!window)
            return;
        snapshot.refresh_rate = sanitize_refresh_rate(snapshot.refresh_rate);
        snapshot.device_pixel_ratio = sanitize_device_pixel_ratio(snapshot.device_pixel_ratio);
        bool const is_new = !m_state->simulated_windows.contains(window);
        m_state->simulated_windows.set(window, snapshot);
        if (is_new) {
            auto* mutable_window = const_cast<QWindow*>(window);
            std::weak_ptr<State> weak_state = m_state;
            QObject::connect(mutable_window, &QObject::destroyed, mutable_window, [weak_state, window]() {
                if (auto state = weak_state.lock())
                    state->simulated_windows.remove(window);
            });
        }
    }

    void clear_simulated_screen_for_window(QWindow const* window)
    {
        if (!window)
            return;
        m_state->simulated_windows.remove(window);
    }

    void clear_all_simulated_screens()
    {
        m_state->simulated_windows.clear();
    }

    Optional<DisplayMetadataSnapshot> simulated_screen_for_window(QWindow const* window) const
    {
        if (!window)
            return {};
        return m_state->simulated_windows.get(window).copy();
    }

    DisplayMetadataSnapshot snapshot_for_window(QWindow const* window, double window_dpr = 0.0)
    {
        if (auto sim = simulated_screen_for_window(window); sim.has_value())
            return *sim;

        QScreen* screen = window ? window->screen() : nullptr;
        if (!screen)
            screen = QGuiApplication::primaryScreen();

        double const raw_hz = screen ? static_cast<double>(screen->refreshRate()) : kDefaultRefreshRate;
        double const raw_dpr = (std::isfinite(window_dpr) && window_dpr > 0.0)
            ? window_dpr
            : (window
                    ? static_cast<double>(window->devicePixelRatio())
                    : (screen ? static_cast<double>(screen->devicePixelRatio()) : 1.0));

        return DisplayMetadataSnapshot {
            .display_id = display_id_for_screen(screen),
            .refresh_rate = sanitize_refresh_rate(raw_hz),
            .device_pixel_ratio = sanitize_device_pixel_ratio(raw_dpr),
            .high_dynamic_range_headroom = {},
        };
    }

private:
    struct State {
        u64 next_display_id { 1 };
        HashMap<QScreen*, u64> screen_ids;
        HashMap<QWindow const*, DisplayMetadataSnapshot> simulated_windows;
    };

    DisplayMetadataRegistry()
        : m_state(std::make_shared<State>())
    {
    }

    std::shared_ptr<State> m_state;
};

}
