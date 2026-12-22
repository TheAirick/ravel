#include "ribbon/RibbonStill.h"

#include <QPainter>
#include <QSvgRenderer>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <algorithm>
#include <cmath>

namespace Ravel {

std::array<std::array<float, 3>, 8> ribbonRamp(RibbonLook const& look)
{
    std::array<std::array<float, 3>, 8> out {};
    for (size_t i = 0; i < out.size(); ++i) {
        QColor const c = look.greys.isEmpty() ? QColor(Qt::gray) : look.greys[std::min<qsizetype>(i, look.greys.size() - 1)];
        out[i] = { std::pow(c.redF(), 2.2f), std::pow(c.greenF(), 2.2f), std::pow(c.blueF(), 2.2f) };
    }
    return out;
}

QByteArray ribbonMarkSvg(QByteArray const& iconSvg)
{
    // The plate and its rim are paths directly in the root; the shadows are groups inside the clipped
    // group. Everything else is the ribbon.
    QByteArray out;
    QXmlStreamReader in(iconSvg);
    QXmlStreamWriter write(&out);
    int depth = 0;
    while (!in.atEnd()) {
        in.readNext();
        if (in.isStartElement()) {
            bool const plate = depth == 1 && in.name() == u"path", shadow = depth == 2 && in.name() == u"g";
            if (plate || shadow) {
                in.skipCurrentElement();
                continue;
            }
            ++depth;
        } else if (in.isEndElement()) {
            --depth;
        }
        if (in.isStartElement() || in.isEndElement() || in.isCharacters())
            write.writeCurrentToken(in);
    }
    return in.hasError() ? QByteArray() : out;
}

QImage ribbonMarkImage(QByteArray const& iconSvg, int size)
{
    QImage image(std::max(1, size), std::max(1, size), QImage::Format_RGBA8888_Premultiplied);
    image.fill(Qt::transparent);
    QSvgRenderer svg(ribbonMarkSvg(iconSvg));
    if (svg.isValid()) {
        QPainter p(&image);
        p.setRenderHint(QPainter::Antialiasing);
        svg.render(&p, QRectF(0, 0, image.width(), image.height()));
    }
    return image;
}

namespace {

float smooth(float a, float b, float x)
{
    x = std::clamp((x - a) / (b - a), 0.f, 1.f);
    return x * x * (3 - 2 * x);
}
float mix(float a, float b, float t) { return a + (b - a) * t; }

// Fills one triangle and hands every covered pixel its three weights.
template<typename Fill>
void triangle(float const (&x)[3], float const (&y)[3], int width, int height, Fill fill)
{
    float const area = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0]);
    if (std::abs(area) < 1e-7f)
        return;
    float const k = 1 / area;
    int const x0 = std::max(0, int(std::floor(std::min({ x[0], x[1], x[2] }) - .5f))), x1 = std::min(width - 1, int(std::ceil(std::max({ x[0], x[1], x[2] }) - .5f)));
    int const y0 = std::max(0, int(std::floor(std::min({ y[0], y[1], y[2] }) - .5f))), y1 = std::min(height - 1, int(std::ceil(std::max({ y[0], y[1], y[2] }) - .5f)));
    // Pixels exactly on an edge two triangles share belong to just one of them.
    auto owns = [&](int a, int b) { float const dx = (x[b] - x[a]) * k, dy = (y[b] - y[a]) * k; return dy < 0 || (dy == 0 && dx > 0); };
    bool const own[3] = { owns(1, 2), owns(2, 0), owns(0, 1) };
    for (int py = y0; py <= y1; ++py) {
        for (int px = x0; px <= x1; ++px) {
            float const cx = px + .5f, cy = py + .5f;
            float const w0 = ((x[1] - cx) * (y[2] - cy) - (y[1] - cy) * (x[2] - cx)) * k;
            float const w1 = ((x[2] - cx) * (y[0] - cy) - (y[2] - cy) * (x[0] - cx)) * k;
            float const w2 = 1 - w0 - w1;
            if (w0 < 0 || w1 < 0 || w2 < 0 || (w0 == 0 && !own[0]) || (w1 == 0 && !own[1]) || (w2 == 0 && !own[2]))
                continue;
            fill(px, py, w0, w1, w2);
        }
    }
}

}

