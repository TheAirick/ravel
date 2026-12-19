#pragma once

#include <QColor>
#include <QImage>
#include <QQuickItem>
#include <QtQml/qqmlregistration.h>

namespace Ravel {

// Software-renderer fallback for StartPageWash.qml.
// Renders the exact same smooth radial glow + static Interleaved Gradient Noise dither
// as shell/shaders/start_page_wash.frag once into a cached physical-pixel QImage.
class StartPageWashItem : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QColor backdropColor READ backdropColor WRITE setBackdropColor NOTIFY backdropColorChanged)
    Q_PROPERTY(QColor accentColor READ accentColor WRITE setAccentColor NOTIFY accentColorChanged)
    Q_PROPERTY(qreal topAlpha READ topAlpha WRITE setTopAlpha NOTIFY topAlphaChanged)
    Q_PROPERTY(qreal bottomAlpha READ bottomAlpha WRITE setBottomAlpha NOTIFY bottomAlphaChanged)
    Q_PROPERTY(qreal cornerRadius READ cornerRadius WRITE setCornerRadius NOTIFY cornerRadiusChanged)

public:
    explicit StartPageWashItem(QQuickItem* parent = nullptr);

    QColor backdropColor() const { return m_backdropColor; }
    void setBackdropColor(QColor const& color);

    QColor accentColor() const { return m_accentColor; }
    void setAccentColor(QColor const& color);

    qreal topAlpha() const { return m_topAlpha; }
    void setTopAlpha(qreal alpha);

    qreal bottomAlpha() const { return m_bottomAlpha; }
    void setBottomAlpha(qreal alpha);

    qreal cornerRadius() const { return m_cornerRadius; }
    void setCornerRadius(qreal radius);

    QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData* data) override;
    void geometryChange(QRectF const& newGeometry, QRectF const& oldGeometry) override;
    void itemChange(ItemChange change, ItemChangeData const& value) override;

    static float interleavedGradientNoise(int px, int py);
    static QImage renderWashImage(
        int pixelW,
        int pixelH,
        qreal logicalW,
        qreal logicalH,
        QColor const& backdrop,
        QColor const& accent,
        qreal topAlpha,
        qreal bottomAlpha,
        qreal cornerRadius,
        bool dither = true);

signals:
    void backdropColorChanged();
    void accentColorChanged();
    void topAlphaChanged();
    void bottomAlphaChanged();
    void cornerRadiusChanged();

private:
    void invalidateCache();

    QColor m_backdropColor { QStringLiteral("#111318") };
    QColor m_accentColor { QStringLiteral("#7AA2F7") };
    qreal m_topAlpha { 0.22 };
    qreal m_bottomAlpha { 0.13 };
    qreal m_cornerRadius { 0.0 };

    QImage m_cache;
    int m_cachedPixelW { 0 };
    int m_cachedPixelH { 0 };
    qreal m_cachedLogicalW { 0.0 };
    qreal m_cachedLogicalH { 0.0 };
    QColor m_cachedBackdrop;
    QColor m_cachedAccent;
    qreal m_cachedTopAlpha { -1.0 };
    qreal m_cachedBottomAlpha { -1.0 };
    qreal m_cachedCornerRadius { -1.0 };
    bool m_textureDirty { true };
};

} // namespace Ravel
