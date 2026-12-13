#include "RoundedWebViewNode.h"

#include <QMatrix4x4>

#include <algorithm>
#include <cmath>
#include <cstring>

static void ensure_ravel_shader_resources_initialized()
{
    Q_INIT_RESOURCE(ravel_shaders);
}

namespace Ravel {

namespace {

struct alignas(16) RoundedWebViewUniforms {
    float matrix[16];
    float uvRect[4];
    float bgColor[4];
    float itemSize[2];
    float contentSize[2];
    float cornerRadius;
    float opacity;
    float forceOpaque;
    float pad;
};
static_assert(sizeof(RoundedWebViewUniforms) == 128);

float smoothstep(float edge0, float edge1, float x)
{
    if (edge1 <= edge0)
        return x < edge0 ? 0.0f : 1.0f;
    float const t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

class RoundedWebViewMaterialShader final : public QSGMaterialShader {
public:
    RoundedWebViewMaterialShader()
    {
        ensure_ravel_shader_resources_initialized();
        setShaderFileName(VertexStage, QStringLiteral(":/ravel/shaders/rounded_webview.vert.qsb"));
        setShaderFileName(FragmentStage, QStringLiteral(":/ravel/shaders/rounded_webview.frag.qsb"));
    }

    bool updateUniformData(RenderState& state, QSGMaterial* newMaterial, QSGMaterial*) override
    {
        auto const* mat = static_cast<RoundedWebViewMaterial const*>(newMaterial);
        auto* buf = state.uniformData();
        if (!buf || buf->size() < static_cast<int>(sizeof(RoundedWebViewUniforms)))
            return false;

        RoundedWebViewUniforms u {};
        QMatrix4x4 const m = state.combinedMatrix();
        std::memcpy(u.matrix, m.constData(), sizeof(u.matrix));

        QRectF const uv = mat->uvRect();
        u.uvRect[0] = static_cast<float>(uv.x());
        u.uvRect[1] = static_cast<float>(uv.y());
        u.uvRect[2] = static_cast<float>(uv.width());
        u.uvRect[3] = static_cast<float>(uv.height());

        QColor const bg = mat->backgroundColor();
        float const bgAlpha = static_cast<float>(bg.alphaF());
        u.bgColor[0] = static_cast<float>(bg.redF()) * bgAlpha;
        u.bgColor[1] = static_cast<float>(bg.greenF()) * bgAlpha;
        u.bgColor[2] = static_cast<float>(bg.blueF()) * bgAlpha;
        u.bgColor[3] = bgAlpha;

        QSizeF const itemSz = mat->itemSize();
        u.itemSize[0] = static_cast<float>(std::max<qreal>(itemSz.width(), 0.0));
        u.itemSize[1] = static_cast<float>(std::max<qreal>(itemSz.height(), 0.0));

        QSizeF const contentSz = mat->contentSize();
        u.contentSize[0] = static_cast<float>(std::max<qreal>(contentSz.width(), 0.0));
        u.contentSize[1] = static_cast<float>(std::max<qreal>(contentSz.height(), 0.0));

        u.cornerRadius = std::max(0.0f, mat->cornerRadius());
        u.opacity = static_cast<float>(state.opacity());
        u.forceOpaque = mat->forceOpaque() ? 1.0f : 0.0f;
        u.pad = 0.0f;

        std::memcpy(buf->data(), &u, sizeof(u));
        return true;
    }

    void updateSampledImage(RenderState& state, int binding, QSGTexture** texture, QSGMaterial* newMaterial, QSGMaterial*) override
    {
        if (binding != 1)
            return;
        auto const* mat = static_cast<RoundedWebViewMaterial const*>(newMaterial);
        auto* tex = mat->texture();
        *texture = tex;
        if (tex)
            tex->commitTextureOperations(state.rhi(), state.resourceUpdateBatch());
    }
};

}

float clamp_corner_radius(float radius, float width, float height)
{
    if (radius <= 0.0f || width <= 0.0f || height <= 0.0f)
        return 0.0f;
    return std::min(radius, 0.5f * std::min(width, height));
}

float rounded_rect_sdf(float px, float py, float width, float height, float corner_radius)
{
    float const r = clamp_corner_radius(corner_radius, width, height);
    float const half_w = 0.5f * width;
    float const half_h = 0.5f * height;
    float const qx = std::abs(px - half_w) - (half_w - r);
    float const qy = std::abs(py - half_h) - (half_h - r);
    float const out_x = std::max(qx, 0.0f);
    float const out_y = std::max(qy, 0.0f);
    return std::hypot(out_x, out_y) + std::min(std::max(qx, qy), 0.0f) - r;
}

float rounded_rect_coverage(float px, float py, float width, float height, float corner_radius, float dpr)
{
    float const r = clamp_corner_radius(corner_radius, width, height);
    if (r <= 0.0f)
        return (px >= 0.0f && py >= 0.0f && px <= width && py <= height) ? 1.0f : 0.0f;
    float const dist = rounded_rect_sdf(px, py, width, height, r);
    float const safe_dpr = dpr > 0.01f ? dpr : 1.0f;
    float const pixel_width = 1.0f / safe_dpr;
    return 1.0f - smoothstep(-0.5f * pixel_width, 0.5f * pixel_width, dist);
}

AnchoredUvSample compute_anchored_uv(
    float px,
    float py,
    float content_width,
    float content_height,
    QRectF const& uv_rect)
{
    if (content_width <= 0.5f || content_height <= 0.5f
        || px < 0.0f || py < 0.0f
        || px > content_width || py > content_height) {
        return {};
    }
    float const nx = std::clamp(px / content_width, 0.0f, 1.0f);
    float const ny = std::clamp(py / content_height, 0.0f, 1.0f);
    return AnchoredUvSample {
        .in_content = true,
        .u = static_cast<float>(uv_rect.x()) + nx * static_cast<float>(uv_rect.width()),
        .v = static_cast<float>(uv_rect.y()) + ny * static_cast<float>(uv_rect.height()),
    };
}

QRectF compute_pip_overscan_uv_rect(
    int frame_w,
    int frame_h,
    int buf_w,
    int buf_h,
    double crop_right_px,
    double crop_bottom_px)
{
    double const safeBufW = static_cast<double>(std::max(1, buf_w));
    double const safeBufH = static_cast<double>(std::max(1, buf_h));
    double const rawW = static_cast<double>(std::max(1, frame_w));
    double const rawH = static_cast<double>(std::max(1, frame_h));
    double const effectiveCropR = (frame_w >= 8 && crop_right_px > 0.0) ? std::min(crop_right_px, rawW - 1.0) : 0.0;
    double const effectiveCropB = (frame_h >= 8 && crop_bottom_px > 0.0) ? std::min(crop_bottom_px, rawH - 1.0) : 0.0;
    return QRectF(
        0.0,
        0.0,
        std::clamp((rawW - effectiveCropR) / safeBufW, 0.0, 1.0),
        std::clamp((rawH - effectiveCropB) / safeBufH, 0.0, 1.0));
}

PremulRgba premultiply_color(QColor const& color)
{
    float const a = std::clamp(static_cast<float>(color.alphaF()), 0.0f, 1.0f);
    return PremulRgba {
        .r = static_cast<float>(color.redF()) * a,
        .g = static_cast<float>(color.greenF()) * a,
        .b = static_cast<float>(color.blueF()) * a,
        .a = a,
    };
}

PremulRgba compose_frosted_backdrop_premul(
    PremulRgba blurred_backdrop,
    PremulRgba tint_premul,
    PremulRgba workspace_tint_premul,
    PremulRgba border_premul,
    float border_mask,
    float outer_mask,
    float opacity)
{
    float const tint_a = std::clamp(tint_premul.a, 0.0f, 1.0f);
    float const inv_tint_a = 1.0f - tint_a;
    float const tint_sr = (tint_a > 0.001f) ? (tint_premul.r / tint_a) : 0.0f;
    float const tint_sg = (tint_a > 0.001f) ? (tint_premul.g / tint_a) : 0.0f;
    float const tint_sb = (tint_a > 0.001f) ? (tint_premul.b / tint_a) : 0.0f;

    float const inv_acc_a = 1.0f - std::clamp(blurred_backdrop.a, 0.0f, 1.0f);
    float const bg_r = blurred_backdrop.r + tint_sr * inv_acc_a;
    float const bg_g = blurred_backdrop.g + tint_sg * inv_acc_a;
    float const bg_b = blurred_backdrop.b + tint_sb * inv_acc_a;

    float frosted_r = bg_r * inv_tint_a + tint_premul.r;
    float frosted_g = bg_g * inv_tint_a + tint_premul.g;
    float frosted_b = bg_b * inv_tint_a + tint_premul.b;

    float const inv_ws_a = 1.0f - std::clamp(workspace_tint_premul.a, 0.0f, 1.0f);
    frosted_r = frosted_r * inv_ws_a + workspace_tint_premul.r;
    frosted_g = frosted_g * inv_ws_a + workspace_tint_premul.g;
    frosted_b = frosted_b * inv_ws_a + workspace_tint_premul.b;

    float const inv_b_a = 1.0f - std::clamp(border_premul.a, 0.0f, 1.0f);
    float const bo_r = frosted_r * inv_b_a + border_premul.r;
    float const bo_g = frosted_g * inv_b_a + border_premul.g;
    float const bo_b = frosted_b * inv_b_a + border_premul.b;

    float const bm = std::clamp(border_mask, 0.0f, 1.0f);
    float const rim_r = frosted_r + (bo_r - frosted_r) * bm;
    float const rim_g = frosted_g + (bo_g - frosted_g) * bm;
    float const rim_b = frosted_b + (bo_b - frosted_b) * bm;

    float const om = std::clamp(outer_mask, 0.0f, 1.0f);
    float const op = std::clamp(opacity, 0.0f, 1.0f);
    return PremulRgba {
        .r = rim_r * om * op,
        .g = rim_g * om * op,
        .b = rim_b * om * op,
        .a = om * op,
    };
}

RoundedWebViewMaterial::RoundedWebViewMaterial()
{
    setFlag(QSGMaterial::RequiresFullMatrix, true);
    setFlag(QSGMaterial::Blending, false);
}

void RoundedWebViewMaterial::setCornerRadius(float radius)
{
    float const clamped = std::max(0.0f, radius);
    m_cornerRadius = clamped;
    setFlag(QSGMaterial::Blending, clamped > 0.0f);
}

QSGMaterialType* RoundedWebViewMaterial::type() const
{
    static QSGMaterialType s_type;
    return &s_type;
}

int RoundedWebViewMaterial::compare(QSGMaterial const* other) const
{
    if (this == other)
        return 0;
    auto const* o = static_cast<RoundedWebViewMaterial const*>(other);
    if (m_texture != o->m_texture)
        return m_texture < o->m_texture ? -1 : 1;
    if (m_cornerRadius != o->m_cornerRadius)
        return m_cornerRadius < o->m_cornerRadius ? -1 : 1;
    if (m_forceOpaque != o->m_forceOpaque)
        return m_forceOpaque < o->m_forceOpaque ? -1 : 1;
    if (m_itemSize != o->m_itemSize)
        return (m_itemSize.width() != o->m_itemSize.width())
            ? (m_itemSize.width() < o->m_itemSize.width() ? -1 : 1)
            : (m_itemSize.height() < o->m_itemSize.height() ? -1 : 1);
    if (m_contentSize != o->m_contentSize)
        return (m_contentSize.width() != o->m_contentSize.width())
            ? (m_contentSize.width() < o->m_contentSize.width() ? -1 : 1)
            : (m_contentSize.height() < o->m_contentSize.height() ? -1 : 1);
    if (m_uvRect != o->m_uvRect) {
        if (m_uvRect.x() != o->m_uvRect.x())
            return m_uvRect.x() < o->m_uvRect.x() ? -1 : 1;
        if (m_uvRect.y() != o->m_uvRect.y())
            return m_uvRect.y() < o->m_uvRect.y() ? -1 : 1;
        if (m_uvRect.width() != o->m_uvRect.width())
            return m_uvRect.width() < o->m_uvRect.width() ? -1 : 1;
        return m_uvRect.height() < o->m_uvRect.height() ? -1 : 1;
    }
    if (m_backgroundColor != o->m_backgroundColor)
        return m_backgroundColor.rgba() < o->m_backgroundColor.rgba() ? -1 : 1;
    return 0;
}

QSGMaterialShader* RoundedWebViewMaterial::createShader(QSGRendererInterface::RenderMode) const
{
    return new RoundedWebViewMaterialShader();
}

RoundedWebViewNode::RoundedWebViewNode()
    : m_geometry(QSGGeometry::defaultAttributes_Point2D(), 4)
{
    m_geometry.setDrawingMode(QSGGeometry::DrawTriangleStrip);
    setGeometry(&m_geometry);
    setMaterial(&m_material);
    setFlags(QSGNode::OwnsGeometry | QSGNode::OwnsMaterial, false);
}

RoundedWebViewNode::~RoundedWebViewNode()
{
    if (m_ownsTexture && m_material.texture()) {
        delete m_material.texture();
        m_material.setTexture(nullptr);
    }
}

void RoundedWebViewNode::setTexture(QSGTexture* texture, bool ownsTexture)
{
    if (m_material.texture() == texture) {
        m_ownsTexture = ownsTexture;
        return;
    }
    if (m_ownsTexture && m_material.texture())
        delete m_material.texture();
    m_material.setTexture(texture);
    m_ownsTexture = ownsTexture;
    markDirty(QSGNode::DirtyMaterial);
}

void RoundedWebViewNode::setPresentation(
    QRectF const& bounds,
    QSizeF const& contentSize,
    QRectF const& uvRect,
    QColor const& backgroundColor,
    float cornerRadius,
    bool forceOpaque)
{
    if (m_lastBounds != bounds) {
        QSGGeometry::updateRectGeometry(&m_geometry, bounds);
        m_lastBounds = bounds;
        markDirty(QSGNode::DirtyGeometry);
    }

    m_material.setItemSize(bounds.size());
    m_material.setContentSize(contentSize);
    m_material.setUvRect(uvRect);
    m_material.setBackgroundColor(backgroundColor);
    m_material.setCornerRadius(cornerRadius);
    m_material.setForceOpaque(forceOpaque);
    markDirty(QSGNode::DirtyMaterial);
}

}