QImage ribbonStill(RibbonMesh const& mesh, RibbonLook const& look, QSizeF window, QSize pixels)
{
    QImage image(pixels, QImage::Format_RGBA8888_Premultiplied);
    image.fill(Qt::transparent);
    if (mesh.vertices.empty() || pixels.isEmpty() || window.isEmpty())
        return image;
    float const scale = pixels.width() / float(window.width());
    int const width = pixels.width(), height = pixels.height();
    auto const ramp = ribbonRamp(look);
    auto pixel = [&](int x, int y) { return image.scanLine(y) + x * 4; };

    // The soft shadow on the window, at a coarse size; overlaps keep the darker one.
    int const sw = std::max(1, int(window.width() / 2.5)), sh = std::max(1, int(window.height() / 2.5));
    std::vector<float> soft(size_t(sw) * sh, 0.f);
    auto const& sv = mesh.shadowVertices;
    for (size_t j = 0; j + 2 < sv.size(); ++j) {
        RibbonMesh::ShadowVertex const* v[3] = { &sv[j], &sv[j + 1], &sv[j + 2] };
        float x[3], y[3];
        for (int i = 0; i < 3; ++i) {
            x[i] = v[i]->x * sw / float(window.width());
            y[i] = v[i]->y * sh / float(window.height());
        }
        triangle(x, y, sw, sh, [&](int px, int py, float a, float b, float c) {
            auto at = [&](float RibbonMesh::ShadowVertex::* m) { return v[0]->*m * a + v[1]->*m * b + v[2]->*m * c; };
            float const half = at(&RibbonMesh::ShadowVertex::half), blur = at(&RibbonMesh::ShadowVertex::blur);
            float const dark = (1 - smooth(half - blur, half + blur, std::abs(at(&RibbonMesh::ShadowVertex::across)))) * at(&RibbonMesh::ShadowVertex::fade);
            float& s = soft[size_t(py) * sw + px];
            s = std::max(s, dark);
        });
    }
    float const tint[3] = { look.shadow.redF(), look.shadow.greenF(), look.shadow.blueF() };
    for (int py = 0; py < height; ++py) {
        float const v = std::clamp((py + .5f) * sh / height - .5f, 0.f, sh - 1.f);
        int const v0 = int(v), v1 = std::min(sh - 1, v0 + 1);
        for (int px = 0; px < width; ++px) {
            float const u = std::clamp((px + .5f) * sw / width - .5f, 0.f, sw - 1.f);
            int const u0 = int(u), u1 = std::min(sw - 1, u0 + 1);
            float const a = mix(mix(soft[size_t(v0) * sw + u0], soft[size_t(v0) * sw + u1], u - u0), mix(soft[size_t(v1) * sw + u0], soft[size_t(v1) * sw + u1], u - u0), v - v0) * float(look.shadowStrength);
            uchar* o = pixel(px, py);
            for (int c = 0; c < 3; ++c)
                o[c] = uchar(std::lround(tint[c] * a * 255));
            o[3] = uchar(std::lround(a * 255));
        }
    }

    // The ribbon seen from the light.
    int const hw = std::max(1, int(window.width())), hh = std::max(1, int(window.height()));
    struct Top {
        float along { -1e9f }, z { -1e9f };
    };
    std::vector<Top> heights(size_t(hw) * hh);
    auto each = [&](auto draw) {
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
            draw(mesh.vertices[mesh.indices[i]], mesh.vertices[mesh.indices[i + 1]], mesh.vertices[mesh.indices[i + 2]]);
    };
    using V = RibbonMesh::Vertex;
    each([&](V const& p, V const& q, V const& r) {
        V const* v[3] = { &p, &q, &r };
        float x[3], y[3];
        for (int i = 0; i < 3; ++i) {
            x[i] = v[i]->x + RibbonMesh::ShiftX * v[i]->z;
            y[i] = v[i]->y + RibbonMesh::ShiftY * v[i]->z;
        }
        triangle(x, y, hw, hh, [&](int px, int py, float a, float b, float c) {
            heights[size_t(py) * hw + px] = { p.along * a + q.along * b + r.along * c, p.z * a + q.z * b + r.z * c };
        });
    });

    // The satin, far to near. The same lines as ribbon_band.frag, without the icon: a still never
    // shows the way into the R.
    struct V3 {
        float x, y, z;
    };
    auto unit = [](V3 v) { float const l = 1 / std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); return V3 { v.x * l, v.y * l, v.z * l }; };
    auto dot = [](V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
    V3 const toLight = unit({ -.46f, -.62f, .78f }), glint = unit({ toLight.x, toLight.y, toLight.z + 1 });
    constexpr int Taps = 16;
    std::array<std::pair<float, float>, Taps> disc;
    for (int k = 0; k < Taps; ++k) {
        float const r = 9 * std::sqrt((k + .5f) / Taps), a = k * 2.39996f;
        disc[k] = { r * std::cos(a), r * std::sin(a) };
    }
    each([&](V const& p, V const& q, V const& r) {
        float const x[3] = { p.x * scale, q.x * scale, r.x * scale }, y[3] = { p.y * scale, q.y * scale, r.y * scale };
        // How fast the distance to each edge grows from pixel to pixel is the same all over a triangle.
        float const area = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0]);
        auto steepness = [&](float a, float b, float c) {
            float const dx = ((b - a) * (y[2] - y[0]) - (c - a) * (y[1] - y[0])) / area, dy = ((c - a) * (x[1] - x[0]) - (b - a) * (x[2] - x[0])) / area;
            return std::max(1e-4f, std::hypot(dx, dy));
        };
        float const left = steepness(p.fromLeft, q.fromLeft, r.fromLeft), right = steepness(p.fromRight, q.fromRight, r.fromRight);
        triangle(x, y, width, height, [&](int px, int py, float a, float b, float c) {
            auto at = [&](float V::* m) { return p.*m * a + q.*m * b + r.*m * c; };
            float const cover = std::clamp(std::min(at(&V::fromLeft) / left, at(&V::fromRight) / right) + .5f, 0.f, 1.f);
            if (cover <= 0)
                return;
            float const across = at(&V::across), half = at(&V::half), along = at(&V::along), z = at(&V::z);
            V3 const n = unit({ at(&V::nx) + at(&V::wx) * across * .07f, at(&V::ny) + at(&V::wy) * across * .07f, at(&V::nz) + at(&V::wz) * across * .07f });
            float covered = 0;
            float const lx = at(&V::x) + RibbonMesh::ShiftX * z, ly = at(&V::y) + RibbonMesh::ShiftY * z;
            for (auto const& [ox, oy] : disc) {
                Top const& t = heights[size_t(std::clamp(int(ly + oy), 0, hh - 1)) * hw + std::clamp(int(lx + ox), 0, hw - 1)];
                covered += t.z > z + 3 && std::abs(t.along - along) > 120 ? 1 : 0;
            }
            float const l = 1 - covered / Taps;
            float tone = (.16f + .66f * smooth(-.10f, 1, dot(n, toLight)) + .30f * at(&V::sheen) * smooth(.55f, 1, dot(n, glint))) * mix(.40f, 1, l);
            tone += smooth(half - 1.7f, half - .6f, std::abs(across) * half) * .14f * l;
            tone = std::clamp(tone, 0.f, 1.f) * 7;
            int const i = std::min(int(tone), 6);
            float const f = smooth(0, 1, tone - i);
            uchar* o = pixel(px, py);
            for (int k = 0; k < 3; ++k)
                o[k] = uchar(std::lround(mix(o[k], std::pow(mix(ramp[i][k], ramp[i + 1][k], f), 1 / 2.2f) * 255, cover)));
            o[3] = uchar(std::lround(mix(o[3], 255, cover)));
        });
    });
    return image;
}

}
