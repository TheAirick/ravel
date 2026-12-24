#pragma once

#include <QJsonObject>
#include <QVector>

#include <functional>
#include <optional>

namespace Ravel {

enum class SplitSide {
    Left,
    Right,
    Top,
    Bottom,
};

// RAV-309: where the pages of a split stand. Two to four pages in one or two lines; a line is a row
// (pages beside each other) or, with `columns`, a column (pages one above another). The shapes:
//
//   rows [2], [3]            side by side
//   columns [2]              one above the other
//   columns [1,2], [2,1]     one large page with two stacked beside it
//   rows [1,2], [2,1]        one wide page with two below or above it
//   columns [2,2]            two by two; the columns share one width, each has its own heights
//
// Pages are listed line by line, left to right and top to bottom. A plain row keeps what a split was before
// this: `paneTabIds` and `paneRatios` say everything.
struct SplitLayout {
    static constexpr int kMaxPages = 4;
    static constexpr qreal kMinRatio = 0.18;
    // Sizes closer to even than this count as even (a gap let go a pixel or two off).
    static constexpr qreal kEvenTolerance = 0.005;

    QVector<int> paneTabIds;
    QVector<qreal> paneRatios; // each page's share of its line
    bool columns { false };
    QVector<int> lineCounts;    // pages in each line
    QVector<qreal> lineRatios; // each line's share of the split

    // The usual shape for these pages: side by side, and four two by two.
    static SplitLayout usual(QVector<int> const& ids);
    static SplitLayout row(QVector<int> const& ids, QVector<qreal> const& ratios = {});
    static SplitLayout stack(int upper, int lower);
    // Two side by side; three with the first large and two stacked beside it; four two by two, read
    // left to right and top to bottom.
    static SplitLayout forGathered(QVector<int> const& ids);

    static QVector<qreal> normalizedRatios(QVector<qreal> const& ratios, int count);
    // True for one of the shapes above with every size in range.
    bool isValid() const;
    // Fixes sizes out of range; anything that isn't one of the shapes becomes the usual one.
    void normalize();

    int count() const { return static_cast<int>(paneTabIds.size()); }
    bool contains(int id) const { return paneTabIds.contains(id); }
    bool isRow() const { return !columns && lineCounts.size() == 1; }
    bool isStacked() const { return !isRow(); }
    int lineOf(int id) const;
    int placeInLine(int id) const;
    bool sameShape(SplitLayout const& other) const;
    bool isEven() const;
    void makeEven();

    // The page on that side of `id`, or -1.
    int neighbour(int id, SplitSide side) const;

    // The other pages, the ones it shares a line with first, each time the next one before the previous.
    QVector<int> nearest(int id) const;

    // Without that page: the ones that shared its line, or the other line, take its room. One page left
    // is a row of one.
    SplitLayout without(int id) const;
    SplitLayout only(std::function<bool(int)> const& keep) const;
    // Pages renamed; a page that becomes -1 is taken out.
    SplitLayout renamed(std::function<int(int)> const& name) const;

    // `id` standing next to `target` on that side; a page already in the split leaves its place first.
    // Empty when no shape has room there.
    std::optional<SplitLayout> with(int target, int id, SplitSide side) const;
    // One more page wherever there is room: at the end, or in front.
    std::optional<SplitLayout> withAdded(int id, bool inFront) const;
    // Trade places. In the same line each page takes its size along; otherwise the places keep theirs.
    SplitLayout traded(int a, int b) const;
    // Move the gap between two pages (in one line) or between their two lines; `share` is the part of
    // the two together that the first gets.
    bool resize(int before, int after, qreal share);

    // Only for a split that isn't a plain row; ids and page sizes are saved beside it.
    QJsonObject shapeToJson() const;
    void readShape(QJsonObject const& shape);

private:
    int firstOfLine(int line) const;
    int idAt(int line, int place) const;
    void simplify();
};

} // namespace Ravel
