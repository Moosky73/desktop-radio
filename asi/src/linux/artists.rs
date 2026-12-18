//! Linux build: no Spotify window to read (UI Automation is Windows-only); the QBZ helper sends the artists itself.
pub struct Artists;
impl Artists {
    pub const fn new() -> Self { Self }
    pub fn available(&self) -> bool { false }
    pub fn read(&mut self, _title: &str, _first: &str, _album: &str) -> Option<Vec<String>> { None }
    pub fn local_bar(&mut self, _title: &str) -> Option<bool> { None }
    pub fn volume(&mut self) -> Option<f64> { None }
}
pub fn join(artists: &[String]) -> String {
    match artists {
        [] => String::new(),
        [a] => a.clone(),
        [rest @ .., last] => format!("{} & {last}", rest.join(", ")),
    }
}
