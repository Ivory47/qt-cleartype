// The scene graph backend plugin, each monitor's ClearType settings and the state the parts
// share. The glyph atlas, material/shader and glyph node live in atlas.cpp, material.cpp and
// glyph_node.cpp.

#include "backend.h"
#include "internal.h"
#include "qt-cleartype/cleartype.h"

#include <QtCore/QHash>
#include <QtCore/QMutex>
#include <QtCore/QtPlugin>
#include <QtGui/private/qguiapplication_p.h>
#include <QtGui/qpa/qplatformintegration.h>
#include <QtQuick/QQuickWindow>
#include <QtQuick/private/qquickwindow_p.h>
#include <QtQuick/private/qsgdefaultcontext_p.h>

#include <atomic>
#include <optional>

#ifdef _WIN32
#include <QtGui/QScreen>
#include <QtGui/qscreen_platform.h>
#include <dwrite_1.h>
#include <windows.h>
#endif

namespace {

/// The backend's key (backend.json).
const QString BACKEND = QStringLiteral("cleartype");

/// Where glyph nodes report what they draw, while `record_text` asks for it.
QList<cleartype::DrawnGlyphs>* g_record = nullptr;
/// What each window's ClearType text is corrected with, by the window's render context (the
/// key glyph nodes know; one per window). Set on the GUI thread, read on render threads.
QMutex g_paramsLock;
QHash<const QSGRenderContext*, cleartype::TextParams> g_windowParams;
/// For every window instead (`override_text_params`).
std::optional<cleartype::TextParams> g_override;
/// For a render context no window has claimed (yet): the primary monitor's.
cleartype::TextParams g_fallback = cleartype_internal::DEFAULT_PARAMS;
/// Raised on every change, so glyph nodes notice without taking the lock each frame.
std::atomic<quint64> g_generation{ 0 };
/// Qt rasterises ClearType glyphs in the system's subpixel order (its engine reads the
/// default rendering parameters once): true when that is blue first.
bool g_atlasBgr = false;

/// Qt's default context with this crate's native text.
class TextContext : public QSGDefaultContext
{
  public:
    QSGGlyphNode* createGlyphNode(QSGRenderContext* rc, QSGTextNode::RenderType type) override
    {
        if (type == QSGTextNode::NativeRendering)
            return new cleartype_internal::GlyphNode(rc);
        return QSGDefaultContext::createGlyphNode(rc, type);
    }
};

} // namespace

namespace cleartype_internal {

QList<cleartype::DrawnGlyphs>*
text_record()
{
    return g_record;
}

cleartype::TextParams
params_for(const QSGRenderContext* rc)
{
    QMutexLocker lock(&g_paramsLock);
    if (g_override)
        return *g_override;
    const auto it = g_windowParams.constFind(rc);
    return it != g_windowParams.constEnd() ? *it : g_fallback;
}

quint64
params_generation()
{
    return g_generation.load();
}

bool
atlas_bgr()
{
    return g_atlasBgr;
}

bool
same_blend(const cleartype::TextBlend& a, const cleartype::TextBlend& b)
{
    return a.contrast == b.contrast && a.slope == b.slope && a.offset == b.offset &&
           a.grey_contrast == b.grey_contrast && a.grey_slope == b.grey_slope &&
           a.grey_offset == b.grey_offset && a.level == b.level && a.swap == b.swap;
}

QVector4D
premultiply(const QVector4D& c, float opacity)
{
    const float o = c.w() * opacity;
    return QVector4D(c.x() * o, c.y() * o, c.z() * o, o);
}

} // namespace cleartype_internal

QStringList
ClearTypeBackend::keys() const
{
    return { BACKEND };
}

QSGContext*
ClearTypeBackend::create(const QString& key) const
{
    return key == BACKEND ? new TextContext : nullptr;
}

QSGContextFactoryInterface::Flags
ClearTypeBackend::flags(const QString&) const
{
    // what Qt's default (no backend plugin) has
    return {};
}

