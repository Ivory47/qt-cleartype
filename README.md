# qt-cleartype

ClearType text for Qt Quick on Windows that looks like Windows' own. Made for the file explorer
Lume and split out of it. A Rust crate (cxx-qt) around a C++ Qt Quick scene graph backend.

Qt Quick's native text takes DirectWrite's glyphs but blends them without the contrast and gamma
correction Windows applies, so light text on dark comes out thin with coloured edges. This crate:

- corrects the coverage as DirectWrite does, by the text's colour (within 2/255 of Direct2D);
- uses each monitor's own settings (what the ClearType Tuner writes: gamma, contrast, level,
  subpixel order), and follows a window to another monitor;
- keeps every glyph exactly its size on the pixel grid, also at 125 % or 150 %, where Qt
  stretches some by a pixel.

Elsewhere than on Windows, and where Qt doesn't draw with the GPU, Qt's own drawing stays.

## Use
```toml
[dependencies]
qt-cleartype = { git = "ssh://git@github.com/Ivory47/qt-cleartype.git", rev = "<commit>" }
```
After the `QGuiApplication` is made and before the first window, call `qt_cleartype::install()`, or in C++:
```cpp
#include "qt-cleartype/cleartype.h"

cleartype::install();
cleartype::follow_screen(window); // each QQuickWindow, before it shows
```
Your crate's `build.rs` must use `cxx-qt-build`, which finds the headers by itself. Without
`follow_screen` a window uses the primary monitor's settings.

Not drawn: outlined, raised and sunken text (it comes out plain). Greyscale (ClearType turned off)
is a little softer than Windows', which rasterises it separately.

## Build and test
Needs Qt **6.12.0** with its private headers and Qt Shader Tools (`qsb`), and `QMAKE` set to its
qmake. To run anything, also put Qt's `bin` on `PATH` and set `QT_PLUGIN_PATH` and `QML_IMPORT_PATH`.

- `cargo test`: the blend maths. With `QT_CLEARTYPE_TEST_GPU=1` also the comparison with Direct2D at
  four scales (Windows, a real GPU; shows no window).
- `cargo run --bin text-reference -- DIR`: that comparison as pictures and a report.

**Another Qt version:** this uses Qt's private API, so `build.rs` refuses any version but the one it was
checked with. Compare the sources with Qt's (`qsgdefaultglyphnode*.cpp`, `qsgrhitextureglyphcache.cpp`,
`textmask.vert`, `qwindowsfontenginedirectwrite.cpp`), change `TESTED_QT`, run the comparison.

## Parts
| File | What |
|---|---|
| `include/` | what programs call: `cleartype.h`, `reference.h` |
| `src/backend.cpp` | the scene graph backend and the settings per monitor |
| `src/glyph_node.cpp`, `material.cpp`, `atlas.cpp` | one run of glyphs, its material, the glyph texture |
| `src/shaders/` | the correction per pixel; the glyphs' places |
| `src/blend.rs` | the correction's maths, tested; keep `cleartype.frag` in step |
| `src/reference.cpp`, `samples/` | the comparison with Direct2D |

GPL-3.0-or-later; see `THIRD-PARTY.md` for the parts from Qt and Windows Terminal.
