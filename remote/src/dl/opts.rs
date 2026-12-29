//! The options of a download and of all downloads: lines `key=value`, as the app sends them (docs/notes/remote-protocol.md).
//! This file checks them and changes them into the options of aria2 and yt-dlp.
//!
//! A user name, a password, a cookie and a header stay in memory. They are never in downloads.json, and never on the
//! command line of a program, where each process of the user can read them.

use std::collections::BTreeMap;

use serde_json::{json, Value};

/// The options that no file keeps.
const SECRET: &[&str] = &["user", "pass", "cookie", "header"];
/// The longest text of all options of a download.
const MAX_TEXT: usize = 32 << 10;

#[derive(Clone, Default, Debug, PartialEq, Eq)]
pub struct Opts(BTreeMap<String, String>);

fn only(v: &str, extra: &str) -> bool {
    v.chars().all(|c| c.is_ascii_alphanumeric() || extra.contains(c))
}

/// What is wrong with a value. None: it is good.
fn wrong(key: &str, v: &str) -> Option<&'static str> {
    let one_of = |list: &[&str]| list.contains(&v);
    let good = match key {
        // Videos: the height at most, the kind of the file, the kind of the sound file, the languages of the subtitles, also
        // automatic subtitles, the items of a playlist, the browser with the cookies, metadata in the file, sponsor
        // parts out, and a part of the video.
        "quality" => v.parse::<u32>().is_ok_and(|q| (100..=8640).contains(&q)),
        "container" => one_of(&["mp4", "mkv", "webm"]),
        "sound" => one_of(&["mp3", "m4a", "opus", "flac", "wav"]),
        "subs" => only(v, ".*,-_"),
        "items" => v == "all" || v.chars().all(|c| c.is_ascii_digit() || ",:-".contains(c)),
        // A cookies.txt file. yt-dlp gets a copy of it, because it writes to the file.
        "cookiefile" => std::path::Path::new(v).is_absolute() && !v.contains('"'),
        "browser" => one_of(&["firefox", "edge", "chrome", "chromium", "brave", "opera", "vivaldi"]),
        "autosubs" | "meta" | "sponsor" | "pick" => one_of(&["0", "1"]),
        "retry" | "bytype" | "awake" => one_of(&["0", "1"]),
        "cut" => v.contains('-') && v.chars().all(|c| c.is_ascii_digit() || ":.-".contains(c)),
        // Files.
        "hash" => matches!(v.len(), 32 | 40 | 64 | 128) && v.chars().all(|c| c.is_ascii_hexdigit()),
        "name" => {
            !v.contains(['/', '\\', ':', '*', '?', '"', '<', '>', '|']) && v.trim() == v && !v.ends_with('.') && v.len() < 240
        }
        "user" | "pass" | "cookie" => true,
        "header" => v.split_once(':').is_some_and(|(k, _)| !k.is_empty() && only(k, "-_")),
        // Torrents: the files (1 is the first), the ratio and the minutes of the seeding, and more trackers.
        "files" => v.chars().all(|c| c.is_ascii_digit() || ",-".contains(c)),
        "ratio" => v.parse::<f64>().is_ok_and(|r| (0.0..=1000.0).contains(&r)),
        "seedtime" => v.parse::<u32>().is_ok(),
        "trackers" => v.split(',').all(|t| ["http://", "https://", "udp://"].iter().any(|s| t.starts_with(s))),
        "proxy" => v.starts_with("http://") && url::Url::parse(v).is_ok(),
        _ => return Some("Conqueror doesn't know an option of this download."),
    };
    (!good).then_some(match key {
        "hash" => "The checksum is not valid. Enter an MD5, SHA-1, SHA-256 or SHA-512 value.",
        "name" => "The file name is not valid.",
        "items" => "Enter the items as numbers, for example 1-5,8.",
        "cut" => "Enter the part of the video as start-end, for example 1:30-4:00.",
        "header" => "Enter the header as Name: value.",
        "ratio" => "Enter the seed ratio as a number, for example 1.5.",
        "trackers" => "A tracker must start with http://, https:// or udp://.",
        "cookiefile" => "Enter the full path of the cookies.txt file.",
        "proxy" => "Enter the proxy as http://server:port.",
        "subs" => "Enter the subtitle languages as codes, for example en,de.",
        _ => "An option of the download is not valid.",
    })
}

