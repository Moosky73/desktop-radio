//! Linux build: no Windows audio device or ducking diagnostics.
pub struct Diag;
impl Diag {
    pub const fn new() -> Self { Self }
    pub fn tick(&mut self, _artists: &mut crate::artists::Artists) {}
}
