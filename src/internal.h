// Types and helpers the backend's parts share; not for users of the crate.
// Split across atlas.cpp (GlyphCache, AtlasTexture), material.cpp (TextMaterial, TextShader),
// glyph_node.cpp (GlyphNode) and backend.cpp (the backend plugin and monitor settings).
#pragma once

#include "qt-cleartype/cleartype.h"

#include <QtCore/QList>
#include <QtCore/QPointF>
#include <QtCore/QRectF>
#include <QtCore/QSize>
#include <QtCore/QVarLengthArray>
#include <QtGui/QColor>
#include <QtGui/QGlyphRun>
#include <QtGui/QRawFont>
#include <QtGui/QVector4D>
#include <QtGui/private/qfontengine_p.h>
#include <QtGui/private/qtextureglyphcache_p.h>
#include <QtQuick/QSGGeometry>
#include <QtQuick/QSGMaterial>
#include <QtQuick/QSGMaterialShader>
#include <QtQuick/QSGNode>
#include <QtQuick/QSGTexture>
#include <QtQuick/private/qsgadaptationlayer_p.h>
#include <QtQuick/private/qsgdefaultrendercontext_p.h>
#include <rhi/qrhi.h>

#include <climits>
#include <utility>

namespace cleartype_internal {

/// Where Qt Quick keeps its built-in shaders (inside Qt's library).
inline const QString QT_SHADERS = QStringLiteral(":/qt-project.org/scenegraph/shaders_ng/");
/// This crate's, for ClearType glyphs (build.rs compiles them into the resources).
inline const QString OWN_SHADERS = QStringLiteral(":/qt-cleartype/shaders/");
/// DirectWrite's defaults (the ClearType Tuner untouched), where Windows can't be asked.
inline const cleartype::TextParams DEFAULT_PARAMS{ 1.8f, 0.5f, 1.0f, 1.0f, false };
/// glyph.vert's: a glyph exactly half a pixel off the grid rounds up (the record does the same).
constexpr qreal ROUNDING_BIAS = 1.0 / 64.0;
/// The smallest atlas, as Qt's (glyphs are added in rows).
constexpr int MIN_ATLAS_WIDTH = 128;
constexpr int MIN_ATLAS_HEIGHT = 32;
/// One node's glyphs at most: its indexes are 16 bit (4 vertices a glyph); the rest goes to
/// child nodes, as in Qt.
constexpr int MAX_GLYPHS_PER_NODE = (USHRT_MAX + 1) / 4;
/// Byte sizes in the shaders' uniform block (std140).
constexpr quint32 MAT4_BYTES = 64;
constexpr quint32 VEC2_BYTES = 8;
constexpr quint32 FLOAT_BYTES = 4;
constexpr quint32 VEC4_BYTES = 16;
/// cleartype.frag's block: after Qt's (mvp, projection, textureScale, dpr, colour) come the
/// blend's slope, offset, tune (level, swap) and grey (greyscale's correction).
constexpr quint32 SLOPE_OFFSET = 2 * MAT4_BYTES + VEC2_BYTES + 2 * FLOAT_BYTES + VEC4_BYTES;
constexpr quint32 TUNE_OFFSET = SLOPE_OFFSET + 2 * VEC4_BYTES;
constexpr quint32 GREY_OFFSET = TUNE_OFFSET + VEC4_BYTES;

/// Shared backend state (backend.cpp).
QList<cleartype::DrawnGlyphs>* text_record();
cleartype::TextParams params_for(const QSGRenderContext* rc);
quint64 params_generation();
bool atlas_bgr();

bool same_blend(const cleartype::TextBlend& a, const cleartype::TextBlend& b);
QVector4D premultiply(const QVector4D& c, float opacity);

/// The glyph atlas: QImageTextureGlyphCache places the glyphs, this keeps them in a texture.
class GlyphCache : public QImageTextureGlyphCache
{
  public:
    GlyphCache(QSGDefaultRenderContext* rc, QFontEngine::GlyphFormat format, const QTransform& matrix,
               const QColor& color);
    ~GlyphCache() override;

    void createTextureData(int width, int height) override;
    void resizeTextureData(int width, int height) override;
    void beginFillTexture() override;
    void fillTexture(const Coord& c, glyph_t glyph, const QFixedPoint& subPixelPosition) override;
    void endFillTexture() override;

    int glyphPadding() const override;
    int maxTextureWidth() const override;
    int maxTextureHeight() const override;

    QRhiTexture* texture() const { return m_texture; }
    int width() const { return qMax(0, m_size.width()); }
    int height() const { return qMax(0, m_size.height()); }

    void commitResourceUpdates(QRhiResourceUpdateBatch* into);
    /// True when the 8-bit shaders must read `.a` instead of `.r`.
    bool alphaSwizzled() const;

  private:
    QRhiTexture* createEmptyTexture(QRhiTexture::Format format);
    void prepareGlyphImage(QImage* img);

