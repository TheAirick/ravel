#include "ribbon/RibbonLook.h"

#include <QPainter>
#include <QSvgRenderer>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <algorithm>
#include <cmath>

namespace Ravel {

std::array<std::array<float, 3>, 8> ribbonRamp(RibbonLook const& look)
{
    std::array<std::array<float, 3>, 8> out {};
    for (size_t i = 0; i < out.size(); ++i) {
        QColor const c = look.greys.isEmpty() ? QColor(Qt::gray) : look.greys[std::min<qsizetype>(i, look.greys.size() - 1)];
        out[i] = { std::pow(c.redF(), 2.2f), std::pow(c.greenF(), 2.2f), std::pow(c.blueF(), 2.2f) };
    }
    return out;
}

QByteArray ribbonMarkSvg(QByteArray const& iconSvg)
{
    // The plate and its rim are paths directly in the root; the shadows are groups inside the clipped
    // group. Everything else is the ribbon.
    QByteArray out;
    QXmlStreamReader in(iconSvg);
    QXmlStreamWriter write(&out);
    int depth = 0;
    while (!in.atEnd()) {
        in.readNext();
        if (in.isStartElement()) {
            bool const plate = depth == 1 && in.name() == u"path", shadow = depth == 2 && in.name() == u"g";
            if (plate || shadow) {
                in.skipCurrentElement();
                continue;
            }
            ++depth;
        } else if (in.isEndElement()) {
            --depth;
        }
        if (in.isStartElement() || in.isEndElement() || in.isCharacters())
            write.writeCurrentToken(in);
    }
    return in.hasError() ? QByteArray() : out;
}

QImage ribbonMarkImage(QByteArray const& iconSvg, int size)
{
    QImage image(std::max(1, size), std::max(1, size), QImage::Format_RGBA8888_Premultiplied);
    image.fill(Qt::transparent);
    QSvgRenderer svg(ribbonMarkSvg(iconSvg));
    if (svg.isValid()) {
        QPainter p(&image);
        p.setRenderHint(QPainter::Antialiasing);
        svg.render(&p, QRectF(0, 0, image.width(), image.height()));
    }
    return image;
}

}
