#include "engine/StartPageWashItem.h"

#include <QQuickWindow>
#include <QSGSimpleTextureNode>
#include <QSGTexture>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Ravel {

namespace {

inline float fractf(float x)
{
    return x - std::floor(x);
}

inline float smoothstepf(float edge0, float edge1, float x)
{
    float const t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline uint8_t toByte(float v)
{
    return static_cast<uint8_t>(std::clamp(std::lround(v * 255.0f), 0L, 255L));
}

} // namespace

StartPageWashItem::StartPageWashItem(QQuickItem* parent)
    : QQuickItem(parent)
{
    setFlag(ItemHasContents, true);
}

void StartPageWashItem::setBackdropColor(QColor const& color)
{
    if (m_backdropColor == color)
        return;
    m_backdropColor = color;
    invalidateCache();
    emit backdropColorChanged();
}

void StartPageWashItem::setAccentColor(QColor const& color)
{
    if (m_accentColor == color)
        return;
    m_accentColor = color;
    invalidateCache();
    emit accentColorChanged();
}

void StartPageWashItem::setTopAlpha(qreal alpha)
{
    if (qFuzzyCompare(m_topAlpha + 1.0, alpha + 1.0))
        return;
    m_topAlpha = alpha;
    invalidateCache();
    emit topAlphaChanged();
}

void StartPageWashItem::setBottomAlpha(qreal alpha)
{
    if (qFuzzyCompare(m_bottomAlpha + 1.0, alpha + 1.0))
        return;
    m_bottomAlpha = alpha;
    invalidateCache();
    emit bottomAlphaChanged();
}

void StartPageWashItem::setCornerRadius(qreal radius)
{
    if (qFuzzyCompare(m_cornerRadius + 1.0, radius + 1.0))
        return;
    m_cornerRadius = radius;
    invalidateCache();
    emit cornerRadiusChanged();
}

void StartPageWashItem::invalidateCache()
{
    m_cachedPixelW = 0;
    m_cachedPixelH = 0;
    m_textureDirty = true;
    update();
}

void StartPageWashItem::geometryChange(QRectF const& newGeometry, QRectF const& oldGeometry)
{
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size())
        update();
}

void StartPageWashItem::itemChange(ItemChange change, ItemChangeData const& value)
{
    QQuickItem::itemChange(change, value);
    if (change == ItemDevicePixelRatioHasChanged || change == ItemSceneChange) {
        m_textureDirty = true;
        update();
    }
}

float StartPageWashItem::interleavedGradientNoise(int px, int py)
{
    float const v = float(px) * 0.06711056f + float(py) * 0.00583715f;
    return fractf(52.9829189f * fractf(v));
}

QImage StartPageWashItem::renderWashImage(
    int pixelW,
    int pixelH,
    qreal logicalW,
    qreal logicalH,
    QColor const& backdrop,
    QColor const& accent,
    qreal topAlpha,
    qreal bottomAlpha,
    qreal cornerRadius,
    bool dither)
{
    if (pixelW <= 0 || pixelH <= 0)
        return QImage();

    float const safeW = std::max(float(logicalW), 1.0f);
    float const safeH = std::max(float(logicalH), 1.0f);
    float const maxDim = std::max(safeW, safeH);

    float const baseR = float(backdrop.redF());
    float const baseG = float(backdrop.greenF());
    float const baseB = float(backdrop.blueF());
    float const accR = float(accent.redF());
    float const accG = float(accent.greenF());
    float const accB = float(accent.blueF());

    float const topA = float(topAlpha);
    float const botA = float(bottomAlpha);
    float const c1x = safeW * 0.24f;
    float const c1y = safeH * 0.14f;
    float const r1 = std::max(maxDim * 0.72f, 1.0f);
    float const invR1Sq = 1.0f / (r1 * r1);

    float const c2x = safeW * 0.80f;
    float const c2y = safeH * 0.86f;
    float const r2 = std::max(maxDim * 0.60f, 1.0f);
    float const invR2Sq = 1.0f / (r2 * r2);

    bool const clipCorners = cornerRadius > 0.01;
    float const halfW = safeW * 0.5f;
    float const halfH = safeH * 0.5f;
    float const clampedR = clipCorners ? std::clamp(float(cornerRadius), 0.0f, std::min(halfW, halfH)) : 0.0f;
    float const cornerInnerX = halfW - clampedR;
    float const cornerInnerY = halfH - clampedR;

    QImage img(pixelW, pixelH, QImage::Format_ARGB32_Premultiplied);
    float const invPixW = safeW / float(pixelW);
    float const invPixH = safeH / float(pixelH);

    for (int py = 0; py < pixelH; ++py) {
        QRgb* row = reinterpret_cast<QRgb*>(img.scanLine(py));
        float const ly = (float(py) + 0.5f) * invPixH;
        float const d1y = ly - c1y;
        float const d1ySq = d1y * d1y;
        float const d2y = ly - c2y;
        float const d2ySq = d2y * d2y;
        float const qy = clipCorners ? (std::abs(ly - halfH) - cornerInnerY) : 0.0f;

        for (int px = 0; px < pixelW; ++px) {
            float const lx = (float(px) + 0.5f) * invPixW;
            float const d1x = lx - c1x;
            float const s1 = 1.0f - std::clamp((d1x * d1x + d1ySq) * invR1Sq, 0.0f, 1.0f);
            float const w1 = s1 * s1 * s1 * (0.5f + 0.5f * s1);
            float const a1 = std::clamp(topA * w1, 0.0f, 1.0f);

            float const d2x = lx - c2x;
            float const s2 = 1.0f - std::clamp((d2x * d2x + d2ySq) * invR2Sq, 0.0f, 1.0f);
            float const w2 = s2 * s2;
            float const a2 = std::clamp(botA * w2, 0.0f, 1.0f);

            float r = baseR + (accR - baseR) * a1;
            float g = baseG + (accG - baseG) * a1;
            float b = baseB + (accB - baseB) * a1;
            r = r + (accR - r) * a2;
            g = g + (accG - g) * a2;
            b = b + (accB - b) * a2;

            if (dither) {
                float const noise = (interleavedGradientNoise(px, py) - 0.5f) / 255.0f;
                r = std::clamp(r + noise, 0.0f, 1.0f);
                g = std::clamp(g + noise, 0.0f, 1.0f);
                b = std::clamp(b + noise, 0.0f, 1.0f);
            }

            if (clipCorners) {
                float const qx = std::abs(lx - halfW) - cornerInnerX;
                float const mx = std::max(qx, 0.0f);
                float const my = std::max(qy, 0.0f);
                float const dist = std::sqrt(mx * mx + my * my) + std::min(std::max(qx, qy), 0.0f) - clampedR;
                float const outerMask = 1.0f - smoothstepf(-0.75f, 0.75f, dist);
                row[px] = qRgba(toByte(r * outerMask), toByte(g * outerMask), toByte(b * outerMask), toByte(outerMask));
            } else {
                row[px] = qRgba(toByte(r), toByte(g), toByte(b), 255);
            }
        }
    }
    return img;
}

