#include "ribbon/RibbonLayer.h"

#include <QQuickWindow>
#include <QSGGeometryNode>
#include <QSGMaterial>
#include <QSGTexture>
#include <QSGTextureProvider>

#include <cstring>

static void ensure_ribbon_shaders()
{
    Q_INIT_RESOURCE(ravel_ribbon_shaders);
}

namespace Ravel {

namespace {

using Part = RibbonLayer::Part;

struct alignas(16) RibbonUniforms { // ribbon.glsl
    float matrix[16];
    float ramp[8][4];
    float mark[4];
    float shade[4];
    float view[2];
    float opacity;
    float shadows;
    float landing;
    float trackLength;
    float pad[2];
};
static_assert(sizeof(RibbonUniforms) == 256);

class RibbonMaterial;

class RibbonShader final : public QSGMaterialShader {
public:
    explicit RibbonShader(Part part)
    {
        ensure_ribbon_shaders();
        QString const name = part == Part::Satin ? QStringLiteral("band") : part == Part::Heights ? QStringLiteral("heights") : QStringLiteral("shadow");
        setShaderFileName(VertexStage, QStringLiteral(":/ravel/shaders/ribbon_%1.vert.qsb").arg(name));
        setShaderFileName(FragmentStage, QStringLiteral(":/ravel/shaders/ribbon_%1.frag.qsb").arg(name));
        setFlag(UpdatesGraphicsPipelineState, part == Part::Shadow);
    }
    bool updateUniformData(RenderState& state, QSGMaterial* now, QSGMaterial* before) override;
    void updateSampledImage(RenderState& state, int binding, QSGTexture** texture, QSGMaterial* now, QSGMaterial* before) override;
    bool updateGraphicsPipelineState(RenderState&, GraphicsPipelineState* ps, QSGMaterial*, QSGMaterial*) override
    {
        // Where the shadow overlaps itself the darker one counts.
        ps->blendEnable = true;
        ps->srcColor = ps->dstColor = GraphicsPipelineState::One;
        ps->srcAlpha = ps->dstAlpha = GraphicsPipelineState::One;
        ps->opColor = ps->opAlpha = GraphicsPipelineState::BlendOp::Max;
        return true;
    }
};

class RibbonMaterial final : public QSGMaterial {
public:
    explicit RibbonMaterial(Part part)
        : part(part)
    {
        setFlag(Blending | RequiresFullMatrix | NoBatching);
    }
    QSGMaterialType* type() const override
    {
        static QSGMaterialType types[3];
        return &types[static_cast<int>(part)];
    }
    QSGMaterialShader* createShader(QSGRendererInterface::RenderMode) const override { return new RibbonShader(part); }
    int compare(QSGMaterial const* other) const override { return this == other ? 0 : this < other ? -1 : 1; }

    Part part;
    RibbonUniforms uniforms {};
    std::unique_ptr<QSGTexture> mark;
    qint64 markKey { 0 };
    QPointer<QSGTextureProvider> heights;
};

bool RibbonShader::updateUniformData(RenderState& state, QSGMaterial* now, QSGMaterial*)
{
    RibbonUniforms u = static_cast<RibbonMaterial*>(now)->uniforms;
    QMatrix4x4 const matrix = state.combinedMatrix();
    std::memcpy(u.matrix, matrix.constData(), sizeof(u.matrix));
    u.opacity = state.opacity();
    std::memcpy(state.uniformData()->data(), &u, sizeof(u));
    return true;
}

void RibbonShader::updateSampledImage(RenderState& state, int binding, QSGTexture** texture, QSGMaterial* now, QSGMaterial*)
{
    auto* m = static_cast<RibbonMaterial*>(now);
    QSGTexture* t = binding == 1 && m->heights ? m->heights->texture() : nullptr;
    if (!t)
        t = m->mark.get(); // never read when there are no shadows, but something must be bound
    if (!t)
        return;
    t->setFiltering(binding == 1 ? QSGTexture::Nearest : QSGTexture::Linear);
    t->setHorizontalWrapMode(QSGTexture::ClampToEdge);
    t->setVerticalWrapMode(QSGTexture::ClampToEdge);
    t->commitTextureOperations(state.rhi(), state.resourceUpdateBatch());
    *texture = t;
}

QSGGeometry::AttributeSet const& satinAttributes()
{
    static QSGGeometry::Attribute const list[] = {
        QSGGeometry::Attribute::createWithAttributeType(0, 3, QSGGeometry::FloatType, QSGGeometry::PositionAttribute),
        QSGGeometry::Attribute::createWithAttributeType(1, 3, QSGGeometry::FloatType, QSGGeometry::UnknownAttribute),
        QSGGeometry::Attribute::createWithAttributeType(2, 3, QSGGeometry::FloatType, QSGGeometry::UnknownAttribute),
        QSGGeometry::Attribute::createWithAttributeType(3, 4, QSGGeometry::FloatType, QSGGeometry::UnknownAttribute),
        QSGGeometry::Attribute::createWithAttributeType(4, 3, QSGGeometry::FloatType, QSGGeometry::UnknownAttribute),
    };
    static QSGGeometry::AttributeSet const set { 5, sizeof(RibbonMesh::Vertex), list };
    return set;
}

QSGGeometry::AttributeSet const& shadowAttributes()
{
    static QSGGeometry::Attribute const list[] = {
        QSGGeometry::Attribute::createWithAttributeType(0, 2, QSGGeometry::FloatType, QSGGeometry::PositionAttribute),
        QSGGeometry::Attribute::createWithAttributeType(1, 4, QSGGeometry::FloatType, QSGGeometry::UnknownAttribute),
    };
    static QSGGeometry::AttributeSet const set { 2, sizeof(RibbonMesh::ShadowVertex), list };
    return set;
}

// The transform fits the track to the item while a track for a new window size is still being made.
class RibbonNode final : public QSGTransformNode {
public:
    explicit RibbonNode(Part part)
        : material(part)
        , geometry(part == Part::Shadow ? shadowAttributes() : satinAttributes(), 0, 0)
    {
        geometry.setDrawingMode(part == Part::Shadow ? QSGGeometry::DrawTriangleStrip : QSGGeometry::DrawTriangles);
        geometry.setVertexDataPattern(QSGGeometry::StreamPattern);
        geometry.setIndexDataPattern(QSGGeometry::StreamPattern);
        shape.setGeometry(&geometry);
        shape.setMaterial(&material);
        shape.setFlag(QSGNode::OwnedByParent, false);
        appendChildNode(&shape);
        if (part == Part::Satin)
            setFlag(UsePreprocess);
    }
    ~RibbonNode() override { removeChildNode(&shape); }
    void preprocess() override
    {
        if (!material.heights)
            return;
        if (auto* layer = qobject_cast<QSGDynamicTexture*>(material.heights->texture()))
            layer->updateTexture();
    }

