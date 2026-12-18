//! Linux build: the mod as a PengVIn native mod (a Linux library PengVIn's mod host loads; PengVIn no longer loads
//! Windows .asi/.dll mods). PengVIn calls `tick` on the game's script thread; on the first one the start-up thread is
//! made with the game's own CreateThread (PengVIn's), so it is a game thread, as under the .asi loader, and the
//! start-up runs from there as before. `shutdown` takes everything out, as DLL_PROCESS_DETACH did.
use pengvin_mod::{declare_mod, Host, LogLevel, NativeMod};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::OnceLock;

static HOST: OnceLock<Host> = OnceLock::new();

/// PengVIn's mod host (set when PengVIn loads the library, before anything else of ours runs).
pub fn host() -> Option<Host> { HOST.get().copied() }

/// PengVIn's data folder for the mod (mods/.pengvin/data/<id>): the player engine's choice and route journal.
pub fn data_dir() -> Option<std::path::PathBuf> {
    host().map(|h| std::path::PathBuf::from(h.data_dir())).filter(|p| !p.as_os_str().is_empty())
}

/// Messages for the screen, shown from the game's script thread (tick).
static TOASTS: std::sync::Mutex<Vec<String>> = std::sync::Mutex::new(Vec::new());
pub fn toast(msg: &str) { if let Ok(mut t) = TOASTS.lock() { if t.len() < 8 { t.push(msg.to_string()); } } }

/// The mod's folder (its package folder in PengVIn's mods folder): settings, the log, the loudness memory.
pub fn mod_dir() -> Option<std::path::PathBuf> {
    host().map(|h| std::path::PathBuf::from(h.mod_dir())).filter(|p| !p.as_os_str().is_empty())
}

struct ViRadio { started: AtomicBool }

// Windows virtual keys, as PengVIn reports keys
const VK_M: u8 = 0x4d;
const VK_L: u8 = 0x4c;
const VK_J: u8 = 0x4a;

type CreateThread = unsafe extern "win64" fn(usize, usize, unsafe extern "win64" fn(*mut core::ffi::c_void) -> u32,
                                             *mut core::ffi::c_void, u32, *mut u32) -> usize;

unsafe extern "win64" fn start_thread(_: *mut core::ffi::c_void) -> u32 { crate::main_thread_body() }

/// A thread made with the game's CreateThread (PengVIn's): a game thread, so game functions may be called on it, as
/// on every thread under the .asi loader. A thread from std::thread is a plain Linux thread, which must not call into
/// the game. Waited for by polling, as JoinHandle is.
pub struct GameThread { done: std::sync::Arc<AtomicBool> }

struct Start { f: fn(), done: std::sync::Arc<AtomicBool> }

unsafe extern "win64" fn game_thread_entry(p: *mut core::ffi::c_void) -> u32 {
    let start = Box::from_raw(p as *mut Start);
    let _ = std::panic::catch_unwind(start.f); // logged by the panic hook (lib.rs log_panics)
    start.done.store(true, Ordering::SeqCst);
    0
}

impl GameThread {
    pub fn spawn(f: fn()) -> Result<GameThread, String> {
        let ct = crate::linux::win32::import("CreateThread");
        if ct == 0 { return Err("the game's CreateThread was not found".into()); }
        let ct: CreateThread = unsafe { std::mem::transmute(ct) };
        let done = std::sync::Arc::new(AtomicBool::new(false));
        let p = Box::into_raw(Box::new(Start { f, done: done.clone() }));
        let h = unsafe { ct(0, 0, game_thread_entry, p as *mut core::ffi::c_void, 0, std::ptr::null_mut()) };
        if h == 0 {
            drop(unsafe { Box::from_raw(p) });
            return Err("CreateThread failed".into());
        }
        Ok(GameThread { done })
    }
    pub fn is_finished(&self) -> bool { self.done.load(Ordering::SeqCst) }
    pub fn join(self) -> Result<(), ()> {
        while !self.is_finished() { std::thread::sleep(std::time::Duration::from_millis(10)); }
        Ok(())
    }
}

impl NativeMod for ViRadio {
    const HAS_KEY_LISTENER: bool = true;

    fn init(host: Host) -> Result<Self, String> {
        let _ = HOST.set(host);
        host.log(LogLevel::Info, &format!("Desktop Radio {} loaded; settings in {}", env!("CARGO_PKG_VERSION"), host.mod_dir()));
        Ok(Self { started: AtomicBool::new(false) })
    }

    fn tick(&self, _frame: u32, _dt: f64, _player_ready: bool) {
        if let Some(h) = host() {
            if let Ok(mut t) = TOASTS.try_lock() {
                for m in t.drain(..) { h.toast(&format!("Desktop Radio: {m}"), 4000); }
            }
        }
        if self.started.swap(true, Ordering::SeqCst) { return; }
        if crate::RUNNING.swap(true, Ordering::SeqCst) { return; }
        let ct = crate::linux::win32::import("CreateThread");
        if ct == 0 {
            crate::log("start-up: the game's CreateThread was not found; nothing started");
            crate::RUNNING.store(false, Ordering::SeqCst);
            return;
        }
        let ct: CreateThread = unsafe { std::mem::transmute(ct) };
        let h = unsafe { ct(0, 0, start_thread, std::ptr::null_mut(), 0, std::ptr::null_mut()) };
        if h == 0 {
            crate::log("start-up: CreateThread failed; nothing started");
            crate::RUNNING.store(false, Ordering::SeqCst);
        }
    }

    /// Ctrl+Alt+M: the next music player. Ctrl+Shift+L / Ctrl+Shift+J: next / previous song while the station plays
    /// (like the controller skip). These chords are kept from the game.
    fn on_key(&self, vk: u8, down: bool, repeats: u16, modifiers: u8) -> bool {
        use pengvin_mod::input::{MOD_ALT, MOD_CTRL, MOD_SHIFT};
        let mods = modifiers & (MOD_CTRL | MOD_ALT | MOD_SHIFT);
        if mods == MOD_CTRL | MOD_SHIFT && (vk == VK_L || vk == VK_J) {
            if down && repeats == 0 {
                crate::pad::press(if vk == VK_L { crate::pad::Skip::Next } else { crate::pad::Skip::Previous });
            }
            return true;
        }
        if vk != VK_M || mods != MOD_CTRL | MOD_ALT { return false; }
        if down && repeats == 0 {
            crate::log("player: Ctrl+Alt+M");
            if !crate::player::cycle() { toast("the player engine is not running"); }
        }
        true
    }

    fn shutdown(&self) {
        crate::player::shutdown(); // the player back on the desktop first
        crate::detach();
    }
}

declare_mod!(ViRadio);
