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
    // OpenSSL is only needed for its headers' absence: artwork_cache.cpp loads libcrypto at run time.
    let libraries: Vec<_> = ["dbus-1", "libpipewire-0.3", "libcurl"]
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
    // The C++ runtime goes into the library (other distributions may have an older one), its symbols
    // kept private so the game's or another mod's copy is never disturbed.
    build.cpp_link_stdlib(None);
    build.compile("radio_backend");
    let gcc = std::process::Command::new(std::env::var("CXX").unwrap_or_else(|_| "g++".into()))
        .arg("-print-file-name=libstdc++.a").output().expect("g++ for the C++ runtime");
    let archive = std::path::PathBuf::from(String::from_utf8_lossy(&gcc.stdout).trim());
    let dir = archive.parent().expect("libstdc++.a location");
    println!("cargo:rustc-link-search=native={}", dir.display());
    println!("cargo:rustc-link-lib=static=stdc++");
    println!("cargo:rustc-cdylib-link-arg=-Wl,--exclude-libs,ALL");
    for name in libraries {
        pkg_config::probe_library(name).expect("native dependency already checked");
    }
}
