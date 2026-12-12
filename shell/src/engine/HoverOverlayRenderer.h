#pragma once

#include <QImage>
#include <QPoint>
#include <QSize>
#include <QString>

namespace Ravel {

struct HoverOverlayMetrics {
    // Matches shell/qml/Theme.qml tokens.
    static constexpr int margin = 8;            // Theme.spaceSm
    static constexpr int horizontal_padding = 8; // Theme.spaceSm
    static constexpr int height = 28;           // Theme.rowHeight (32) - Theme.spaceXs (4)
    static constexpr int corner_radius = 6;     // Theme.radiusSm
    static constexpr int border_width = 1;      // Theme.borderWidth
    static constexpr int font_pixel_size = 12;  // Theme.fontSizeSm
    static constexpr int min_logical_width = 24;
    static constexpr int max_logical_width_cap = 720;
};

// Renders a dark-glass link hover preview pill onto a premultiplied ARGB32 HiDPI QImage
// matching Theme.qml styling. Returns a null QImage when url is empty/blank or maxLogicalWidth
// cannot fit a readable pill.
QImage render_hover_preview_pill(QString const& url, int maxLogicalWidth, double devicePixelRatio);

// Computes the bottom-left logical position of the hover preview pill in parent wl_surface
// coordinates given the web view's top-left origin, view logical size, and pill logical size.
QPoint hover_preview_pill_position(QPoint const& viewSurfaceOrigin, QSize const& viewLogicalSize, QSize const& pillLogicalSize);

}