Q_IMPORT_PLUGIN(ClearTypeBackend)

namespace cleartype {

void
install()
{
#ifdef _WIN32
    QQuickWindow::setTextRenderType(QQuickWindow::NativeTextRendering);
    // Platforms without GPU drawing (offscreen, the tests' headless windows) get Qt's software
    // backend, which Qt picks only when no backend is named.
    if (!QGuiApplicationPrivate::platformIntegration()->hasCapability(QPlatformIntegration::RhiBasedRendering))
        return;
    g_fallback = text_params_for(nullptr);
    // the order Qt's DirectWrite engine rasterises in: the system's default parameters
    IDWriteFactory* f = nullptr;
    if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                      reinterpret_cast<IUnknown**>(&f)))) {
        IDWriteRenderingParams* rp = nullptr;
        if (SUCCEEDED(f->CreateRenderingParams(&rp))) {
            g_atlasBgr = rp->GetPixelGeometry() == DWRITE_PIXEL_GEOMETRY_BGR;
            rp->Release();
        }
        f->Release();
    }
    QQuickWindow::setSceneGraphBackend(BACKEND);
#endif
}

TextParams
text_params_for(QScreen* screen)
{
#ifdef _WIN32
    HMONITOR monitor = nullptr;
    if (screen)
        if (auto* native = screen->nativeInterface<QNativeInterface::QWindowsScreen>())
            monitor = native->handle();
    if (!monitor)
        monitor = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    IDWriteFactory* f = nullptr;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&f))))
        return cleartype_internal::DEFAULT_PARAMS;
    TextParams p = cleartype_internal::DEFAULT_PARAMS;
    IDWriteRenderingParams* rp = nullptr;
    if (SUCCEEDED(f->CreateMonitorRenderingParams(monitor, &rp))) {
        const DWRITE_PIXEL_GEOMETRY g = rp->GetPixelGeometry();
        IDWriteRenderingParams1* rp1 = nullptr;
        float grey = rp->GetEnhancedContrast();
        if (SUCCEEDED(rp->QueryInterface(__uuidof(IDWriteRenderingParams1), reinterpret_cast<void**>(&rp1)))) {
            grey = rp1->GetGrayscaleEnhancedContrast();
            rp1->Release();
        }
        p = TextParams{ rp->GetGamma(), rp->GetEnhancedContrast(), grey,
                              g == DWRITE_PIXEL_GEOMETRY_FLAT ? 0.0f : rp->GetClearTypeLevel(),
                              g == DWRITE_PIXEL_GEOMETRY_BGR };
        rp->Release();
    }
    f->Release();
    return p;
#else
    Q_UNUSED(screen);
    return cleartype_internal::DEFAULT_PARAMS;
#endif
}

void
follow_screen(QQuickWindow* window)
{
    if (QQuickWindow::sceneGraphBackend() != BACKEND)
        return;
    const QSGRenderContext* rc = QQuickWindowPrivate::get(window)->context;
    auto apply = [window, rc] {
        const TextParams p = text_params_for(window->screen());
        {
            QMutexLocker lock(&g_paramsLock);
            const auto it = g_windowParams.constFind(rc);
            if (it != g_windowParams.constEnd() && *it == p)
                return;
            g_windowParams.insert(rc, p);
        }
        ++g_generation;
        window->update();
    };
    apply();
    QObject::connect(window, &QWindow::screenChanged, window, apply);
    QObject::connect(window, &QObject::destroyed, qApp, [rc] {
        QMutexLocker lock(&g_paramsLock);
        g_windowParams.remove(rc);
    });
}

void
override_text_params(const TextParams* p)
{
    {
        QMutexLocker lock(&g_paramsLock);
        if (p)
            g_override = *p;
        else
            g_override.reset();
    }
    ++g_generation;
}

void
record_text(QList<DrawnGlyphs>* to)
{
    g_record = to;
}

} // namespace cleartype
