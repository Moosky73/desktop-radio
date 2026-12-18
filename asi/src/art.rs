//! The song's album cover as the wheel icon (`album_art = true` in vi_radio.toml; off by default).
//! QBZ fork: the Linux helper fetches QBZ's cover (MPRIS mpris:artUrl), crops it to the middle square, scales it to
//! 256x256 RGBA and writes it to a file; qbz.rs hands us its path on Wine's Z: drive. A song with no cover shows the
//! station's own icon. (Windows' image decoders, which the Spotify build used, are not in Wine.)
use crate::log;
use std::time::{Duration, Instant};

/// A cover that could not be read is tried again this often while its song plays.
const RETRY: Duration = Duration::from_secs(2);

pub struct Art {
    on: bool,
    path: Option<String>, // the cover file the wheel shows (or is about to)
    shown: Option<u64>,   // hash of its pixels
    retry_at: Option<Instant>,
    last_err: String,
}

impl Art {
    pub fn new(on: bool) -> Self {
        if on { log("art: album_art = true: the wheel icon shows the song's album cover"); }
        Art { on, path: None, shown: None, retry_at: None, last_err: String::new() }
    }

    /// A read is due now (the link loop wakes up for it).
    pub fn due(&self) -> bool { self.on && self.retry_at.is_some_and(|t| Instant::now() >= t) }

    /// Each link tick with the song's cover file (None: the song has none).
    pub fn tick(&mut self, path: Option<&str>, _key: &str) {
        if !self.on { return; }
        let same = self.path.as_deref() == path;
        if same && self.retry_at.map_or(true, |t| Instant::now() < t)
            && (self.shown.is_none() || crate::icon::art_target() == self.shown) { return; }
        self.path = path.map(String::from);
        self.retry_at = None;
        let Some(p) = path else {
            self.shown = None;
            if crate::icon::art_target().is_some() { crate::icon::show_art(None); }
            return;
        };
        match std::fs::read(p) {
            Ok(px) if px.len() == crate::icon::PIXELS => {
                let h = hash(&px);
                self.shown = Some(h);
                if crate::icon::art_target() != Some(h) { crate::icon::show_art(Some((h, px))); }
            }
            Ok(px) => self.failed(format!("{p}: {} bytes, want {}", px.len(), crate::icon::PIXELS)),
            Err(e) => self.failed(format!("{p}: {e}")),
        }
    }

    fn failed(&mut self, e: String) {
        if e != self.last_err { log(&format!("art: cover not read: {e}")); self.last_err = e; }
        self.retry_at = Some(Instant::now() + RETRY);
    }
}

/// The station's built-in icon: QBZ's, 256x256 straight RGBA8 (assets/icon_rgba.bin, made with tools/make_icon.py).
pub(crate) fn builtin_icon() -> Vec<u8> { include_bytes!("../../assets/icon_rgba.bin").to_vec() }

fn hash(px: &[u8]) -> u64 {
    // FNV-1a over every 4th pixel: enough to tell covers apart
    let mut h: u64 = 0xcbf29ce484222325;
    for c in px.chunks_exact(16) { for &b in &c[..3] { h = (h ^ b as u64).wrapping_mul(0x100000001b3); } }
    h
}
