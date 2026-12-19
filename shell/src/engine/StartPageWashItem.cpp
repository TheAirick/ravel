#include "engine/StartPageWashItem.h"

#include <QQuickWindow>
#include <QSGSimpleTextureNode>
#include <QSGTexture>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <vector>

namespace Ravel {

namespace {

inline float smoothstepf(float edge0, float edge1, float x)
{
    float t = (x - edge0) / (edge1 - edge0);
    if (t < 0.0f)
        t = 0.0f;
    else if (t > 1.0f)
        t = 1.0f;
    return t * t * (3.0f - 2.0f * t);
}

inline uint8_t toByte(float v)
{
    if (v <= 0.0f)
        return 0;
    if (v >= 1.0f)
        return 255;
    return static_cast<uint8_t>(v * 255.0f + 0.5f);
}

inline float clamp01(float v)
{
    if (v < 0.0f)
        return 0.0f;
    if (v > 1.0f)
        return 1.0f;
    return v;
}

struct WashCacheKey {
    int pixelW { 0 };
    int pixelH { 0 };
    long long logicalW100 { 0 };
    long long logicalH100 { 0 };
    QRgb backdropRgba { 0 };
    QRgb accentRgba { 0 };
    long long topAlpha10000 { 0 };
    long long bottomAlpha10000 { 0 };
    long long cornerRadius100 { 0 };

    bool operator==(WashCacheKey const& o) const
    {
        return pixelW == o.pixelW
            && pixelH == o.pixelH
            && logicalW100 == o.logicalW100
            && logicalH100 == o.logicalH100
            && backdropRgba == o.backdropRgba
            && accentRgba == o.accentRgba
            && topAlpha10000 == o.topAlpha10000
            && bottomAlpha10000 == o.bottomAlpha10000
            && cornerRadius100 == o.cornerRadius100;
    }
};

struct WashCacheEntry {
    WashCacheKey key;
    QImage image;
};

constexpr size_t kMaxGlobalWashCache = 4;

std::mutex& washCacheMutex()
{
    static std::mutex m;
    return m;
}

std::vector<WashCacheEntry>& globalWashCache()
{
    static std::vector<WashCacheEntry> cache;
    return cache;
}

QImage lookupGlobalWashCache(WashCacheKey const& key)
{
    std::lock_guard<std::mutex> const lock(washCacheMutex());
    auto& cache = globalWashCache();
    for (size_t i = 0; i < cache.size(); ++i) {
        if (cache[i].key == key) {
            if (i != 0)
                std::rotate(cache.begin(), cache.begin() + static_cast<ptrdiff_t>(i), cache.begin() + static_cast<ptrdiff_t>(i + 1));
            return cache.front().image;
        }
    }
    return QImage();
}

void insertGlobalWashCache(WashCacheKey const& key, QImage const& img)
{
    if (img.isNull())
        return;
    std::lock_guard<std::mutex> const lock(washCacheMutex());
    auto& cache = globalWashCache();
    for (auto it = cache.begin(); it != cache.end(); ++it) {
        if (it->key == key) {
            it->image = img;
            std::rotate(cache.begin(), it, it + 1);
            return;
        }
    }
    cache.insert(cache.begin(), WashCacheEntry { key, img });
    if (cache.size() > kMaxGlobalWashCache)
        cache.pop_back();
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
    float const fv = v - std::floor(v);
    float const h = 52.9829189f * fv;
    return h - std::floor(h);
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
    float const dr = float(accent.redF()) - baseR;
    float const dg = float(accent.greenF()) - baseG;
    float const db = float(accent.blueF()) - baseB;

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
    float const edgeThresh = clampedR - 1.0f;
    constexpr float kInv255 = 1.0f / 255.0f;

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
        float const pyTerm = float(py) * 0.00583715f;
        float const dyMid = ly - halfH;
        float const qy = clipCorners ? ((dyMid < 0.0f ? -dyMid : dyMid) - cornerInnerY) : 0.0f;
        bool const edgeRowY = clipCorners && (qy > edgeThresh);
        bool const cornerRowY = clipCorners && (qy > 0.0f);

        for (int px = 0; px < pixelW; ++px) {
            float const lx = (float(px) + 0.5f) * invPixW;
            float const d1x = lx - c1x;
            float t1 = (d1x * d1x + d1ySq) * invR1Sq;
            if (t1 < 0.0f)
                t1 = 0.0f;
            else if (t1 > 1.0f)
                t1 = 1.0f;
            float const s1 = 1.0f - t1;
            float const s1Sq = s1 * s1;
            float a1 = topA * (s1Sq * s1 * (0.5f + 0.5f * s1));
            if (a1 < 0.0f)
                a1 = 0.0f;
            else if (a1 > 1.0f)
                a1 = 1.0f;

            float const d2x = lx - c2x;
            float t2 = (d2x * d2x + d2ySq) * invR2Sq;
            if (t2 < 0.0f)
                t2 = 0.0f;
            else if (t2 > 1.0f)
                t2 = 1.0f;
            float const s2 = 1.0f - t2;
            float a2 = botA * (s2 * s2);
            if (a2 < 0.0f)
                a2 = 0.0f;
            else if (a2 > 1.0f)
                a2 = 1.0f;

            float const a = a1 + a2 - a1 * a2;
            float r = baseR + dr * a;
            float g = baseG + dg * a;
            float b = baseB + db * a;

            if (dither) {
                float v = float(px) * 0.06711056f + pyTerm;
                v -= float(int(v));
                float h = 52.9829189f * v;
                h -= float(int(h));
                float const noise = (h - 0.5f) * kInv255;
                r += noise;
                g += noise;
                b += noise;
            }

            if (clipCorners) {
                float const dxMid = lx - halfW;
                float const qx = (dxMid < 0.0f ? -dxMid : dxMid) - cornerInnerX;
                if (edgeRowY || qx > edgeThresh || (cornerRowY && qx > 0.0f)) {
                    float const mx = qx > 0.0f ? qx : 0.0f;
                    float const my = qy > 0.0f ? qy : 0.0f;
                    float const maxQ = qx > qy ? qx : qy;
                    float const dist = std::sqrt(mx * mx + my * my) + (maxQ < 0.0f ? maxQ : 0.0f) - clampedR;
                    float const outerMask = 1.0f - smoothstepf(-0.75f, 0.75f, dist);
                    r = clamp01(r);
                    g = clamp01(g);
                    b = clamp01(b);
                    row[px] = qRgba(toByte(r * outerMask), toByte(g * outerMask), toByte(b * outerMask), toByte(outerMask));
                    continue;
                }
            }
            row[px] = qRgba(toByte(r), toByte(g), toByte(b), 255);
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
        WashCacheKey const key {
            pw,
            ph,
            std::llround(lw * 100.0),
            std::llround(lh * 100.0),
            m_backdropColor.rgba(),
            m_accentColor.rgba(),
            std::llround(m_topAlpha * 10000.0),
            std::llround(m_bottomAlpha * 10000.0),
            std::llround(m_cornerRadius * 100.0),
        };
        QImage cached = lookupGlobalWashCache(key);
        if (cached.isNull()) {
            cached = renderWashImage(pw, ph, lw, lh, m_backdropColor, m_accentColor,
                m_topAlpha, m_bottomAlpha, m_cornerRadius, /*dither=*/true);
            insertGlobalWashCache(key, cached);
        }
        m_cache = std::move(cached);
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
