#include "ribbon/RibbonMesh.h"

#include <algorithm>
#include <cmath>

namespace Ravel {

namespace {

struct V3 {
    float x { 0 }, y { 0 }, z { 0 };
    V3 operator+(V3 o) const { return { x + o.x, y + o.y, z + o.z }; }
    V3 operator-(V3 o) const { return { x - o.x, y - o.y, z - o.z }; }
    V3 operator*(float k) const { return { x * k, y * k, z * k }; }
};
float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
V3 normalize(V3 a) { return a * (1 / std::max(1e-6f, std::sqrt(dot(a, a)))); }

struct Section {
    V3 middle, half;
    float inMark;
};

// The track at any place between two samples.
class Reader {
public:
    Reader(RibbonTrack const& track, std::array<float, 6> const& lifts)
        : m_samples(track.samples().data())
        , m_last(static_cast<float>(track.samples().size()) - 1.001f)
        , m_lifts(lifts)
    {
    }
    Section at(float s) const
    {
        float const x = std::clamp(s / static_cast<float>(RibbonTrack::Step), 0.f, m_last);
        int const i = static_cast<int>(x);
        float const f = x - i;
        auto const &a = m_samples[i], &b = m_samples[i + 1];
        auto m = [f](float p, float q) { return p + (q - p) * f; };
        return { { m(a.x, b.x), m(a.y, b.y), m(a.z, b.z) + m_lifts[static_cast<size_t>(a.piece)] },
            { m(a.wx, b.wx), m(a.wy, b.wy), m(a.wz, b.wz) }, m(a.inMark, b.inMark) };
    }

private:
    RibbonTrack::Sample const* m_samples;
    float m_last;
    std::array<float, 6> const& m_lifts;
};

}

void RibbonMesh::build(RibbonTrack const& track, RibbonMotion const& motion, bool withShadow, int sections)
{
    constexpr int Cap = CapSections;
    int const K = sections;
    vertices.resize(static_cast<size_t>(K) * 2);
    indices.clear();
    shadowVertices.clear();
    landing = motion.landing(track);
    trackLength = static_cast<float>(std::max(1.0, track.length()));
    if (track.isEmpty())
        return;

    Reader const read(track, motion.lifts());
    float const head = static_cast<float>(motion.head()), tail = static_cast<float>(motion.tail()), length = head - tail;
    bool const landed = motion.hasLanded();
    float const unit = static_cast<float>(track.unit());
    auto width = [&](float s) {
        V3 const h = read.at(s).half;
        return 2 * std::sqrt(dot(h, h));
    };
    // How the two ends are cut: they become the arm and the foot of the R.
    float const capTail = std::min(width(tail), length * .45f), capHead = std::min(width(head), length * .45f);
    V3 const light = normalize({ -.46f, -.62f, .78f }), glint = normalize(light + V3 { 0, 0, 1 });

    float const W = static_cast<float>(track.layout().window.width()), H = static_cast<float>(track.layout().window.height());
    m_order.clear();
    float previousZ = 0;
    bool previousSeen = false, previousHidden = false;
    for (int j = 0; j < K; ++j) {
        float lo = 0, hi = 1, s;
        if (j < Cap) {
            float e = float(j) / Cap;
            e *= e;
            s = tail + capTail * e;
            hi = .055f + .945f * std::sqrt(1 - (1 - e) * (1 - e));
        } else if (j >= K - Cap) {
            float e = float(K - 1 - j) / Cap;
            e *= e;
            s = head - capHead * e;
            float const y = std::clamp(1 - e * 7.6f, 0.f, 1.f);
            lo = .75f * (1 - std::sqrt(std::max(0.f, 1 - (1 - e) * (1 - e))));
            hi = 1 - .25f * (1 - std::sqrt(1 - y * y));
        } else {
            s = tail + capTail + (length - capTail - capHead) * float(j - Cap) / (K - 2 * Cap);
        }
        if (landed) {
            lo = 0;
            hi = 1;
        }

        Section const c = read.at(s);
        V3 const along = read.at(s + 7).middle - read.at(s - 7).middle;
        V3 const T = normalize(along + V3 { 1e-4f, 0, 0 }), W3 = normalize(c.half - T * dot(c.half, T));
        V3 n = cross(T, W3);
        if (n.z < 0)
            n = n * -1;
        float const fromHead = head - s; // ripples belong to the ribbon and travel with it
        n = n + T * (.17f * std::sin(fromHead / 88) + .11f * std::sin(fromHead / 37 + 1.3f));
        float const th = dot(T, glint), across2 = std::max(0.f, 1 - th * th);
        float const sheen = across2 * across2 * across2 * across2 * across2 * across2; // sqrt(..)^12

        float const half = std::sqrt(dot(c.half, c.half));
        float const flat = std::max(.5f, std::hypot(c.half.x, c.half.y));
        V3 const g = landed ? c.half * (1 + .6f * unit / std::max(half, .01f)) : c.half;
        // One more pixel on each side, for soft edges without multisampling.
        float const more = 1 / flat, px = (hi - lo) * 2 * flat;
        auto put = [&](Vertex& v, float across, float fromLeft, float fromRight) {
            V3 const p = c.middle + g * across;
            v = { p.x, p.y, p.z, n.x, n.y, n.z, W3.x, W3.y, W3.z, sheen, across, half, c.inMark, fromLeft, fromRight, s };
        };
        put(vertices[j * 2], 1 - 2 * lo + more, -1, px + 1);
        put(vertices[j * 2 + 1], 1 - 2 * hi - more, px + 1, -1);

        bool const seen = c.middle.x > -2 * half && c.middle.x < W + 2 * half && c.middle.y > -2 * half && c.middle.y < H + 2 * half;
        bool const hidden = s > track.hiddenBegin() && s < track.hiddenEnd(); // behind the front of the R
        if (j > 0 && (seen || previousSeen) && !(hidden && previousHidden))
            m_order.push_back({ previousZ + c.middle.z, static_cast<uint16_t>(j - 1) });
        previousZ = c.middle.z;
        previousSeen = seen;
        previousHidden = hidden;
    }

    // Far to near, so what passes over is drawn over. No depth buffer needed.
    std::ranges::stable_sort(m_order, {}, &Order::z);
    indices.reserve(static_cast<size_t>(K) * 6);
    for (Order const& o : m_order) {
        uint16_t const a = o.section * 2;
        for (int const k : { 0, 1, 2, 2, 1, 3 })
            indices.push_back(static_cast<uint16_t>(a + k));
    }

    if (!withShadow)
        return;
    shadowVertices.resize(ShadowSections * 2);
    for (int j = 0; j < ShadowSections; ++j) {
        float const s = tail + length * float(j) / (ShadowSections - 1);
        Section const c = read.at(s);
        V3 const d = read.at(s + 7).middle - read.at(s - 7).middle;
        float const l = std::max(std::hypot(d.x, d.y), 1e-4f), nx = -d.y / l, ny = d.x / l;
        float const half = std::max(1.f, std::abs(c.half.x * nx + c.half.y * ny));
        float const blur = 3 + std::max(c.middle.z, 0.f) * .30f, reach = half + blur;
        float const end = std::clamp(std::min(s - tail, head - s) / (blur + half), 0.f, 1.f);
        float const fade = half / (half + blur * .5f) * std::exp(-c.middle.z * .004f) * end * end * (3 - 2 * end);
        for (int side = 0; side < 2; ++side) {
            float const at = side ? reach : -reach;
            shadowVertices[j * 2 + side] = { c.middle.x + ShiftX * c.middle.z + nx * at, c.middle.y + ShiftY * c.middle.z + ny * at, at, half, blur, fade };
        }
    }
}

}
