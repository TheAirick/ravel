#pragma once

#include <QImage>
#include <QPointF>
#include <QRectF>
#include <QString>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace Ravel {

// RAV-314: the highlight of a full-width row in a rounded box, measured in drawn pixels.
struct RowHighlight {
    int outside { 0 }; // pixels it paints on or past the box's 1 px border: 0 is right
    int missing { 0 }; // pixels at the row's two ends, inside the border, that it leaves out: 0 is right
    int painted { 0 }; // pixels it paints at the row's two ends: 0 means there was no highlight
    bool ok() const { return outside == 0 && missing == 0 && painted > 0; }
    QString text() const { return QStringLiteral("outside=%1 missing=%2 painted=%3").arg(outside).arg(missing).arg(painted); }
};

// `before` and `after` are the window without and with the highlight; `box` and `row` are in window
// coordinates. Only the 8 px at each end of the row are searched for gaps, where rows have no text.
inline RowHighlight measureRowHighlight(QImage const& before, QImage const& after, QRectF const& box, QRectF const& row,
    qreal radius, qreal scale)
{
    RowHighlight out;
    if (before.isNull() || before.size() != after.size() || scale <= 0)
        return out;
    QRectF const inner = box.adjusted(1, 1, -1, -1);
    qreal const innerRadius = std::max<qreal>(0, radius - 1);
    int const x0 = std::max(0, int(std::floor((box.left() - 4) * scale)));
    int const x1 = std::min(before.width() - 1, int(std::ceil((box.right() + 4) * scale)));
    int const y0 = std::max(0, int(std::floor((box.top() - 4) * scale)));
    int const y1 = std::min(before.height() - 1, int(std::ceil((box.bottom() + 4) * scale)));
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            QPointF const p((x + 0.5) / scale, (y + 0.5) / scale);
            // Distance from the pixel's middle to the inside of the border, in drawn pixels (outside is > 0).
            qreal const qx = std::abs(p.x() - inner.center().x()) - (inner.width() / 2 - innerRadius);
            qreal const qy = std::abs(p.y() - inner.center().y()) - (inner.height() / 2 - innerRadius);
            qreal const distance = scale
                * (std::hypot(std::max<qreal>(qx, 0), std::max<qreal>(qy, 0)) + std::min<qreal>(std::max(qx, qy), 0) - innerRadius);
            QRgb const a = before.pixel(x, y);
            QRgb const b = after.pixel(x, y);
            int const change = std::max({ std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b)) });
            // A pixel is partly covered up to half a pixel from a straight edge and 0.71 from a round one.
            bool const roundPart = qx > 0 && qy > 0;
            if (distance >= (roundPart ? 0.75 : 0.499)) {
                if (change > 1)
                    ++out.outside;
                continue;
            }
            bool const inRow = (p.y() - row.top()) * scale > 1 && (row.bottom() - p.y()) * scale > 1;
            bool const atAnEnd = p.x() < inner.left() + 8 || p.x() > inner.right() - 8;
            if (distance < -1 && inRow && atAnEnd) {
                if (change >= 3)
                    ++out.painted;
                else
                    ++out.missing;
            }
        }
    }
    return out;
}

}
