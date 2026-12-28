// The text material and what its shaders are fed.
#include "internal.h"

#include <QtGui/QMatrix4x4>
#include <QtGui/QVector2D>
#include <QtGui/private/qrawfont_p.h>

#include <cstring>

namespace cleartype_internal {

const QSGGeometry::AttributeSet&
glyph_attributes()
{
    static const QSGGeometry::Attribute attrs[] = {
        QSGGeometry::Attribute::createWithAttributeType(0, 2, QSGGeometry::FloatType,
                                                        QSGGeometry::PositionAttribute),
        QSGGeometry::Attribute::createWithAttributeType(1, 2, QSGGeometry::FloatType,
                                                        QSGGeometry::TexCoordAttribute),
        QSGGeometry::Attribute::createWithAttributeType(2, 2, QSGGeometry::FloatType,
                                                        QSGGeometry::UnknownAttribute),
    };
    static const QSGGeometry::AttributeSet set = { 3, sizeof(GlyphVertex), attrs };
    return set;
}

TextMaterial::TextMaterial(QSGRenderContext* rc, const QVector4D& color, const QRawFont& font,
                           QFontEngine::GlyphFormat format)
  : m_rc(static_cast<QSGDefaultRenderContext*>(rc))
  , m_font(font)
  , m_color(color)
{
    // merged by moving only: glyph.vert takes the node's axes from the matrix
    setFlag(Blending | RequiresFullMatrixExceptTranslate, true);
    updateCache(format);
    updateBlend();
}

TextMaterial::~TextMaterial()
{
    if (m_retainedFontEngine)
        m_rc->unregisterFontengineForCleanup(m_retainedFontEngine);
    delete m_texture;
}

QSGMaterialType*
TextMaterial::type() const
{
    static QSGMaterialType argb, rgb, gray;
    switch (cache()->glyphFormat()) {
        case QFontEngine::Format_ARGB:
            return &argb;
        case QFontEngine::Format_A32:
            return &rgb;
        default:
            return &gray;
    }
}

QSGMaterialShader*
TextMaterial::createShader(QSGRendererInterface::RenderMode) const
{
    return new TextShader(cache()->glyphFormat(), viewCount(), cache()->alphaSwizzled());
}

int
TextMaterial::compare(const QSGMaterial* o) const
{
    const auto* other = static_cast<const TextMaterial*>(o);
    if (m_cache != other->m_cache)
        return m_cache.data() < other->m_cache.data() ? -1 : 1;
    for (int i = 0; i < 4; ++i)
        if (m_color[i] != other->m_color[i])
            return m_color[i] > other->m_color[i] ? 1 : -1;
    return 0;
}

void
TextMaterial::setColor(const QColor& c)
{
    const QColor rgb = c.toRgb();
    const QVector4D v(rgb.redF(), rgb.greenF(), rgb.blueF(), rgb.alphaF());
    if (m_color == v)
        return;
    m_color = v;
    // a colour font's cache is per colour
    if (m_cache && m_cache->glyphFormat() == QFontEngine::Format_ARGB)
        updateCache(QFontEngine::Format_ARGB);
    updateBlend();
}

bool
TextMaterial::refreshBlend()
{
    if (m_generation == params_generation())
        return false;
    const cleartype::TextBlend before = m_blend;
    updateBlend();
    return !same_blend(before, m_blend);
}

bool
TextMaterial::ensureUpToDate()
{
    const QSize size(cache()->width(), cache()->height());
    if (size == m_size)
        return false;
    delete m_texture;
    m_texture = new AtlasTexture(cache()->texture(), size);
    m_size = size;
    return true;
}

void
TextMaterial::populate(const QPointF& p, const QList<quint32>& indexes,
                       const QList<QPointF>& positions, QSGGeometry* geometry, QRectF* bounds,
                       QPointF* baseLine, QList<std::pair<QPointF, QPointF>>* origins)
{
    const QPointF origin(p.x(), p.y() - m_font.ascent());
    QList<QFixedPoint> fixed;
    fixed.reserve(positions.size());
    for (const QPointF& at : positions)
        fixed.append(QFixedPoint::fromPointF(origin + at));

    QFontEngine* fe = QRawFontPrivate::get(m_font)->fontEngine;
    GlyphCache* c = cache();
    c->populate(fe, indexes.size(), indexes.constData(), fixed.data(), QPainter::RenderHints(), true);
    c->fillInPendingGlyphs();

    const int margin = fe->glyphMargin(c->glyphFormat());
    const qreal sx = c->transform().m11();
    const qreal sy = c->transform().m22();
    const qreal scaledMargin = margin / sx;

    geometry->allocate(indexes.size() * 4, indexes.size() * 6);
    auto* vp = static_cast<GlyphVertex*>(geometry->vertexData());
    quint16* ip = geometry->indexDataAsUShort();
    const bool subPixel = fe->supportsHorizontalSubPixelPositions();
    for (qsizetype i = 0; i < indexes.size(); ++i) {
        const QPointF at = positions.at(i) + origin;
        QFixed spp;
        if (subPixel)
            spp = fe->subPixelPositionForX(QFixed::fromReal(fixed.at(i).x.toReal() * sx));
        const QTextureGlyphCache::Coord& g =
          c->coords.value(QTextureGlyphCache::GlyphAndSubPixelPosition(indexes.at(i), QFixedPoint(spp, 0)));
        // rounded in device pixels, then back (as Qt and the raster engine do)
        const qreal x = qFloor(at.x() * sx) / sx + g.baseLineX / sx - scaledMargin;
        const qreal y = qRound(at.y() * sy) / sy - g.baseLineY / sy - scaledMargin;
        const qreal w = g.w / sx;
        const qreal h = g.h / sy;
        *bounds |= QRectF(x + scaledMargin, y + scaledMargin, w, h);
        if (baseLine->isNull())
            *baseLine = at;
        // the glyph's image was made at this subpixel offset, its baseline row lands here
        if (origins)
            origins->append({ QPointF((qFloor(at.x() * sx) + spp.toReal()) / sx, qRound(at.y() * sy) / sy),
                              QPointF(x, y) });
        const float x1 = x, x2 = x + w, y1 = y, y2 = y + h;
        const float t1 = g.x, t2 = g.x + g.w, u1 = g.y, u2 = g.y + g.h;
        const float cw = float(w), ch = float(h);
        vp[4 * i + 0] = { x1, y1, t1, u1, 0, 0 };
        vp[4 * i + 1] = { x2, y1, t2, u1, cw, 0 };
        vp[4 * i + 2] = { x1, y2, t1, u2, 0, ch };
        vp[4 * i + 3] = { x2, y2, t2, u2, cw, ch };
        const quint16 o = quint16(i * 4);
        const quint16 quad[] = { o, quint16(o + 2), quint16(o + 3), quint16(o + 3), quint16(o + 1), o };
        std::memcpy(ip + 6 * i, quad, sizeof(quad));
    }
}

void
TextMaterial::updateBlend()
{
    m_generation = params_generation();
    const cleartype::TextParams p = params_for(m_rc);
    m_blend = cleartype::text_blend({ m_color.x(), m_color.y(), m_color.z() }, p, atlas_bgr());
}

void
TextMaterial::updateCache(QFontEngine::GlyphFormat format)
{
    // Safe across threads as in Qt: only called while the GUI thread is blocked for sync.
    QFontEngine* fe = QRawFontPrivate::get(m_font)->fontEngine;
    if (!fe)
        return;
    if (format == QFontEngine::Format_None)
        format = fe->glyphFormat != QFontEngine::Format_None ? fe->glyphFormat : QFontEngine::Format_A32;
    const qreal dpr = m_rc->currentDevicePixelRatio();
    QTransform transform = QTransform::fromScale(dpr, dpr);
    if (!fe->supportsTransformation(transform))
        transform = QTransform();
    const QColor colour = format == QFontEngine::Format_ARGB
                            ? QColor::fromRgbF(m_color.x(), m_color.y(), m_color.z(), m_color.w())
                            : QColor();
    // keyed by the render context, as Qt's: Qt clears them when the context goes. Qt's own
    // glyph node (which would use the same key) is never made while this backend runs.
    void* key = m_rc;
    m_cache = fe->glyphCache(key, format, transform, colour);
    if (!m_cache || int(m_cache->glyphFormat()) != format || !dynamic_cast<GlyphCache*>(m_cache.data())) {
        m_cache = new GlyphCache(m_rc, format, transform, colour);
        fe->setGlyphCache(key, m_cache.data());
        if (m_retainedFontEngine)
            m_rc->unregisterFontengineForCleanup(m_retainedFontEngine);
        m_retainedFontEngine = fe;
        m_rc->registerFontengineForCleanup(fe);
    }
}

TextShader::TextShader(QFontEngine::GlyphFormat format, int viewCount, bool alphaSwizzled)
  : m_format(format)
{
    if (format == QFontEngine::Format_A32) {
        // ClearType: this crate's correction (single view only: no multiview/XR)
        setShaderFileName(VertexStage, OWN_SHADERS + QStringLiteral("glyph.vert.qsb"));
        setShaderFileName(FragmentStage, OWN_SHADERS + QStringLiteral("cleartype.frag.qsb"));
        setFlag(UpdatesGraphicsPipelineState, true);
        return;
    }
    // every format: glyph.vert's vertices keep each glyph its image's size
    setShaderFileName(VertexStage, OWN_SHADERS + QStringLiteral("glyph.vert.qsb"));
    QString frag;
    switch (format) {
        case QFontEngine::Format_ARGB:
            frag = QStringLiteral("32bitcolortext.frag.qsb");
            break;
        default:
            frag = alphaSwizzled ? QStringLiteral("8bittextmask_a.frag.qsb")
                                 : QStringLiteral("8bittextmask.frag.qsb");
            break;
    }
    setShaderFileName(FragmentStage, QT_SHADERS + frag, viewCount);
}

bool
TextShader::updateUniformData(RenderState& state, QSGMaterial* now, QSGMaterial* before)
{
    auto* mat = static_cast<TextMaterial*>(now);
    auto* old = static_cast<TextMaterial*>(before);
    // before updateSampledImage (the renderer's order): the atlas may have grown
    const bool grown = mat->ensureUpToDate();

    // `buf` is one for all batches drawn with this shader, copied into each batch's own buffer
    // only when this returns true, so it always does: a value found in `buf` may have been put
    // there for another batch (a window's new size reached only the first)
    QByteArray* buf = state.uniformData();
    quint32 offset = 0;
    const auto putMatrix = [&](quint32 at, const QMatrix4x4& m) {
        std::memcpy(buf->data() + at, m.constData(), MAT4_BYTES);
    };
    putMatrix(offset, state.modelViewMatrix());
    offset += MAT4_BYTES;
    const int views = qMin(state.projectionMatrixCount(), now->viewCount());
    for (int v = 0; v < views; ++v) {
        putMatrix(offset, state.projectionMatrix(v));
        offset += MAT4_BYTES;
    }
    const QRhiTexture* oldTex = old ? old->texture()->rhiTexture() : nullptr;
    if (grown || !old || oldTex != mat->texture()->rhiTexture()) {
        const QVector2D scale(1.0f / mat->cache()->width(), 1.0f / mat->cache()->height());
        std::memcpy(buf->data() + offset, &scale, VEC2_BYTES);
    }
    offset += VEC2_BYTES;
    const float dpr = state.devicePixelRatio();
    std::memcpy(buf->data() + offset, &dpr, FLOAT_BYTES);
    offset += 2 * FLOAT_BYTES; // dpr and the padding before the vec4
    mat->cache()->commitResourceUpdates(state.resourceUpdateBatch());

    {
        // colour fonts: alpha only; RGB masks: the shader uses alpha only, the colour comes
        // through the blend constant
        const QVector4D colour = m_format == QFontEngine::Format_ARGB
                                   ? QVector4D(0, 0, 0, mat->color().w() * state.opacity())
                                   : premultiply(mat->color(), state.opacity());
        std::memcpy(buf->data() + offset, &colour, VEC4_BYTES);
    }
    if (m_format == QFontEngine::Format_A32 && (!old || !same_blend(mat->blend(), old->blend()))) {
        const cleartype::TextBlend& b = mat->blend();
        const QVector4D slope(b.slope[0], b.slope[1], b.slope[2], 0.0f);
        const QVector4D off(b.offset[0], b.offset[1], b.offset[2], b.contrast);
        const QVector4D tune(b.level, b.swap ? 1.0f : 0.0f, 0.0f, 0.0f);
        std::memcpy(buf->data() + SLOPE_OFFSET, &slope, VEC4_BYTES);
        std::memcpy(buf->data() + SLOPE_OFFSET + VEC4_BYTES, &off, VEC4_BYTES);
        std::memcpy(buf->data() + TUNE_OFFSET, &tune, VEC4_BYTES);
        const QVector4D grey(b.grey_contrast, b.grey_slope, b.grey_offset, 0.0f);
        std::memcpy(buf->data() + GREY_OFFSET, &grey, VEC4_BYTES);
    }
    return true;
}

void
TextShader::updateSampledImage(RenderState&, int binding, QSGTexture** texture, QSGMaterial* now,
                               QSGMaterial*)
{
    if (binding != 1)
        return;
    QSGTexture* t = static_cast<TextMaterial*>(now)->texture();
    t->setFiltering(QSGTexture::Nearest);
    *texture = t;
}

bool
TextShader::updateGraphicsPipelineState(RenderState&, GraphicsPipelineState* ps, QSGMaterial* now,
                                        QSGMaterial*)
{
    const QVector4D c = static_cast<TextMaterial*>(now)->color();
    ps->blendEnable = true;
    ps->srcColor = GraphicsPipelineState::ConstantColor;
    ps->dstColor = GraphicsPipelineState::OneMinusSrcColor;
    ps->blendConstant = QColor::fromRgbF(c.x(), c.y(), c.z());
    return true;
}

} // namespace cleartype_internal
