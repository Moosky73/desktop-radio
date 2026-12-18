//! Linux build: local files are not measured from the file (Media Foundation is Windows-only); loud.rs measures each
//! song while it plays, as it did under PengVIn's .asi loader (where Media Foundation was not there either).
use std::collections::HashSet;
pub fn start(_known: HashSet<String>) {}
pub fn want(_key: &str) {}
pub fn take_done() -> Vec<(String, f64, f64)> { Vec::new() }
pub fn stop() -> bool { true }