QSGNode* StartPageWashItem::updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*)
{
    qreal const lw = width();
    qreal const lh = height();
    if (!window() || lw <= 0.5 || lh <= 0.5) {
        delete oldNode;
        return nullptr;
    }

    qreal const dpr = std::max(window()->effectiveDevicePixelRatio(), 1.0);
    int const pw = std::max(1, int(std::lround(lw * dpr)));
    int const ph = std::max(1, int(std::lround(lh * dpr)));

    bool const cacheValid = !m_cache.isNull()
        && m_cachedPixelW == pw
        && m_cachedPixelH == ph
        && qFuzzyCompare(m_cachedLogicalW + 1.0, lw + 1.0)
        && qFuzzyCompare(m_cachedLogicalH + 1.0, lh + 1.0)
        && m_cachedBackdrop == m_backdropColor
        && m_cachedAccent == m_accentColor
        && qFuzzyCompare(m_cachedTopAlpha + 1.0, m_topAlpha + 1.0)
        && qFuzzyCompare(m_cachedBottomAlpha + 1.0, m_bottomAlpha + 1.0)
        && qFuzzyCompare(m_cachedCornerRadius + 1.0, m_cornerRadius + 1.0);

    if (!cacheValid) {
        m_cache = renderWashImage(pw, ph, lw, lh, m_backdropColor, m_accentColor,
            m_topAlpha, m_bottomAlpha, m_cornerRadius, /*dither=*/true);
        m_cachedPixelW = pw;
        m_cachedPixelH = ph;
        m_cachedLogicalW = lw;
        m_cachedLogicalH = lh;
        m_cachedBackdrop = m_backdropColor;
        m_cachedAccent = m_accentColor;
        m_cachedTopAlpha = m_topAlpha;
        m_cachedBottomAlpha = m_bottomAlpha;
        m_cachedCornerRadius = m_cornerRadius;
        m_textureDirty = true;
    }

    auto* node = static_cast<QSGSimpleTextureNode*>(oldNode);
    if (!node) {
        node = new QSGSimpleTextureNode();
        node->setOwnsTexture(true);
        node->setFiltering(QSGTexture::Nearest);
    }

    if (m_textureDirty || !node->texture()) {
        QQuickWindow::CreateTextureOptions const opts = m_cornerRadius > 0.01
            ? QQuickWindow::TextureHasAlphaChannel
            : QQuickWindow::TextureIsOpaque;
        if (auto* tex = window()->createTextureFromImage(m_cache, opts)) {
            tex->setFiltering(QSGTexture::Nearest);
            node->setTexture(tex);
            m_textureDirty = false;
        }
    }

    if (!node->texture()) {
        delete node;
        return nullptr;
    }

    node->setRect(QRectF(0.0, 0.0, lw, lh));
    return node;
}

} // namespace Ravel
