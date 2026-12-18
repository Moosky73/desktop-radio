//! Linux build (PengVIn's native mod host): no self-update. The library is built from source and installed by hand
//! (it would need a Linux release asset, which upstream does not publish).
pub fn on_boot() -> bool { true }
pub fn on_unsupported() {}
pub fn on_start() -> bool { true }
pub fn launch() { crate::log("update: off in the Linux build (installed by hand)"); }
pub fn start() {}
pub fn stop() -> bool { true }
