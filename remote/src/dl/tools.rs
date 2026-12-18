//! Finds aria2 and yt-dlp, and writes Mark-of-the-Web.

use std::path::{Path, PathBuf};

/// CREATE_NO_WINDOW: a console program without a console window.
pub const NO_WINDOW: u32 = 0x0800_0000;

/// Finds a program: the variable `env` (tests), the folder of ConquerorRemote.exe (and its `tools` folder),
/// winget's Links folders (its portable packages put a link there), then PATH.
pub fn find(file: &str, env: &str) -> Option<PathBuf> {
    if let Some(p) = std::env::var_os(env).filter(|p| !p.is_empty()).map(PathBuf::from) {
        return p.is_file().then_some(p);
    }
    let mut dirs: Vec<PathBuf> = Vec::new();
    if let Some(d) = std::env::current_exe().ok().and_then(|e| e.parent().map(Path::to_path_buf)) {
        dirs.push(d.join("tools"));
        dirs.push(d);
    }
    if let Some(l) = std::env::var_os("LOCALAPPDATA") {
        dirs.push(PathBuf::from(l).join("Microsoft").join("WinGet").join("Links"));
    }
    if let Some(p) = std::env::var_os("ProgramFiles") {
        dirs.push(PathBuf::from(p).join("WinGet").join("Links"));
    }
    if let Some(path) = std::env::var_os("PATH") {
        dirs.extend(std::env::split_paths(&path));
    }
    dirs.into_iter().map(|d| d.join(file)).find(|p| p.is_file())
}

/// A URL for the mark: without a user name and a password.
fn clean(u: &str) -> String {
    match url::Url::parse(u) {
        Ok(mut p) if p.scheme() != "magnet" => {
            let _ = p.set_username("");
            let _ = p.set_password(None);
            p.to_string()
        }
        Ok(_) => "about:internet".into(),
        Err(_) => "about:internet".into(),
    }
}

/// The text of the Zone.Identifier stream: zone 3 (Internet), the page and the file's address.
pub fn motw_text(host: &str, referrer: &str) -> String {
    let mut s = String::from("[ZoneTransfer]\r\nZoneId=3\r\n");
    if !referrer.is_empty() {
        s.push_str(&format!("ReferrerUrl={}\r\n", clean(referrer)));
    }
    s.push_str(&format!("HostUrl={}\r\n", clean(host)));
    s
}

/// Writes Mark-of-the-Web on a file. False on a disk without alternate data streams (FAT32, exFAT).
pub fn mark(file: &Path, host: &str, referrer: &str) -> bool {
    if !file.is_file() {
        return false;
    }
    let mut ads = file.as_os_str().to_owned();
    ads.push(":Zone.Identifier");
    std::fs::write(PathBuf::from(ads), motw_text(host, referrer)).is_ok()
}

/// Ends a process and all its children (yt-dlp is a launcher that starts a second process).
pub async fn kill_tree(pid: u32) {
    let mut c = tokio::process::Command::new("taskkill.exe");
    c.args(["/PID", &pid.to_string(), "/T", "/F"]).creation_flags(NO_WINDOW);
    c.stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null());
    if let Ok(mut ch) = c.spawn() {
        let _ = tokio::time::timeout(std::time::Duration::from_secs(10), ch.wait()).await;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mark_text() {
        let t = motw_text("https://me:pw@example.com/a.zip", "https://example.com/");
        assert_eq!(t, "[ZoneTransfer]\r\nZoneId=3\r\nReferrerUrl=https://example.com/\r\nHostUrl=https://example.com/a.zip\r\n");
        assert!(motw_text("magnet:?xt=urn:btih:a", "").ends_with("HostUrl=about:internet\r\n"));
    }

    #[test]
    fn mark_file() {
        let d = std::env::temp_dir().join(format!("conq-motw-{}", std::process::id()));
        std::fs::create_dir_all(&d).unwrap();
        let f = d.join("a.bin");
        std::fs::write(&f, b"x").unwrap();
        if mark(&f, "https://example.com/a.bin", "") {
            let mut ads = f.as_os_str().to_owned();
            ads.push(":Zone.Identifier");
            let t = std::fs::read_to_string(PathBuf::from(ads)).unwrap();
            assert!(t.contains("ZoneId=3"));
        }
        assert!(!mark(&d.join("none.bin"), "https://example.com/", ""));
        let _ = std::fs::remove_dir_all(&d);
    }
}
