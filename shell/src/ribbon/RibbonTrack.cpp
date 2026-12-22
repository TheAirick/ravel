#include "ribbon/RibbonTrack.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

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

// Heights: at every crossing one strand goes over and the other under, taking turns along the ribbon,
// so it threads through its own loops.
std::vector<float> heights(Path const& p, double apart, int& crossings)
{
    constexpr int G = 4, Block = 16;
    Path q;
    for (size_t i = 0; i < p.size(); i += G)
        q.push_back(p[i]);
    int const n = static_cast<int>(q.size());
    struct Hit {
        int i, j, over { 0 };
    };
    std::vector<Hit> hits;

    // Boxes around short stretches, so only stretches that touch are compared line by line.
    struct Box {
        double x0 { 1e9 }, y0 { 1e9 }, x1 { -1e9 }, y1 { -1e9 };
        bool touches(Box const& o) const { return x0 <= o.x1 && o.x0 <= x1 && y0 <= o.y1 && o.y0 <= y1; }
    };
    std::vector<Box> boxes(static_cast<size_t>((n - 1 + Block - 1) / Block));
    for (int i = 0; i < n - 1; ++i) {
        Box& b = boxes[static_cast<size_t>(i / Block)];
        for (P const v : { q[i], q[i + 1] })
            b = { std::min(b.x0, v.x), std::min(b.y0, v.y), std::max(b.x1, v.x), std::max(b.y1, v.y) };
    }
    auto side = [](P u, P v, P w) { return (v.x - u.x) * (w.y - u.y) - (v.y - u.y) * (w.x - u.x); };
    for (int i = 0; i < n - 1; ++i) {
        P const a = q[i], b = q[i + 1];
        Box const own { std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y) };
        for (int block = (i + 6) / Block; block < static_cast<int>(boxes.size()); ++block) {
            if (!own.touches(boxes[block]))
                continue;
            for (int j = std::max(i + 6, block * Block); j < std::min(n - 1, (block + 1) * Block); ++j) {
                P const c = q[j], d = q[j + 1];
                if (side(a, b, c) * side(a, b, d) < 0 && side(c, d, a) * side(c, d, b) < 0)
                    hits.push_back({ i, j });
            }
        }
    }
    struct Seen {
        int at, hit;
        bool first;
    };
    std::vector<Seen> seen;
    for (int h = 0; h < static_cast<int>(hits.size()); ++h) {
        seen.push_back({ hits[h].i, h, true });
        seen.push_back({ hits[h].j, h, false });
    }
    std::ranges::stable_sort(seen, {}, &Seen::at);
    int last = -1, at = -99;
    for (Seen const& v : seen) {
        int const want = v.at - at > 9 ? -last : last;
        Hit& h = hits[v.hit];
        if (!h.over)
            h.over = v.first ? want : -want;
        last = v.first ? h.over : -h.over;
        at = v.at;
    }

    std::vector<float> z(n, 0.f), old(n);
    float const gap = static_cast<float>(apart);
    for (int round = 0; round < 900 && !hits.empty(); ++round) {
        std::swap(z, old);
        float const* s = old.data();
        float* o = z.data();
        for (int i = 1; i < n - 1; ++i)
            o[i] = ((s[i - 1] + s[i + 1]) * .45f + s[i] * .1f) * .9995f;
        o[0] = ((s[0] + s[1]) * .45f + s[0] * .1f) * .9995f;
        o[n - 1] = ((s[n - 2] + s[n - 1]) * .45f + s[n - 1] * .1f) * .9995f;
        if (round >= 880)
            continue;
        for (Hit const& h : hits) {
            for (int k = -7; k <= 7; ++k) {
                int const i = std::clamp(h.i + k, 0, n - 1), j = std::clamp(h.j + k, 0, n - 1);
                float const d = gap - (o[i] - o[j]) * h.over;
                if (d > 0) {
                    o[i] += d * .5f * h.over;
                    o[j] -= d * .5f * h.over;
                }
            }
        }
    }
    crossings = static_cast<int>(hits.size());
    std::vector<float> out(p.size());
    for (size_t i = 0; i < p.size(); ++i) {
        double const x = std::min(double(i) / G, n - 1.001);
        int const k = static_cast<int>(x);
        out[i] = static_cast<float>(mix(z[k], z[k + 1], x - k));
    }
    return out;
}

