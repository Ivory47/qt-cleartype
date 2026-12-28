//! What Rust programs call of the C++ side.

#[cxx_qt::bridge]
mod ffi {
    unsafe extern "C++" {
        include!("cxx-qt-lib/qstring.h");
        type QString = cxx_qt_lib::QString;

        include!("qt-cleartype/cleartype.h");
        /// Draws Qt Quick's text with this crate's backend (Windows only, nothing elsewhere).
        /// After the QGuiApplication is made, before the first window. Each window then needs
        /// `cleartype::follow_screen` (C++), else it uses the primary monitor's settings.
        #[namespace = "cleartype"]
        fn install();

        include!("qt-cleartype/reference.h");
        /// Draws the samples in the QML file `sample_qml` (a URL) with this crate and with
        /// Direct2D, and saves pictures and a report in `dir`. After [`install`]; 0 when it ran.
        #[namespace = "cleartype"]
        fn text_reference(dir: &QString, sample_qml: &QString) -> i32;
    }
}

pub use ffi::{install, text_reference};
