//! PengVIn build only (`--features pengvin`): PengVIn loads a mod only when every function it imports is one PengVIn
//! provides (its census gate). Rust's standard library and the windows crate import some it does not have: file reads
//! and writes through ntdll, sockets through the WSA calls, the hash-map seed, the thread stack guarantee, and calls
//! of code this fork never runs (processes, pipes, links, WinRT).
//!
//! Each of those is defined here as its `__imp_` pointer. The linker takes these before the import libraries, so the
//! DLL imports none of them: the ones in use are done with calls PengVIn has (ReadFile, WriteFile, send, recv,
//! socket), the rest fail the way Windows does when a call is unavailable.
#![allow(non_upper_case_globals, clippy::missing_safety_doc)]
use core::ffi::c_void;
use windows_sys::Win32::Foundation::{GetLastError, SetLastError};
use windows_sys::Win32::Networking::WinSock::{recv, send, socket, SOCKET, SOCKET_ERROR};
use windows_sys::Win32::Storage::FileSystem::{ReadFile, SetFilePointerEx, WriteFile, FILE_BEGIN};
use windows_sys::Win32::System::Performance::QueryPerformanceCounter;

type P = *mut c_void;
const ERROR_CALL_NOT_IMPLEMENTED: u32 = 120;
const ERROR_HANDLE_EOF: u32 = 38;
const ERROR_BROKEN_PIPE: u32 = 109;
const STATUS_UNSUCCESSFUL: i32 = 0xC000_0001u32 as i32;
const STATUS_NOT_IMPLEMENTED: i32 = 0xC000_0002u32 as i32;
const STATUS_END_OF_FILE: i32 = 0xC000_0011u32 as i32;
const STATUS_PIPE_BROKEN: i32 = 0xC000_014Bu32 as i32;
const E_NOTIMPL: i32 = 0x8000_4001u32 as i32;

/// Exports `$f` under the import's own name and a pointer to it as `__imp_<name>`: code that calls the import either
/// way lands here, and the linker never pulls in the import library's entry for it.
macro_rules! imp {
    ($($name:ident = $f:ident : $t:ty;)*) => { $(
        #[allow(non_snake_case)]
        mod $name {
            #[allow(unused_imports)]
            use super::*;
            #[export_name = concat!("__imp_", stringify!($name))]
            #[used]
            pub static POINTER: $t = super::$f;
        }
    )* };
}

unsafe fn unavailable() { SetLastError(ERROR_CALL_NOT_IMPLEMENTED); }

// ---- in use: file reads and writes (std::fs::File goes through NtReadFile / NtWriteFile) ----

#[repr(C)]
pub struct IoStatus { status: isize, info: usize }

unsafe fn seek_to(h: P, off: *const i64) -> bool {
    // a negative offset is one of the "use the file pointer" markers
    off.is_null() || *off < 0 || SetFilePointerEx(h, *off, core::ptr::null_mut(), FILE_BEGIN) != 0
}

unsafe fn io_done(iosb: *mut IoStatus, status: i32, n: u32) -> i32 {
    if !iosb.is_null() { (*iosb).status = status as isize; (*iosb).info = n as usize; }
    status
}

unsafe fn io_failed(iosb: *mut IoStatus) -> i32 {
    match GetLastError() {
        ERROR_HANDLE_EOF => io_done(iosb, STATUS_END_OF_FILE, 0),
        ERROR_BROKEN_PIPE => io_done(iosb, STATUS_PIPE_BROKEN, 0),
        _ => io_done(iosb, STATUS_UNSUCCESSFUL, 0), // RtlNtStatusToDosError gives back GetLastError
    }
}

pub type NtIo = unsafe extern "system" fn(P, P, P, P, *mut IoStatus, P, u32, *const i64, P) -> i32;

#[export_name = "NtReadFile"]
unsafe extern "system" fn nt_read_file(h: P, _: P, _: P, _: P, iosb: *mut IoStatus, buf: P, len: u32, off: *const i64, _: P) -> i32 {
    if !seek_to(h, off) { return io_failed(iosb); }
    let mut n = 0u32;
    if ReadFile(h, buf as *mut u8, len, &mut n, core::ptr::null_mut()) == 0 { return io_failed(iosb); }
    io_done(iosb, 0, n)
}

#[export_name = "NtWriteFile"]
unsafe extern "system" fn nt_write_file(h: P, _: P, _: P, _: P, iosb: *mut IoStatus, buf: P, len: u32, off: *const i64, _: P) -> i32 {
    if !seek_to(h, off) { return io_failed(iosb); }
    let mut n = 0u32;
    if WriteFile(h, buf as *const u8, len, &mut n, core::ptr::null_mut()) == 0 { return io_failed(iosb); }
    io_done(iosb, 0, n)
}