// Outside the window, from one edge round to the next. 120 samples however far it is, so the ribbon
// spends no time out there.
constexpr int LeadSamples = 120;
Path lead(P a, P b, double W, double H)
{
    constexpr double m = 420;
    auto rim = [&](P p) {
        P o { std::clamp(p.x, -m, W + m), std::clamp(p.y, -m, H + m) };
        double const gaps[4] = { o.x + m, W + m - o.x, o.y + m, H + m - o.y };
        switch (std::min_element(gaps, gaps + 4) - gaps) {
        case 0: o.x = -m; break;
        case 1: o.x = W + m; break;
        case 2: o.y = -m; break;
        default: o.y = H + m; break;
        }
        return o;
    };
    double const w = W + 2 * m, h = H + 2 * m, around = 2 * (w + h);
    auto where = [&](P p) {
        double const x = p.x + m, y = p.y + m;
        return y <= .01 ? x : x >= w - .01 ? w + y : y >= h - .01 ? w + h + w - x : 2 * w + h + h - y;
    };
    auto at = [&](double t) -> P {
        t = std::fmod(std::fmod(t, around) + around, around);
        if (t < w)
            return { t - m, -m };
        if (t < w + h)
            return { W + m, t - w - m };
        if (t < 2 * w + h)
            return { W + m - (t - w - h), H + m };
        return { -m, H + m - (t - 2 * w - h) };
    };
    P const p = rim(a), q = rim(b);
    double const s = where(p);
    double d = where(q) - s;
    if (d > around / 2)
        d -= around;
    if (d < -around / 2)
        d += around;
    Path out;
    for (int i = 0; i < LeadSamples; ++i)
        out.push_back(i < 12 ? mix(a, p, i / 12.0) : i > 107 ? mix(q, b, (i - 107) / 12.0) : at(s + d * (i - 12) / 95.0));
    return out;
}

// Adds a stretch: which way the ribbon faces at every point, and how wide it is.
template<typename Half, typename Bank>
void lay(std::vector<RibbonTrack::Sample>& out, Path const& p, std::vector<float> const& z, int piece, Half half, Bank bank)
{
    int const n = static_cast<int>(p.size());
    std::vector<double> fit; // where a bend is tight the ribbon slims, so its inside edge never folds
    if (piece < RibbonTrack::Ending && n > 200) {
        constexpr int G = 8;
        int const m = (n + G - 1) / G;
        std::vector<double> raw(m), low(m);
        for (int k = 0; k < m; ++k) {
            int const i = std::clamp(k * G, 12, n - 13);
            double const a = std::atan2(p[i].y - p[i - 12].y, p[i].x - p[i - 12].x);
            double turn = std::abs(std::atan2(p[i + 12].y - p[i].y, p[i + 12].x - p[i].x) - a);
            if (turn > Pi)
                turn = 2 * Pi - turn;
            raw[k] = std::min(1.0, .56 * 12 * DS / std::max(turn, 1e-4) / half(i));
        }
        for (int k = 0; k < m; ++k)
            low[k] = *std::min_element(raw.begin() + std::max(0, k - 4), raw.begin() + std::min(m, k + 5));
        fit.resize(m);
        for (int k = 0; k < m; ++k) {
            double sum = 0;
            for (int e = -5; e <= 5; ++e)
                sum += low[std::clamp(k + e, 0, m - 1)];
            fit[k] = sum / 11;
        }
    }
    double heading = 0;
    for (int i = 0; i < n; ++i) {
        P const a = p[std::max(0, i - 3)], b = p[std::min(n - 1, i + 3)];
        double t = std::atan2(b.y - a.y, b.x - a.x);
        if (i > 0) {
            while (t - heading > Pi)
                t -= 2 * Pi;
            while (t - heading < -Pi)
                t += 2 * Pi;
        }
        heading = t;
        double const tilt = bank(i) * std::sin(heading - 5.3); // tilts as it turns: wide here, slim there, never edge-on
        double h = half(i);
        if (!fit.empty()) {
            size_t const k = static_cast<size_t>(i >> 3);
            h *= mix(fit[k], fit[std::min(fit.size() - 1, k + 1)], (i & 7) / 8.0);
        }
        out.push_back({ float(p[i].x), float(p[i].y), z.empty() ? 0.f : z[i], 0.f,
            float(std::sin(heading) * std::cos(tilt) * h), float(-std::cos(heading) * std::cos(tilt) * h), float(std::sin(tilt) * h), float(piece) });
    }
}

}

