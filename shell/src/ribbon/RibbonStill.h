#pragma once

#include "ribbon/RibbonMesh.h"

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QList>
#include <QSize>

namespace Ravel {

struct RibbonLook {
    QList<QColor> greys;      // eight, dark to bright
    QColor shadow { Qt::black };
    double shadowStrength { .6 };
    double markDim { 1 };     // holds back the icon's near-white until it sits on its own dark plate

    bool operator==(RibbonLook const&) const = default;
};

// The eight greys in linear light, the way the shader and the still picture mix them.
std::array<std::array<float, 3>, 8> ribbonRamp(RibbonLook const& look);

// The icon's own drawing with its plate and shadows left out: what the ribbon turns into.
// Read from the icon file itself, so it can't differ from it.
QByteArray ribbonMarkSvg(QByteArray const& iconSvg);
QImage ribbonMarkImage(QByteArray const& iconSvg, int size);

// One still picture, drawn by the processor, for computers without a graphics card. Same shape and
// same satin as the moving ribbon. Safe on any thread.
QImage ribbonStill(RibbonMesh const& mesh, RibbonLook const& look, QSizeF window, QSize pixels);

}
