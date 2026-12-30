//! Compiles the cxx-qt bridges, the C++ backend and (on Windows) the shaders, which go into the
//! program as Qt resources. Qt is found through `QMAKE`.

use std::path::{Path, PathBuf};

use cxx_qt_build::CxxQtBuilder;

/// The Qt version this crate's use of Qt's private API was checked against: copies of Qt
/// Quick's glyph node, material and atlas, and Qt's DirectWrite engine's rendering mode. Private
/// classes change between Qt versions without notice.
const TESTED_QT: &str = "6.12.0";
/// The Qt modules whose private headers the C++ parts reach.
const PRIVATE_MODULES: &[&str] = &["QtCore", "QtGui", "QtQml", "QtQuick"];
/// The system libraries they call into on Windows: DirectWrite's settings, and what
/// `text_reference` draws with.
const WINDOWS_LIBS: &[&str] = &["d2d1", "dwrite", "d3d11", "user32"];
const SHADERS: &[&str] = &["src/shaders/glyph.vert", "src/shaders/cleartype.frag"];
/// Where they go in the resources (internal.h loads them from there).
const SHADER_PREFIX: &str = "/qt-cleartype/shaders";
/// The resource file's name also names Qt's function that registers it, so it must be unlike
/// any other's in the program (cxx-qt-build's own are all `resources_N`).
const QRC_FILE: &str = "qt_cleartype_shaders.qrc";
/// The shading languages Qt's own built-in shaders come in (Qt Quick's CMake), so every
/// graphics API Qt might pick on Windows finds its variant.
const QSB_TARGETS: &[&str] = &["--glsl", "100es,120,150", "--hlsl", "50", "--msl", "12"];
/// Vertex shaders also get the "batchable" variant: Qt Quick's renderer asks for it when it
/// merges nodes into one draw.
const QSB_VERTEX: &str = "-b";

fn main() {
    check_qt_version();
    println!("cargo::rerun-if-changed=build.rs");
    println!("cargo::rerun-if-changed=src/internal.h");
    println!("cargo::rerun-if-changed=src/backend.json");
    let env = |name: &str| std::env::var(name).unwrap_or_default();
    let windows = env("CARGO_CFG_TARGET_OS") == "windows";
    let msvc = env("CARGO_CFG_TARGET_ENV") == "msvc";
    let private = private_includes();
    let mut builder = CxxQtBuilder::new()
        .crate_include_root(Some("include".into()))
        .qt_module("Quick")
        .files(["src/blend.rs", "src/api.rs"])
        // moc'd for its plugin metadata
        .cpp_file("src/backend.h")
        .cpp_files([
            "src/atlas.cpp",
            "src/material.cpp",
            "src/glyph_node.cpp",
            "src/backend.cpp",
            "src/reference.cpp",
        ]);
    // SAFETY: only adds include folders and the sources' encoding; cxx-qt-build's own flags stay
    builder = unsafe {
        builder.cc_builder(|cc| {
            for dir in &private {
                cc.include(dir);
            }
            if msvc {
                cc.flag("/utf-8");
            }
        })
    };
    if windows {
        builder = builder.qrc(shader_resources());
        for lib in WINDOWS_LIBS {
            println!("cargo::rustc-link-lib={lib}");
        }
    }
    builder.build().reexport_dependency("cxx-qt").export();
}

/// Refuses another Qt with a message rather than building something that may misdraw text.
fn check_qt_version() {
    let found = query("QT_VERSION");
    assert!(
        found == TESTED_QT,
        "Qt {found}, but qt-cleartype uses Qt's private API checked against Qt {TESTED_QT} only. \
         Compare its src/*.cpp with the Qt sources they follow (README.md), set TESTED_QT in \
         build.rs and run `cargo test` with QT_CLEARTYPE_TEST_GPU=1 on Windows."
    );
}

/// One of qmake's answers about this Qt (`qmake -query`).
fn query(what: &str) -> String {
    let qmake = std::env::var("QMAKE").unwrap_or_else(|_| "qmake6".into());
    println!("cargo::rerun-if-env-changed=QMAKE");
    let out = std::process::Command::new(&qmake)
        .args(["-query", what])
        .output()
        .unwrap_or_else(|e| {
            panic!("can't run {qmake} -query {what}: {e}; set QMAKE to Qt's qmake")
        });
    String::from_utf8_lossy(&out.stdout).trim().to_string()
}

/// Qt's private header folders (`<headers>/QtQuick/6.12.0` and `.../QtQuick` below it):
/// cxx-qt-build adds only the public ones.
fn private_includes() -> Vec<PathBuf> {
    let headers = PathBuf::from(query("QT_INSTALL_HEADERS"));
    let version = query("QT_VERSION");
    let mut dirs = Vec::new();
    for module in PRIVATE_MODULES {
        let dir = headers.join(module).join(&version);
        assert!(
            dir.is_dir(),
            "Qt's private headers are missing: no {} (install them with Qt)",
            dir.display()
        );
        dirs.push(dir.join(module));
        dirs.push(dir);
    }
    dirs
}

/// Compiles the shaders with Qt's qsb (Qt Shader Tools) into OUT_DIR, and writes the resource
/// file that lists them.
fn shader_resources() -> PathBuf {
    let out = PathBuf::from(std::env::var("OUT_DIR").expect("cargo sets OUT_DIR"));
    let qsb = PathBuf::from(query("QT_HOST_BINS")).join("qsb.exe");
    assert!(
        qsb.is_file(),
        "no {}: install Qt Shader Tools",
        qsb.display()
    );
    let mut qrc = format!("<RCC>\n  <qresource prefix=\"{SHADER_PREFIX}\">\n");
    for src in SHADERS {
        let name = compile_shader(&qsb, Path::new(src), &out);
        // paths in a resource file are relative to it
        qrc += &format!("    <file>{name}</file>\n");
    }
    qrc += "  </qresource>\n</RCC>\n";
    let file = out.join(QRC_FILE);
    std::fs::write(&file, qrc).unwrap_or_else(|e| panic!("can't write {}: {e}", file.display()));
    // watched like the shaders in it; what it lists changes only with this script
    date_like(&file, Path::new("build.rs"));
    file
}

/// Compiles one shader into `out`; the file's name there.
fn compile_shader(qsb: &Path, src: &Path, out: &Path) -> String {
    println!("cargo::rerun-if-changed={}", src.display());
    let name = format!("{}.qsb", src.file_name().expect("a file").to_string_lossy());
    let to = out.join(&name);
    let mut command = std::process::Command::new(qsb);
    if src.extension().is_some_and(|e| e == "vert") {
        command.arg(QSB_VERTEX);
    }
    let status = command
        .args(QSB_TARGETS)
        .arg("-o")
        .arg(&to)
        .arg(src)
        .status()
        .unwrap_or_else(|e| panic!("can't run {}: {e}", qsb.display()));
    assert!(status.success(), "qsb failed on {}", src.display());
    date_like(&to, src);
    name
}

/// Gives `made`, a file this script made from `src`, `src`'s date. cxx-qt-build has Cargo watch
/// every resource, and one dated after the script started counts as changed: each `cargo`
/// command would build the crate again. `src` is watched itself.
fn date_like(made: &Path, src: &Path) {
    let date = std::fs::metadata(src).and_then(|m| m.modified());
    let set = date.and_then(|d| {
        let f = std::fs::OpenOptions::new().write(true).open(made)?;
        f.set_modified(d)
    });
    set.unwrap_or_else(|e| panic!("can't date {} like {}: {e}", made.display(), src.display()));
}
