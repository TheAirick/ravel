#pragma once

#include <QRectF>
#include <QSizeF>

#include <algorithm>
#include <vector>

namespace Ravel {

// RAV-182: the road the welcome's ribbon travels, and nothing about how it is drawn.
//
// One big turn around the place where the icon will be: down the right side, along the bottom, up the
// left, and into the arm of the icon's R. The ribbon is the stretch of road between its tail and its
// head, so it can only move the way a train does. The maths and every number are the approved mockup's
// (docs/design/rav-182/welcome-mockup.html).
struct RibbonLayout {
    QSizeF window;
    QRectF mark; // where the finished icon lands

    bool narrow() const { return window.width() < 1080; }
    double halfWidth() const { return window.width() < 560 ? 12 : narrow() ? 14 : std::clamp(window.width() * .0205, 18.0, 28.0); }
    bool operator==(RibbonLayout const&) const = default;
};

class RibbonTrack {
public:
    static constexpr double Step = 2.0; // one sample every 2 px

    struct Sample {
        float x, y, z;    // the middle of the ribbon; z is towards the viewer
        float inMark;     // 0 on the way, 1 inside the R
        float wx, wy, wz; // half its width, as a vector
    };

    static RibbonTrack build(RibbonLayout const& layout); // quick: a millisecond or so

    bool isEmpty() const { return m_samples.size() < 2; }
    std::vector<Sample> const& samples() const { return m_samples; }
    double length() const { return m_samples.empty() ? 0 : (m_samples.size() - 1) * Step; }
    RibbonLayout const& layout() const { return m_layout; }
    double unit() const { return m_layout.mark.width() / 512.0; } // one icon unit in px

    // Places along the way, px from its start.
    double door() const { return m_door; } // where it comes into view
    double join() const { return m_join; } // where the sweep runs into the last stretch
    double arm() const { return m_arm; }   // where the R begins
    // The part of the R that lies exactly behind another part of it, and is never seen.
    double hiddenBegin() const { return m_hiddenBegin; }
    double hiddenEnd() const { return m_hiddenEnd; }

private:
    std::vector<Sample> m_samples;
    RibbonLayout m_layout;
    double m_door { 0 }, m_join { 0 }, m_arm { 0 }, m_hiddenBegin { 0 }, m_hiddenEnd { 0 };
};

}
