#include "ribbon/RibbonMotion.h"

#include <algorithm>
#include <cmath>

namespace Ravel {

namespace {
constexpr double EndingMs = 1500;
}

RibbonMotion::RibbonMotion(RibbonTrack const& track)
    : m_head(track.door())
    , m_arm(track.arm())
    , m_end(track.length())
{
    // How far the front and the end still had to go in the approved ending, which sets its pace.
    double const W = track.layout().window.width(), H = track.layout().window.height();
    bool const narrow = track.layout().narrow();
    m_front.to = track.length();
    m_front.go = narrow ? 1410 + 1.51 * (W - 374) : 2514 + .472 * (W - 1280) + 1.245 * (H - 800);
    m_front.ms = EndingMs * .84;
    m_back.to = m_arm;
    m_back.go = narrow ? 2886 + 1.75 * (W - 374) : 3696 + .972 * (W - 1280) + 1.05 * (H - 800);
    m_back.ms = EndingMs;

    // The moment of that ending at which its front is where the sweep ends.
    double a = 0, b = m_front.ms;
    for (int i = 0; i < 40; ++i) {
        double const middle = (a + b) / 2;
        (ending(m_front, middle).at < track.join() - 30 ? a : b) = middle;
    }
    m_meet = a;
    m_front.meet = ending(m_front, a);
    m_back.meet = ending(m_back, a);
    double const way = m_front.meet.at - track.door();
    m_extra = std::max(0.0, 16 * std::round((way / (.70 * m_front.meet.speed) - a) / 16));
    m_run = m_extra + EndingMs;
    m_front.from = track.door();
    m_front.speed = std::max(.2, 2 * way / (m_extra + a) - m_front.meet.speed); // it only ever gets faster
}

RibbonMotion::Place RibbonMotion::ending(End const& e, double t)
{
    double const x = std::min(1.0, t / e.ms), D = e.go, T = e.ms;
    return {
        e.to - D * (1 - (4.5 - (3.5 + (1.5 - 1.5 * x) * x) * x) * x * x),
        D * x * (9 - (10.5 + (6 - 7.5 * x) * x) * x) / T,
        D * (9 - (21 + (18 - 30 * x) * x) * x) / T / T,
    };
}

double RibbonMotion::place(End const& e) const
{
    double const T = m_extra + m_meet, x = m_time / T;
    if (x >= 1)
        return ending(e, m_time - m_extra).at;
    // A fifth-order curve: place, speed and acceleration all run on into the ending.
    double const D = e.meet.at - e.from, a = e.speed * T, b = e.meet.speed * T, c = e.meet.acceleration * T * T;
    double const k3 = 10 * D - 6 * a - 4 * b + .5 * c, k4 = -15 * D + 8 * a + 7 * b - c, k5 = 6 * D - 3 * a - 3 * b + .5 * c;
    return e.from + x * (a + x * x * (k3 + x * (k4 + x * k5)));
}

bool RibbonMotion::advance(double ms)
{
    if (hasLanded())
        return false;
    m_time = std::min(m_run, m_time + ms);
    m_tail = std::clamp(place(m_back), 0.0, std::max(0.0, m_end - 2));
    m_head = std::clamp(place(m_front), m_tail + 2, m_end);
    return !hasLanded();
}

float RibbonMotion::landing() const
{
    if (hasLanded())
        return 1;
    double const x = std::clamp((90 - (m_arm - m_tail)) / 90, 0.0, 1.0);
    return static_cast<float>(x * x * (3 - 2 * x) * .99);
}

}
