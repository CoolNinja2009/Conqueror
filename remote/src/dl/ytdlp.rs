//! yt-dlp: the check of a page, the command line of a download and the lines that it writes.

use std::path::Path;
use std::time::Duration;

use tokio::io::AsyncWriteExt;

/// What yt-dlp knows about a page.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Probe {
    pub extractor: String,
    pub title: String,
    pub playlist: bool,
}

impl Probe {
    /// The generic extractor found a video in a page that no site extractor knows (also a plain <video> tag:
    /// "HTML5MediaEmbed", "html5").
    pub fn generic(&self) -> bool {
        ["generic", "html5mediaembed", "html5"].iter().any(|g| self.extractor.eq_ignore_ascii_case(g))
    }
}

/// The environment that makes yt-dlp write UTF-8 to its pipes.
fn utf8(c: &mut tokio::process::Command) {
    c.env("PYTHONIOENCODING", "utf-8").env("PYTHONUTF8", "1");
}

/// The standard input of yt-dlp: a pipe when it reads options from it (opts.rs).
pub fn input(text: &str) -> std::process::Stdio {
    if text.is_empty() { std::process::Stdio::null() } else { std::process::Stdio::piped() }
}

/// Gives yt-dlp the options that must not be on its command line.
pub async fn give(child: &mut tokio::process::Child, text: &str) {
    if let Some(mut p) = child.stdin.take() {
        let _ = p.write_all(text.as_bytes()).await;
        let _ = p.shutdown().await;
    }
}

/// yt-dlp needs a JavaScript program for YouTube. It finds only Deno by itself, in PATH and next to it.
pub fn runtime() -> Vec<String> {
    if super::tools::find("deno", "CONQUEROR_DENO").is_some() {
        return Vec::new();
    }
    super::tools::find("node", "CONQUEROR_NODE").map(|p| vec!["--js-runtimes".into(), format!("node:{}", p.display())]).unwrap_or_default()
}

/// A copy of a cookies.txt file for one run of yt-dlp, which writes to it. The end of the value removes it.
pub struct Cookies(std::path::PathBuf);

impl Cookies {
    pub fn copy(from: &str, dir: &Path) -> Result<Cookies, String> {
        let to = Cookies(dir.join(format!("cookies-{}.txt", super::aria2::new_gid())));
        std::fs::copy(from, &to.0).map_err(|e| format!("Conqueror could not read the cookies file: {e}"))?;
        Ok(to)
    }
    pub fn args(&self) -> [String; 2] {
        ["--cookies".into(), self.0.display().to_string()]
    }
}

impl Drop for Cookies {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.0);
    }
}

/// Removes the copies that a killed process left.
pub fn clear_cookies(dir: &Path) {
    for f in std::fs::read_dir(dir).into_iter().flatten().flatten() {
        let n = f.file_name().to_string_lossy().into_owned();
        if n.starts_with("cookies-") && n.ends_with(".txt") {
            let _ = std::fs::remove_file(f.path());
        }
    }
}

/// Asks yt-dlp what a page has (60 s at most). None when yt-dlp knows no video on the page.
pub async fn probe(exe: &Path, url: &str, more: &(Vec<String>, String)) -> Option<Probe> {
    let mut c = tokio::process::Command::new(exe);
    c.args(["-J", "--flat-playlist", "--no-playlist", "--no-warnings", "--encoding", "utf-8"]).args(&more.0).args(["--", url]);
    utf8(&mut c);
    crate::win::background(&mut c);
    c.kill_on_drop(true);
    c.stdin(input(&more.1)).stdout(std::process::Stdio::piped()).stderr(std::process::Stdio::null());
    let mut child = c.spawn().ok()?;
    give(&mut child, &more.1).await;
    let pid = child.id();
    let wait = child.wait_with_output();
    tokio::pin!(wait);
    let Ok(out) = tokio::time::timeout(Duration::from_secs(60), &mut wait).await else {
        // yt-dlp.exe starts itself again: an end of the first process only would leave the second one.
        if let Some(p) = pid {
            crate::win::kill_tree(p).await;
        }
        return None;
    };
    let out = out.ok()?;
    if !out.status.success() {
        return None;
    }
    parse_probe(&out.stdout)
}

pub fn parse_probe(json: &[u8]) -> Option<Probe> {
    let v: serde_json::Value = serde_json::from_slice(json).ok()?;
    let s = |k: &str| v.get(k).and_then(|x| x.as_str()).unwrap_or("").to_owned();
    let extractor = if s("extractor_key").is_empty() { s("extractor") } else { s("extractor_key") };
    Some(Probe { extractor, title: s("title"), playlist: s("_type") == "playlist" })
}

