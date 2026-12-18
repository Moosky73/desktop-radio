// SPDX-License-Identifier: GPL-3.0-or-later
// The player engine (backend/, C++): MPRIS, PipeWire capture, covers. Linked statically into the mod.
fn main() {
    for path in ["backend", "include", "shared"] {
        println!("cargo:rerun-if-changed={path}");
    }
    if std::env::var("CARGO_CFG_WINDOWS").is_ok() { return; }
    let mut build = cc::Build::new();
    build.cpp(true).std("c++20").pic(true)
        .include("backend").include("include").include("shared")
        .flag("-fvisibility=hidden").flag("-pthread")
        .warnings_into_errors(true);
    // Native dependencies after the static engine, so link order also works with toolchains that drop unused
    // dynamic libraries.
    let libraries: Vec<_> = ["dbus-1", "libpipewire-0.3", "libcurl", "libcrypto"]
        .into_iter().map(|name| {
            let library = pkg_config::Config::new().cargo_metadata(false)
                .probe(name).unwrap_or_else(|e| panic!("Desktop Radio needs {name}: {e}"));
            for path in library.include_paths {
                build.include(path);
            }
            name
        }).collect();
    for source in ["mpris", "pipewire_audio", "runtime", "personal", "artwork", "artwork_cache"] {
        build.file(format!("backend/{source}.cpp"));
    }
    build.compile("radio_backend");
    for name in libraries {
        pkg_config::probe_library(name).expect("native dependency already checked");
    }
}
