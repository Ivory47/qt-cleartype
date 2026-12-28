// This crate's text next to Windows' own (reference.h). The samples
// (`samples/TextSample.qml`) are grabbed offscreen with our glyph node,
// which records each glyph it draws (`record_text`); Direct2D then draws exactly those glyphs
// (Qt's font face, size, rendering mode and subpixel places) on the same background. What is
// left between the two images is how the coverage is blended.
//
// We draw once per Direct2D image and theme, with the same settings (overriding the
// windows' own, `override_text_params`): "plain" (uncorrected), "own" (the monitor's, as
// the window draws), "own-flat", "own-swapped". Four Direct2D images:
// - "raw": gamma 1, no contrast: must equal our plain image; if it doesn't, the glyphs or
//   places differ and the other numbers mean nothing ("glyphs" in the report).
// - "windows": the monitor's own settings (what Explorer gets there), against our
//   corrected image.
// - "flat": the same with ClearType level 0, greyscale.
// - "swapped": the same with the other subpixel order (BGR on an RGB monitor).
// Each of the last three against ours drawn with the same settings.

#include "qt-cleartype/reference.h"

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "qt-cleartype/cleartype.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QTextStream>
#include <QtCore/QtEndian>
#include <QtGui/QGuiApplication>
#include <QtGui/QImage>
#include <QtGui/QScreen>
#include <QtGui/private/qfontengine_p.h>
#include <QtGui/private/qrawfont_p.h>
#include <QtGui/private/qwindowsfontenginedirectwrite_p.h>
#include <QtQml/QQmlComponent>
#include <QtQml/QQmlEngine>
#include <QtQuick/QQuickItem>
#include <QtQuick/QQuickWindow>

#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite_3.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace {

const QStringList THEMES = { QStringLiteral("dark"), QStringLiteral("light") };
/// The cards `TextSample.qml` draws (their `objectName`).
const QString SAMPLE = QStringLiteral("sample");
/// Per channel, of 255: this close counts as the same.
constexpr int CLOSE = 2;
/// The plain blend: no gamma, no contrast (DirectWrite's gamma 1 is linear).
constexpr float RAW_GAMMA = 1.0f;
/// ClearType level for greyscale.
constexpr float FLAT_LEVEL = 0.0f;
/// The tag of the font table with the font's smoothing per size.
constexpr char GASP[] = "gasp";
/// GASP_SYMMETRIC_SMOOTHING, in a gasp range's flags.
constexpr quint16 GASP_SYMMETRIC = 0x8;
/// Channels whose text and background colours are closer than this (of 255) say nothing
/// about coverage, so the spread leaves them out.
constexpr int MIN_CONTRAST = 48;
/// Coverage in percent.
constexpr double PERCENT = 100.0;
/// Pixel size past which DirectWrite (and Qt) smooth symmetrically by default.
constexpr qreal SYMMETRIC_FROM = 16.0;

/// What DirectWrite draws text with: one set per image.
struct Params
{
    float gamma;
    float contrast;
    float grayContrast;
    float level;
    DWRITE_PIXEL_GEOMETRY geometry;
};

/// How Qt's DirectWrite engine rasterises a font (Qt 6.12, qwindowsfontenginedirectwrite.cpp:
/// determineHinting, hintingPreferenceToRenderingMode, useSymmetricAntialiasing; the last is
/// private there, so it is redone here from the same public data).
struct Mode
{
    DWRITE_RENDERING_MODE1 render;
    DWRITE_MEASURING_MODE measure;
    DWRITE_GRID_FIT_MODE grid;
};

bool
symmetric(QFontEngine* fe)
{
    bool s = fe->fontDef.pixelSize > SYMMETRIC_FROM || !fe->hasHinting();
    const QByteArray gasp = fe->getSfntTable(QFont::Tag(GASP).value());
    constexpr int HEAD = 4, RANGE = 4;
    if (gasp.size() > HEAD) {
        const auto* p = reinterpret_cast<const uchar*>(gasp.constData());
        const quint16 ranges = qFromBigEndian<quint16>(p + 2);
        if (gasp.size() >= HEAD + ranges * RANGE) {
            for (int i = 0; i < ranges; ++i) {
                const quint16 maxPpem = qFromBigEndian<quint16>(p + HEAD + i * RANGE);
                if (maxPpem >= fe->fontDef.pixelSize) {
                    s = qFromBigEndian<quint16>(p + HEAD + i * RANGE + 2) & GASP_SYMMETRIC;
                    break;
                }
            }
        }
    }
    return s;
}