impl Opts {
    /// Reads the lines. An empty value removes the option (merge).
    pub fn parse(text: &str) -> Result<Opts, &'static str> {
        if text.len() > MAX_TEXT {
            return Err("The options are too long.");
        }
        let mut m = BTreeMap::new();
        for line in text.split('\n').filter(|l| !l.is_empty()) {
            let (k, v) = line.split_once('=').ok_or("An option of the download is not valid.")?;
            if v.chars().any(|c| c.is_control()) {
                return Err("An option of the download is not valid.");
            }
            if !v.is_empty() {
                if let Some(e) = wrong(k, v) {
                    return Err(e);
                }
            }
            m.insert(k.to_owned(), v.to_owned());
        }
        Ok(Opts(m))
    }

    pub fn get(&self, k: &str) -> Option<&str> {
        self.0.get(k).map(String::as_str).filter(|v| !v.is_empty())
    }
    pub fn on(&self, k: &str) -> bool {
        self.get(k) == Some("1")
    }
    pub fn remove(&mut self, k: &str) {
        self.0.remove(k);
    }
    /// Takes the new values. An empty value removes the old one.
    pub fn merge(&mut self, new: Opts) {
        self.0.extend(new.0);
        self.0.retain(|_, v| !v.is_empty());
    }
    /// The lines for the file: without the secrets.
    pub fn saved(&self) -> String {
        self.text(false)
    }
    /// The lines for a link that the user selected on `page`. The name and the checksum are of one file. The sign-in goes only to
    /// the server of the page.
    pub fn for_link(&self, page: &str, link: &str) -> String {
        let mut o = self.clone();
        let of = |u: &str| url::Url::parse(u.strip_prefix("ytdlp:").unwrap_or(u)).ok().map(|u| u.origin()).filter(|o| o.is_tuple());
        if of(page).is_none() || of(page) != of(link) {
            SECRET.iter().for_each(|k| o.remove(k));
        }
        o.remove("name");
        o.remove("hash");
        o.text(true)
    }
    /// True with a password, a cookie or a header.
    pub fn secret(&self) -> bool {
        SECRET.iter().any(|k| self.get(k).is_some())
    }
    fn text(&self, secrets: bool) -> String {
        let keep = self.0.iter().filter(|(k, v)| !v.is_empty() && (secrets || !SECRET.contains(&k.as_str())));
        keep.map(|(k, v)| format!("{k}={v}\n")).collect()
    }
    /// The lines of the file. A line that is not valid does not stop the others.
    pub fn load(text: &str) -> Opts {
        let mut o = Opts::default();
        for l in text.lines() {
            if let Ok(x) = Opts::parse(l) {
                o.merge(x);
            }
        }
        o
    }
}

/// The options of one download in aria2. `it` wins over the options of all downloads.
pub fn aria2(it: &Opts, all: &Opts, torrent: bool) -> serde_json::Map<String, Value> {
    let mut m = serde_json::Map::new();
    let mut put = |k: &str, v: Option<&str>| {
        if let Some(v) = v {
            m.insert(k.to_owned(), json!(v));
        }
    };
    let any = |k: &str| it.get(k).or(all.get(k));
    put("all-proxy", any("proxy"));
    for k in ["http", "ftp"] {
        put(&format!("{k}-user"), it.get("user"));
        put(&format!("{k}-passwd"), it.get("pass"));
    }
    put("seed-ratio", any("ratio"));
    // aria2 stops at the ratio or at the time, whichever comes first. No time of the user: only the ratio.
    put("seed-time", any("seedtime"));
    if torrent {
        put("select-file", it.get("files"));
        put("bt-tracker", it.get("trackers"));
        if it.on("pick") {
            // The files of the torrent wait until the user selects some of them.
            put("pause-metadata", Some("true"));
        }
    } else {
        put("out", it.get("name"));
        if let Some(h) = it.get("hash") {
            let kind = match h.len() {
                32 => "md5",
                40 => "sha-1",
                64 => "sha-256",
                _ => "sha-512",
            };
            put("checksum", Some(&format!("{kind}={}", h.to_ascii_lowercase())));
        }
    }
    let mut heads: Vec<String> = it.get("header").map(str::to_owned).into_iter().collect();
    heads.extend(it.get("cookie").map(|c| format!("Cookie: {c}")));
    if !heads.is_empty() {
        m.insert("header".into(), json!(heads));
    }
    m
}

