//! The song's album cover as the wheel icon (`album_art = true` in desktop_radio.toml; on by default).
//! Desktop Radio: the player engine fetches the cover the player names (MPRIS mpris:artUrl: a web address or a
//! local file); here it is decoded (PNG, JPEG or WebP), cropped to the middle square and scaled to 256x256 RGBA.
//! A song with no cover shows the station's own icon.
use crate::log;
use std::time::{Duration, Instant};

/// A cover that could not be read is tried again this often while its song plays.
const RETRY: Duration = Duration::from_secs(2);

pub struct Art {
    on: bool,
    revision: u64,        // the engine's cover the wheel shows (or is about to)
    shown: Option<u64>,   // hash of its pixels
    retry_at: Option<Instant>,
    last_err: String,
}

impl Art {
    pub fn new(on: bool) -> Self {
        if on { log("art: album_art = true: the wheel icon shows the song's album cover"); }
        Art { on, revision: 0, shown: None, retry_at: None, last_err: String::new() }
    }

    /// A read is due now (the link loop wakes up for it).
    pub fn due(&self) -> bool { self.on && self.retry_at.is_some_and(|t| Instant::now() >= t) }

    /// Each link tick with the engine's cover revision for the song.
    pub fn tick(&mut self, revision: u64, _key: &str) {
        if !self.on { return; }
        let same = self.revision == revision;
        if same && self.retry_at.map_or(true, |t| Instant::now() < t)
            && (self.shown.is_none() || crate::icon::art_target() == self.shown) { return; }
        self.revision = revision;
        self.retry_at = None;
        let Some(bytes) = crate::player::artwork(revision) else {
            // no cover for this song (or not fetched yet: a new revision comes when it is)
            self.shown = None;
            if crate::icon::art_target().is_some() { crate::icon::show_art(None); }
            return;
        };
        match square(&bytes) {
            Ok(px) => {
                let h = hash(&px);
                self.shown = Some(h);
                if crate::icon::art_target() != Some(h) { crate::icon::show_art(Some((h, px))); }
            }
            Err(e) => self.failed(e),
        }
    }

    fn failed(&mut self, e: String) {
        if e != self.last_err { log(&format!("art: cover not read: {e}")); self.last_err = e; }
        self.retry_at = Some(Instant::now() + RETRY);
    }
}

/// The middle square of the image, scaled to the icon's 256x256, straight RGBA8.
fn square(bytes: &[u8]) -> Result<Vec<u8>, String> {
    let img = image::load_from_memory(bytes).map_err(|e| format!("{} bytes: {e}", bytes.len()))?;
    let (w, h) = (img.width(), img.height());
    if w == 0 || h == 0 { return Err("empty image".into()); }
    let side = w.min(h);
    let img = img.crop_imm((w - side) / 2, (h - side) / 2, side, side)
        .resize_exact(crate::icon::W as u32, crate::icon::H as u32, image::imageops::FilterType::Triangle);
    Ok(img.to_rgba8().into_raw())
}

/// The station's built-in icon: Desktop Radio's, 256x256 straight RGBA8 (assets/icon_rgba.bin, made with tools/make_icon.py).
pub(crate) fn builtin_icon() -> Vec<u8> { include_bytes!("../../assets/icon_rgba.bin").to_vec() }

fn hash(px: &[u8]) -> u64 {
    // FNV-1a over every 4th pixel: enough to tell covers apart
    let mut h: u64 = 0xcbf29ce484222325;
    for c in px.chunks_exact(16) { for &b in &c[..3] { h = (h ^ b as u64).wrapping_mul(0x100000001b3); } }
    h
}
