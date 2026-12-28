//! `text-reference DIR [SAMPLES.qml]`: this crate's text next to Windows' own (Direct2D), as
//! pictures and a report in DIR. Shows no window; needs a GPU.

use std::process::ExitCode;

use cxx_qt_lib::{QGuiApplication, QString, QUrl};

const SAMPLES: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/samples/TextSample.qml");

fn main() -> ExitCode {
    let mut args = std::env::args().skip(1);
    let Some(dir) = args.next() else {
        eprintln!("usage: text-reference DIR [SAMPLES.qml]");
        return ExitCode::from(2);
    };
    let samples = args.next().unwrap_or_else(|| SAMPLES.into());
    let _app = QGuiApplication::new();
    qt_cleartype::install();
    let url = QUrl::from_local_file(&QString::from(&samples)).to_string();
    match qt_cleartype::text_reference(&QString::from(&dir), &QString::from(&url)) {
        0 => ExitCode::SUCCESS,
        _ => ExitCode::FAILURE,
    }
}
