//! Linux build: the Win32 functions the shared code calls. On Linux, windows-sys declares them without linking them to
//! anything; these definitions (same symbol names, same signatures) are what those declarations bind to.
//!
//! The memory functions go to PengVIn's own Win32 layer, the same functions the .asi build was bound to by PengVIn's
//! loader, so memory behaves as it did there. They are looked up once through the game's own imports
//! (GetModuleHandleW / GetProcAddress, which PengVIn serves), and called with the Windows calling convention.
//! Reads of game memory go through PengVIn's mod host (guarded: a bad address fails instead of crashing).
#![allow(non_snake_case)]
use core::ffi::c_void;
use std::sync::OnceLock;
use windows_sys::Win32::Foundation::{BOOL, HANDLE, HMODULE};
use windows_sys::Win32::System::Memory::MEMORY_BASIC_INFORMATION;

type GetModuleHandleW = unsafe extern "win64" fn(*const u16) -> *mut c_void;
type GetProcAddress = unsafe extern "win64" fn(*mut c_void, *const u8) -> *mut c_void;

/// A function from the game's import table: its IAT slot's current value (what PengVIn bound it to), or 0.
pub fn import(name: &str) -> usize {
    let Some(host) = crate::linux::native::host() else { return 0 };
    let base = host.title_base();
    unsafe { find_import(base, name) }.unwrap_or(0)
}

/// Walks the mapped image's import directory for `name` (any DLL) and reads its IAT slot.
unsafe fn find_import(base: usize, name: &str) -> Option<usize> {
    let rd32 = |a: usize| core::ptr::read_unaligned(a as *const u32) as usize;
    if base == 0 || core::ptr::read_unaligned(base as *const u16) != 0x5a4d { return None; }
    let pe = base + rd32(base + 0x3c);
    if rd32(pe) != 0x4550 { return None; }
    let imp = rd32(pe + 24 + 112 + 8); // OptionalHeader64.DataDirectory[1] (imports)
    if imp == 0 { return None; }
    let mut d = base + imp;
    loop {
        let (oft, nm, ft) = (rd32(d), rd32(d + 12), rd32(d + 16));
        if nm == 0 { return None; }
        let names = base + if oft != 0 { oft } else { ft };
        let mut i = 0;
        loop {
            let e = core::ptr::read_unaligned((names + i * 8) as *const u64);
            if e == 0 { break; }
            if e >> 63 == 0 {
                let s = std::ffi::CStr::from_ptr((base + e as usize + 2) as *const core::ffi::c_char);
                if s.to_bytes() == name.as_bytes() {
                    return Some(core::ptr::read_unaligned((base + ft + i * 8) as *const u64) as usize);
                }
            }
            i += 1;
        }
        d += 20;
    }
}

/// A PengVIn Win32 function by name (kernel32), looked up once.
fn resolve(slot: &'static OnceLock<usize>, name: &'static str) -> usize {
    *slot.get_or_init(|| unsafe {
        let gmh = import("GetModuleHandleW");
        let gpa = import("GetProcAddress");
        let mut f = 0;
        if gmh != 0 && gpa != 0 {
            let gmh: GetModuleHandleW = std::mem::transmute(gmh);
            let gpa: GetProcAddress = std::mem::transmute(gpa);
            let k32: Vec<u16> = "kernel32.dll".encode_utf16().chain(Some(0)).collect();
            let h = gmh(k32.as_ptr());
            let c = std::ffi::CString::new(name).unwrap_or_default();
            f = gpa(h, c.as_ptr() as *const u8) as usize;
        }
        if f == 0 { f = import(name); }
        crate::log(&format!("win32: {name} -> {}", if f != 0 { format!("{f:#x} (PengVIn)") } else { "not found".into() }));
        f
    })
}

macro_rules! forward {
    ($slot:ident, $name:ident ( $($a:ident : $t:ty),* ) -> $r:ty, $fail:expr) => {
        static $slot: OnceLock<usize> = OnceLock::new();
        #[no_mangle]
        pub unsafe extern "system" fn $name($($a: $t),*) -> $r {
            let f = resolve(&$slot, stringify!($name));
            if f == 0 { return $fail; }
            let f: unsafe extern "win64" fn($($t),*) -> $r = std::mem::transmute(f);
            f($($a),*)
        }
    };
}

forward!(VA, VirtualAlloc(a: *const c_void, n: usize, kind: u32, prot: u32) -> *mut c_void, std::ptr::null_mut());
forward!(VF, VirtualFree(a: *mut c_void, n: usize, kind: u32) -> BOOL, 0);
forward!(VQ, VirtualQuery(a: *const c_void, out: *mut MEMORY_BASIC_INFORMATION, len: usize) -> usize, 0);
forward!(VP, VirtualProtect(a: *const c_void, n: usize, prot: u32, old: *mut u32) -> BOOL, 0);
forward!(GLE, GetLastError() -> u32, 0);
forward!(CH, CloseHandle(h: HANDLE) -> BOOL, 0);
// hook.rs owner(): which module another mod's hook points into, for the log
forward!(GMHE, GetModuleHandleExW(flags: u32, name: *const u16, out: *mut HMODULE) -> BOOL, 0);
forward!(GMFN, GetModuleFileNameW(m: HMODULE, buf: *mut u16, len: u32) -> u32, 0);

/// x86-64 keeps instruction fetch coherent with stores.
#[no_mangle]
pub unsafe extern "system" fn FlushInstructionCache(_p: HANDLE, _a: *const c_void, _n: usize) -> BOOL { 1 }

#[no_mangle]
pub unsafe extern "system" fn GetCurrentProcess() -> HANDLE { -1isize as HANDLE }

/// Guarded read of game memory (PengVIn's host): a bad address fails, it never faults.
#[no_mangle]
pub unsafe extern "system" fn ReadProcessMemory(_p: HANDLE, a: *const c_void, out: *mut c_void, n: usize, got: *mut usize) -> BOOL {
    let ok = match crate::linux::native::host() {
        Some(h) => h.memory().read(a as usize, std::slice::from_raw_parts_mut(out as *mut u8, n)),
        None => false,
    };
    if !got.is_null() { *got = if ok { n } else { 0 }; }
    ok as BOOL
}

fn epoch() -> std::time::Instant {
    static T0: OnceLock<std::time::Instant> = OnceLock::new();
    *T0.get_or_init(std::time::Instant::now)
}

/// Nanoseconds on the monotonic clock.
#[no_mangle]
pub unsafe extern "system" fn QueryPerformanceCounter(out: *mut i64) -> BOOL {
    if out.is_null() { return 0; }
    *out = epoch().elapsed().as_nanos() as i64;
    1
}

#[no_mangle]
pub unsafe extern "system" fn QueryPerformanceFrequency(out: *mut i64) -> BOOL {
    if out.is_null() { return 0; }
    *out = 1_000_000_000;
    1
}
