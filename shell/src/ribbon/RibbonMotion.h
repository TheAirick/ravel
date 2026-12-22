#pragma once

#include "ribbon/RibbonTrack.h"

#include <array>

namespace Ravel {

// RAV-201: where the ribbon is on its track. A head and a tail, and how both get to where the step
// wants them. Position and speed always run on smoothly from what came before, so a new step, Back,
// or a new window size can come at any moment.
class RibbonMotion {
public:
    static constexpr double Drift = 84;     // px still to go when the ribbon has arrived
    static constexpr double DriftMs = 7000; // and how long it takes over them
    static constexpr int Steps = RibbonTrack::MaxFigures; // 0..4; the next one is the ending

    double head() const { return m_head.at; }
    double tail() const { return m_tail.at; }
    double headSpeed() const { return m_head.speed; } // px per ms
    int step() const { return m_step; }
    bool isMoving() const { return m_time < m_total; }
    bool isDrifting() const { return isMoving() && m_time >= m_run; }
    bool hasLanded() const { return m_landed; }
    // 0..1: how far the ribbon has turned into the icon's own drawing.
    float landing(RibbonTrack const& track) const;
    // How high each figure travels, so two figures that meet on the way pass over each other.
    std::array<float, 6> const& lifts() const { return m_lifts; }

    void placeAtStart();                               // outside, before the first way in
    void jump(RibbonTrack const& track, int step);     // at rest on a step, at once
    void go(RibbonTrack const& track, int step, double ms, bool drift);
    void stopDrift(RibbonTrack const& track);          // arrive without the slow last part
    bool advance(RibbonTrack const& track, double ms); // true while there is more to come
    // The same place, speed and destination on a new track.
    void moveTo(RibbonTrack const& from, RibbonTrack const& to);

private:
    struct End {
        double at { 0 }, speed { 0 };
        double p0 { 0 }, v0 { 0 }, a0 { 0 }, p1 { 0 }, v1 { 0 }, time { 1 }, to { 0 }, drift { 0 };
    };
    struct Place {
        double position, speed, acceleration;
    };
    static Place place(End const& end, double t);
    static double restHead(RibbonTrack const& track, int step);
    static double restTail(RibbonTrack const& track, int step);

    End m_head, m_tail;
    int m_step { 0 };
    double m_time { 0 }, m_run { 0 }, m_total { 0 };
    bool m_landed { false };
    std::array<float, 6> m_lifts { 124, 34, 124, 34, 124, 0 };
};

}
