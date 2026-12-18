//! yt-dlp: the check of a page, the command line of a download and the lines that it writes.

use std::path::Path;
use std::time::Duration;

use super::tools::NO_WINDOW;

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

/// Asks yt-dlp what a page has (60 s at most). None when yt-dlp knows no video on the page.
pub async fn probe(exe: &Path, url: &str) -> Option<Probe> {
    let mut c = tokio::process::Command::new(exe);
    c.args(["-J", "--flat-playlist", "--no-playlist", "--no-warnings", "--encoding", "utf-8", "--", url]);
    utf8(&mut c);
    c.creation_flags(NO_WINDOW).kill_on_drop(true);
    c.stdin(std::process::Stdio::null()).stdout(std::process::Stdio::piped()).stderr(std::process::Stdio::null());
    let child = c.spawn().ok()?;
    let out = tokio::time::timeout(Duration::from_secs(60), child.wait_with_output()).await.ok()?.ok()?;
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

/// The command line of a download (after the program). limit: bytes/s, 0 none.
pub fn args(url: &str, folder: &str, ffmpeg: &str, limit: u64, audio: bool) -> Vec<String> {
    let mut a: Vec<String> = [
        "--newline",
        "--no-colors",
        "--progress",
        "--encoding",
        "utf-8",
        "--no-mtime",
        "--no-playlist",
        "--continue",
        "--progress-template",
        "download:CQP %(progress.downloaded_bytes)s %(progress.total_bytes)s %(progress.total_bytes_estimate)s %(progress.speed)s",
        "--print",
        "before_dl:CQN %(title)s",
        "--print",
        "after_move:CQF %(filepath)s",
        "-o",
        "%(title).150B [%(id)s].%(ext)s",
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
    if audio {
        a.push("-x".into());
    }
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
        return Line::Title(t.to_owned());
    }
    if let Some(p) = line.strip_prefix("CQF ") {
        return Line::File(p.to_owned());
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
        assert_eq!(parse_line("CQN Ä title"), Line::Title("Ä title".into()));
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
        let a = args("https://x/v", "C:\\D", "", 1000, true);
        assert_eq!(&a[a.len() - 2..], ["--", "https://x/v"]);
        assert!(a.windows(2).any(|w| w == ["--limit-rate", "1000"]));
        assert!(a.contains(&"-x".to_owned()) && !a.contains(&"--ffmpeg-location".to_owned()));
    }
}