Mode
modeFor(QFontEngine* fe)
{
    const auto asked = QFont::HintingPreference(fe->fontDef.hintingPreference);
    QFont::HintingPreference h = asked;
    if (h == QFont::PreferDefaultHinting) {
        if (!qFuzzyCompare(qApp->devicePixelRatio(), 1.0))
            h = fe->fontDef.pixelSize > SYMMETRIC_FROM ? QFont::PreferNoHinting : QFont::PreferVerticalHinting;
        else
            h = QFont::PreferFullHinting;
    }
    Mode m{};
    switch (h) {
        case QFont::PreferNoHinting:
            m.render = DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC;
            break;
        case QFont::PreferVerticalHinting:
            m.render = DWRITE_RENDERING_MODE1_NATURAL;
            break;
        default:
            m.render = symmetric(fe) ? DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC : DWRITE_RENDERING_MODE1_GDI_CLASSIC;
            break;
    }
    m.measure = m.render == DWRITE_RENDERING_MODE1_GDI_CLASSIC ? DWRITE_MEASURING_MODE_GDI_CLASSIC
                                                               : DWRITE_MEASURING_MODE_NATURAL;
    // as Qt: from the font's own setting, not the one worked out above
    m.grid = asked == QFont::PreferNoHinting ? DWRITE_GRID_FIT_MODE_DISABLED : DWRITE_GRID_FIT_MODE_DEFAULT;
    return m;
}

QString
geometryName(DWRITE_PIXEL_GEOMETRY g)
{
    switch (g) {
        case DWRITE_PIXEL_GEOMETRY_RGB:
            return QStringLiteral("RGB");
        case DWRITE_PIXEL_GEOMETRY_BGR:
            return QStringLiteral("BGR");
        default:
            return QStringLiteral("flat");
    }
}

QString
hresult(const char* what, HRESULT hr)
{
    return QStringLiteral("%1 failed (0x%2)").arg(QLatin1String(what)).arg(quint32(hr), 8, 16, QLatin1Char('0'));
}

