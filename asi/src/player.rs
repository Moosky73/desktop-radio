//! Desktop Radio: the music player, through the player engine (backend/, C++) running inside the mod. It takes the
//! place of the QBZ fork's Linux helper and does what that did, for any MPRIS player:
//! - the player's state and song (title, artists, album, cover), polled by the link thread (`Ctrl::poll`);
//! - commands from the link thread: "play" | "pause" | "next" | "previous", and "route_game" | "route_desktop":
//!   while routed, the player's own streams are turned down to -80 dB (not heard on the desktop) and recorded
//!   directly, raised back to their level; nothing is moved, so EasyEffects and other routing tools are left alone;
//! - the recorded sound, 48 kHz stereo f32, handed to beat.rs through an in-process ring (`take_audio`);
//! - Ctrl+Alt+M: the next player (Automatic, then each open player), remembered in player.txt.
//! If the game quits, the engine is shut down (lib.rs detach -> `shutdown`), which turns the player back up. After a
//! crash, the next start does that from its journal (data folder `routes`).
use crate::log;
use std::collections::VecDeque;
use std::ffi::{c_char, c_void, CString};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Mutex;

// ---- the engine's C interface (include/spotify_radio.h) ----

const ABI: u32 = 4;
const PLAY: u32 = 5;
const PAUSE: u32 = 6;
const NEXT: u32 = 1;
const PREVIOUS: u32 = 2;
const CYCLE_PLAYER: u32 = 4;
const ROUTE_GAME: u32 = 7;
const ROUTE_DESKTOP: u32 = 8;

#[repr(C)]
struct Output {
    context: *mut c_void,
    write: unsafe extern "C" fn(*mut c_void, *const f32, usize) -> usize,
    flush: unsafe extern "C" fn(*mut c_void),
}

#[repr(C)]
struct Info {
    size: u32,
    abi: u32,
    title: [c_char; 512],
    artist: [c_char; 512],
    status: [c_char; 256],
    captured_frames: u64,
    rendered_frames: u64,
    underruns: u64,
    overruns: u64,
    routed_streams: u32,
    playing: u32,
    artwork_revision: u64,
    player: [c_char; 128],
    notice: [c_char; 192],
    notice_revision: u32,
    reserved: u32,
    album: [c_char; 256],
    artists: [c_char; 512],
    running: u32,
    capturing: u32,
}

enum Runtime {}

extern "C" {
    fn spotify_radio_create_link(data_dir: *const c_char, output: *const Output, error: *mut c_char, size: u32) -> *mut Runtime;
    fn spotify_radio_command(runtime: *mut Runtime, command: u32) -> i32;
    fn spotify_radio_info(runtime: *mut Runtime, info: *mut Info) -> i32;
    fn spotify_radio_artwork(runtime: *mut Runtime, revision: u64, bytes: *mut u8, capacity: usize) -> usize;
    fn spotify_radio_destroy(runtime: *mut Runtime);
}

fn text(field: &[c_char]) -> String {
    let bytes: Vec<u8> = field.iter().take_while(|&&c| c != 0).map(|&c| c as u8).collect();
    String::from_utf8_lossy(&bytes).into_owned()
}

/// The engine, while it runs. Every call into it holds this lock, so `shutdown` never destroys it under a caller.
struct Engine(*mut Runtime);
unsafe impl Send for Engine {}
static ENGINE: Mutex<Option<Engine>> = Mutex::new(None);
static SHUT: AtomicBool = AtomicBool::new(false);

// ---- the recorded sound: written by the engine's PipeWire thread, read by beat.rs ----

/// Up to 1 s of interleaved stereo; older samples are dropped when the reader falls behind.
const RING_MAX: usize = 48_000 * 2;
static RING: Mutex<VecDeque<f32>> = Mutex::new(VecDeque::new());

unsafe extern "C" fn write_audio(_: *mut c_void, pcm: *const f32, count: usize) -> usize {
    if pcm.is_null() || count == 0 { return 0; }
    let samples = unsafe { std::slice::from_raw_parts(pcm, count) };
    if let Ok(mut r) = RING.lock() {
        r.extend(samples.iter().copied());
        let over = r.len().saturating_sub(RING_MAX);
        if over > 0 { r.drain(..over + over % 2); }
    }
    count
}

unsafe extern "C" fn flush_audio(_: *mut c_void) {
    if let Ok(mut r) = RING.lock() { r.clear(); }
}

static OUTPUT: Output = Output { context: std::ptr::null_mut(), write: write_audio, flush: flush_audio };
unsafe impl Sync for Output {}

/// The recorded sound since the last call (whole stereo frames), appended to `out`.
pub fn take_audio(out: &mut Vec<f32>) {
    if let Ok(mut r) = RING.lock() {
        let n = r.len() / 2 * 2;
        out.extend(r.drain(..n));
    }
}

/// The engine is running (its sound can come through the game).
pub fn running() -> bool { ENGINE.lock().map(|e| e.is_some()).unwrap_or(false) }

/// Start the engine (link thread start-up). Its data (player.txt, the route journal) goes in `data_dir`.
fn start(data_dir: &std::path::Path) {
    if SHUT.load(Ordering::SeqCst) { return; }
    let Ok(mut e) = ENGINE.lock() else { return };
    if e.is_some() { return; }
    let Ok(dir) = CString::new(data_dir.to_string_lossy().as_bytes()) else { return };
    let mut err = [0 as c_char; 256];
    let r = unsafe { spotify_radio_create_link(dir.as_ptr(), &OUTPUT, err.as_mut_ptr(), err.len() as u32) };
    if r.is_null() {
        log(&format!("player: the player engine did not start: {}", text(&err)));
    } else {
        *e = Some(Engine(r));
        log(&format!("player: engine started (data in {})", data_dir.display()));
    }
}

