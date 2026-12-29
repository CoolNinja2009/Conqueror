//! Finds aria2 and yt-dlp, and writes Mark-of-the-Web.

use std::path::{Path, PathBuf};

/// Finds a program: the variable `env` (tests), the folder of ConquerorRemote.exe (and its `tools` folder),
/// winget's Links folders (its portable packages put a link there) or ~/.local/bin (pipx), then PATH. `name` has no ".exe".
pub fn find(name: &str, env: &str) -> Option<PathBuf> {
    let file = format!("{name}{}", std::env::consts::EXE_SUFFIX);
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
    if let Some(h) = std::env::var_os("HOME").filter(|_| cfg!(unix)) {
        dirs.push(PathBuf::from(h).join(".local/bin"));
    }
    if let Some(path) = std::env::var_os("PATH") {
        dirs.extend(std::env::split_paths(&path));
    }
    dirs.into_iter().map(|d| d.join(&file)).find(|p| p.is_file())
}

/// Deletes what a download that is not complete wrote. Only files in its folder that are newer than the download: a file
/// of the user with the same name stays. aria2: only while its control file proves that the file is not complete.
/// False when a file is still open: try again.
pub fn delete_parts(folder: &str, name: &str, paths: &[String], aria2: bool, added: u64) -> bool {
    let folder = Path::new(folder);
    let mine = |p: &Path| -> bool {
        let inside = p.strip_prefix(folder).is_ok_and(|r| {
            r.components().next().is_some() && r.components().all(|c| matches!(c, std::path::Component::Normal(_)))
        });
        let new = std::fs::symlink_metadata(p).ok().filter(|m| m.is_file()).and_then(|m| m.created().ok()).is_some_and(|t| {
            t.duration_since(std::time::UNIX_EPOCH).is_ok_and(|d| d.as_millis() as u64 >= added)
        });
        inside && new
    };
    let with = |p: &Path, end: &str| PathBuf::from(format!("{}{end}", p.display()));
    let ok = std::cell::Cell::new(true);
    let delete = |p: &Path| {
        if mine(p) && std::fs::remove_file(p).is_err() {
            ok.set(false);
        }
    };
    let whole = with(&folder.join(name), ".aria2");   // the control file of a torrent
    let whole_there = whole.is_file();
    for p in paths.iter().map(Path::new) {
        if aria2 {
            let control = with(p, ".aria2");
            if whole_there || control.is_file() {
                delete(p);
                if !p.exists() {
                    delete(&control);
                }
            }
        } else {
            for end in ["", ".part", ".ytdl"] {
                delete(&with(p, end));
            }
        }
    }
    // Without the paths, the control file must stay: it is the only sign that the files are not complete.
    if aria2 && ok.get() && !paths.is_empty() {
        delete(&whole);
    }
    if !ok.get() {
        return false;
    }
    // The folders of the download that are empty now.
    for p in paths.iter().map(Path::new) {
        let mut d = p.parent();
        while let Some(x) = d.filter(|x| *x != folder && x.starts_with(folder)) {
            if std::fs::remove_dir(x).is_err() {
                break;
            }
            d = x.parent();
        }
    }
    true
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

/// Marks a file as one from the internet, with the attributes that browsers write. False on a disk without attributes.
#[cfg(unix)]
pub fn mark(file: &Path, host: &str, referrer: &str) -> bool {
    let put = |name: &str, u: &str| xattr::set(file, name, clean(u).as_bytes()).is_ok();
    file.is_file() && put("user.xdg.origin.url", host) && (referrer.is_empty() || put("user.xdg.referrer.url", referrer))
}

/// Writes Mark-of-the-Web on a file. False on a disk without alternate data streams (FAT32, exFAT).
#[cfg(windows)]
pub fn mark(file: &Path, host: &str, referrer: &str) -> bool {
    if !file.is_file() {
        return false;
    }
    let mut ads = file.as_os_str().to_owned();
    ads.push(":Zone.Identifier");
    std::fs::write(PathBuf::from(ads), motw_text(host, referrer)).is_ok()
}

/// True when a file has the mark.
#[cfg(test)]
pub fn marked(file: &Path) -> bool {
    #[cfg(unix)]
    return xattr::get(file, "user.xdg.origin.url").unwrap().is_some_and(|v| !v.is_empty());
    #[cfg(windows)]
    return std::fs::read_to_string(format!("{}:Zone.Identifier", file.display())).unwrap().contains("ZoneId=3");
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
            assert!(marked(&f));
        }
        assert!(!mark(&d.join("none.bin"), "https://example.com/", ""));
        let _ = std::fs::remove_dir_all(&d);
    }
}
