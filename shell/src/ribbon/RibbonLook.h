#pragma once

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QList>

#include <array>

namespace Ravel {

struct RibbonLook {
    QList<QColor> greys;      // eight, dark to bright
    QColor shadow { Qt::black };
    double markDim { 1 };     // holds back the icon's near-white until it sits on its own dark plate

    bool operator==(RibbonLook const&) const = default;
};

// The eight greys in linear light, the way the shader mixes them.
std::array<std::array<float, 3>, 8> ribbonRamp(RibbonLook const& look);

// The icon's own drawing with its plate and shadows left out: what the ribbon turns into.
// Read from the icon file itself, so it can't differ from it.
QByteArray ribbonMarkSvg(QByteArray const& iconSvg);
QImage ribbonMarkImage(QByteArray const& iconSvg, int size);

}
