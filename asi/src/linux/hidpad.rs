//! Linux build: no HID reading. PengVIn's mod host reports every controller, a DualSense included (pad.rs).
pub struct Hid;
impl Hid {
    pub fn open() -> Result<Option<Hid>, String> { Ok(None) }
    pub fn poll(&mut self) -> Result<Option<u16>, ()> { Ok(None) }
}
