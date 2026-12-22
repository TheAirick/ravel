#pragma once

#include "ribbon/RibbonMotion.h"
#include "ribbon/RibbonTrack.h"

#include <cstdint>
#include <vector>

namespace Ravel {

// RAV-201: the ribbon's shape at one moment, ready to draw. The graphics card and the still picture
// drawn without one both use exactly these numbers.
struct RibbonMesh {
    // One strip, two points per cross-section.
    static constexpr int Sections = 1600;
    static constexpr int SimpleSections = 600; // while moving, on a computer that can't keep up
    static constexpr int CapSections = 48;  // the rounded front and the cut tail need finer ones
    static constexpr int ShadowSections = 800;
    static constexpr float ShiftX = .44f;   // which way shadows fall, px per px of height
    static constexpr float ShiftY = .60f;

    struct Vertex {
        float x, y, z;                  // px; z is towards the viewer
        float nx, ny, nz;               // the way it faces, with its soft ripples
        float wx, wy, wz;               // unit vector across the ribbon
        float sheen, across, half, inMark;
        float fromLeft, fromRight, along; // px to the two edges, and px along the track
    };
    struct ShadowVertex {
        float x, y;
        float across, half, blur, fade;
    };

    std::vector<Vertex> vertices;             // 2 per section
    std::vector<uint16_t> indices;            // triangles, far to near, only what can be seen
    std::vector<ShadowVertex> shadowVertices; // a strip; 2 per section
    float landing { 0 };                      // 1: it is the icon now
    float trackLength { 1 };

    void build(RibbonTrack const& track, RibbonMotion const& motion, bool withShadow, int sections = Sections);

private:
    struct Order {
        float z;
        uint16_t section;
    };
    std::vector<Order> m_order;
};

}
