//! QBZ fork: the link to QBZ, a native Linux app the game (running in Wine/Proton) can't see. The Linux helper
//! (helper/vi-radio-qbz.py) talks to QBZ over MPRIS and PipeWire and serves this DLL on 127.0.0.1:47791:
//! - "AUDIO" connection (beat.rs): QBZ's sound, raw interleaved stereo f32 at 48 kHz, while the helper has QBZ's
//!   output moved to its silent virtual output (it is heard only through the game then);
//! - "CTRL" connection (this file, link thread): JSON lines from the helper with QBZ's state and song
//!   ({"running", "playing", "title", "artists", "album", "art"}), and commands from us ({"cmd": "play" | "pause" |
//!   "next" | "previous" | "route_game" | "route_desktop"}).
//! If this connection drops (game closed or crashed), the helper puts QBZ's sound back on the speakers by itself.
use crate::log;
use std::io::{ErrorKind, Read, Write};
use std::net::{SocketAddr, TcpStream};
use std::time::{Duration, Instant};

pub const PORT: u16 = 47791;
pub fn addr() -> SocketAddr { SocketAddr::from(([127, 0, 0, 1], PORT)) }

/// What the helper last said about QBZ.
#[derive(Clone, Default, Debug, PartialEq)]
pub struct Meta {
    pub running: bool,
    pub playing: bool,
    pub status: String,
    pub title: String,
    pub artists: Vec<String>,
    pub album: String,
    /// the cover as 256x256 RGBA in a file, as a Windows path (Wine's Z: drive); None: no cover
    pub art: Option<String>,
}

fn parse(v: &serde_json::Value) -> Meta {
    let s = |k: &str| v.get(k).and_then(|x| x.as_str()).unwrap_or("").to_string();
    Meta {
        running: v.get("running").and_then(|x| x.as_bool()).unwrap_or(false),
        playing: v.get("playing").and_then(|x| x.as_bool()).unwrap_or(false),
        status: s("status"),
        title: s("title"),
        artists: v.get("artists").and_then(|x| x.as_array())
            .map(|a| a.iter().filter_map(|x| x.as_str()).filter(|x| !x.is_empty()).map(String::from).collect())
            .unwrap_or_default(),
        album: s("album"),
        art: v.get("art").and_then(|x| x.as_str()).filter(|p| p.starts_with('/'))
            .map(|p| if cfg!(windows) { format!("Z:{}", p.replace('/', "\\")) } else { p.to_string() }),
    }
}

/// The control connection, owned by the link thread. Non-blocking: a tick never waits on the helper.
#[cfg(not(feature = "pengvin"))]
pub struct Ctrl {
    s: Option<TcpStream>,
    buf: Vec<u8>,
    meta: Option<Meta>,
    next_try: Instant,
    said_waiting: bool,
    last_rx: Instant,
}

#[cfg(not(feature = "pengvin"))]
impl Ctrl {
    pub fn new() -> Self {
        Ctrl { s: None, buf: Vec::new(), meta: None, next_try: Instant::now(), said_waiting: false, last_rx: Instant::now() }
    }

    fn connect(&mut self) {
        if self.s.is_some() || Instant::now() < self.next_try { return; }
        self.next_try = Instant::now() + Duration::from_secs(2);
        match TcpStream::connect_timeout(&addr(), Duration::from_millis(300)) {
            Ok(mut s) => {
                let _ = s.set_nodelay(true);
                if s.write_all(b"CTRL\n").is_err() || s.set_nonblocking(true).is_err() { return; }
                self.s = Some(s);
                self.buf.clear();
                self.last_rx = Instant::now();
                self.said_waiting = false;
                log("qbz: connected to the helper");
            }
            Err(e) => if !self.said_waiting {
                log(&format!("qbz: the helper is not reachable on {} ({e}); start vi-radio-qbz.py. Trying again every 2 s", addr()));
                self.said_waiting = true;
            },
        }
    }

    fn lost(&mut self, why: &str) {
        if self.s.take().is_some() { log(&format!("qbz: connection to the helper lost ({why})")); }
        self.meta = None;
        self.said_waiting = false;
    }

