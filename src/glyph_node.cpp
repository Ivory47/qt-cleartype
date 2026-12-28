// The scene graph node that draws one run of glyphs.
#include "internal.h"

#include <QtGui/QMatrix4x4>
#include <QtGui/private/qrawfont_p.h>

#include <cmath>
#include <cstring>
#include <utility>

namespace cleartype_internal {

GlyphNode::GlyphNode(QSGRenderContext* rc)
  : QSGGlyphNode(QSGTextNode::NativeRendering)
  , m_rc(rc)
  , m_geometry(glyph_attributes(), 0)
{
    setFlag(UsePreprocess);
    setFlag(OwnsMaterial);
    m_geometry.setDrawingMode(QSGGeometry::DrawTriangles);
    setGeometry(&m_geometry);
}

GlyphNode::~GlyphNode()
{
    cleanup();
}

void
GlyphNode::setGlyphs(const QPointF& position, const QGlyphRun& glyphs)
{
    m_position = position;
    m_glyphs = glyphs;
    m_dirtyGeometry = true;
}

void
GlyphNode::setColor(const QColor& color)
{
    m_color = color;
    if (material() && !m_recycled) {
        static_cast<TextMaterial*>(material())->setColor(color);
        markDirty(DirtyMaterial);
    }
}

void
GlyphNode::recycle()
{
    QSGGlyphNode::recycle();
    cleanup();
    m_glyphs = QGlyphRun{};
    m_position = QPointF{};
    m_color = QColor{};
    m_baseLine = QPointF{};
    m_geometry.allocate(0, 0);
    m_dirtyGeometry = true;
    m_antialiasing = DefaultAntialiasing;
    m_recycled = true;
}

void
GlyphNode::update()
{
    m_recycled = false;
    const QRawFont font = m_glyphs.rawFont();
    const QFontEngine* fe = QRawFontPrivate::get(font)->fontEngine;
    QFontEngine::GlyphFormat format = QFontEngine::Format_None; // the engine's own
    if (fe->glyphFormat != QFontEngine::Format_ARGB) {
        if (m_antialiasing == GrayAntialiasing)
            format = QFontEngine::Format_A8;
        else if (m_antialiasing != DefaultAntialiasing)
            format = QFontEngine::Format_A32;
    }
    const QColor rgb = m_color.toRgb();
    auto* mat = new TextMaterial(m_rc, QVector4D(rgb.redF(), rgb.greenF(), rgb.blueF(), rgb.alphaF()),
                                 font, format);
    QRectF bounds;
    // a child node's glyphs are already in its parent's record
    const bool record = text_record() && !m_sub;
    m_origins.clear();
    mat->populate(m_position, m_glyphs.glyphIndexes(), m_glyphs.positions(), geometry(), &bounds,
                  &m_baseLine, record ? &m_origins : nullptr);
    m_recordPending = record;
    setBoundingRect(bounds);
    setMaterial(mat);
    markDirty(DirtyGeometry);
}

void
GlyphNode::preprocess()
{
    qDeleteAll(m_nodesToDelete);
    m_nodesToDelete.clear();
    if (m_dirtyGeometry)
        updateGeometry();
    if (m_recordPending && text_record())
        addToRecord();
    m_recordPending = false;
    // the window went to a monitor with other settings
    if (auto* m = static_cast<TextMaterial*>(material()); m && m->refreshBlend())
        markDirty(DirtyMaterial);
}

/// Adds this node's glyphs to the record, in scene coordinates: in the tree by now (the
/// render runs preprocess), so the transforms above it are known.
void
GlyphNode::addToRecord()
{
    QMatrix4x4 m;
    qreal opacity = 1;
    for (QSGNode* n = parent(); n; n = n->parent()) {
        if (n->type() == QSGNode::TransformNodeType)
            m = static_cast<QSGTransformNode*>(n)->matrix() * m;
        else if (n->type() == QSGNode::OpacityNodeType)
            opacity *= static_cast<QSGOpacityNode*>(n)->opacity();
    }
    cleartype::DrawnGlyphs d{ m_glyphs.rawFont(), m_color, opacity, m_glyphs.glyphIndexes(), {} };
    d.origins.reserve(m_origins.size());
    // as glyph.vert draws: the quad's corner on the pixel grid, the origin moved with it
    const qreal dpr = static_cast<TextMaterial*>(material())->cache()->transform().m11();
    for (const auto& [origin, corner] : std::as_const(m_origins)) {
        const QPointF c = m.map(corner);
        const QPointF snapped(std::floor(c.x() * dpr + 0.5 + ROUNDING_BIAS) / dpr,
                              std::floor(c.y() * dpr + 0.5 + ROUNDING_BIAS) / dpr);
        d.origins.append(m.map(origin) + snapped - c);
    }
    text_record()->append(d);
}

void
GlyphNode::cleanup()
{
    if (m_sub)
        return;
    qDeleteAll(m_nodesToDelete);
    m_nodesToDelete.clear();
}

/// Glyphs past one node's limit go to child nodes (as Qt's; the parent's own geometry
/// keeps the first MAX_GLYPHS_PER_NODE, its index buffer can't hold more).
void
GlyphNode::updateGeometry()
{
    for (QSGNode* n = firstChild(); n; n = n->nextSibling())
        m_nodesToDelete.append(n); // may still be in the preprocess list: deleted next time
    removeAllChildNodes();

    const QList<quint32> indexes = m_glyphs.glyphIndexes();
    if (indexes.size() > MAX_GLYPHS_PER_NODE) {
        const QList<QPointF> positions = m_glyphs.positions();
        QGlyphRun rest(m_glyphs);
        rest.setGlyphIndexes(indexes.mid(MAX_GLYPHS_PER_NODE));
        rest.setPositions(positions.mid(MAX_GLYPHS_PER_NODE));
        auto* sub = new GlyphNode(m_rc);
        sub->m_sub = true;
        sub->setColor(m_color);
        sub->setGlyphs(m_position, rest);
        sub->update();
        sub->updateGeometry(); // preprocess won't run for it before it's drawn
        appendChildNode(sub);

        // keep only the first glyphs' quads here
        constexpr int VERTICES = 4, INDEXES = 6;
        QSGGeometry* g = geometry();
        const auto* first = static_cast<const GlyphVertex*>(g->vertexData());
        const QList<GlyphVertex> v(first, first + MAX_GLYPHS_PER_NODE * VERTICES);
        const QList<quint16> ix(g->indexDataAsUShort(),
                                g->indexDataAsUShort() + MAX_GLYPHS_PER_NODE * INDEXES);
        g->allocate(MAX_GLYPHS_PER_NODE * VERTICES, MAX_GLYPHS_PER_NODE * INDEXES);
        std::memcpy(g->vertexData(), v.constData(), v.size() * sizeof(v[0]));
        std::memcpy(g->indexDataAsUShort(), ix.constData(), ix.size() * sizeof(ix[0]));
        markDirty(DirtyGeometry);
    }
    m_dirtyGeometry = false;
}

} // namespace cleartype_internal