RibbonTrack RibbonTrack::build(RibbonLayout const& layout, std::optional<int> from)
{
    RibbonTrack t;
    int const figures = std::min<int>(layout.figures.size(), MaxFigures);
    double const W = layout.window.width(), H = layout.window.height(), wide = layout.halfWidth;
    if (figures == 0 || W < 1 || H < 1 || layout.mark.width() < 1)
        return t;
    for (RibbonFigure const& f : layout.figures) {
        if (f.points.size() < 4 || f.rest < 1 || f.rest >= f.points.size())
            return t;
    }
    if (from && (*from < 0 || *from >= figures - 1))
        from.reset();
    t.m_layout = layout;
    t.m_from = from;

    auto& out = t.m_samples;
    std::optional<P> end;
    int lastPiece = 0;
    auto join = [&](P first) {
        if (end)
            lay(out, lead(*end, first, W, H), {}, lastPiece, [&](int) { return wide; }, [](int) { return 0.0; });
    };
    for (int k = 0; k < (from ? *from + 1 : figures); ++k) {
        RibbonFigure const& f = layout.figures[k];
        Path pts;
        for (QPointF const& q : f.points)
            pts.push_back({ q.x(), q.y() });
        Path const p = curve(pts, f.soft);
        Piece piece;
        std::vector<float> const z = heights(p, layout.gap, piece.crossings);
        join(p.front());
        lastPiece = k;
        size_t const first = out.size();
        lay(out, p, z, k, [&](int) { return wide; }, [](int) { return 1.12; });

        // Where the front rests: the track's nearest point to the figure's, near the same part of the way.
        double upto = 0, all = 0;
        for (size_t i = 1; i < pts.size(); ++i) {
            all += dist(pts[i], pts[i - 1]);
            if (static_cast<int>(i) == f.rest)
                upto = all;
        }
        size_t best = 0;
        double nearest = 1e9;
        for (size_t i = 0; i < p.size(); ++i) {
            double const d = dist(p[i], pts[f.rest]) + std::abs(double(i) / p.size() - upto / all) * 600;
            if (d < nearest) {
                nearest = d;
                best = i;
            }
        }
        piece.begin = piece.tail = first * DS;
        piece.head = (first + best) * DS;
        piece.end = (first + p.size() - 1) * DS;
        t.m_pieces[k] = piece;
        end = p.back();
    }

    // The last run: in from the left, and straight into the arm of the R.
    Rails const& r = rails();
    double const s = t.unit(), cx = layout.mark.center().x(), cy = layout.mark.center().y();
    auto X = [&](double v) { return cx + (v - 256) * s; };
    auto Y = [&](double v) { return cy + (v - 256) * s; };
    double const armX = X(Rails::Arm), armY = Y(136.5), armHalf = 36.5 * s;
    Path way;
    for (int i = 0; i < 16; ++i) {
        double const x = mix(-240, armX, i / 15.0);
        way.push_back({ x, armY + H * .20 * (1 - smooth(x, -armX * .22, armX * .80)) });
    }
    way = curve(way, layout.endingSoft);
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
    join(way.front());
    Piece ending;
    ending.begin = out.size() * DS;
    lay(out, way, std::vector<float>(way.size(), float(26 * s + 4)), Ending,
        [&](int i) { return mix(wide, armHalf, smooth(i, L * .25, L)); },
        [&](int i) { return .5 * (1 - smooth(i, L * .35, L * .92)); });
    ending.tail = out.size() * DS;
    auto rail = [&](double u) {
        size_t const k = std::clamp<size_t>(std::ranges::lower_bound(r.len, u) - r.len.begin(), 1, r.len.size() - 1);
        double const f = (u - r.len[k - 1]) / (r.len[k] - r.len[k - 1]);
        P const a = mix(r.a[k - 1], r.a[k], f), b = mix(r.b[k - 1], r.b[k], f);
        double const inside = u < 170 ? smooth((a.x - 140) / 100, 0, 1) : 1;
        out.push_back({ float(X((a.x + b.x) / 2)), float(Y((a.y + b.y) / 2)), float(mix(r.z[k - 1], r.z[k], f) * s + 4), float(inside),
            float((a.x - b.x) / 2 * s), float((a.y - b.y) / 2 * s), 0.f, float(Ending) });
    };
    auto walk = [&](double u0, double u1) { // with a sample exactly on the fold
        int const n = static_cast<int>(std::lround((u1 - u0) * s / DS));
        for (int i = 0; i < n; ++i)
            rail(mix(u0, u1, double(i) / n));
    };
    walk(0, r.fold);
    t.m_hiddenBegin = out.size() * DS;
    walk(r.fold, r.total());
    t.m_hiddenEnd = t.m_hiddenBegin + (r.legBegin - r.fold) * s;
    rail(r.total());
    ending.head = ending.end = (out.size() - 1) * DS;
    t.m_pieces[Ending] = ending;
    return t;
}

int RibbonTrack::pieceAt(double s) const
{
    int at = 0;
    for (int k = 0; k <= Ending; ++k) {
        if (m_pieces[k] && s >= m_pieces[k]->begin)
            at = k;
    }
    return at;
}

double RibbonTrack::mapTo(RibbonTrack const& other, double s, double* slope) const
{
    // Matching places on both tracks: each figure's start, resting point and end.
    double a0 = 0, b0 = 0, a1 = length(), b1 = other.length();
    auto knot = [&](double a, double b) {
        if (a <= s && a >= a0) {
            a0 = a;
            b0 = b;
        } else if (a > s && a < a1) {
            a1 = a;
            b1 = b;
        }
    };
    for (int k = 0; k <= Ending; ++k) {
        auto const &p = m_pieces[k], &q = other.m_pieces[k];
        if (!p || !q)
            continue;
        knot(p->begin, q->begin);
        if (k == Ending)
            knot(p->tail, q->tail);
        knot(p->head, q->head);
        knot(p->end, q->end);
    }
    double const m = a1 > a0 ? (b1 - b0) / (a1 - a0) : 1;
    if (slope)
        *slope = m;
    return std::clamp(b0 + (s - a0) * m, 0.0, other.length());
}

}