    /// Read what the helper sent; the latest state (None: no helper).
    pub fn poll(&mut self) -> Option<&Meta> {
        self.connect();
        let mut err: Option<String> = None;
        if let Some(s) = self.s.as_mut() {
            let mut tmp = [0u8; 16384];
            loop {
                match s.read(&mut tmp) {
                    Ok(0) => { err = Some("closed by the helper".into()); break; }
                    Ok(n) => { self.buf.extend_from_slice(&tmp[..n]); self.last_rx = Instant::now(); }
                    Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                    Err(e) if e.kind() == ErrorKind::Interrupted => continue,
                    Err(e) => { err = Some(e.to_string()); break; }
                }
            }
        }
        while let Some(i) = self.buf.iter().position(|&b| b == b'\n') {
            let line: Vec<u8> = self.buf.drain(..=i).collect();
            if let Ok(v) = serde_json::from_slice::<serde_json::Value>(&line[..line.len() - 1]) { self.meta = Some(parse(&v)); }
        }
        if self.buf.len() > 1 << 20 { self.buf.clear(); }
        if err.is_none() && self.s.is_some() && self.last_rx.elapsed() > Duration::from_secs(6) {
            err = Some("no word from it for 6 s".into());
        }
        if let Some(e) = err { self.lost(&e); }
        self.meta.as_ref()
    }

    pub fn connected(&self) -> bool { self.s.is_some() }

    /// Send a command; false = not connected (or the connection broke).
    pub fn send(&mut self, cmd: &str) -> bool {
        self.connect();
        let Some(s) = self.s.as_mut() else { return false };
        let line = format!("{{\"cmd\":\"{cmd}\"}}\n");
        let mut done = 0;
        let t0 = Instant::now();
        while done < line.len() {
            match s.write(&line.as_bytes()[done..]) {
                Ok(n) => done += n,
                Err(e) if e.kind() == ErrorKind::WouldBlock && t0.elapsed() < Duration::from_millis(200) => std::thread::sleep(Duration::from_millis(5)),
                Err(e) => { let e = e.to_string(); self.lost(&e); return false; }
            }
        }
        true
    }
}

/// PengVIn build: PengVIn runs the game in a loopback-only network namespace, so the helper's 127.0.0.1 is out of
/// reach. The link goes through files instead, in $XDG_RUNTIME_DIR/vi-radio-qbz-link (the helper's LINK_DIR):
/// commands are appended to `cmd` (with their time, and an "alive" every second, which also makes systemd start the
/// helper through vi-radio-qbz.path), QBZ's state is read from `state.json` (fresh while its "beat" is under 6 s
/// old), and QBZ's sound from `audio.ring` (beat.rs).
#[cfg(feature = "pengvin")]
pub mod file {
    use std::path::PathBuf;

    /// The link folder, as a Windows path (PengVIn's Z: is /, as Wine's).
    pub fn dir() -> PathBuf {
        let base = std::env::var("XDG_RUNTIME_DIR").ok().filter(|d| d.starts_with('/')).unwrap_or_else(|| "/tmp".into());
        #[cfg(windows)]
        return PathBuf::from(format!("Z:{}/vi-radio-qbz-link", base.trim_end_matches('/')).replace('/', "\\"));
        // Linux build: a Linux path
        #[cfg(not(windows))]
        return PathBuf::from(format!("{}/vi-radio-qbz-link", base.trim_end_matches('/')));
    }

    /// Seconds since 1970, the helper's time.time().
    pub fn now() -> f64 {
        std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs_f64()).unwrap_or(0.0)
    }
}

#[cfg(feature = "pengvin")]
pub struct Ctrl {
    meta: Option<Meta>,
    linked: bool,
    said_waiting: bool,
    next_alive: Instant,
}

#[cfg(feature = "pengvin")]
impl Ctrl {
    pub fn new() -> Self {
        let d = file::dir();
        let _ = std::fs::create_dir_all(&d);
        // a fresh command file per game: nothing of an earlier game is read again
        let _ = std::fs::File::create(d.join("cmd"));
        log(&format!("qbz: file link in {}", d.display()));
        Ctrl { meta: None, linked: false, said_waiting: false, next_alive: Instant::now() }
    }

