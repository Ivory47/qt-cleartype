#pragma once

#include <QtCore/QString>

namespace cleartype {

/// Draws the text samples of `sample_qml` with this crate's glyph node, then the same glyphs at
/// the same places with Direct2D, as Windows draws text; saves both as PNGs in `dir` with a
/// report (report.txt, report.json) of how far apart they are. What the samples must have:
/// `samples/TextSample.qml`. Windows only (elsewhere it says so). Needs the QGuiApplication and
/// `install`. The exit code: 0 when it ran, 1 when it couldn't.
int
text_reference(const QString& dir, const QString& sample_qml);

} // namespace cleartype