/// The options of one download for yt-dlp, and the lines that it reads from its standard input (the secrets).
pub fn ytdlp(it: &Opts, all: &Opts, audio: bool) -> (Vec<String>, String) {
    let mut a: Vec<String> = Vec::new();
    let mut put = |p: &[&str]| a.extend(p.iter().map(|s| s.to_string()));
    if audio {
        put(&["-x"]);
        if let Some(f) = it.get("sound") {
            // 0 is the best quality of the encoder.
            put(&["--audio-format", f, "--audio-quality", "0"]);
        }
    } else {
        if let Some(q) = it.get("quality") {
            // A video without a height that yt-dlp knows is better than no video.
            let f = format!("bv*[height<=?{q}]+ba/b[height<=?{q}]/wv*+ba/w");
            put(&["-f", &f]);
        }
        if let Some(c) = it.get("container") {
            put(&["--merge-output-format", c, "--remux-video", c]);
            if c == "mp4" {
                put(&["-S", "res,ext:mp4:m4a"]);   // the streams that go into an MP4 without a loss
            }
        }
        if let Some(l) = it.get("subs") {
            put(&["--write-subs", "--sub-langs", l, "--embed-subs"]);
            if it.on("autosubs") {
                put(&["--write-auto-subs"]);
            }
        }
        if it.on("sponsor") {
            put(&["--sponsorblock-remove", "sponsor,selfpromo"]);
        }
    }
    if it.on("meta") {
        put(&["--embed-metadata", "--embed-thumbnail", "--embed-chapters"]);
    }
    if let Some(c) = it.get("cut") {
        put(&["--download-sections", &format!("*{c}")]);
    }
    // The file wins (mod.rs gives --cookies with a copy of it).
    if let Some(b) = it.get("browser").or(all.get("browser")).filter(|_| cookie_file(it, all).is_none()) {
        put(&["--cookies-from-browser", b]);
    }
    if let Some(i) = it.get("items") {
        put(&["--yes-playlist"]);
        if i != "all" {
            put(&["--playlist-items", i]);
        }
    }
    let mut stdin = String::new();
    // The name and the password of a proxy can be in its address.
    if let Some(p) = it.get("proxy").or(all.get("proxy")) {
        stdin += &format!("--proxy {}\n", quote(p));
    }
    if let Some(u) = it.get("user") {
        stdin += &format!("--username {}\n--password {}\n", quote(u), quote(it.get("pass").unwrap_or("")));
    }
    if let Some(h) = it.get("header") {
        stdin += &format!("--add-headers {}\n", quote(h));
    }
    if let Some(c) = it.get("cookie") {
        stdin += &format!("--add-headers {}\n", quote(&format!("Cookie:{c}")));
    }
    if !stdin.is_empty() {
        put(&["--config-locations", "-"]);
    }
    (a, stdin)
}

pub fn cookie_file<'a>(it: &'a Opts, all: &'a Opts) -> Option<&'a str> {
    it.get("cookiefile").or(all.get("cookiefile"))
}