    RibbonMaterial material;
    QSGGeometry geometry;
    QSGGeometryNode shape;
};

}

RibbonLayer::RibbonLayer(QQuickItem* parent)
    : QQuickItem(parent)
{
    setFlag(ItemHasContents);
}

void RibbonLayer::setRibbon(RibbonItem* ribbon)
{
    if (m_ribbon == ribbon)
        return;
    if (m_ribbon)
        disconnect(m_ribbon, nullptr, this, nullptr);
    m_ribbon = ribbon;
    if (m_ribbon)
        connect(m_ribbon, &RibbonItem::moved, this, &QQuickItem::update);
    emit ribbonChanged();
    update();
}

void RibbonLayer::setHeights(QQuickItem* heights)
{
    if (m_heights == heights)
        return;
    m_heights = heights;
    emit heightsChanged();
    update();
}

void RibbonLayer::geometryChange(QRectF const& now, QRectF const& before)
{
    QQuickItem::geometryChange(now, before);
    if (now.size() != before.size())
        update();
}

QSGNode* RibbonLayer::updatePaintNode(QSGNode* old, UpdatePaintNodeData*)
{
    if (!m_ribbon || !m_ribbon->track() || width() < 1 || height() < 1) {
        delete old;
        return nullptr;
    }
    auto* node = static_cast<RibbonNode*>(old);
    if (!node)
        node = new RibbonNode(m_part);
    RibbonMesh const& mesh = m_ribbon->mesh();
    ++m_builds;

    QSizeF const view = m_ribbon->track()->layout().window;
    QMatrix4x4 fit;
    fit.scale(static_cast<float>(width() / view.width()), static_cast<float>(height() / view.height()));
    if (node->matrix() != fit)
        node->setMatrix(fit);

    auto fill = [node](auto const& vertices, std::vector<uint16_t> const& indices) {
        int const vertexCount = static_cast<int>(vertices.size()), indexCount = static_cast<int>(indices.size());
        if (node->geometry.vertexCount() != vertexCount || node->geometry.indexCount() != indexCount)
            node->geometry.allocate(vertexCount, indexCount);
        if (vertexCount)
            std::memcpy(node->geometry.vertexData(), vertices.data(), vertices.size() * sizeof(vertices[0]));
        if (indexCount)
            std::memcpy(node->geometry.indexData(), indices.data(), indices.size() * sizeof(uint16_t));
        node->geometry.markVertexDataDirty();
        node->geometry.markIndexDataDirty();
    };
    if (m_part == Part::Shadow)
        fill(mesh.shadowVertices, {});
    else
        fill(mesh.vertices, mesh.indices);

    RibbonMaterial& m = node->material;
    RibbonUniforms& u = m.uniforms;
    RibbonLook const& look = m_ribbon->look();
    auto const ramp = ribbonRamp(look);
    for (size_t i = 0; i < ramp.size(); ++i)
        std::memcpy(u.ramp[i], ramp[i].data(), sizeof(float) * 3);
    QRectF const mark = m_ribbon->markRect();
    u.mark[0] = static_cast<float>(mark.center().x());
    u.mark[1] = static_cast<float>(mark.center().y());
    u.mark[2] = static_cast<float>(mark.width());
    u.mark[3] = static_cast<float>(look.markDim);
    u.shade[0] = look.shadow.redF();
    u.shade[1] = look.shadow.greenF();
    u.shade[2] = look.shadow.blueF();
    u.view[0] = static_cast<float>(view.width());
    u.view[1] = static_cast<float>(view.height());
    u.landing = mesh.landing;
    u.trackLength = mesh.trackLength;
    if (m_part == Part::Satin) {
        QImage const& image = m_ribbon->markImage();
        if (!m.mark || m.markKey != image.cacheKey()) {
            QImage blank(1, 1, QImage::Format_RGBA8888_Premultiplied);
            blank.fill(Qt::transparent);
            m.mark.reset(window()->createTextureFromImage(image.isNull() ? blank : image, QQuickWindow::TextureHasAlphaChannel));
            m.markKey = image.cacheKey();
        }
        m.heights = m_heights && m_heights->isTextureProvider() ? m_heights->textureProvider() : nullptr;
        u.shadows = m.heights ? static_cast<float>(m_ribbon->shadows()) : 0;
    }
    node->shape.markDirty(QSGNode::DirtyGeometry | QSGNode::DirtyMaterial);
    return node;
}

}
