#include "HoverOverlayRenderer.h"

#include <QColor>
#include <QFont>
#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QRectF>

#include <algorithm>
#include <cmath>

namespace Ravel {

QImage render_hover_preview_pill(QString const& url, int maxLogicalWidth, double devicePixelRatio)
{
    QString const trimmed = url.trimmed();
    if (trimmed.isEmpty())
        return {};

    int const clampedMaxWidth = std::min(maxLogicalWidth, HoverOverlayMetrics::max_logical_width_cap);
    if (clampedMaxWidth < HoverOverlayMetrics::min_logical_width)
        return {};

    double const dpr = (std::isfinite(devicePixelRatio) && devicePixelRatio > 0.0) ? devicePixelRatio : 1.0;

    QFont font;
    font.setPixelSize(HoverOverlayMetrics::font_pixel_size);
    QFontMetricsF const metrics(font);

    int const horizontalPadding = HoverOverlayMetrics::horizontal_padding;
    qreal const maxTextWidth = static_cast<qreal>(std::max(1, clampedMaxWidth - 2 * horizontalPadding));
    // Pre-truncate huge URLs (e.g. megabyte data: URIs) before QFontMetricsF::elidedText.
    constexpr qsizetype maxPreElideLength = 512;
    QString elideInput = trimmed;
    if (elideInput.size() > maxPreElideLength) {
        constexpr qsizetype keepHalf = 250;
        elideInput = elideInput.left(keepHalf) + QStringLiteral("...") + elideInput.right(keepHalf);
    }
    QString const displayText = metrics.elidedText(elideInput, Qt::ElideMiddle, maxTextWidth);
    if (displayText.isEmpty())
        return {};

    qreal const measuredTextWidth = std::min(metrics.horizontalAdvance(displayText), maxTextWidth);
    int const logicalWidth = std::clamp(
        static_cast<int>(std::ceil(measuredTextWidth)) + 2 * horizontalPadding,
        HoverOverlayMetrics::min_logical_width,
        clampedMaxWidth);
    int const logicalHeight = HoverOverlayMetrics::height;

    int const pixelWidth = std::max(1, static_cast<int>(std::lround(logicalWidth * dpr)));
    int const pixelHeight = std::max(1, static_cast<int>(std::lround(logicalHeight * dpr)));

    QImage image(pixelWidth, pixelHeight, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(dpr);
    image.fill(Qt::transparent);

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    // Inset by 0.5 logical px so the 1px border renders crisply without clipping.
    qreal const halfBorder = static_cast<qreal>(HoverOverlayMetrics::border_width) * 0.5;
    QRectF const pillRect(
        halfBorder,
        halfBorder,
        static_cast<qreal>(logicalWidth) - static_cast<qreal>(HoverOverlayMetrics::border_width),
        static_cast<qreal>(logicalHeight) - static_cast<qreal>(HoverOverlayMetrics::border_width));
    qreal const radius = static_cast<qreal>(HoverOverlayMetrics::corner_radius);

    QPainterPath path;
    path.addRoundedRect(pillRect, radius, radius);

    // Dark-glass surface (#171A21 @ ~93% alpha) and hairline border (#2A303C) matching Theme.qml.
    painter.fillPath(path, QColor(0x17, 0x1A, 0x21, 0xEE));
    painter.setPen(QPen(QColor(0x2A, 0x30, 0x3C, 0xFA), static_cast<qreal>(HoverOverlayMetrics::border_width)));
    painter.drawPath(path);

    painter.setFont(font);
    painter.setPen(QColor(0x9A, 0xA5, 0xB4));
    QRectF const textRect(
        static_cast<qreal>(horizontalPadding),
        0.0,
        static_cast<qreal>(logicalWidth - 2 * horizontalPadding),
        static_cast<qreal>(logicalHeight));
    painter.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, displayText);
    painter.end();

    return image;
}

QPoint hover_preview_pill_position(QPoint const& viewSurfaceOrigin, QSize const& viewLogicalSize, QSize const& pillLogicalSize)
{
    int const margin = HoverOverlayMetrics::margin;
    int const localX = margin;
    int const localY = std::max(0, viewLogicalSize.height() - margin - pillLogicalSize.height());
    return QPoint(viewSurfaceOrigin.x() + localX, viewSurfaceOrigin.y() + localY);
}

}
