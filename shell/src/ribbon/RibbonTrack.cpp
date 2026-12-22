#include "ribbon/RibbonTrack.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace Ravel {

namespace {

constexpr double Pi = std::numbers::pi;
constexpr double DS = RibbonTrack::Step;

struct P {
    double x { 0 }, y { 0 };
};
using Path = std::vector<P>;

double mix(double a, double b, double t) { return a + (b - a) * t; }
P mix(P a, P b, double t) { return { mix(a.x, b.x, t), mix(a.y, b.y, t) }; }
double smooth(double x, double a, double b)
{
    x = std::clamp((x - a) / (b - a), 0.0, 1.0);
    return x * x * (3 - 2 * x);
}
double dist(P a, P b) { return std::hypot(a.x - b.x, a.y - b.y); }

// ---- the R, read off the icon's own outline (512-unit artboard) ---------------------------------
// Two rails run along the two edges of the ribbon: arm, bowl, bar, left bend, stem, then back up
// behind the stem and bar, and out as the leg.
struct Rails {
    static constexpr double Arm = 124;
    static constexpr double Leg = 188.6;
    Path a, b;
    std::vector<double> z, len;
    double fold { 0 }, legBegin { 0 };

    Rails()
    {
        double const quarter = Pi / 2;
        auto line = [](P p, P q, int n) {
            Path out;
            for (int i = 0; i < n; ++i)
                out.push_back(mix(p, q, double(i) / (n - 1)));
            return out;
        };
        auto arc = [](P c, double r, double from, double to, int n) {
            Path out;
            for (int i = 0; i < n; ++i) {
                double const t = mix(from, to, double(i) / (n - 1));
                out.push_back({ c.x + r * std::cos(t), c.y + r * std::sin(t) });
            }
            return out;
        };
        auto put = [this](Path const& p, Path const& q, double height) {
            a.insert(a.end(), p.begin(), p.end());
            b.insert(b.end(), q.begin(), q.end());
            z.insert(z.end(), p.size(), height);
        };
        int const n = 90;
        put(line({ Arm, 100 }, { 284, 100 }, n), line({ Arm, 173 }, { 284, 173 }, n), 26);
        put(arc({ 284, 203.5 }, 103.5, -quarter, quarter, 160), arc({ 284, 203.5 }, 30, -quarter, quarter, 160), 34);
        put(line({ 284, 307 }, { 197, 307 }, n), line({ 284, 233 }, { 197, 233 }, n), 40);
        put(line({ 197, 307 }, { 197, 307 }, n), arc({ 197, 306 }, 73, -quarter, -2 * quarter, n), 34);
        Path right = line({ 197, 307 }, { 197, 338 }, 30);
        P const c[4] = { { 197, 338 }, { 197, 378.3 }, { 166.5, 411 }, { 130, 411 } };
        for (int i = 0; i < 70; ++i) {
            double const t = i / 69.0, s = 1 - t;
            double const w[4] = { s * s * s, 3 * s * s * t, 3 * s * t * t, t * t * t };
            right.push_back({ w[0] * c[0].x + w[1] * c[1].x + w[2] * c[2].x + w[3] * c[3].x,
                w[0] * c[0].y + w[1] * c[1].y + w[2] * c[2].y + w[3] * c[3].y });
        }
        Path left = line({ 124, 306 }, { 124, 409 }, 100);
        put(right, left, 20);
        size_t const foldAt = a.size() - 1;
        std::ranges::reverse(right);
        std::ranges::reverse(left);
        put(right, left, 4);
        put(line({ 197, 307 }, { 197, 307 }, 60), arc({ 197, 306 }, 73, -2 * quarter, -quarter, 60), 4);
        put(line({ 197, 307 }, { 210, 307 }, 20), line({ 197, 233 }, { 210, 233 }, 20), 4);
        size_t const legAt = a.size() - 1;
        put(line({ 210, 307 }, { 210, 307 }, 40), arc({ 210, 307 }, 70, -quarter, -quarter / 2, 40), 4);
        put(line({ 210, 307 }, { 210 + .7221 * Leg, 307 + .6918 * Leg }, 120),
            line({ 259.5, 257.5 }, { 259.5 + .6973 * Leg, 257.5 + .7168 * Leg }, 120), 10);

        len.push_back(0);
        for (size_t i = 1; i < a.size(); ++i)
            len.push_back(len[i - 1] + std::hypot(a[i].x + b[i].x - a[i - 1].x - b[i - 1].x, a[i].y + b[i].y - a[i - 1].y - b[i - 1].y) / 2 + 1e-4);
        for (int pass = 0; pass < 2; ++pass) { // no steps in height, so no seams
            std::vector<double> const old = z;
            int const last = static_cast<int>(old.size()) - 1;
            for (int i = 0; i <= last; ++i) {
                double sum = 0;
                int const lo = std::max(0, i - 45), hi = std::min(last, i + 45);
                for (int k = lo; k <= hi; ++k)
                    sum += old[k];
                z[i] = sum / (hi - lo + 1);
            }
        }
        fold = len[foldAt];
        legBegin = len[legAt];
    }
    double total() const { return len.back(); }
};

Rails const& rails()
{
    static Rails const r;
    return r;
}

// ---- lines --------------------------------------------------------------------------------------

Path resample(Path const& p, double step)
{
    Path out { p.front() };
    double run = 0, want = step;
    for (size_t i = 1; i < p.size(); ++i) {
        double const d = dist(p[i], p[i - 1]);
        while (run + d >= want && d > 0) {
            out.push_back(mix(p[i - 1], p[i], (want - run) / d));
            want += step;
        }
        run += d;
    }
    return out;
}

// A smooth line through the points: centripetal spline, then averaged so bends start and end gently.
Path curve(Path const& pts, double soft)
{
    size_t const count = pts.size();
    Path p;
    p.reserve(count + 2);
    p.push_back({ 2 * pts[0].x - pts[1].x, 2 * pts[0].y - pts[1].y });
    p.insert(p.end(), pts.begin(), pts.end());
    p.push_back({ 2 * pts[count - 1].x - pts[count - 2].x, 2 * pts[count - 1].y - pts[count - 2].y });

    Path raw;
    for (size_t i = 1; i + 2 < p.size(); ++i) {
        P const a = p[i - 1], b = p[i], c = p[i + 1], d = p[i + 2];
        double const t1 = std::sqrt(dist(a, b)) + 1e-4, t2 = t1 + std::sqrt(dist(b, c)) + 1e-4, t3 = t2 + std::sqrt(dist(c, d)) + 1e-4;
        int const n = std::max(2, static_cast<int>(std::ceil(dist(b, c) / 4)));
        for (int j = 0; j < n; ++j) {
            double const t = mix(t1, t2, double(j) / n);
            auto between = [t](P x, P y, double u, double v) { return P { (x.x * (v - t) + y.x * (t - u)) / (v - u), (x.y * (v - t) + y.y * (t - u)) / (v - u) }; };
            P const a1 = between(a, b, 0, t1), a2 = between(b, c, t1, t2), a3 = between(c, d, t2, t3);
            raw.push_back(between(between(a1, a2, 0, t2), between(a2, a3, t1, t3), t1, t2));
        }
    }
    raw.push_back(pts.back());

    Path r = resample(raw, DS);
    int const w = std::max(1, static_cast<int>(std::lround(soft / DS))), last = static_cast<int>(r.size()) - 1;
    std::vector<P> sum(r.size() + 1);
    for (int pass = 0; pass < 3; ++pass) {
        for (int i = 0; i <= last; ++i)
            sum[i + 1] = { sum[i].x + r[i].x, sum[i].y + r[i].y };
        for (int i = 0; i <= last; ++i) {
            int const k = std::min({ w, i, last - i });
            r[i] = { (sum[i + k + 1].x - sum[i - k].x) / (2 * k + 1), (sum[i + k + 1].y - sum[i - k].y) / (2 * k + 1) };
        }
    }
    return resample(r, DS);
}

}