/// Draws recorded glyphs with Direct2D on a Direct3D 11 texture, as Explorer's text is drawn
/// (hardware, not Direct2D's software target).
class Painter
{
  public:
    bool init(QString* err)
    {
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                       nullptr, 0, D3D11_SDK_VERSION, &m_device, nullptr, &m_context);
        if (FAILED(hr))
            return *err = hresult("D3D11CreateDevice", hr), false;
        hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, m_d2d.GetAddressOf());
        if (FAILED(hr))
            return *err = hresult("D2D1CreateFactory", hr), false;
        hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory3),
                                 reinterpret_cast<IUnknown**>(m_dwrite.GetAddressOf()));
        if (FAILED(hr))
            return *err = hresult("DWriteCreateFactory", hr), false;
        return true;
    }

    /// The settings Windows has for the primary monitor (the hidden window's screen).
    bool monitor(Params* p, QString* err)
    {
        ComPtr<IDWriteRenderingParams> rp;
        const HMONITOR m = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
        HRESULT hr = m_dwrite->CreateMonitorRenderingParams(m, &rp);
        if (FAILED(hr))
            return *err = hresult("CreateMonitorRenderingParams", hr), false;
        ComPtr<IDWriteRenderingParams1> rp1;
        const float gray = SUCCEEDED(rp.As(&rp1)) ? rp1->GetGrayscaleEnhancedContrast() : rp->GetEnhancedContrast();
        *p = Params{ rp->GetGamma(), rp->GetEnhancedContrast(), gray, rp->GetClearTypeLevel(), rp->GetPixelGeometry() };
        return true;
    }

    /// `runs` drawn on `background` (device pixels; origins in logical pixels, times `dpr`).
    /// `skipped` counts glyphs of fonts that aren't DirectWrite's (none expected).
    QImage draw(const QImage& background, const QList<cleartype::DrawnGlyphs>& runs, qreal dpr, const Params& p,
                int* skipped, QString* err)
    {
        const QImage bg = background.convertToFormat(QImage::Format_RGB32); // bytes B, G, R, X
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = UINT(bg.width());
        desc.Height = UINT(bg.height());
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        const D3D11_SUBRESOURCE_DATA init{ bg.constBits(), UINT(bg.bytesPerLine()), 0 };
        ComPtr<ID3D11Texture2D> tex;
        HRESULT hr = m_device->CreateTexture2D(&desc, &init, &tex);
        if (FAILED(hr))
            return *err = hresult("CreateTexture2D", hr), QImage();
        ComPtr<IDXGISurface> surface;
        tex.As(&surface);
        // alpha ignored: ClearType needs an opaque target
        const auto props = D2D1::RenderTargetProperties(
          D2D1_RENDER_TARGET_TYPE_HARDWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
        ComPtr<ID2D1RenderTarget> rt;
        hr = m_d2d->CreateDxgiSurfaceRenderTarget(surface.Get(), &props, &rt);
        if (FAILED(hr))
            return *err = hresult("CreateDxgiSurfaceRenderTarget", hr), QImage();
        rt->SetDpi(USER_DEFAULT_SCREEN_DPI, USER_DEFAULT_SCREEN_DPI); // one unit = one device pixel
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
        rt->SetTransform(D2D1::Matrix3x2F::Scale(float(dpr), float(dpr)));

        rt->BeginDraw();
        for (const cleartype::DrawnGlyphs& run : runs) {
            QFontEngine* fe = QRawFontPrivate::get(run.font)->fontEngine;
            if (!fe || fe->type() != QFontEngine::DirectWrite) {
                *skipped += run.glyphs.size();
                continue;
            }
            IDWriteFontFace* face = static_cast<QWindowsFontEngineDirectWrite*>(fe)->directWriteFontFace();
            const Mode mode = modeFor(fe);
            ComPtr<IDWriteRenderingParams3> rp;
            hr = m_dwrite->CreateCustomRenderingParams(p.gamma, p.contrast, p.grayContrast, p.level, p.geometry,
                                                       mode.render, mode.grid, &rp);
            if (FAILED(hr)) {
                rt->EndDraw();
                return *err = hresult("CreateCustomRenderingParams", hr), QImage();
            }
            rt->SetTextRenderingParams(rp.Get());
            const QColor c = run.color.toRgb();
            ComPtr<ID2D1SolidColorBrush> brush;
            rt->CreateSolidColorBrush(D2D1::ColorF(c.redF(), c.greenF(), c.blueF(), float(c.alphaF() * run.opacity)),
                                      &brush);
            // one glyph at a time, each at the very spot we drew it
            for (qsizetype i = 0; i < run.glyphs.size(); ++i) {
                const UINT16 glyph = UINT16(run.glyphs.at(i));
                const FLOAT advance = 0;
                const DWRITE_GLYPH_OFFSET offset{};
                const DWRITE_GLYPH_RUN g{ face, FLOAT(fe->fontDef.pixelSize), 1, &glyph, &advance, &offset, FALSE, 0 };
                const QPointF o = run.origins.at(i);
                rt->DrawGlyphRun(D2D1::Point2F(float(o.x()), float(o.y())), &g, brush.Get(), mode.measure);
            }
        }
        hr = rt->EndDraw();
        if (FAILED(hr))
            return *err = hresult("EndDraw", hr), QImage();
        return read(tex.Get(), desc, err);
    }

  private:
    QImage read(ID3D11Texture2D* tex, D3D11_TEXTURE2D_DESC desc, QString* err)
    {
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        HRESULT hr = m_device->CreateTexture2D(&desc, nullptr, &staging);
        if (FAILED(hr))
            return *err = hresult("CreateTexture2D (staging)", hr), QImage();
        m_context->CopyResource(staging.Get(), tex);
        D3D11_MAPPED_SUBRESOURCE map{};
        hr = m_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map);
        if (FAILED(hr))
            return *err = hresult("Map", hr), QImage();
        QImage out(int(desc.Width), int(desc.Height), QImage::Format_RGB32);
        for (int y = 0; y < out.height(); ++y)
            std::memcpy(out.scanLine(y), static_cast<const uchar*>(map.pData) + y * map.RowPitch, desc.Width * 4);
        m_context->Unmap(staging.Get(), 0);
        return out;
    }

    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    ComPtr<ID2D1Factory> m_d2d;
    ComPtr<IDWriteFactory3> m_dwrite;
};

