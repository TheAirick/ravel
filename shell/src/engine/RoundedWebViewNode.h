#pragma once

#include <QColor>
#include <QRectF>
#include <QSGGeometry>
#include <QSGGeometryNode>
#include <QSGMaterial>
#include <QSGMaterialShader>
#include <QSGTexture>
#include <QSizeF>

namespace Ravel {

// Pure SDF rounded-rectangle & 1:1 top-left UV anchor helpers matching
// shell/shaders/rounded_webview.frag. Unit-tested directly in ravel-presentation-tests.
float clamp_corner_radius(float radius, float width, float height);
float rounded_rect_sdf(float px, float py, float width, float height, float corner_radius);
float rounded_rect_coverage(float px, float py, float width, float height, float corner_radius, float dpr = 1.0f);

struct AnchoredUvSample {
    bool in_content { false };
    float u { 0.0f };
    float v { 0.0f };
};

AnchoredUvSample compute_anchored_uv(
    float px,
    float py,
    float content_width,
    float content_height,
    QRectF const& uv_rect = QRectF(0.0, 0.0, 1.0, 1.0));

// Computes UV bounds for PiP video frames with a subtle right/bottom overscan crop (~2 device px)
// to clip 1px BT.709 YUV/VA-API macroblock padding edges cleanly inside the 12px rounded frame.
QRectF compute_pip_overscan_uv_rect(
    int frame_w,
    int frame_h,
    int buf_w,
    int buf_h,
    double crop_right_px = 2.0,
    double crop_bottom_px = 2.0);

// Premultiplied Porter-Duff compositing helper matching shell/shaders/frosted_backdrop.frag.
// Qt Quick 6 ShaderEffect uploads QColor uniforms premultiplied (rgb * a, a).
struct PremulRgba {
    float r { 0.0f };
    float g { 0.0f };
    float b { 0.0f };
    float a { 0.0f };
};

PremulRgba premultiply_color(QColor const& color);
PremulRgba compose_frosted_backdrop_premul(
    PremulRgba blurred_backdrop,
    PremulRgba tint_premul,
    PremulRgba workspace_tint_premul,
    PremulRgba border_premul,
    float border_mask,
    float outer_mask = 1.0f,
    float opacity = 1.0f);

class RoundedWebViewMaterial final : public QSGMaterial {
public:
    RoundedWebViewMaterial();

    QSGMaterialType* type() const override;
    int compare(QSGMaterial const* other) const override;
    QSGMaterialShader* createShader(QSGRendererInterface::RenderMode renderMode) const override;

    QSGTexture* texture() const { return m_texture; }
    void setTexture(QSGTexture* texture) { m_texture = texture; }

    QRectF uvRect() const { return m_uvRect; }
    void setUvRect(QRectF const& uvRect) { m_uvRect = uvRect; }

    QColor backgroundColor() const { return m_backgroundColor; }
    void setBackgroundColor(QColor const& color) { m_backgroundColor = color; }

    QSizeF itemSize() const { return m_itemSize; }
    void setItemSize(QSizeF const& size) { m_itemSize = size; }

    QSizeF contentSize() const { return m_contentSize; }
    void setContentSize(QSizeF const& size) { m_contentSize = size; }

    float cornerRadius() const { return m_cornerRadius; }
    void setCornerRadius(float radius);

    bool forceOpaque() const { return m_forceOpaque; }
    void setForceOpaque(bool forceOpaque) { m_forceOpaque = forceOpaque; }

private:
    QSGTexture* m_texture { nullptr };
    QRectF m_uvRect { 0.0, 0.0, 1.0, 1.0 };
    QColor m_backgroundColor { QColor(0x11, 0x13, 0x18) };
    QSizeF m_itemSize;
    QSizeF m_contentSize;
    float m_cornerRadius { 0.0f };
    bool m_forceOpaque { true };
};

// Textured QSGGeometryNode rendering a web frame (zero-copy EGL dma-buf or CPU QImage)
// with a 1px anti-aliased SDF rounded-rectangle clip in a single GPU draw call.
class RoundedWebViewNode final : public QSGGeometryNode {
public:
    RoundedWebViewNode();
    ~RoundedWebViewNode() override;

    void setTexture(QSGTexture* texture, bool ownsTexture);
    QSGTexture* texture() const { return m_material.texture(); }
    bool ownsTexture() const { return m_ownsTexture; }

    void setPresentation(
        QRectF const& bounds,
        QSizeF const& contentSize,
        QRectF const& uvRect,
        QColor const& backgroundColor,
        float cornerRadius,
        bool forceOpaque);

private:
    QSGGeometry m_geometry;
    RoundedWebViewMaterial m_material;
    bool m_ownsTexture { false };
    QRectF m_lastBounds;
};

}