/// A sentence that tells what to do about an error of yt-dlp, or "".
pub fn ytdlp_help(msg: &str) -> &'static str {
    let m = msg.to_ascii_lowercase();
    let has = |l: &[&str]| l.iter().any(|x| m.contains(x));
    if has(&["not a bot", "private video", "members-only", "members only", "login required", "sign in to", "age-restricted", "confirm your age"]) {
        "The site wants an account. Add the video again with the cookies of Firefox or a cookies.txt file."
    } else if has(&["could not copy chrome cookie", "failed to decrypt", "dpapi"]) {
        "Chrome, Edge and Brave lock their cookies. Use Firefox or a cookies.txt file."
    } else if has(&["no such option", "http error 403", "unable to extract", "nsig", "signature extraction", "player response"]) {
        "yt-dlp can be too old for this site. Select Update yt-dlp in the download settings, then try again."
    } else if has(&["requested format is not available"]) {
        "YouTube needs the program Deno for all formats. Install it with: winget install DenoLand.Deno"
    } else {
        ""
    }
}

/// A value for a configuration of yt-dlp, which it splits as a POSIX shell does.
fn quote(s: &str) -> String {
    format!("'{}'", s.replace('\'', "'\"'\"'"))
}

/// The folder for a kind of file, in the folder of the download (the option bytype). None: it stays there.
pub fn type_folder(name: &str) -> Option<&'static str> {
    let ext = name.rsplit_once('.')?.1.to_ascii_lowercase();
    let is = |list: &str| list.split(' ').any(|x| x == ext);
    if is("mp4 mkv webm avi mov wmv flv m4v mpg mpeg ts") {
        Some("Videos")
    } else if is("mp3 flac wav ogg opus m4a aac wma") {
        Some("Music")
    } else if is("jpg jpeg png gif webp bmp tif tiff heic avif svg psd") {
        Some("Pictures")
    } else if is("pdf doc docx xls xlsx ppt pptx odt ods odp txt rtf epub mobi csv") {
        Some("Documents")
    } else if is("zip 7z rar tar gz xz bz2 zst tgz cab") {
        Some("Archives")
    } else if is("exe msi msix msixbundle appx deb rpm appimage apk dmg pkg iso img") {
        Some("Programs")
    } else {
        None
    }
}

/// The waits before the next tries of a download that failed.
pub const WAITS: &[u64] = &[10_000, 30_000, 120_000, 600_000, 1_800_000];

/// An error of aria2 that can go away: a time-out, a lost connection, a name that has no address now, a busy server.
pub fn aria2_soft(code: &str) -> bool {
    matches!(code, "2" | "5" | "6" | "19" | "29")
}