/// The command line of a download (after the program). limit: bytes/s, 0 none. more: the options of opts.rs. list: a
/// playlist gets a folder of its own, with a number before each name.
pub fn args(url: &str, folder: &str, ffmpeg: &str, limit: u64, more: &[String], list: bool) -> Vec<String> {
    let mut a: Vec<String> = [
        "--newline",
        "--no-colors",
        "--progress",
        // --print makes yt-dlp quiet. Without this, it does not name the files that it writes.
        "--no-quiet",
        "--encoding",
        "utf-8",
        "--no-mtime",
        "--no-playlist",
        "--continue",
        // Parts of a stream at the same time, and more tries for a part that fails.
        "--concurrent-fragments",
        "4",
        "--retries",
        "10",
        "--fragment-retries",
        "10",
        "--socket-timeout",
        "20",
        "--progress-template",
        "download:CQP %(progress.downloaded_bytes)s %(progress.total_bytes)s %(progress.total_bytes_estimate)s %(progress.speed)s",
        "--print",
        "before_dl:CQN %(title)j",
        "--print",
        "after_move:CQF %(filepath)s",
        "-o",
        if list { "%(playlist_title).100B/%(playlist_index)03d %(title).150B [%(id)s].%(ext)s" } else { "%(title).150B [%(id)s].%(ext)s" },
        "-P",
    ]
    .iter()
    .map(|s| s.to_string())
    .collect();
    a.push(folder.to_owned());
    if !ffmpeg.is_empty() {
        a.push("--ffmpeg-location".into());
        a.push(ffmpeg.to_owned());
    }
    if limit > 0 {
        a.push("--limit-rate".into());
        a.push(limit.to_string());
    }
    a.extend_from_slice(more);
    a.push("--".into());
    a.push(url.to_owned());
    a
}

/// One line of yt-dlp's output.
#[derive(Debug, Clone, PartialEq)]
pub enum Line {
    /// Bytes done, bytes in all (0 when not known), bytes/s.
    Progress { done: u64, total: u64, speed: u64 },
    Title(String),
    File(String),
    /// A file that yt-dlp writes now (also one stream of the video).
    Part(String),
    Error(String),
    Other(String),
}

fn num(s: &str) -> u64 {
    s.parse::<f64>().ok().filter(|f| f.is_finite() && *f >= 0.0).map(|f| f as u64).unwrap_or(0)
}

pub fn parse_line(line: &str) -> Line {
    let line = line.trim_end_matches(['\r', '\n']);
    if let Some(rest) = line.strip_prefix("CQP ") {
        let f: Vec<&str> = rest.split(' ').collect();
        if f.len() >= 4 {
            let total = match num(f[1]) {
                0 => num(f[2]),
                t => t,
            };
            return Line::Progress { done: num(f[0]), total, speed: num(f[3]) };
        }
    }
    if let Some(t) = line.strip_prefix("CQN ") {
        // JSON: a title can have a line break, and the next line must not look like one of ours.
        return Line::Title(serde_json::from_str(t).unwrap_or_default());
    }
    if let Some(p) = line.strip_prefix("CQF ") {
        return Line::File(p.to_owned());
    }
    if let Some(p) = line.strip_prefix("[download] Destination: ") {
        return Line::Part(p.to_owned());
    }
    if let Some(e) = line.strip_prefix("ERROR: ") {
        return Line::Error(e.to_owned());
    }
    Line::Other(line.to_owned())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lines() {
        assert_eq!(parse_line("CQP 1024 2048 NA 512.5\r"), Line::Progress { done: 1024, total: 2048, speed: 512 });
        assert_eq!(parse_line("CQP 10 NA 99.7 NA"), Line::Progress { done: 10, total: 99, speed: 0 });
        assert_eq!(parse_line("CQN \"\\u00c4 title\""), Line::Title("Ä title".into()));
        assert_eq!(parse_line("CQF C:\\D\\a [x].mp4"), Line::File("C:\\D\\a [x].mp4".into()));
        assert_eq!(parse_line("ERROR: [youtube] x: Video unavailable"), Line::Error("[youtube] x: Video unavailable".into()));
        assert_eq!(parse_line("CQP bad"), Line::Other("CQP bad".into()));
    }

    #[test]
    fn probes() {
        let p = parse_probe(br#"{"extractor_key":"Youtube","title":"T","_type":"video"}"#).unwrap();
        assert!(!p.generic() && !p.playlist && p.title == "T");
        let p = parse_probe(br#"{"extractor":"generic","_type":"playlist"}"#).unwrap();
        assert!(p.generic() && p.playlist);
        assert!(parse_probe(br#"{"extractor":"html5","extractor_key":"HTML5MediaEmbed"}"#).unwrap().generic());
        assert!(parse_probe(b"not json").is_none());
    }

    #[test]
    fn command_line() {
        let a = args("https://x/v", "C:\\D", "", 1000, &["-x".to_owned()], false);
        assert_eq!(&a[a.len() - 2..], ["--", "https://x/v"]);
        assert!(a.windows(2).any(|w| w == ["--limit-rate", "1000"]));
        assert!(a.contains(&"-x".to_owned()) && !a.contains(&"--ffmpeg-location".to_owned()));
    }
}
