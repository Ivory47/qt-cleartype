//! ClearType text for Qt Quick on Windows, drawn as DirectWrite draws it, with each monitor's
//! own settings. The drawing is C++ (a Qt Quick scene graph backend); see README.md for how it
//! works and how a program uses it, from C++ (`qt-cleartype/cleartype.h`) or from Rust.

mod api;
mod blend;

pub use api::{install, text_reference};
pub use blend::TextParams;