/// The same for the text of yt-dlp.
pub fn ytdlp_soft(msg: &str) -> bool {
    let m = msg.to_ascii_lowercase();
    [
        "timed out", "timeout", "connection", "getaddrinfo", "temporary failure", "name resolution", "network is unreachable",
        "incomplete read", "bytes read", "http error 429", "http error 500", "http error 502", "http error 503", "http error 504",
        "remote end closed", "ssl: unexpected_eof",
    ]
    .iter()
    .any(|x| m.contains(x))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn values() {
        let o = Opts::parse("quality=1080\nuser=me\npass=a=b'c\nfiles=1,3-5\n").unwrap();
        assert_eq!(o.get("pass"), Some("a=b'c"));
        assert_eq!(o.saved(), "files=1,3-5\nquality=1080\n");
        assert_eq!(Opts::load(&o.saved()).text(true), o.saved());
        let mut p = o.clone();
        p.merge(Opts::parse("files=\nquality=720").unwrap());
        assert_eq!((p.get("files"), p.get("quality")), (None, Some("720")));
        for bad in [
            "x=1", "quality=best", "container=exe", "name=../a", "name=a\\b", "name=C:x", "hash=12", "header=a\rb: c", "items=1;2",
            "trackers=file:///c", "subs=en --exec", "proxy=socks5://a:1", "noequals", "browser=firefox:C:\\x", "cut=5",
        ] {
            assert!(Opts::parse(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn for_aria2() {
        let all = Opts::parse("ratio=2\nproxy=http://p:1").unwrap();
        let it = Opts::parse(&format!("hash={}\nname=a b.zip\ncookie=k=v\nheader=X-A: 1\nfiles=2\nratio=0.5", "AB".repeat(32))).unwrap();
        let v = aria2(&it, &all, false);
        assert_eq!(v["checksum"], json!(format!("sha-256={}", "ab".repeat(32))));
        assert_eq!(v["header"], json!(["X-A: 1", "Cookie: k=v"]));
        assert_eq!((&v["out"], &v["seed-ratio"], &v["all-proxy"]), (&json!("a b.zip"), &json!("0.5"), &json!("http://p:1")));
        assert!(!v.contains_key("select-file"));
        let t = aria2(&Opts::parse("files=2\nname=x\npick=1").unwrap(), &all, true);
        assert_eq!((&t["select-file"], &t["pause-metadata"]), (&json!("2"), &json!("true")));
        assert!(!t.contains_key("out"));
    }

    #[test]
    fn links_of_a_page() {
        let o = Opts::parse("user=u\npass=p\nheader=A: b\nname=x\nhash=\nquality=720").unwrap();
        assert!(o.secret() && !Opts::parse("user=\nquality=720").unwrap().secret());
        assert_eq!(o.for_link("https://a.example/list", "https://a.example/x"), "header=A: b\npass=p\nquality=720\nuser=u\n");
        assert_eq!(o.for_link("https://a.example/list", "ytdlp:https://a.example/list"), "header=A: b\npass=p\nquality=720\nuser=u\n");
        for other in ["https://b.example/x", "http://a.example/x", "https://a.example:8443/x", "magnet:?xt=1"] {
            assert_eq!(o.for_link("https://a.example/list", other), "quality=720\n", "{other}");
        }
    }

    #[test]
    fn help_and_cookies() {
        assert!(ytdlp_help("[youtube] x: Sign in to confirm you're not a bot").contains("cookies"));
        assert!(ytdlp_help("HTTP Error 403: Forbidden").contains("Update yt-dlp"));
        assert_eq!(ytdlp_help("Video unavailable"), "");
        assert_eq!((type_folder("a.b.MKV"), type_folder("setup.exe"), type_folder("x"), type_folder("a.bin")), (Some("Videos"), Some("Programs"), None, None));
        let file = if cfg!(windows) { "cookiefile=C:\\a b\\c.txt" } else { "cookiefile=/a b/c.txt" };
        let o = Opts::parse(&format!("{file}\nbrowser=firefox")).unwrap();
        assert!(!ytdlp(&o, &Opts::default(), false).0.iter().any(|a| a == "--cookies-from-browser"));
        assert!(Opts::parse("cookiefile=c.txt").is_err());
    }

    #[test]
    fn for_ytdlp() {
        let it = Opts::parse("quality=720\ncontainer=mp4\nuser=me\npass=it's --exec x\ncookie=a=b").unwrap();
        let (a, stdin) = ytdlp(&it, &Opts::default(), false);
        let line = a.join(" ");
        assert!(line.contains("height<=?720") && line.contains("--remux-video mp4") && line.ends_with("--config-locations -"), "{line}");
        assert!(!line.contains("exec") && !line.contains("Cookie"));
        assert_eq!(stdin, "--username 'me'\n--password 'it'\"'\"'s --exec x'\n--add-headers 'Cookie:a=b'\n");
        let (a, stdin) = ytdlp(&Opts::parse("sound=mp3\nquality=720").unwrap(), &Opts::default(), true);
        assert_eq!((a.join(" ").as_str(), stdin.as_str()), ("-x --audio-format mp3 --audio-quality 0", ""));
    }

    #[test]
    fn errors_that_go_away() {
        assert!(aria2_soft("6") && !aria2_soft("3") && !aria2_soft("9"));
        assert!(ytdlp_soft("Unable to download webpage: The read operation timed out"));
        assert!(ytdlp_soft("unable to download video data: HTTP Error 503: Service Unavailable"));
        assert!(!ytdlp_soft("Video unavailable. This video is private"));
        assert!(!ytdlp_soft("HTTP Error 403: Forbidden"));
    }
}
