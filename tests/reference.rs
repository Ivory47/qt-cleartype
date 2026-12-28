//! This crate's text against Windows' own: runs `text-reference` and checks its report. Windows
//! only, and opt-in (`QT_CLEARTYPE_TEST_GPU=1`), as it needs a real GPU. It shows no window.
#![cfg(windows)]

use std::process::Command;

use serde_json::Value;

const OPT_IN: &str = "QT_CLEARTYPE_TEST_GPU";
/// Per channel, of 255: this close to Direct2D counts as the same (rounding).
const CLOSE: u64 = 2;
/// The samples' half-transparent cards (TextSample.qml).
const FADED: &str = "faded";
/// Greyscale has no colour (a spread of a percent is rounding).
const GREY_SPREAD: u64 = 1;

/// The report of one run, at `scale` (`QT_SCALE_FACTOR`) if given.
fn reference(scale: Option<&str>) -> Value {
    let dir = tempfile::tempdir().unwrap();
    let mut c = Command::new(env!("CARGO_BIN_EXE_text-reference"));
    c.arg(dir.path())
        .env_remove("QT_QPA_PLATFORM")
        .env_remove("QT_SCALE_FACTOR");
    if let Some(s) = scale {
        c.env("QT_SCALE_FACTOR", s);
    }
    let out = c.output().unwrap();
    assert!(
        out.status.success(),
        "text-reference failed: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let json = std::fs::read(dir.path().join("report.json")).unwrap();
    serde_json::from_slice(&json).unwrap()
}

fn num(v: &Value, path: &[&str]) -> u64 {
    path.iter()
        .fold(v, |v, k| &v[*k])
        .as_u64()
        .unwrap_or_else(|| panic!("no {path:?} in {v}"))
}

/// Every card: the same glyphs as Direct2D's, Windows' blend in either subpixel order within
/// [`CLOSE`], greyscale without colour. Greyscale's shapes aren't checked: Windows rasterises
/// greyscale itself.
fn check(report: &Value, what: &str) {
    let cards = report["cards"].as_array().unwrap();
    assert!(!cards.is_empty(), "{what}: no cards");
    for c in cards {
        let name = format!("{what} {} {}", c["theme"], c["card"]);
        // half-transparent text is rounded once more, differently in the two
        let faded = c["card"].as_str().is_some_and(|c| c.starts_with(FADED));
        let glyphs = if faded { CLOSE } else { 0 };
        assert!(
            num(c, &["glyphs"]) <= glyphs,
            "{name}: other glyphs than Direct2D: {c}"
        );
        for (image, field, most) in [
            ("windows", "max", CLOSE),
            ("swapped", "max", CLOSE),
            ("flat", "spreadMax", GREY_SPREAD),
        ] {
            assert!(num(c, &[image, field]) <= most, "{name}: {}", c[image]);
        }
    }
}

/// One test per scale, so they run at the same time.
fn run(scale: Option<&str>) {
    if std::env::var_os(OPT_IN).is_none() {
        eprintln!("{OPT_IN} not set; skipped");
        return;
    }
    check(&reference(scale), scale.unwrap_or("screen's scale"));
}

#[test]
fn as_windows_draws_it_at_the_screens_scale() {
    run(None);
}

#[test]
fn as_windows_draws_it_at_125_percent() {
    run(Some("1.25"));
}

#[test]
fn as_windows_draws_it_at_150_percent() {
    run(Some("1.5"));
}

#[test]
fn as_windows_draws_it_at_200_percent() {
    run(Some("2"));
}
