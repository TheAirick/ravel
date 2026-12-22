#include "ribbon/RibbonMotion.h"

#include <algorithm>
#include <cmath>

namespace Ravel {

namespace {
constexpr std::array<float, 6> Lifts { 124, 34, 124, 34, 124, 0 };
}

double RibbonMotion::restHead(RibbonTrack const& track, int step)
{
    auto const& p = track.piece(step);
    return p ? p->head : 0;
}

double RibbonMotion::restTail(RibbonTrack const& track, int step)
{
    auto const& p = track.piece(step);
    return p ? p->tail : 0;
}

float RibbonMotion::landing(RibbonTrack const& track) const
{
    if (m_landed)
        return 1;
    if (m_step != RibbonTrack::Ending)
        return 0;
    double const x = std::clamp((90 - (restTail(track, m_step) - m_tail.at)) / 90, 0.0, 1.0);
    return static_cast<float>(x * x * (3 - 2 * x) * .99);
}

void RibbonMotion::placeAtStart()
{
    m_head = {};
    m_tail = {};
    m_head.at = 2;
    m_step = 0;
    m_time = m_run = m_total = 0;
    m_landed = false;
}

void RibbonMotion::jump(RibbonTrack const& track, int step)
{
    m_head = {};
    m_tail = {};
    m_head.at = restHead(track, step);
    m_tail.at = restTail(track, step);
    m_step = step;
    m_time = m_run = m_total = 0;
    m_landed = step == RibbonTrack::Ending;
    m_lifts = Lifts;
}

void RibbonMotion::go(RibbonTrack const& track, int step, double ms, bool drift)
{
    double const toHead = restHead(track, step), toTail = restTail(track, step);
    m_step = step;
    m_time = 0;
    m_run = ms;
    m_total = ms + (drift ? DriftMs : 0);
    m_landed = false;
    double const slow = drift ? (toHead < m_head.at ? -Drift : Drift) : 0;
    auto plan = [&](End& e, double to, double time) {
        e.p0 = e.at;
        e.v0 = e.speed;
        e.drift = slow;
        e.p1 = to - slow;
        e.v1 = 3 * slow / DriftMs;
        e.a0 = 9 * (e.p1 - e.p0) / time / time;
        e.time = time;
        e.to = to;
    };
    plan(m_head, toHead, step == RibbonTrack::Ending ? ms * .84 : ms * .97);
    plan(m_tail, toTail, ms);
}

void RibbonMotion::stopDrift(RibbonTrack const& track)
{
    if (!isMoving() || m_head.drift == 0)
        return;
    if (isDrifting()) { // nearly there: stay where it is
        m_total = m_time;
        m_head.speed = m_tail.speed = 0;
        return;
    }
    // Keep the arrival and end it there, at a standstill, from the present place and speed.
    double const left = std::max(m_run - m_time, 200.0);
    Place const h = place(m_head, m_time), t = place(m_tail, m_time);
    m_time = 0;
    m_run = m_total = left;
    m_head = { h.position, h.speed, h.position, h.speed, h.acceleration, restHead(track, m_step), 0, left * .97, restHead(track, m_step), 0 };
    m_tail = { t.position, t.speed, t.position, t.speed, t.acceleration, restTail(track, m_step), 0, left, restTail(track, m_step), 0 };
}

// A fifth-order curve: place, speed and acceleration all run on from the start values given.
RibbonMotion::Place RibbonMotion::place(End const& e, double t)
{
    if (t >= e.time) {
        double const x = std::clamp((t - e.time) / DriftMs, 0.0, 1.0), left = 1 - x;
        return { e.to - e.drift * left * left * left, 3 * e.drift / DriftMs * left * left, -6 * e.drift / DriftMs / DriftMs * left };
    }
    double const T = e.time, x = t / T, D = e.p1 - e.p0, a = e.v0 * T, b = e.v1 * T, c = e.a0 * T * T;
    double const k3 = 10 * D - 6 * a - 4 * b - 1.5 * c, k4 = -15 * D + 8 * a + 7 * b + 1.5 * c, k5 = 6 * D - 3 * a - 3 * b - .5 * c;
    return {
        e.p0 + x * (a + x * (c / 2 + x * (k3 + x * (k4 + x * k5)))),
        (a + x * (c + x * (3 * k3 + x * (4 * k4 + x * 5 * k5)))) / T,
        (c + x * (6 * k3 + x * (12 * k4 + x * 20 * k5))) / T / T,
    };
}

bool RibbonMotion::advance(RibbonTrack const& track, double ms)
{
    if (!isMoving())
        return false;
    m_time = std::min(m_total, m_time + ms);
    Place const h = place(m_head, m_time), t = place(m_tail, m_time);
    m_head.speed = h.speed;
    m_tail.speed = t.speed;
    m_tail.at = std::clamp(t.position, 0.0, std::max(0.0, track.length() - 2));
    m_head.at = std::clamp(h.position, m_tail.at + 2, track.length());

    // On the short way to the R the figures take turns from the one it starts at, so the last figure
    // always passes over the run into the R.
    std::array<float, 6> want = Lifts;
    if (auto const from = track.skippedFrom()) {
        for (int k = 0; k <= *from; ++k)
            want[k] = (*from - k) % 2 ? 34.f : 124.f;
    }
    float const f = static_cast<float>(1 - std::exp(-ms / 90));
    for (size_t k = 0; k < want.size(); ++k)
        m_lifts[k] += (want[k] - m_lifts[k]) * f;

    if (isMoving())
        return true;
    m_head.speed = m_tail.speed = 0;
    m_landed = m_step == RibbonTrack::Ending;
    return false;
}

void RibbonMotion::moveTo(RibbonTrack const& from, RibbonTrack const& to)
{
    if (!isMoving()) {
        m_head.at = from.mapTo(to, m_head.at);
        m_tail.at = from.mapTo(to, m_tail.at);
        return;
    }
    auto carry = [&](End& e, double rest) {
        Place const now = place(e, m_time);
        double here = 1, there = 1;
        double const at = from.mapTo(to, e.at, &here), arrive = from.mapTo(to, e.p1, &there);
        e.p0 = e.at = at; // the rest of the same curve, on the new track
        e.v0 = e.speed = now.speed * here;
        e.a0 = now.acceleration * here;
        e.p1 = arrive;
        e.v1 *= there;
        e.to = rest;
        e.drift = rest - arrive;
        e.time -= m_time; // negative once it is in the slow last part, which keeps its place in it
    };
    carry(m_head, restHead(to, m_step));
    carry(m_tail, restTail(to, m_step));
    m_run -= m_time;
    m_total -= m_time;
    m_time = 0;
}

}