/// One card of the samples: its place in device pixels and its colours.
struct Sample
{
    QString label;
    QRect rect;
    QColor fg;
    QColor bg;
};

void
findSamples(QQuickItem* item, qreal dpr, QList<Sample>* out)
{
    for (QQuickItem* child : item->childItems()) {
        if (child->objectName() == SAMPLE) {
            const QRectF r = child->mapRectToScene(QRectF(0, 0, child->width(), child->height()));
            const QRect d(qRound(r.x() * dpr), qRound(r.y() * dpr), qRound(r.width() * dpr), qRound(r.height() * dpr));
            out->append({ child->property("label").toString(), d, child->property("fg").value<QColor>(),
                          child->property("color").value<QColor>() });
        }
        findSamples(child, dpr, out);
    }
}

int
channelDiff(QRgb a, QRgb b)
{
    return std::max({ std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b)) });
}

/// The colour fringes: how far apart a pixel's three coverages are (in percent), the
/// coverage of a channel being how far it went from the background to the text colour.
/// -1 when fewer than two channels tell (text and background alike there).
int
spread(QRgb c, const QColor& fg, const QColor& bg)
{
    const int px[] = { qRed(c), qGreen(c), qBlue(c) };
    const int f[] = { fg.red(), fg.green(), fg.blue() };
    const int g[] = { bg.red(), bg.green(), bg.blue() };
    double lo = 1e9, hi = -1e9;
    int used = 0;
    for (int k = 0; k < 3; ++k) {
        if (std::abs(f[k] - g[k]) < MIN_CONTRAST)
            continue;
        const double a = double(px[k] - g[k]) / (f[k] - g[k]);
        lo = std::min(lo, a);
        hi = std::max(hi, a);
        ++used;
    }
    return used < 2 ? -1 : qRound((hi - lo) * PERCENT);
}

/// How one image compares with ours over one card. Text pixels: those where either image
/// differs from the background.
struct Compared
{
    int maxDiff = 0;
    int textPixels = 0;
    int close = 0;   // text pixels within CLOSE
    double spreadSum = 0;   // of `other`
    int spreadPixels = 0;
    int spreadMax = 0;
};

Compared
compare(const QImage& own, const QImage& other, const QImage& bg, const Sample& s)
{
    Compared c;
    const QRect& r = s.rect;
    for (int y = r.top(); y <= r.bottom(); ++y) {
        for (int x = r.left(); x <= r.right(); ++x) {
            const QRgb a = own.pixel(x, y), b = other.pixel(x, y), g = bg.pixel(x, y);
            const int d = channelDiff(a, b);
            c.maxDiff = std::max(c.maxDiff, d);
            if (channelDiff(a, g) == 0 && channelDiff(b, g) == 0)
                continue;
            ++c.textPixels;
            if (d <= CLOSE)
                ++c.close;
            const int sp = spread(b, s.fg, s.bg);
            if (sp >= 0) {
                c.spreadSum += sp;
                ++c.spreadPixels;
                c.spreadMax = std::max(c.spreadMax, sp);
            }
        }
    }
    return c;
}

/// One comparison in report.json: largest difference, share within CLOSE (0..1), the
/// Direct2D image's largest colour spread.
QJsonObject
toJson(const Compared& c)
{
    return QJsonObject{ { QStringLiteral("max"), c.maxDiff },
                        { QStringLiteral("close"), c.textPixels ? double(c.close) / c.textPixels : 1.0 },
                        { QStringLiteral("spreadMax"), c.spreadMax } };
}

int
meanSpread(const Compared& c)
{
    return c.spreadPixels ? qRound(c.spreadSum / c.spreadPixels) : 0;
}

/// "max  37  61% close spread  12/ 140" (spread: mean/max over the text pixels, in percent).
QString
describe(const Compared& c)
{
    const int pct = c.textPixels ? qRound(PERCENT * c.close / c.textPixels) : int(PERCENT);
    const int mean = meanSpread(c);
    return QStringLiteral("max %1 %2% close spread %3/%4")
      .arg(c.maxDiff, 3)
      .arg(pct, 3)
      .arg(mean, 3)
      .arg(c.spreadMax, 3);
}