RibbonTrack RibbonTrack::build(RibbonLayout const& layout)
{
    RibbonTrack t;
    t.m_layout = layout;
    double const W = layout.window.width(), H = layout.window.height(), half = layout.halfWidth();
    if (W < 1 || H < 1 || layout.mark.width() < 1)
        return t;
    bool const narrow = layout.narrow();
    Rails const& r = rails();
    double const s = t.unit(), cx = layout.mark.center().x(), cy = layout.mark.center().y();
    auto X = [&](double v) { return cx + (v - 256) * s; };
    auto Y = [&](double v) { return cy + (v - 256) * s; };
    double const armX = X(Rails::Arm), armY = Y(136.5), armHalf = 36.5 * s;

    // The last stretch: in from the left, and straight into the arm of the R.
    Path way;
    for (int i = 0; i < 16; ++i) {
        double const x = mix(-240, armX, i / 15.0);
        way.push_back({ x, armY + H * .20 * (1 - smooth(x, -armX * .22, armX * .80)) });
    }
    way = curve(way, narrow ? 12 : 30);
    int L = static_cast<int>(way.size()) - 1;
    for (int i = 0; i <= L; ++i)
        way[i].y = mix(way[i].y, armY, smooth(i, L - 70, L));
    way[L] = { armX, armY };
    { // even steps, right up to the arm
        double run = 0;
        for (int i = 1; i <= L; ++i)
            run += dist(way[i], way[i - 1]);
        size_t const count = static_cast<size_t>(std::lround(run / DS));
        way = resample(way, run / count * .999999);
        way.resize(std::min(way.size(), count));
        L = static_cast<int>(way.size()) - 1;
    }
    if (narrow) { // little room: the turn itself lands level on the arm
        for (P& q : way) {
            if (q.x > armX * .7)
                q.y = armY;
        }
    }

    // The sweep that leads to it, as parts of the window's width and height.
    int const join = static_cast<int>(std::ranges::find_if(way, [&](P q) { return q.x >= armX * (narrow ? .95 : .56); }) - way.begin());
    int const M = narrow ? 14 : 60; // over how many samples the two run together
    if (join <= M || join >= L)
        return t;
    Path pts { { W * .70, -1900 } };
    auto through = [&](std::initializer_list<P> list) {
        for (P const q : list)
            pts.push_back({ q.x * W, q.y * H });
    };
    if (narrow) {
        through({ { .80, -.5 }, { .90, -.1 }, { .935, .18 }, { .945, .44 }, { .90, .66 }, { .72, .775 }, { .48, .80 } });
        double const top = armY / H, middle = (top + .80) / 2;
        for (double const degrees : { -66, -44, -22, 0, 22, 44, 63, 78 }) {
            double const a = degrees / 180 * Pi;
            through({ { mix(armX * .86 / W, .062, std::cos(a)), middle - (middle - top) * std::sin(a) } });
        }
    } else {
        through({ { .81, -.70 }, { .885, -.20 }, { .935, .14 }, { .945, .44 }, { .905, .70 }, { .79, .85 }, { .60, .91 }, { .39, .90 }, { .205, .835 }, { .105, .715 }, { .088, .575 }, { .148, .472 } });
    }
    for (double const k : narrow ? std::initializer_list<double> { .4, .9 } : std::initializer_list<double> { 0, .2, .4 })
        pts.push_back(way[std::lround(mix(join, L, k))]);
    Path p = curve(pts, narrow ? 14 : 34);
    size_t cut = 0;
    double nearest = 1e9;
    for (size_t i = p.size() / 2 + 1; i < p.size(); ++i) {
        if (double const d = dist(p[i], way[join]); d < nearest) {
            nearest = d;
            cut = i;
        }
    }
    p.resize(cut);
    for (int i = 1; i <= M; ++i)
        p[cut - i] = mix(p[cut - i], way[join - i], smooth(M - i, 0, M));
    int const n = static_cast<int>(p.size());
    p.insert(p.end(), way.begin() + join, way.end());
    int const count = static_cast<int>(p.size());
    if (narrow) { // little room there: round the join
        for (int pass = 0; pass < 2; ++pass) {
            Path const q = p;
            for (int i = n - 90; i < count - 1; ++i) {
                int const k = std::min(5, (i - n + 90) >> 2);
                P sum;
                for (int e = -k; e <= k; ++e) {
                    P const v = i + e < count ? q[i + e] : P { armX + (i + e - count + 1) * DS, armY };
                    sum = { sum.x + v.x, sum.y + v.y };
                }
                p[i] = { sum.x / (2 * k + 1), sum.y / (2 * k + 1) };
            }
        }
    }

    // Where a bend is tight the ribbon slims, so its inside edge never folds.
    constexpr int G = 8;
    int const m = (count + G - 1) / G;
    std::vector<double> raw(m), low(m), fit(m);
    for (int k = 0; k < m; ++k) {
        int const i = std::clamp(k * G, 12, count - 13);
        double const a = std::atan2(p[i].y - p[i - 12].y, p[i].x - p[i - 12].x);
        double turn = std::abs(std::atan2(p[i + 12].y - p[i].y, p[i + 12].x - p[i].x) - a);
        if (turn > Pi)
            turn = 2 * Pi - turn;
        raw[k] = std::min(1.0, .56 * 12 * DS / std::max(turn, 1e-4) / half);
    }
    for (int k = 0; k < m; ++k)
        low[k] = *std::min_element(raw.begin() + std::max(0, k - 4), raw.begin() + std::min(m, k + 5));
    for (int k = 0; k < m; ++k) {
        for (int e = -5; e <= 5; ++e)
            fit[k] += low[std::clamp(k + e, 0, m - 1)] / 11;
    }

    auto& out = t.m_samples;
    double heading = 0;
    for (int i = 0; i < count; ++i) {
        P const a = p[std::max(0, i - 3)], b = p[std::min(count - 1, i + 3)];
        double to = std::atan2(b.y - a.y, b.x - a.x);
        if (i > 0) {
            while (to - heading > Pi)
                to -= 2 * Pi;
            while (to - heading < -Pi)
                to += 2 * Pi;
        }
        heading = to;
        int const j = i - n + join; // the same place on the last stretch
        double const on = smooth(i, n - 160, n);
        double const slim = mix(mix(fit[i >> 3], fit[std::min(m - 1, (i >> 3) + 1)], (i & 7) / 8.0), 1, on);
        // It tilts as it turns: wide here, slim there, never edge-on.
        double const tilt = mix(1, .5 * (1 - smooth(j, L * .35, L * .92)), on) * std::sin(heading - 5.3);
        double const w = mix(half, armHalf, smooth(j, L * .25, L)) * slim;
        out.push_back({ float(p[i].x), float(p[i].y), float(26 * s + 4 + 70 * (1 - smooth(i, n * .45, n))), 0.f,
            float(std::sin(heading) * std::cos(tilt) * w), float(-std::cos(heading) * std::cos(tilt) * w), float(std::sin(tilt) * w) });
    }
    t.m_join = n * DS;
    t.m_arm = out.size() * DS;
    t.m_door = (std::ranges::find_if(out, [&](Sample const& v) { return v.y >= -half * 2; }) - out.begin()) * DS;

    auto rail = [&](double u) {
        size_t const k = std::clamp<size_t>(std::ranges::lower_bound(r.len, u) - r.len.begin(), 1, r.len.size() - 1);
        double const f = (u - r.len[k - 1]) / (r.len[k] - r.len[k - 1]);
        P const a = mix(r.a[k - 1], r.a[k], f), b = mix(r.b[k - 1], r.b[k], f);
        double const inside = u < 170 ? smooth((a.x - 140) / 100, 0, 1) : 1;
        out.push_back({ float(X((a.x + b.x) / 2)), float(Y((a.y + b.y) / 2)), float(mix(r.z[k - 1], r.z[k], f) * s + 4), float(inside),
            float((a.x - b.x) / 2 * s), float((a.y - b.y) / 2 * s), 0.f });
    };
    auto walk = [&](double u0, double u1) { // with a sample exactly on the fold
        int const steps = static_cast<int>(std::lround((u1 - u0) * s / DS));
        for (int i = 0; i < steps; ++i)
            rail(mix(u0, u1, double(i) / steps));
    };
    walk(0, r.fold);
    t.m_hiddenBegin = out.size() * DS;
    walk(r.fold, r.total());
    t.m_hiddenEnd = t.m_hiddenBegin + (r.legBegin - r.fold) * s;
    rail(r.total());
    return t;
}

}
