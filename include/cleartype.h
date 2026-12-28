#pragma once

#include "qt-cleartype/src/blend.cxxqt.h"

// What a program calls: `install` once, then `follow_screen` for each window.

#include <QtCore/QList>
#include <QtCore/QPointF>
#include <QtGui/QColor>
#include <QtGui/QRawFont>

class QQuickWindow;
class QScreen;

namespace cleartype {

/// Qt Quick draws text natively, through this crate's glyph node: selects the "cleartype"
/// scene graph backend. Call after the QGuiApplication is made, before the first window.
/// Windows only; elsewhere, and on platforms without GPU drawing (offscreen), Qt's own drawing
/// stays.
void
install();

/// What Windows has for the monitor `screen` shows on (the ClearType Tuner's gamma,
/// contrast, level and subpixel order); Windows' defaults elsewhere, or when it
/// can't say. A "flat" monitor gets level 0.
TextParams
text_params_for(QScreen* screen);

/// Draws `window`'s ClearType text with its monitor's settings, now and whenever it moves to
/// another monitor. Before the window first shows; nothing unless this backend draws.
void
follow_screen(QQuickWindow* window);

/// While `p` isn't null, every window's text uses it instead of its monitor's
/// (`text_reference`). GUI thread.
void
override_text_params(const TextParams* p);

/// One glyph node's text as it was drawn: each glyph's baseline origin in the scene (logical
/// pixels, after the node's own rounding to device pixels), and the opacity it was drawn with
/// (its items' and their parents').
struct DrawnGlyphs
{
    QRawFont font;
    QColor color;
    qreal opacity;
    QList<quint32> glyphs;
    QList<QPointF> origins;
};

/// While `to` isn't null, every glyph node adds what it draws there (`text_reference`).
/// GUI thread only: for a window grabbed offscreen, whose scene graph runs on the GUI thread.
void
record_text(QList<DrawnGlyphs>* to);

} // namespace cleartype