#[export_name = "RtlNtStatusToDosError"]
unsafe extern "system" fn rtl_status_to_dos(status: i32) -> u32 {
    match status {
        STATUS_UNSUCCESSFUL => GetLastError(),
        STATUS_NOT_IMPLEMENTED => ERROR_CALL_NOT_IMPLEMENTED,
        STATUS_END_OF_FILE => ERROR_HANDLE_EOF,
        STATUS_PIPE_BROKEN => ERROR_BROKEN_PIPE,
        _ => 31, // ERROR_GEN_FAILURE
    }
}

imp! {
    NtReadFile = nt_read_file: NtIo;
    NtWriteFile = nt_write_file: NtIo;
    RtlNtStatusToDosError = rtl_status_to_dos: unsafe extern "system" fn(i32) -> u32;
}

// ---- in use: sockets (std::net makes its sockets with WSASocketW; vectored I/O goes through WSASend / WSARecv) ----

#[repr(C)]
pub struct WsaBuf { len: u32, buf: *mut u8 }

#[export_name = "WSASocketW"]
unsafe extern "system" fn wsa_socket(af: i32, ty: i32, proto: i32, _: P, _: u32, _: u32) -> SOCKET { socket(af, ty, proto) }

#[export_name = "WSASend"]
unsafe extern "system" fn wsa_send(s: SOCKET, bufs: *const WsaBuf, n: u32, sent: *mut u32, flags: u32, _: P, _: P) -> i32 {
    let mut total = 0u32;
    for i in 0..n as usize {
        let b = &*bufs.add(i);
        if b.len == 0 { continue; }
        let r = send(s, b.buf, b.len as i32, flags as i32);
        if r < 0 { if total > 0 { break; } return SOCKET_ERROR; }
        total += r as u32;
        if (r as u32) < b.len { break; }
    }
    if !sent.is_null() { *sent = total; }
    0
}

#[export_name = "WSARecv"]
unsafe extern "system" fn wsa_recv(s: SOCKET, bufs: *const WsaBuf, n: u32, got: *mut u32, flags: *mut u32, _: P, _: P) -> i32 {
    let Some(b) = (0..n as usize).map(|i| &*bufs.add(i)).find(|b| b.len > 0) else {
        if !got.is_null() { *got = 0; }
        return 0;
    };
    let r = recv(s, b.buf, b.len as i32, if flags.is_null() { 0 } else { *flags as i32 });
    if r < 0 { return SOCKET_ERROR; }
    if !got.is_null() { *got = r as u32; }
    if !flags.is_null() { *flags = 0; }
    0
}

#[export_name = "WSADuplicateSocketW"]
unsafe extern "system" fn wsa_duplicate(_: SOCKET, _: u32, _: P) -> i32 { unavailable(); SOCKET_ERROR }
#[export_name = "GetHostNameW"]
unsafe extern "system" fn host_name(_: P, _: i32) -> i32 { unavailable(); SOCKET_ERROR }

imp! {
    WSASocketW = wsa_socket: unsafe extern "system" fn(i32, i32, i32, P, u32, u32) -> SOCKET;
    WSASend = wsa_send: unsafe extern "system" fn(SOCKET, *const WsaBuf, u32, *mut u32, u32, P, P) -> i32;
    WSARecv = wsa_recv: unsafe extern "system" fn(SOCKET, *const WsaBuf, u32, *mut u32, *mut u32, P, P) -> i32;
    WSADuplicateSocketW = wsa_duplicate: unsafe extern "system" fn(SOCKET, u32, P) -> i32;
    GetHostNameW = host_name: unsafe extern "system" fn(P, i32) -> i32;
}

// ---- in use: the hash-map seed, thread start-up, handle flags ----