    QSGDefaultRenderContext* m_rc;
    QRhi* m_rhi;
    bool m_resizeWithTextureCopy;
    QRhiTexture* m_texture = nullptr;
    QSize m_size;
    bool m_bgra = false;
    QVarLengthArray<QRhiTextureUploadEntry, 16> m_uploads;
};

/// The atlas as a scene graph texture (it doesn't own it).
class AtlasTexture : public QSGTexture
{
  public:
    AtlasTexture(QRhiTexture* t, QSize size);
    qint64 comparisonKey() const override;
    QRhiTexture* rhiTexture() const override;
    QSize textureSize() const override;
    bool hasAlphaChannel() const override;
    bool hasMipmaps() const override;

  private:
    QRhiTexture* m_texture;
    QSize m_size;
};

/// One corner of a glyph's quad (glyph.vert's inputs): where it is, where in the atlas, and
/// its offset from the glyph's top left corner (all but the atlas in node coordinates).
struct GlyphVertex
{
    float x, y;
    float tx, ty;
    float cx, cy;
};

const QSGGeometry::AttributeSet& glyph_attributes();

/// Qt's text shaders, fed as Qt feeds them.
class TextShader : public QSGMaterialShader
{
  public:
    TextShader(QFontEngine::GlyphFormat format, int viewCount, bool alphaSwizzled);
    bool updateUniformData(RenderState& state, QSGMaterial* now, QSGMaterial* before) override;
    void updateSampledImage(RenderState& state, int binding, QSGTexture** texture,
                            QSGMaterial* now, QSGMaterial* before) override;
    bool updateGraphicsPipelineState(RenderState& state, GraphicsPipelineState* ps,
                                     QSGMaterial* now, QSGMaterial* before) override;

  private:
    QFontEngine::GlyphFormat m_format;
};

class TextMaterial : public QSGMaterial
{
  public:
    TextMaterial(QSGRenderContext* rc, const QVector4D& color, const QRawFont& font,
                 QFontEngine::GlyphFormat format);
    ~TextMaterial() override;

    QSGMaterialType* type() const override;
    QSGMaterialShader* createShader(QSGRendererInterface::RenderMode) const override;
    int compare(const QSGMaterial* o) const override;

    void setColor(const QColor& c);
    const QVector4D& color() const { return m_color; }
    /// The ClearType correction for this colour on this window's monitor (blend.rs).
    const cleartype::TextBlend& blend() const { return m_blend; }
    /// Takes the window's settings again if they changed (another monitor); true if the
    /// correction did.
    bool refreshBlend();

    GlyphCache* cache() const { return static_cast<GlyphCache*>(m_cache.data()); }
    QSGTexture* texture() const { return m_texture; }

    /// Wraps the atlas texture again when the atlas grew; true if it did.
    bool ensureUpToDate();

    /// Fills the geometry with one quad per glyph (as Qt's `QSGTextMaskMaterial::populate`).
    /// `origins`, if given, gets each glyph's baseline origin as drawn and the top left corner
    /// of its quad, which glyph.vert rounds to the pixel grid (node coordinates).
    void populate(const QPointF& p, const QList<quint32>& indexes, const QList<QPointF>& positions,
                  QSGGeometry* geometry, QRectF* bounds, QPointF* baseLine,
                  QList<std::pair<QPointF, QPointF>>* origins);

  private:
    void updateBlend();
    void updateCache(QFontEngine::GlyphFormat format);

    QSGDefaultRenderContext* m_rc;
    AtlasTexture* m_texture = nullptr;
    QExplicitlySharedDataPointer<QFontEngineGlyphCache> m_cache;
    QRawFont m_font;
    QFontEngine* m_retainedFontEngine = nullptr;
    QVector4D m_color;
    cleartype::TextBlend m_blend{};
    quint64 m_generation = 0;
    QSize m_size;
};

/// One run of glyphs. Styles other than Normal (outlined, raised, sunken) are drawn plain.
class GlyphNode : public QSGGlyphNode
{
  public:
    explicit GlyphNode(QSGRenderContext* rc);
    ~GlyphNode() override;

    void setGlyphs(const QPointF& position, const QGlyphRun& glyphs) override;
    void setColor(const QColor& color) override;
    void setStyle(QQuickText::TextStyle) override {}
    void setStyleColor(const QColor&) override {}
    QPointF baseLine() const override { return m_baseLine; }
    void setPreferredAntialiasingMode(AntialiasingMode mode) override { m_antialiasing = mode; }

    void recycle() override;
    void update() override;
    void preprocess() override;

  private:
    void addToRecord();
    void cleanup();
    void updateGeometry();

    QSGRenderContext* m_rc;
    QSGGeometry m_geometry;
    QGlyphRun m_glyphs;
    QPointF m_position;
    QPointF m_baseLine;
    QColor m_color;
    AntialiasingMode m_antialiasing = DefaultAntialiasing;
    bool m_dirtyGeometry = false;
    bool m_recycled = false;
    bool m_sub = false;
    QList<QSGNode*> m_nodesToDelete;
    // while recording: each glyph's origin and its quad's corner, node coordinates
    QList<std::pair<QPointF, QPointF>> m_origins;
    bool m_recordPending = false;
};

} // namespace cleartype_internal
