// The glyph atlas and its scene graph texture.
#include "internal.h"

#include <utility>

namespace cleartype_internal {

GlyphCache::GlyphCache(QSGDefaultRenderContext* rc, QFontEngine::GlyphFormat format,
                       const QTransform& matrix, const QColor& color)
  : QImageTextureGlyphCache(format, matrix, color)
  , m_rc(rc)
  , m_rhi(rc->rhi())
{
    // Qt's reason: some OpenGL drivers have trouble with alpha render targets
    m_resizeWithTextureCopy = m_rhi->backend() != QRhi::OpenGLES2;
}

GlyphCache::~GlyphCache()
{
    m_rc->deferredReleaseGlyphCacheTexture(m_texture);
}

void
GlyphCache::createTextureData(int width, int height)
{
    width = qMax(MIN_ATLAS_WIDTH, width);
    height = qMax(MIN_ATLAS_HEIGHT, height);
    if (!m_resizeWithTextureCopy)
        QImageTextureGlyphCache::createTextureData(width, height);
    m_size = QSize(width, height);
}

void
GlyphCache::resizeTextureData(int width, int height)
{
    width = qMax(MIN_ATLAS_WIDTH, width);
    height = qMax(MIN_ATLAS_HEIGHT, height);
    if (m_size.width() >= width && m_size.height() >= height)
        return;
    m_size = QSize(width, height);
    if (!m_texture)
        return;
    QRhiTexture* t = createEmptyTexture(m_texture->format());
    if (!t)
        return;
    QRhiResourceUpdateBatch* updates = m_rc->glyphCacheResourceUpdates();
    if (m_resizeWithTextureCopy) {
        updates->copyTexture(t, m_texture);
    } else {
        QImageTextureGlyphCache::resizeTextureData(width, height);
        QImage img = image();
        prepareGlyphImage(&img);
        QRhiTextureSubresourceUploadDescription desc(img);
        const QSize old = m_texture->pixelSize();
        desc.setSourceSize(QSize(qMin(old.width(), width), qMin(old.height(), height)));
        updates->uploadTexture(t, QRhiTextureUploadEntry(0, 0, desc));
    }
    m_rc->deferredReleaseGlyphCacheTexture(m_texture);
    m_texture = t;
}

void
GlyphCache::beginFillTexture()
{
    Q_ASSERT(m_uploads.isEmpty());
}

void
GlyphCache::fillTexture(const Coord& c, glyph_t glyph, const QFixedPoint& subPixelPosition)
{
    QImage mask;
    if (!m_resizeWithTextureCopy) {
        QImageTextureGlyphCache::fillTexture(c, glyph, subPixelPosition);
        mask = image().copy(QRect(c.x, c.y, c.w, c.h));
    } else {
        mask = textureMapForGlyph(glyph, subPixelPosition);
    }
    prepareGlyphImage(&mask);
    QRhiTextureSubresourceUploadDescription desc;
    desc.setImage(mask);
    desc.setDestinationTopLeft(QPoint(c.x, c.y));
    m_uploads.append(QRhiTextureUploadEntry(0, 0, desc));
}

void
GlyphCache::endFillTexture()
{
    if (m_uploads.isEmpty())
        return;
    if (!m_texture) {
        const QFontEngine::GlyphFormat f = glyphFormat();
        const bool colour = f == QFontEngine::Format_A32 || f == QFontEngine::Format_ARGB;
        m_texture = createEmptyTexture(
          colour ? (m_bgra ? QRhiTexture::BGRA8 : QRhiTexture::RGBA8) : QRhiTexture::RED_OR_ALPHA8);
        if (!m_texture)
            return;
    }
    QRhiTextureUploadDescription desc;
    desc.setEntries(m_uploads.cbegin(), m_uploads.cend());
    m_rc->glyphCacheResourceUpdates()->uploadTexture(m_texture, desc);
    m_uploads.clear();
}

int
GlyphCache::glyphPadding() const
{
    return glyphFormat() == QFontEngine::Format_Mono ? 8 : 1;
}

int
GlyphCache::maxTextureWidth() const
{
    return m_rhi->resourceLimit(QRhi::TextureSizeMax);
}

int
GlyphCache::maxTextureHeight() const
{
    const int max = m_rhi->resourceLimit(QRhi::TextureSizeMax);
    // Qt's limit when the atlas grows by re-uploading its image
    constexpr int IMAGE_RESIZE_MAX_HEIGHT = 1024;
    return m_resizeWithTextureCopy ? max : qMin(IMAGE_RESIZE_MAX_HEIGHT, max);
}

void
GlyphCache::commitResourceUpdates(QRhiResourceUpdateBatch* into)
{
    if (QRhiResourceUpdateBatch* updates = m_rc->maybeGlyphCacheResourceUpdates()) {
        into->merge(updates);
        m_rc->resetGlyphCacheResources();
    }
}

bool
GlyphCache::alphaSwizzled() const
{
    return !m_rhi->isFeatureSupported(QRhi::RedOrAlpha8IsRed);
}

QRhiTexture*
GlyphCache::createEmptyTexture(QRhiTexture::Format format)
{
    QRhiTexture* t = m_rhi->newTexture(format, m_size, 1, QRhiTexture::UsedAsTransferSource);
    if (!t->create()) {
        qWarning("qt-cleartype: can't make a %dx%d glyph atlas", m_size.width(), m_size.height());
        delete t;
        return nullptr;
    }
    // cleared, else bits of old memory show around the glyphs
    constexpr int RGBA_BYTES = 4;
    QByteArray data(m_size.width() * m_size.height() *
                      (format == QRhiTexture::RED_OR_ALPHA8 ? 1 : RGBA_BYTES),
                    0);
    QRhiTextureSubresourceUploadDescription desc(data.constData(), data.size());
    desc.setSourceSize(m_size);
    m_rc->glyphCacheResourceUpdates()->uploadTexture(t, QRhiTextureUploadEntry(0, 0, desc));
    return t;
}

/// Mono masks as 8-bit; RGB masks get the average coverage as alpha (for translucent
/// targets) and go up as BGRA where the device takes it.
void
GlyphCache::prepareGlyphImage(QImage* img)
{
    const bool bgra = m_rhi->isTextureFormatSupported(QRhiTexture::BGRA8);
    m_bgra = false;
    if (img->format() == QImage::Format_Mono) {
        *img = std::move(*img).convertToFormat(QImage::Format_Grayscale8);
        return;
    }
    if (img->format() != QImage::Format_RGB32 &&
        img->format() != QImage::Format_ARGB32_Premultiplied)
        return;
    if (img->format() == QImage::Format_RGB32 || !bgra) {
        for (int y = 0; y < img->height(); ++y) {
            QRgb* row = reinterpret_cast<QRgb*>(img->scanLine(y));
            for (int x = 0; x < img->width(); ++x) {
                QRgb& p = row[x];
                if (img->format() == QImage::Format_RGB32) {
                    constexpr int CHANNELS = 3;
                    const int avg = (qRed(p) + qGreen(p) + qBlue(p) + 1) / CHANNELS;
                    p = qRgba(qRed(p), qGreen(p), qBlue(p), avg);
                }
                if (!bgra)
                    p = qRgba(qBlue(p), qGreen(p), qRed(p), qAlpha(p)); // to RGBA bytes
            }
        }
    }
    m_bgra = bgra;
}

AtlasTexture::AtlasTexture(QRhiTexture* t, QSize size)
  : m_texture(t)
  , m_size(size)
{
}

qint64
AtlasTexture::comparisonKey() const
{
    return qint64(qintptr(m_texture));
}

QRhiTexture*
AtlasTexture::rhiTexture() const
{
    return m_texture;
}

QSize
AtlasTexture::textureSize() const
{
    return m_size;
}

bool
AtlasTexture::hasAlphaChannel() const
{
    return false;
}

bool
AtlasTexture::hasMipmaps() const
{
    return false;
}

} // namespace cleartype_internal
