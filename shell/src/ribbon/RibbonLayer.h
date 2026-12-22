#pragma once

#include "ribbon/RibbonItem.h"

#include <QPointer>
#include <QQuickItem>
#include <QtQml/qqmlregistration.h>

namespace Ravel {

// RAV-201: one of the three things the graphics card draws for the ribbon. Only Qt Quick's public,
// stable drawing classes are used, so a prebuilt Ravel keeps working when a distro updates Qt.
class RibbonLayer : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(Ravel::RibbonItem* ribbon READ ribbon WRITE setRibbon NOTIFY ribbonChanged REQUIRED)
    Q_PROPERTY(Part part MEMBER m_part NOTIFY partChanged REQUIRED)
    Q_PROPERTY(QQuickItem* heights READ heights WRITE setHeights NOTIFY heightsChanged)

public:
    enum class Part {
        Satin,   // the ribbon itself
        Heights, // the ribbon seen from the light, for the shadows it casts on itself
        Shadow,  // its soft shadow on the window
    };
    Q_ENUM(Part)

    explicit RibbonLayer(QQuickItem* parent = nullptr);

    RibbonItem* ribbon() const { return m_ribbon; }
    void setRibbon(RibbonItem* ribbon);
    QQuickItem* heights() const { return m_heights; }
    void setHeights(QQuickItem* heights);

    quint64 builds() const { return m_builds; } // how often the shape was handed over; for tests

signals:
    void ribbonChanged();
    void heightsChanged();
    void partChanged();

protected:
    QSGNode* updatePaintNode(QSGNode* old, UpdatePaintNodeData*) override;
    void geometryChange(QRectF const& now, QRectF const& before) override;

private:
    QPointer<RibbonItem> m_ribbon;
    QPointer<QQuickItem> m_heights;
    Part m_part { Part::Satin };
    quint64 m_builds { 0 };
};

}