/// Hash-map keys only (not cryptography): the performance counter and an address, mixed (splitmix64).
#[export_name = "ProcessPrng"]
unsafe extern "system" fn process_prng(buf: *mut u8, len: usize) -> i32 {
    let mut t = 0i64;
    QueryPerformanceCounter(&mut t);
    let mut x = (t as u64) ^ (buf as u64).rotate_left(32) ^ 0x9e37_79b9_7f4a_7c15;
    for i in 0..len {
        if i % 8 == 0 {
            x = x.wrapping_add(0x9e37_79b9_7f4a_7c15);
        }
        let mut z = x ^ (i as u64 / 8);
        z = (z ^ (z >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
        z ^= z >> 31;
        *buf.add(i) = (z >> ((i % 8) * 8)) as u8;
    }
    1
}
#[export_name = "SetThreadStackGuarantee"]
unsafe extern "system" fn stack_guarantee(_: *mut u32) -> i32 { 1 }
#[export_name = "SetHandleInformation"]
unsafe extern "system" fn handle_info(_: P, _: u32, _: u32) -> i32 { 1 }
/// std::thread::sleep falls back to Sleep when this fails
#[export_name = "CreateWaitableTimerExW"]
unsafe extern "system" fn waitable_timer(_: P, _: P, _: u32, _: u32) -> P { unavailable(); core::ptr::null_mut() }

imp! {
    ProcessPrng = process_prng: unsafe extern "system" fn(*mut u8, usize) -> i32;
    SetThreadStackGuarantee = stack_guarantee: unsafe extern "system" fn(*mut u32) -> i32;
    SetHandleInformation = handle_info: unsafe extern "system" fn(P, u32, u32) -> i32;
    CreateWaitableTimerExW = waitable_timer: unsafe extern "system" fn(P, P, u32, u32) -> P;
}

// ---- not used by this fork: fail as unavailable ----

macro_rules! fails {
    ($($sym:ident = $f:ident ($($a:ident),*) -> $r:ty = $v:expr;)*) => { $(
        #[allow(clippy::too_many_arguments)]
        #[export_name = stringify!($sym)]
        unsafe extern "system" fn $f($(_: $a),*) -> $r { unavailable(); $v }
        imp! { $sym = $f: unsafe extern "system" fn($($a),*) -> $r; }
    )* };
}

fails! {
    CopyFileExW = copy_file_ex(P, P, P, P, P, u32) -> i32 = 0;
    CreateFileMappingA = file_mapping_a(P, P, u32, u32, u32, P) -> P = core::ptr::null_mut();
    CreateHardLinkW = hard_link(P, P, P) -> i32 = 0;
    CreatePipe = create_pipe(P, P, P, u32) -> i32 = 0;
    CreateProcessW = create_process(P, P, P, P, i32, u32, P, P, P, P) -> i32 = 0;
    CreateSymbolicLinkW = symbolic_link(P, P, u32) -> u8 = 0;
    DeviceIoControl = device_io(P, u32, P, u32, P, u32, P, P) -> i32 = 0;
    GetExitCodeProcess = exit_code(P, P) -> i32 = 0;
    GetSystemDirectoryW = system_dir(P, u32) -> u32 = 0;
    GetWindowsDirectoryW = windows_dir(P, u32) -> u32 = 0;
    LockFileEx = lock_file(P, u32, u32, u32, u32, P) -> i32 = 0;
    UnlockFile = unlock_file(P, u32, u32, u32, u32) -> i32 = 0;
    Process32FirstW = process_first(P, P) -> i32 = 0;
    Process32NextW = process_next(P, P) -> i32 = 0;
    QueryDosDeviceW = dos_device(P, P, u32) -> u32 = 0;
    ReadFileEx = read_file_ex(P, P, u32, P, P) -> i32 = 0;
    WriteFileEx = write_file_ex(P, P, u32, P, P) -> i32 = 0;
    SetWaitableTimer = set_timer(P, P, i32, P, P, i32) -> i32 = 0;
    NtCreateFile = nt_create_file(P, u32, P, P, P, u32, u32, u32, u32, P, u32) -> i32 = STATUS_NOT_IMPLEMENTED;
    NtCreateNamedPipeFile = nt_named_pipe(P, u32, P, P, u32, u32, u32, u32, u32, u32, u32, u32, u32, P) -> i32 = STATUS_NOT_IMPLEMENTED;
    NtOpenFile = nt_open_file(P, u32, P, P, u32, u32) -> i32 = STATUS_NOT_IMPLEMENTED;
    NtSetInformationFile = nt_set_info(P, P, P, u32, u32) -> i32 = STATUS_NOT_IMPLEMENTED;
    GetUserProfileDirectoryW = profile_dir(P, P, P) -> i32 = 0;
    GetRawInputDeviceList = raw_input_list(P, P, u32) -> u32 = u32::MAX;
    GetRawInputDeviceInfoW = raw_input_info(P, u32, P, P) -> u32 = u32::MAX;
    MessageBoxW = message_box(P, P, P, u32) -> i32 = 1;
    CoCreateFreeThreadedMarshaler = ftm(P, P) -> i32 = E_NOTIMPL;
    CoIncrementMTAUsage = mta_usage(P) -> i32 = E_NOTIMPL;
    RoGetActivationFactory = activation_factory(P, P, P) -> i32 = E_NOTIMPL;
    RoOriginateErrorW = originate_error(i32, u32, P) -> i32 = 0;
    GetErrorInfo = get_error_info(u32, P) -> i32 = 1; // S_FALSE: no error object
    SetErrorInfo = set_error_info(u32, P) -> i32 = 0;
    SysAllocStringLen = sys_alloc(P, u32) -> P = core::ptr::null_mut();
    SysStringLen = sys_len(P) -> u32 = 0;
}

#[export_name = "SysFreeString"]
unsafe extern "system" fn sys_free(_: P) {}
imp! { SysFreeString = sys_free: unsafe extern "system" fn(P); }