/// Stop the engine: the player's streams are turned back up. Called on the way out (link thread end, game exit).
pub fn shutdown() {
    SHUT.store(true, Ordering::SeqCst);
    let engine = ENGINE.lock().ok().and_then(|mut e| e.take());
    if let Some(Engine(r)) = engine {
        unsafe { spotify_radio_destroy(r) };
        log("player: engine stopped; the player is heard on the desktop again");
    }
    flush_audio_now();
}

fn flush_audio_now() { if let Ok(mut r) = RING.lock() { r.clear(); } }

fn command(c: u32) -> bool {
    let Ok(e) = ENGINE.lock() else { return false };
    let Some(Engine(r)) = e.as_ref() else { return false };
    unsafe { spotify_radio_command(*r, c) == 0 }
}

/// The cover's encoded image (PNG/JPEG/WebP) for `revision`, if the engine still has it.
pub fn artwork(revision: u64) -> Option<Vec<u8>> {
    let Ok(e) = ENGINE.lock() else { return None };
    let Some(Engine(r)) = e.as_ref() else { return None };
    let n = unsafe { spotify_radio_artwork(*r, revision, std::ptr::null_mut(), 0) };
    if n == 0 { return None; }
    let mut bytes = vec![0u8; n];
    (unsafe { spotify_radio_artwork(*r, revision, bytes.as_mut_ptr(), n) } == n).then_some(bytes)
}

/// Ctrl+Alt+M: the next player. Its name is shown when the engine has switched (`Ctrl::notice`).
pub fn cycle() -> bool { command(CYCLE_PLAYER) }

// ---- what the link thread sees (the QBZ fork's helper interface) ----

/// The player's state and song.
#[derive(Clone, Default, Debug, PartialEq)]
pub struct Meta {
    pub running: bool,
    pub playing: bool,
    pub status: String,
    pub title: String,
    pub artists: Vec<String>,
    pub album: String,
    /// the cover's revision (art.rs reads it from the engine); 0: none yet
    pub art: u64,
    /// the player's own name ("Helium", "QBZ", ...)
    pub player: String,
}

/// The link thread's handle on the engine.
pub struct Ctrl {
    meta: Option<Meta>,
    status: String,
    notice_revision: u32,
    notices: Vec<String>,
}

impl Ctrl {
    pub fn new() -> Self {
        let dir = crate::linux::native::data_dir().unwrap_or_else(crate::our_dir);
        let _ = std::fs::create_dir_all(&dir);
        start(&dir);
        Ctrl { meta: None, status: String::new(), notice_revision: 0, notices: Vec::new() }
    }

    /// The player's latest state (None: no engine, or no player followed yet).
    pub fn poll(&mut self) -> Option<&Meta> {
        let mut info: Info = unsafe { std::mem::zeroed() };
        info.size = std::mem::size_of::<Info>() as u32;
        info.abi = ABI;
        let ok = {
            let Ok(e) = ENGINE.lock() else { return None };
            match e.as_ref() {
                Some(Engine(r)) => unsafe { spotify_radio_info(*r, &mut info) },
                None => { self.meta = None; return None; }
            }
        };
        if ok == -2 { return self.meta.as_ref(); } // busy this instant: the last state
        if ok != 0 { self.meta = None; return None; }
        let status = text(&info.status);
        if status != self.status {
            if !status.is_empty() { log(&format!("player: {status}")); }
            self.status = status.clone();
        }
        if info.notice_revision != self.notice_revision {
            self.notice_revision = info.notice_revision;
            let n = text(&info.notice);
            if !n.is_empty() { log(&format!("player: {n}")); self.notices.push(n); }
        }
        let track_status = if info.running != 0 { if info.playing != 0 { "Playing" } else { "Paused" } } else { "" };
        self.meta = (info.running != 0).then(|| Meta {
            running: true,
            playing: info.playing != 0,
            status: track_status.into(),
            title: text(&info.title),
            artists: text(&info.artists).lines().map(str::trim).filter(|a| !a.is_empty()).map(String::from).collect(),
            album: text(&info.album),
            art: info.artwork_revision,
            player: text(&info.player),
        });
        self.meta.as_ref()
    }

    /// The engine is up (the "helper" is there).
    pub fn connected(&self) -> bool { running() }

    /// A message for the screen (the player switched with Ctrl+Alt+M, or a problem to fix), once each.
    pub fn take_notice(&mut self) -> Option<String> { if self.notices.is_empty() { None } else { Some(self.notices.remove(0)) } }

    /// Send a command; false = no engine.
    pub fn send(&mut self, cmd: &str) -> bool {
        let c = match cmd {
            "play" => PLAY,
            "pause" => PAUSE,
            "next" => NEXT,
            "previous" => PREVIOUS,
            "route_game" => ROUTE_GAME,
            "route_desktop" => ROUTE_DESKTOP,
            _ => { log(&format!("player: unknown command {cmd:?}")); return false; }
        };
        command(c)
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn info_layout_matches_the_header() {
        assert_eq!(std::mem::size_of::<super::Info>(), 2440); // sizeof(sr_info), include/spotify_radio.h
    }
}
