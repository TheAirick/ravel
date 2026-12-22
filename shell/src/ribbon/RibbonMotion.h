#pragma once

#include "ribbon/RibbonTrack.h"

namespace Ravel {

// RAV-182: the one run of the welcome's ribbon. From just before its front reaches the R this is the
// ending Erik approved, number for number; before that it comes in from outside and joins that ending
// at the same place, speed and acceleration. It only ever gets faster until the R begins to form.
class RibbonMotion {
public:
    RibbonMotion() = default;                      // waiting, far outside the window
    explicit RibbonMotion(RibbonTrack const& track); // about to come into view

    double head() const { return m_head; }
    double tail() const { return m_tail; }
    double runMs() const { return m_run; } // how long the whole run takes
    bool hasLanded() const { return m_time >= m_run; }
    float landing() const; // 0..1: how far the ribbon has turned into the icon's own drawing

    bool advance(double ms); // true while there is more to come

private:
    struct Place {
        double at { 0 }, speed { 0 }, acceleration { 0 };
    };
    struct End { // the head or the tail
        double to { 0 }, go { 0 }, ms { 1 };       // the approved ending
        double from { 0 }, speed { 0 };            // the way in, up to where they meet
        Place meet;
    };
    static Place ending(End const& end, double t);
    double place(End const& end) const;

    End m_front, m_back;
    double m_head { 2 }, m_tail { 0 }, m_arm { 1e9 }, m_end { 2 };
    double m_time { 0 }, m_extra { 0 }, m_meet { 1 }, m_run { 1 };
};

}
