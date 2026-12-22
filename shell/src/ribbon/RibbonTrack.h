#pragma once

#include <QList>
#include <QPointF>
#include <QRectF>
#include <QSizeF>

#include <array>
#include <optional>
#include <vector>

namespace Ravel {

// RAV-201: the road the welcome ribbon travels, and nothing about how it is drawn.
//
// The whole journey is one fixed track: a figure for every step, joined outside the window, with the
// icon's R at the end. The ribbon is the stretch of track between its tail and its head, so it can
// only move the way a train does. The maths is the approved mockup's
// (docs/design/rav-182/welcome-mockup.html); the figures come in as plain points.
struct RibbonFigure {
    QList<QPointF> points; // starts and ends outside the window
    int rest { 0 };        // the point where the front of the ribbon stops
    double soft { 0 };     // how gently bends start and end, px

    bool operator==(RibbonFigure const&) const = default;
};

struct RibbonLayout {
    QSizeF window;
    double halfWidth { 24 };
    double gap { 52 };       // how far apart two strands are where they cross
    double endingSoft { 30 };
    QRectF mark;             // where the finished icon lands
    QList<RibbonFigure> figures;

    bool operator==(RibbonLayout const&) const = default;
};

class RibbonTrack {
public:
    static constexpr double Step = 2.0;    // one sample every 2 px
    static constexpr int MaxFigures = 5;
    static constexpr int Ending = 5;       // the piece number of the run into the R

    struct Sample {
        float x, y, z;    // the middle of the ribbon
        float inMark;     // 0 on the way, 1 inside the R
        float wx, wy, wz; // half its width, as a vector
        float piece;      // which figure; decides how high it travels
    };
    struct Piece {
        double begin { 0 }, tail { 0 }, head { 0 }, end { 0 }; // tail/head: where the ribbon rests
        int crossings { 0 };
    };

    // `from`: when setup is skipped, the figure the way to the R starts from; otherwise unset.
    static RibbonTrack build(RibbonLayout const& layout, std::optional<int> from = {});

    bool isEmpty() const { return m_samples.empty(); }
    std::vector<Sample> const& samples() const { return m_samples; }
    double length() const { return m_samples.empty() ? 0 : (m_samples.size() - 1) * Step; }
    std::optional<Piece> const& piece(int step) const { return m_pieces[static_cast<size_t>(step)]; }
    int pieceAt(double s) const;
    std::optional<int> skippedFrom() const { return m_from; }
    RibbonLayout const& layout() const { return m_layout; }
    double unit() const { return m_layout.mark.width() / 512.0; } // one icon unit in px
    // The part of the R that lies exactly behind another part of it, and is never seen.
    double hiddenBegin() const { return m_hiddenBegin; }
    double hiddenEnd() const { return m_hiddenEnd; }

    // The same place on another track (another window size, or the short way to the R). `slope` gets
    // how much longer this stretch is there, so speeds can be carried over too.
    double mapTo(RibbonTrack const& other, double s, double* slope = nullptr) const;

private:
    std::vector<Sample> m_samples;
    std::array<std::optional<Piece>, MaxFigures + 1> m_pieces;
    std::optional<int> m_from;
    RibbonLayout m_layout;
    double m_hiddenBegin { 0 };
    double m_hiddenEnd { 0 };
};

}