    fn append(&self, cmd: &str) -> bool {
        let d = file::dir();
        let _ = std::fs::create_dir_all(&d);
        let line = format!("{{\"cmd\":\"{cmd}\",\"t\":{:.3}}}\n", file::now());
        std::fs::OpenOptions::new().create(true).append(true).open(d.join("cmd"))
            .and_then(|mut f| f.write_all(line.as_bytes())).is_ok()
    }

    /// Say we are here (once a second) and read the helper's latest state (None: no helper).
    pub fn poll(&mut self) -> Option<&Meta> {
        if Instant::now() >= self.next_alive {
            self.next_alive = Instant::now() + Duration::from_secs(1);
            if !self.append("alive") && !self.said_waiting { log("qbz: cannot write the link's command file"); }
        }
        let state = std::fs::read(file::dir().join("state.json")).ok()
            .and_then(|b| serde_json::from_slice::<serde_json::Value>(&b).ok())
            .filter(|v| v.get("beat").and_then(|b| b.as_f64()).is_some_and(|b| (file::now() - b).abs() < 6.0));
        match state {
            Some(v) => {
                if !self.linked { log("qbz: linked to the helper (file link)"); }
                self.linked = true;
                self.said_waiting = false;
                self.meta = Some(parse(&v));
            }
            None => {
                if self.linked { log("qbz: the helper stopped answering (file link)"); }
                self.linked = false;
                self.meta = None;
                if !self.said_waiting {
                    log("qbz: waiting for the helper (systemd starts it through vi-radio-qbz.path)");
                    self.said_waiting = true;
                }
            }
        }
        self.meta.as_ref()
    }

    pub fn connected(&self) -> bool { self.linked }

    /// Send a command; false = no helper answering (or the file could not be written).
    pub fn send(&mut self, cmd: &str) -> bool { self.append(cmd) && self.linked }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn parses_state() {
        let v: serde_json::Value = serde_json::from_str(r#"{"running":true,"playing":true,"status":"Playing","title":"T",
            "artists":["A","","B"],"album":"Al","art":"/run/user/1000/vi-radio-qbz/x.rgba"}"#).unwrap();
        let m = parse(&v);
        assert!(m.running && m.playing);
        assert_eq!(m.artists, vec!["A".to_string(), "B".to_string()]);
        #[cfg(windows)]
        assert_eq!(m.art.as_deref(), Some("Z:\\run\\user\\1000\\vi-radio-qbz\\x.rgba"));
        #[cfg(not(windows))]
        assert_eq!(m.art.as_deref(), Some("/run/user/1000/vi-radio-qbz/x.rgba"));
        assert_eq!(parse(&serde_json::json!({"running": false})), Meta::default());
    }
}

#[cfg(test)]
mod live {
    /// Needs the helper running: cargo test --target x86_64-pc-windows-gnu live_helper -- --ignored --nocapture (in Wine)
    #[test]
    #[ignore]
    fn live_helper() {
        let mut c = super::Ctrl::new();
        let t0 = std::time::Instant::now();
        while c.poll().is_none() && t0.elapsed().as_secs() < 5 { std::thread::sleep(std::time::Duration::from_millis(100)); }
        println!("meta: {:?}", c.poll());
        assert!(c.connected());
        let mut a = std::net::TcpStream::connect(super::addr()).unwrap();
        use std::io::{Read, Write};
        a.write_all(b"AUDIO\n").unwrap();
        a.set_read_timeout(Some(std::time::Duration::from_millis(200))).unwrap();
        let mut n = 0usize; let mut buf = [0u8; 16384];
        let t1 = std::time::Instant::now();
        while t1.elapsed().as_secs() < 2 { if let Ok(k) = a.read(&mut buf) { n += k; } }
        println!("audio bytes in 2 s: {n} ({} frames/s)", n / 8 / 2);
        if let Some(p) = c.poll().and_then(|m| m.art.clone()) {
            println!("cover {p}: {:?} bytes", std::fs::read(&p).map(|d| d.len()));
        }
    }
}