/// Our image of the samples drawn with `p`, and the record of its glyphs (record empty:
/// our glyph node didn't draw them, e.g. without `install`).
QImage
grab(QQuickWindow* w, const Params& p, QList<cleartype::DrawnGlyphs>* record)
{
    // our text drawn with the same settings Direct2D gets
    const cleartype::TextParams lp{ p.gamma, p.contrast, p.grayContrast,
                               p.geometry == DWRITE_PIXEL_GEOMETRY_FLAT ? FLAT_LEVEL : p.level,
                               p.geometry == DWRITE_PIXEL_GEOMETRY_BGR };
    cleartype::override_text_params(&lp);
    cleartype::record_text(record);
    QImage img = w->grabWindow();
    cleartype::record_text(nullptr);
    return img.convertToFormat(QImage::Format_RGB32);
}

} // namespace

namespace cleartype {

int
text_reference(const QString& dir, const QString& sample_qml)
{
    QTextStream out(stdout);
    auto fail = [&](const QString& why) {
        QTextStream(stderr) << "text reference: " << why << Qt::endl;
        return 1;
    };
    if (!QDir().mkpath(dir))
        return fail(QStringLiteral("can't make %1").arg(dir));

    QString err;
    Painter painter;
    Params windows{};
    if (!painter.init(&err) || !painter.monitor(&windows, &err))
        return fail(err);
    const Params raw{ RAW_GAMMA, 0.0f, 0.0f, windows.level, windows.geometry };
    Params flat = windows;
    flat.level = FLAT_LEVEL;
    // the other subpixel order (a BGR monitor, or an RGB one where this is BGR)
    Params swapped = windows;
    swapped.geometry = windows.geometry == DWRITE_PIXEL_GEOMETRY_BGR ? DWRITE_PIXEL_GEOMETRY_RGB
                                                                     : DWRITE_PIXEL_GEOMETRY_BGR;

    QQmlEngine engine;
    QQmlComponent component(&engine, QUrl(sample_qml));
    std::unique_ptr<QObject> root(component.create());
    auto* window = qobject_cast<QQuickWindow*>(root.get());
    if (!window)
        return fail(QStringLiteral("the samples didn't load: %1").arg(component.errorString()));
    const qreal dpr = window->devicePixelRatio();

    QFile file(QDir(dir).filePath(QStringLiteral("report.txt")));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
        return fail(QStringLiteral("can't write %1").arg(file.fileName()));
    QTextStream report(&file);
    auto line = [&](const QString& s) {
        out << s << Qt::endl;
        report << s << Qt::endl;
    };
    const QScreen* screen = window->screen();
    line(QStringLiteral("screen %1, scale %2; Windows' text settings there: %3, ClearType level %4, "
                        "contrast %5, grey contrast %6, gamma %7")
           .arg(screen ? screen->model() : QStringLiteral("?"))
           .arg(dpr)
           .arg(geometryName(windows.geometry))
           .arg(windows.level)
           .arg(windows.contrast)
           .arg(windows.grayContrast)
           .arg(windows.gamma));
    line(QStringLiteral("per card: glyphs = ours uncorrected against Direct2D raw (largest channel "
                        "difference, must be 0); then ours against each Direct2D image, with the same "
                        "settings: largest "
                        "channel difference, text pixels within %1, and the image's colour spread (how "
                        "far a pixel's three coverages are apart, in percent: mean/max)")
           .arg(CLOSE));

    int failures = 0;
    QJsonArray cards; // report.json, for tests (tests/reference.rs)
    for (const QString& theme : THEMES) {
        window->setProperty("theme", theme);
        window->setProperty("textShown", true);
        // ours as each Direct2D image draws: uncorrected first, which must equal Direct2D's
        // raw image (the glyphs line up), then with the monitor's settings, greyscale, the
        // other subpixel order
        QList<cleartype::DrawnGlyphs> record;
        QList<cleartype::DrawnGlyphs> unused;
        const QImage plain = grab(window, raw, &record);
        const QImage own = grab(window, windows, &unused);
        const QImage ownFlat = grab(window, flat, &unused);
        const QImage ownSwapped = grab(window, swapped, &unused);
        window->setProperty("textShown", false);
        const QImage bg = grab(window, windows, &unused);
        if (plain.isNull() || own.isNull() || ownFlat.isNull() || ownSwapped.isNull() || bg.isNull())
            return fail(QStringLiteral("grabbing the samples failed"));
        if (record.isEmpty())
            return fail(QStringLiteral("the glyph node drew nothing (cleartype::install not called, or a platform without it)"));

        int skipped = 0;
        const QImage rawImg = painter.draw(bg, record, dpr, raw, &skipped, &err);
        const QImage winImg = painter.draw(bg, record, dpr, windows, &skipped, &err);
        const QImage flatImg = painter.draw(bg, record, dpr, flat, &skipped, &err);
        const QImage swappedImg = painter.draw(bg, record, dpr, swapped, &skipped, &err);
        if (rawImg.isNull() || winImg.isNull() || flatImg.isNull() || swappedImg.isNull())
            return fail(err);
        const QDir d(dir);
        const QList<std::pair<QString, const QImage*>> images = {
            { QStringLiteral("plain"), &plain },      { QStringLiteral("own"), &own },
            { QStringLiteral("own-flat"), &ownFlat }, { QStringLiteral("own-swapped"), &ownSwapped },
            { QStringLiteral("raw"), &rawImg },        { QStringLiteral("windows"), &winImg },
            { QStringLiteral("flat"), &flatImg },      { QStringLiteral("swapped"), &swappedImg },
        };
        for (const auto& [name, img] : images)
            img->save(d.filePath(theme + QLatin1Char('-') + name + QStringLiteral(".png")));
        if (skipped)
            line(QStringLiteral("%1: %2 glyphs not in a DirectWrite font, left out").arg(theme).arg(skipped));

        QList<Sample> samples;
        findSamples(window->contentItem(), dpr, &samples);
        for (const Sample& s : std::as_const(samples)) {
            const Compared r = compare(plain, rawImg, bg, s);
            const Compared ownSelf = compare(own, own, bg, s);
            const Compared win = compare(own, winImg, bg, s);
            const Compared fl = compare(ownFlat, flatImg, bg, s);
            const Compared sw = compare(ownSwapped, swappedImg, bg, s);
            if (r.maxDiff > CLOSE)
                ++failures;
            cards.append(QJsonObject{ { QStringLiteral("theme"), theme },
                                      { QStringLiteral("card"), s.label },
                                      { QStringLiteral("glyphs"), r.maxDiff },
                                      { QStringLiteral("windows"), toJson(win) },
                                      { QStringLiteral("flat"), toJson(fl) },
                                      { QStringLiteral("swapped"), toJson(sw) } });
            line(QStringLiteral("%1 %2 | glyphs %3 | windows %4 | flat %5 | swapped %6 | own spread %7/%8")
                   .arg(theme, -5)
                   .arg(s.label, -28)
                   .arg(r.maxDiff, 3)
                   .arg(describe(win))
                   .arg(describe(fl))
                   .arg(describe(sw))
                   .arg(meanSpread(ownSelf), 3)
                   .arg(ownSelf.spreadMax, 3));
        }
    }
    override_text_params(nullptr);
    QFile json(QDir(dir).filePath(QStringLiteral("report.json")));
    if (!json.open(QIODevice::WriteOnly))
        return fail(QStringLiteral("can't write %1").arg(json.fileName()));
    json.write(QJsonDocument(QJsonObject{ { QStringLiteral("dpr"), dpr }, { QStringLiteral("cards"), cards } }).toJson());
    if (failures)
        line(QStringLiteral("%1 cards: ours uncorrected differs from Direct2D's raw image by more than "
                            "%2, so the glyphs or their places don't match and the other numbers "
                            "aren't the blend alone")
               .arg(failures)
               .arg(CLOSE));
    line(QStringLiteral("images in %1").arg(QDir::toNativeSeparators(QDir(dir).absolutePath())));
    return 0;
}

} // namespace cleartype

#else

#include <QtCore/QTextStream>

namespace cleartype {

int
text_reference(const QString&, const QString&)
{
    QTextStream(stderr) << "text reference: Windows only (it compares with Direct2D)" << Qt::endl;
    return 1;
}

} // namespace cleartype

#endif
