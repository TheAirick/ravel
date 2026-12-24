#include "model/SplitLayout.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>

namespace Ravel {

namespace {

bool ratios_fit(QVector<qreal> const& ratios, int count)
{
    if (ratios.size() != count)
        return false;
    qreal const least = std::min(SplitLayout::kMinRatio, 1.0 / std::max(1, count));
    qreal sum = 0.0;
    for (qreal const ratio : ratios) {
        if (!std::isfinite(ratio) || ratio < least - 1e-6)
            return false;
        sum += ratio;
    }
    return std::abs(sum - 1.0) < 1e-6;
}

SplitLayout make_layout(bool columns, QVector<int> const& counts, QVector<qreal> const& lines,
    QVector<int> const& ids, QVector<qreal> const& ratios)
{
    SplitLayout out;
    out.columns = columns;
    out.lineCounts = counts;
    out.lineRatios = lines;
    out.paneTabIds = ids;
    out.paneRatios = ratios;
    out.normalize();
    return out;
}

}

QVector<qreal> SplitLayout::normalizedRatios(QVector<qreal> const& ratios, int count)
{
    if (count <= 0)
        return {};
    if (count == 1)
        return { 1.0 };

    qreal const minR = std::min(kMinRatio, 1.0 / static_cast<qreal>(count));
    QVector<qreal> vals(count, 1.0 / static_cast<qreal>(count));
    if (ratios.size() == count) {
        for (int i = 0; i < count; ++i) {
            qreal const v = ratios.at(i);
            vals[i] = (std::isfinite(v) && v > 0.0) ? v : minR;
        }
    }

    QVector<bool> locked(count, false);
    for (int iter = 0; iter < count; ++iter) {
        int lockedCount = 0;
        qreal unlockedSum = 0.0;
        for (int i = 0; i < count; ++i) {
            if (locked.at(i))
                ++lockedCount;
            else
                unlockedSum += vals.at(i);
        }
        qreal const remainingBudget = std::max<qreal>(0.0, 1.0 - static_cast<qreal>(lockedCount) * minR);
        int const unlockedCount = count - lockedCount;
        if (unlockedCount <= 0)
            break;

        bool anyNewlyLocked = false;
        for (int i = 0; i < count; ++i) {
            if (locked.at(i))
                continue;
            qreal const scaled = (unlockedSum > 0.0)
                ? (vals.at(i) / unlockedSum) * remainingBudget
                : (remainingBudget / static_cast<qreal>(unlockedCount));
            if (scaled < minR - 1e-9) {
                vals[i] = minR;
                locked[i] = true;
                anyNewlyLocked = true;
            } else {
                vals[i] = scaled;
            }
        }
        if (!anyNewlyLocked)
            break;
    }

    qreal sum = 0.0;
    for (qreal v : vals)
        sum += v;
    if (sum > 0.0 && std::abs(sum - 1.0) > 1e-9) {
        vals.last() = std::max(minR, vals.last() + (1.0 - sum));
    }
    return vals;
}

SplitLayout SplitLayout::row(QVector<int> const& ids, QVector<qreal> const& ratios)
{
    SplitLayout out;
    out.paneTabIds = ids;
    out.paneRatios = normalizedRatios(ratios, static_cast<int>(ids.size()));
    out.lineCounts = { static_cast<int>(ids.size()) };
    out.lineRatios = { 1.0 };
    return out;
}

SplitLayout SplitLayout::stack(int upper, int lower)
{
    return make_layout(true, { 2 }, { 1.0 }, { upper, lower }, { 0.5, 0.5 });
}

SplitLayout SplitLayout::usual(QVector<int> const& ids)
{
    if (ids.size() != 4)
        return row(ids);
    SplitLayout out;
    out.paneTabIds = ids;
    out.paneRatios = { 0.5, 0.5, 0.5, 0.5 };
    out.columns = true;
    out.lineCounts = { 2, 2 };
    out.lineRatios = { 0.5, 0.5 };
    return out;
}

SplitLayout SplitLayout::forGathered(QVector<int> const& ids)
{
    if (ids.size() == 3)
        return make_layout(true, { 1, 2 }, { 0.6, 0.4 }, ids, { 1.0, 0.5, 0.5 });
    if (ids.size() == 4)
        return usual({ ids.at(0), ids.at(2), ids.at(1), ids.at(3) });
    return row(ids);
}

bool SplitLayout::isValid() const
{
    int const pages = count();
    bool shape = false;
    if (lineCounts.size() == 1)
        shape = lineCounts.at(0) == pages && (columns ? pages == 2 : (pages >= 1 && pages <= 3));
    else if (lineCounts == QVector<int>({ 1, 2 }) || lineCounts == QVector<int>({ 2, 1 }))
        shape = pages == 3;
    else if (lineCounts == QVector<int>({ 2, 2 }))
        shape = columns && pages == 4;
    if (!shape || paneRatios.size() != pages || !ratios_fit(lineRatios, static_cast<int>(lineCounts.size())))
        return false;
    for (int line = 0; line < lineCounts.size(); ++line) {
        if (!ratios_fit(paneRatios.mid(firstOfLine(line), lineCounts.at(line)), lineCounts.at(line)))
            return false;
    }
    for (int i = 0; i < pages; ++i) {
        if (paneTabIds.indexOf(paneTabIds.at(i)) != i)
            return false;
    }
    return true;
}

void SplitLayout::normalize()
{
    int total = 0;
    for (int const inLine : lineCounts)
        total += inLine;
    if (total != count() || lineCounts.isEmpty() || lineCounts.contains(0)) {
        *this = count() == 4 ? usual(paneTabIds) : row(paneTabIds, paneRatios);
        return;
    }
    lineRatios = normalizedRatios(lineRatios, static_cast<int>(lineCounts.size()));
    QVector<qreal> const given = paneRatios;
    paneRatios.clear();
    for (int line = 0, first = 0; line < lineCounts.size(); first += lineCounts.at(line), ++line)
        paneRatios += normalizedRatios(given.mid(first, lineCounts.at(line)), lineCounts.at(line));
    if (!isValid())
        *this = usual(paneTabIds);
}

int SplitLayout::firstOfLine(int line) const
{
    int first = 0;
    for (int i = 0; i < line; ++i)
        first += lineCounts.at(i);
    return first;
}

int SplitLayout::idAt(int line, int place) const
{
    if (line < 0 || line >= lineCounts.size() || place < 0 || place >= lineCounts.at(line))
        return -1;
    return paneTabIds.at(firstOfLine(line) + place);
}

int SplitLayout::lineOf(int id) const
{
    int const index = static_cast<int>(paneTabIds.indexOf(id));
    if (index < 0)
        return -1;
    int line = 0;
    for (int end = lineCounts.at(0); index >= end; end += lineCounts.at(line))
        ++line;
    return line;
}

int SplitLayout::placeInLine(int id) const
{
    int const line = lineOf(id);
    return line < 0 ? -1 : static_cast<int>(paneTabIds.indexOf(id)) - firstOfLine(line);
}

bool SplitLayout::sameShape(SplitLayout const& other) const
{
    return columns == other.columns && lineCounts == other.lineCounts;
}

bool SplitLayout::isEven() const
{
    auto near = [](qreal ratio, int among) { return std::abs(ratio - 1.0 / among) <= kEvenTolerance; };
    for (qreal const ratio : lineRatios) {
        if (!near(ratio, static_cast<int>(lineRatios.size())))
            return false;
    }
    for (int line = 0; line < lineCounts.size(); ++line) {
        for (int place = 0; place < lineCounts.at(line); ++place) {
            if (!near(paneRatios.at(firstOfLine(line) + place), lineCounts.at(line)))
                return false;
        }
    }
    return true;
}

void SplitLayout::makeEven()
{
    lineRatios.clear();
    paneRatios.clear();
    normalize();
}

int SplitLayout::neighbour(int id, SplitSide side) const
{
    int const line = lineOf(id);
    if (line < 0)
        return -1;
    int const place = placeInLine(id);
    bool const sideways = side == SplitSide::Left || side == SplitSide::Right;
    int const step = side == SplitSide::Left || side == SplitSide::Top ? -1 : 1;
    if (sideways != columns)
        return idAt(line, place + step);
    int const beside = idAt(line + step, place);
    return beside >= 0 ? beside : idAt(line + step, 0);
}

QVector<int> SplitLayout::nearest(int id) const
{
    QVector<int> beside;
    QVector<int> others;
    int const index = static_cast<int>(paneTabIds.indexOf(id));
    if (index < 0)
        return {};
    for (int distance = 1; distance < count(); ++distance) {
        for (int const at : { index + distance, index - distance }) {
            if (at < 0 || at >= count())
                continue;
            int const other = paneTabIds.at(at);
            (lineOf(other) == lineOf(id) ? beside : others).append(other);
        }
    }
    return beside + others;
}

// Two lines of one page each are a single line the other way round.
void SplitLayout::simplify()
{
    if (lineCounts.size() == 2 && lineCounts.at(0) == 1 && lineCounts.at(1) == 1) {
        columns = !columns;
        paneRatios = lineRatios;
        lineCounts = { 2 };
        lineRatios = { 1.0 };
    }
    if (count() == 1)
        columns = false;
}

SplitLayout SplitLayout::without(int id) const
{
    int const line = lineOf(id);
    if (line < 0)
        return *this;
    SplitLayout out = *this;
    int const index = static_cast<int>(paneTabIds.indexOf(id));
    out.paneTabIds.remove(index);
    out.paneRatios.remove(index);
    if (--out.lineCounts[line] == 0) {
        out.lineCounts.remove(line);
        out.lineRatios.remove(line);
    }
    if (out.paneTabIds.isEmpty())
        return {};
    out.simplify();
    out.normalize();
    return out;
}

SplitLayout SplitLayout::only(std::function<bool(int)> const& keep) const
{
    SplitLayout out = *this;
    for (int const id : paneTabIds) {
        if (!keep(id))
            out = out.without(id);
    }
    return out;
}

SplitLayout SplitLayout::renamed(std::function<int(int)> const& name) const
{
    SplitLayout out = only([&](int id) { return name(id) >= 0; });
    for (int& id : out.paneTabIds)
        id = name(id);
    return out;
}

std::optional<SplitLayout> SplitLayout::with(int target, int id, SplitSide side) const
{
    if (target == id || !contains(target))
        return std::nullopt;
    if (contains(id))
        return without(id).with(target, id, side);

    bool const sideways = side == SplitSide::Left || side == SplitSide::Right;
    bool const before = side == SplitSide::Left || side == SplitSide::Top;
    auto pair = [&](int page) { return before ? QVector<int> { id, page } : QVector<int> { page, id }; };
    int const line = lineOf(target);
    int const index = static_cast<int>(paneTabIds.indexOf(target));

    switch (count()) {
    case 1:
        return sideways ? row(pair(target)) : stack(pair(target).at(0), pair(target).at(1));

    case 2: {
        int const other = paneTabIds.at(1 - index);
        if (sideways != columns) {
            // Along the line: three in a row, never three high.
            if (columns)
                return std::nullopt;
            QVector<int> ids = paneTabIds;
            QVector<qreal> sizes = paneRatios;
            sizes[index] /= 2.0;
            sizes.insert(index, sizes.at(index));
            ids.insert(before ? index : index + 1, id);
            return row(ids, sizes);
        }
        // Across it: the target's part becomes two, the other page keeps its own.
        QVector<int> ids = pair(target);
        if (index == 0)
            return make_layout(!columns, { 2, 1 }, paneRatios, ids << other, { 0.5, 0.5, 1.0 });
        return make_layout(!columns, { 1, 2 }, paneRatios, QVector<int> { other } + ids, { 1.0, 0.5, 0.5 });
    }

    case 3: {
        if (isRow()) {
            if (sideways)
                return std::nullopt;
            // Three in a row with one above or below another: two by two, the third page joining its
            // neighbour.
            QVector<int> const over = pair(target);
            if (index == 0) {
                return make_layout(true, { 2, 2 }, { paneRatios.at(0), paneRatios.at(1) + paneRatios.at(2) },
                    over + QVector<int> { paneTabIds.at(1), paneTabIds.at(2) }, { 0.5, 0.5, 0.5, 0.5 });
            }
            int const beside = index == 1 ? paneTabIds.at(2) : paneTabIds.at(1);
            return make_layout(true, { 2, 2 }, { 1.0 - paneRatios.at(index), paneRatios.at(index) },
                QVector<int> { paneTabIds.at(0), beside } + over, { 0.5, 0.5, 0.5, 0.5 });
        }
        // Only beside the page that has a line to itself, where the two by two has its open place.
        if (lineCounts.at(line) != 1 || sideways == columns)
            return std::nullopt;
        QVector<int> const added = pair(target);
        int const pairFirst = line == 0 ? 1 : 0;
        QVector<int> const others = paneTabIds.mid(pairFirst, 2);
        QVector<qreal> const otherSizes = paneRatios.mid(pairFirst, 2);
        if (columns) {
            QVector<qreal> const half { 0.5, 0.5 };
            return line == 0 ? make_layout(true, { 2, 2 }, lineRatios, added + others, half + otherSizes)
                             : make_layout(true, { 2, 2 }, lineRatios, others + added, otherSizes + half);
        }
        QVector<int> const upper = line == 0 ? added : others;
        QVector<int> const lower = line == 0 ? others : added;
        return make_layout(true, { 2, 2 }, otherSizes, { upper.at(0), lower.at(0), upper.at(1), lower.at(1) },
            lineRatios + lineRatios);
    }

    default:
        return std::nullopt;
    }
}

std::optional<SplitLayout> SplitLayout::withAdded(int id, bool inFront) const
{
    if (contains(id) || paneTabIds.isEmpty() || count() >= kMaxPages)
        return std::nullopt;
    int const end = inFront ? paneTabIds.first() : paneTabIds.last();
    if (count() < 3 && isRow()) {
        QVector<int> ids = paneTabIds;
        ids.insert(inFront ? 0 : ids.size(), id);
        return row(ids);
    }
    for (SplitSide const side : { inFront ? SplitSide::Top : SplitSide::Bottom, inFront ? SplitSide::Left : SplitSide::Right }) {
        if (auto next = with(end, id, side))
            return next;
    }
    // The open place is beside the page that has a line to itself.
    int const alone = lineCounts.at(0) == 1 ? paneTabIds.first() : paneTabIds.last();
    return with(alone, id, columns ? SplitSide::Bottom : SplitSide::Right);
}

SplitLayout SplitLayout::traded(int a, int b) const
{
    int const from = static_cast<int>(paneTabIds.indexOf(a));
    int const to = static_cast<int>(paneTabIds.indexOf(b));
    SplitLayout out = *this;
    if (from < 0 || to < 0)
        return out;
    out.paneTabIds.swapItemsAt(from, to);
    if (lineOf(a) == lineOf(b))
        out.paneRatios.swapItemsAt(from, to);
    return out;
}

bool SplitLayout::resize(int before, int after, qreal share)
{
    int const firstLine = lineOf(before);
    int const secondLine = lineOf(after);
    if (firstLine < 0 || secondLine < 0 || before == after || !std::isfinite(share))
        return false;
    bool const within = firstLine == secondLine;
    QVector<qreal>& sizes = within ? paneRatios : lineRatios;
    qsizetype const first = within ? paneTabIds.indexOf(before) : firstLine;
    qsizetype const second = within ? paneTabIds.indexOf(after) : secondLine;
    qreal const both = sizes.at(first) + sizes.at(second);
    qreal const next = std::clamp(share * both, std::min(kMinRatio, both / 2.0), std::max(both - kMinRatio, both / 2.0));
    sizes[first] = next;
    sizes[second] = both - next;
    return true;
}

QJsonObject SplitLayout::shapeToJson() const
{
    if (isRow())
        return {};
    QJsonArray counts;
    QJsonArray sizes;
    for (int i = 0; i < lineCounts.size(); ++i) {
        counts.append(lineCounts.at(i));
        sizes.append(lineRatios.at(i));
    }
    return {
        { QStringLiteral("lines"), columns ? QStringLiteral("columns") : QStringLiteral("rows") },
        { QStringLiteral("counts"), counts },
        { QStringLiteral("sizes"), sizes },
    };
}

void SplitLayout::readShape(QJsonObject const& shape)
{
    columns = shape.value(QStringLiteral("lines")).toString() == QLatin1String("columns");
    lineCounts.clear();
    lineRatios.clear();
    for (auto const& value : shape.value(QStringLiteral("counts")).toArray())
        lineCounts.append(std::clamp(value.toInt(), 0, kMaxPages));
    for (auto const& value : shape.value(QStringLiteral("sizes")).toArray())
        lineRatios.append(value.toDouble());
    normalize();
}

} // namespace Ravel
