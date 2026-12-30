//! Downloads (docs/plans/m12-downloads.md): aria2 and yt-dlp as child processes, the check of a link, the link scan
//! of a page, Mark-of-the-Web, and the list that continues after a restart.
//!
//! The list in `downloads.json` is the source of truth. aria2 has no session file: when aria2 starts, each download
//! that is not finished goes to aria2 again with its old GID, and aria2 continues from its `.aria2` control file.
//!
//! Each window has a process of its own, but only one process has the list and runs the downloads (share.rs).

pub mod aria2;
pub mod opts;
pub mod scan;
pub mod share;
pub mod tools;
pub mod ytdlp;

use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use serde_json::{json, Value};
use tokio::io::AsyncBufReadExt;
use tokio::sync::{broadcast, mpsc};

use crate::proto::{self, DlEvent, Reply, Request};
use aria2::{n, s, Aria2};
use opts::Opts;

// States (DL_EVENT state).
pub const ST_CHECKING: u8 = 0;
pub const ST_QUEUED: u8 = 1;
pub const ST_ACTIVE: u8 = 2;
pub const ST_PAUSED: u8 = 3;
pub const ST_SEEDING: u8 = 4;
pub const ST_FINISHED: u8 = 5;
pub const ST_FAILED: u8 = 6;
pub const ST_SCHEDULED: u8 = 7;
pub const ST_CHOOSE: u8 = 8;
pub const ST_REMOVED: u8 = 255;

// Kinds.
pub const K_UNKNOWN: u8 = 0;
pub const K_FILE: u8 = 1;
pub const K_TORRENT: u8 = 2;
pub const K_VIDEO: u8 = 3;
pub const K_PAGE: u8 = 4;

// Flags (DL_ADD and DL_EVENT).
pub const FL_AUDIO: u32 = 1;
pub const FL_PAUSED: u32 = 2;
pub const FL_JUST_FINISHED: u32 = 256;
pub const FL_NO_MARK: u32 = 512;
/// A torrent that waits until the user selects its files (the option "pick").
pub const FL_PICK: u32 = 1024;

// The tools found (flags of the DL_EVENT with ID 0).
pub const TOOL_ARIA2: u32 = 1;
pub const TOOL_YTDLP: u32 = 2;
pub const TOOL_FFMPEG: u32 = 4;

// DL_CTRL operations.
pub const OP_PAUSE: u8 = 1;
pub const OP_RESUME: u8 = 2;
pub const OP_REMOVE: u8 = 3;
pub const OP_TOP: u8 = 4;
pub const OP_UP: u8 = 5;
pub const OP_DOWN: u8 = 6;
pub const OP_BOTTOM: u8 = 7;
pub const OP_LIMIT: u8 = 8;
pub const OP_RETRY: u8 = 9;
pub const OP_START_NOW: u8 = 10;
pub const OP_CLEAR: u8 = 11;
pub const OP_SCHEDULE: u8 = 12;
/// Removes a download that is not complete, and deletes its partial files.
pub const OP_REMOVE_FILES: u8 = 13;
pub const OP_STOP_SEEDING: u8 = 14;

// DL_DETAIL.
pub const WHAT_FILES: u8 = 1;
pub const WHAT_PEERS: u8 = 2;
pub const WHAT_TRACKERS: u8 = 3;
pub const WHAT_LINKS: u8 = 4;
pub const WHAT_LOG: u8 = 5;

/// The error of a download that lost its sign-in.
const LOST: &str = "The password, the cookies and the header of a download are not saved. Add the link again with them.";
/// The start of the answer to a link that the list has.
const IN_LIST: &str = "This link is in the list already";
/// The most downloads in the list.
const MAX_ITEMS: usize = 5000;
/// The most bytes of a page that the scan reads.
const MAX_PAGE: usize = 4 << 20;
/// The most lines of the log of one download.
const MAX_LOG: usize = 200;
/// The most file paths that a download keeps (a torrent marks all of its files).
const MAX_FILES: usize = 5000;

fn now_ms() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_millis() as u64).unwrap_or(0)
}

/// The folder of the download files: CONQUEROR_DL_DIR, else <CONQUEROR_STATE_DIR>\downloads, else
/// the folder "downloads" in win::state_dir.
pub fn default_dir() -> PathBuf {
    if let Some(d) = std::env::var_os("CONQUEROR_DL_DIR").filter(|d| !d.is_empty()) {
        return PathBuf::from(d);
    }
    if let Some(d) = std::env::var_os("CONQUEROR_STATE_DIR").filter(|d| !d.is_empty()) {
        return PathBuf::from(d).join("downloads");
    }
    crate::win::state_dir().join("downloads")
}

#[derive(Clone, Default)]
struct Item {
    id: u32,
    url: String,
    referrer: String,
    kind: u8,
    state: u8,
    folder: String,
    name: String,
    error: String,
    path: String,
    gid0: String,
    gid: String,
    added: u64,
    finished: u64,
    start_at: u64,
    limit: u64,
    flags: u32,
    send_to: String,
    done: u64,
    total: u64,
    files: Vec<String>,
    links: Vec<scan::Link>,
    no_mark: bool,
    /// The options (opts.rs). The file keeps them without the secrets.
    opts: Opts,
    /// The files that yt-dlp or aria2 wrote until now.
    parts: Vec<String>,
    // Not kept in the file.
    /// The tries after an error that can go away, and the bytes at the last one.
    tries: usize,
    tried_at: u64,
    /// The server sent the whole file in place of a part: one connection only.
    single: bool,
    down: u64,
    up: u64,
    peers: u32,
    seeds: u32,
    log: Vec<String>,
    in_aria2: bool,
    /// The other GIDs of a Metalink with several files: one row shows all of them.
    more: Vec<String>,
    /// The limit that the running yt-dlp got at its start (bytes/s, 0 none), and when it started.
    rate: u64,
    rate_at: Option<Instant>,
    named: bool,
    run: u64,
    pid: Option<u32>,
    /// It finished, and no window knows it yet. A window runs the rules and sends the file.
    just_finished: bool,
    /// It had a password, a cookie or a header, which no file keeps, and the process that knew them ended.
    lost: bool,
    last: Option<DlEvent>,
}

impl Item {
    fn aria(&self) -> bool {
        self.kind == K_FILE || self.kind == K_TORRENT
    }
    /// A download that still has work (or seeds).
    fn busy(&self) -> bool {
        matches!(self.state, ST_CHECKING | ST_QUEUED | ST_ACTIVE | ST_SEEDING | ST_SCHEDULED)
    }
    /// A torrent whose files are known, and the user must select some of them.
    fn picks(&self) -> bool {
        self.kind == K_TORRENT && self.state == ST_PAUSED && self.named && self.opts.on("pick")
    }
    /// The download failed. After an error that can go away (`soft`) it tries again later: it is SCHEDULED and keeps the error.
    fn fail(&mut self, msg: impl Into<String>, soft: bool) {
        self.error = msg.into();
        self.log(self.error.clone());
        self.down = 0;
        self.up = 0;
        if self.done > self.tried_at {
            self.tries = 0;   // the last try got more bytes
        }
        self.tried_at = self.tried_at.max(self.done);   // a new start can count from 0
        self.state = ST_FAILED;
        if let Some(wait) = opts::WAITS.get(self.tries).filter(|_| soft) {
            self.tries += 1;
            self.start_at = now_ms() + wait;
            self.state = ST_SCHEDULED;
            self.log(format!("Tries again in {} s.", wait / 1000));
        }
    }
    /// All GIDs of the download in aria2.
    fn gids(&self) -> Vec<String> {
        std::iter::once(self.gid.clone()).chain(self.more.iter().cloned()).collect()
    }
    /// aria2 does not have the download any more: the next start gives it again with its first GID.
    fn forget_aria2(&mut self) {
        self.in_aria2 = false;
        self.more.clear();
        self.gid = self.gid0.clone();
    }
    fn log(&mut self, line: impl Into<String>) {
        if self.log.len() >= MAX_LOG {
            self.log.remove(0);
        }
        self.log.push(line.into());
    }
    fn event(&self, position: u32) -> DlEvent {
        let mut flags = self.flags & FL_AUDIO;
        if self.just_finished {
            flags |= FL_JUST_FINISHED;
        }
        if self.no_mark {
            flags |= FL_NO_MARK;
        }
        if self.picks() {
            flags |= FL_PICK;
        }
        DlEvent {
            id: self.id,
            state: self.state,
            kind: self.kind,
            flags,
            name: self.name.clone(),
            folder: self.folder.clone(),
            url: self.url.clone(),
            error: self.error.clone(),
            path: self.path.clone(),
            send_to: self.send_to.clone(),
            done: self.done,
            total: self.total,
            down: self.down,
            up: self.up,
            peers: self.peers,
            seeds: self.seeds,
            added: self.added,
            start_at: self.start_at,
            limit: self.limit,
            position,
        }
    }
    fn to_json(&self) -> Value {
        json!({
            "id": self.id, "url": self.url, "referrer": self.referrer, "kind": self.kind, "state": self.state,
            "folder": self.folder, "name": self.name, "error": self.error, "path": self.path, "gid0": self.gid0,
            "added": self.added, "finished": self.finished, "start_at": self.start_at, "limit": self.limit,
            "flags": self.flags & (FL_AUDIO | FL_PAUSED), "send_to": self.send_to, "done": self.done, "total": self.total,
            "files": self.files, "no_mark": self.no_mark, "options": self.opts.saved(), "parts": self.parts,
            "secrets": self.lost || self.opts.secret(), "untold": self.just_finished,
            "links": self.links.iter().map(|l| json!({"url": l.url, "kind": l.kind, "name": l.name})).collect::<Vec<_>>(),
        })
    }
    fn from_json(v: &Value) -> Option<Item> {
        let st = |k: &str| v.get(k).and_then(|x| x.as_str()).unwrap_or("").to_owned();
        let nu = |k: &str| v.get(k).and_then(|x| x.as_u64()).unwrap_or(0);
        let id = nu("id") as u32;
        if id == 0 || st("url").is_empty() {
            return None;
        }
        let strs = |k: &str| -> Vec<String> {
            v.get(k).and_then(|x| x.as_array()).map(|a| a.iter().filter_map(|s| s.as_str().map(str::to_owned)).collect()).unwrap_or_default()
        };
        let links = v
            .get("links")
            .and_then(|x| x.as_array())
            .map(|a| {
                a.iter()
                    .filter_map(|l| {
                        let g = |k: &str| l.get(k).and_then(|x| x.as_str()).map(str::to_owned);
                        Some(scan::Link { url: g("url")?, kind: g("kind")?, name: g("name").unwrap_or_default() })
                    })
                    .collect()
            })
            .unwrap_or_default();
        let gid0 = st("gid0");
        let flag = |k: &str| v.get(k).and_then(|x| x.as_bool()).unwrap_or(false);
        let mut it = Item {
            id,
            url: st("url"),
            referrer: st("referrer"),
            kind: nu("kind") as u8,
            state: nu("state") as u8,
            folder: st("folder"),
            name: st("name"),
            error: st("error"),
            path: st("path"),
            gid: gid0.clone(),
            gid0,
            added: nu("added"),
            finished: nu("finished"),
            start_at: nu("start_at"),
            limit: nu("limit"),
            flags: nu("flags") as u32 & (FL_AUDIO | FL_PAUSED),
            send_to: st("send_to"),
            done: nu("done"),
            total: nu("total"),
            files: strs("files"),
            links,
            opts: Opts::load(&st("options")),
            parts: strs("parts"),
            no_mark: flag("no_mark"),
            lost: flag("secrets"),
            just_finished: flag("untold"),
            ..Default::default()
        };
        // Without its sign-in, a server can send a page in place of the file.
        if it.lost && !matches!(it.state, ST_FINISHED | ST_SEEDING) && it.finished == 0 {
            it.state = ST_FAILED;
            it.error = LOST.into();
        }
        Some(it)
    }
}

#[derive(Default)]
struct St {
    loaded: bool,
    items: Vec<Item>,
    next_id: u32,
    down_limit: u64,
    up_limit: u64,
    active: u32,
    ffmpeg: String,
    /// The options of all downloads.
    opts: Opts,
    /// The download limit that aria2 has now (tick_limits). None: aria2 is new.
    aria2_limit: Option<u64>,
    aria2_error: String,
    aria2_path: Option<PathBuf>,
    ytdlp_path: Option<PathBuf>,
    tools_at: Option<Instant>,
    dirty: bool,
    saved_at: Option<Instant>,
    last_global: Option<DlEvent>,
    marker: Option<bool>,
}

impl St {
    fn find(&mut self, id: u32) -> Option<&mut Item> {
        self.items.iter_mut().find(|i| i.id == id)
    }
    fn tools(&self) -> u32 {
        let mut t = 0;
        if self.aria2_path.is_some() {
            t |= TOOL_ARIA2;
        }
        if self.ytdlp_path.is_some() {
            t |= TOOL_YTDLP;
        }
        if !self.ffmpeg.is_empty() && Path::new(&self.ffmpeg).exists() {
            t |= TOOL_FFMPEG;
        }
        t
    }
    fn global(&self) -> DlEvent {
        let (mut down, mut up) = (0, 0);
        for i in &self.items {
            down += i.down;
            up += i.up;
        }
        DlEvent {
            id: 0,
            flags: self.tools(),
            error: self.aria2_error.clone(),
            done: self.down_limit,
            total: self.up_limit,
            peers: self.active,
            down,
            up,
            ..Default::default()
        }
    }
}

/// The downloads that can start now, in the order of the list. Files, torrents and videos share the places: `active` is
/// the most downloads at the same time of all kinds. A seeding torrent uses no place. A download whose program is missing
/// waits and blocks no other.
fn next_up(items: &[Item], active: u32, aria2: bool, ytdlp: bool) -> Vec<u32> {
    let running = items.iter().filter(|i| i.state == ST_ACTIVE).count();
    let free = (active as usize).saturating_sub(running);
    items
        .iter()
        .filter(|i| i.state == ST_QUEUED && if i.kind == K_VIDEO { ytdlp } else { i.aria() && aria2 })
        .take(free)
        .map(|i| i.id)
        .collect()
}

/// The part of the total limit that one video gets (0: no limit). aria2 is one more part when it downloads.
fn video_share(total: u64, videos: usize, files: bool) -> u64 {
    if total == 0 {
        return 0;
    }
    (total / (videos.max(1) + usize::from(files)) as u64).max(1)
}

/// The limit of aria2: what the running videos leave of the total (0: no limit).
fn aria2_share(total: u64, videos: &[u64]) -> u64 {
    if total == 0 {
        return 0;
    }
    total.saturating_sub(videos.iter().sum()).max(1024)
}

/// The smaller of two limits, where 0 is no limit.
fn least(a: u64, b: u64) -> u64 {
    match (a, b) {
        (0, x) | (x, 0) => x,
        (a, b) => a.min(b),
    }
}

/// The states of the files of one Metalink as one state.
fn join_status(parts: &[&Value]) -> Value {
    let sum = |k: &str| parts.iter().map(|v| n(v, k)).sum::<u64>().to_string();
    let any = |st: &str| parts.iter().find(|v| s(v, "status") == st);
    let lead = any("active").or(any("waiting")).or(any("paused")).or(any("error")).or(any("removed")).unwrap_or(&parts[0]);
    let mut v = (*lead).clone();
    for k in ["totalLength", "completedLength", "downloadSpeed", "uploadSpeed", "connections"] {
        v[k] = json!(sum(k));
    }
    v
}

/// What the check of a link found.
enum Found {
    File(String),
    Torrent(String),
    Video(String),
    Page(Vec<scan::Link>),
    /// The text, and true when the error can go away.
    Fail(String, bool),
}

/// What Dl::busy tells.
pub struct Busy {
    /// A download runs, or it starts in the next day.
    pub work: bool,
    pub bytes: u64,
    /// One waits for its time.
    pub waits: bool,
    /// The PC must not sleep: a download runs, and the user did not turn this off.
    pub awake: bool,
}

pub struct Dl {
    dir: PathBuf,
    st: Mutex<St>,
    aria: tokio::sync::Mutex<Option<Aria2>>,
    events: broadcast::Sender<DlEvent>,
    /// The windows that watch the list: a number and true for the window of this process.
    watchers: Mutex<Vec<(u64, bool)>>,
    started: AtomicBool,
    stop: AtomicBool,
    /// The client of the checks, and its proxy.
    http: Mutex<Option<(String, reqwest::Client)>>,
}

fn err(code: u16, msg: impl Into<String>) -> Reply {
    Reply::Error { code, message: msg.into() }
}

/// A path from aria2 (it can use "/") in the form of this system.
fn win_path(p: &str) -> String {
    if cfg!(windows) { p.replace('/', "\\") } else { p.into() }
}

/// The folder in `folder` that has all the files. The name in a torrent can have "..", a drive or characters that aria2 changes,
/// so only the real paths count. No such folder: `folder`.
fn own_folder(folder: &str, paths: &[String]) -> String {
    let first = |p: &String| match Path::new(p).strip_prefix(folder).ok()?.components().next()? {
        std::path::Component::Normal(n) => Some(n.to_owned()),
        _ => None,
    };
    match paths.first().and_then(first) {
        Some(n) if paths.iter().all(|p| first(p).as_ref() == Some(&n)) => Path::new(folder).join(n).to_string_lossy().into_owned(),
        _ => folder.to_owned(),
    }
}

fn local_torrent(url: &str) -> bool {
    let p = Path::new(url);
    p.is_absolute() && url.to_ascii_lowercase().ends_with(".torrent") && p.is_file()
}

impl Dl {
    pub fn new(dir: PathBuf) -> Arc<Dl> {
        let (events, _) = broadcast::channel(512);
        Arc::new(Dl {
            dir,
            // The tools now, so that the window does not say for a moment that aria2 is missing.
            st: Mutex::new(St {
                active: 3,
                next_id: 1,
                aria2_path: tools::find("aria2c", "CONQUEROR_ARIA2"),
                ytdlp_path: tools::find("yt-dlp", "CONQUEROR_YTDLP"),
                tools_at: Some(Instant::now()),
                ..Default::default()
            }),
            aria: tokio::sync::Mutex::new(None),
            events,
            watchers: Mutex::new(Vec::new()),
            started: AtomicBool::new(false),
            stop: AtomicBool::new(false),
            http: Mutex::new(None),
        })
    }

    fn file(&self) -> PathBuf {
        self.dir.join("downloads.json")
    }

    /// Reads the list. When the file is damaged, it stays as downloads.damaged.json and the copy of the save before it is
    /// used: a bad file must never become an empty list without a trace.
    fn load(&self) -> Option<Value> {
        let read = |p: &Path| -> Option<Value> {
            serde_json::from_slice::<Value>(&std::fs::read(p).ok()?).ok().filter(|v| v.get("items").is_some_and(|i| i.is_array()))
        };
        let main = self.file();
        if let Some(v) = read(&main) {
            return Some(v);
        }
        if main.exists() {
            let _ = std::fs::copy(&main, self.dir.join("downloads.damaged.json"));
        }
        read(&self.dir.join("downloads.json.bak"))
    }

    /// Reads the list and starts the timer, on the first request.
    fn ensure(self: &Arc<Self>) {
        if self.started.swap(true, Ordering::SeqCst) {
            return;
        }
        ytdlp::clear_cookies(&self.dir);
        let checks: Vec<u32> = {
            let mut st = self.st.lock().unwrap();
            {
                if let Some(v) = self.load() {
                    st.next_id = v.get("next").and_then(|x| x.as_u64()).unwrap_or(1).max(1) as u32;
                    st.down_limit = v.get("down").and_then(|x| x.as_u64()).unwrap_or(0);
                    st.up_limit = v.get("up").and_then(|x| x.as_u64()).unwrap_or(0);
                    st.opts = Opts::load(v.get("options").and_then(|x| x.as_str()).unwrap_or(""));
                    st.active = v.get("active").and_then(|x| x.as_u64()).unwrap_or(3).clamp(1, 20) as u32;
                    for it in v.get("items").and_then(|x| x.as_array()).into_iter().flatten() {
                        if let Some(mut i) = Item::from_json(it) {
                            // A download that ran starts again; the speeds of the last run are gone.
                            if i.state == ST_ACTIVE {
                                i.state = ST_QUEUED;
                            }
                            if st.next_id <= i.id {
                                st.next_id = i.id + 1;
                            }
                            st.items.push(i);
                        }
                    }
                }
            }
            st.loaded = true;
            st.items.iter().filter(|i| i.state == ST_CHECKING).map(|i| i.id).collect()
        };
        for id in checks {
            self.spawn_check(id);
        }
        let me = Arc::downgrade(self);
        tokio::spawn(async move {
            loop {
                tokio::time::sleep(Duration::from_secs(1)).await;
                let Some(dl) = me.upgrade() else { break };
                if dl.stop.load(Ordering::SeqCst) {
                    break;
                }
                dl.tick().await;
            }
        });
    }

    fn http(&self) -> Option<reqwest::Client> {
        let proxy = self.st.lock().unwrap().opts.get("proxy").unwrap_or("").to_owned();
        let mut http = self.http.lock().unwrap();
        if let Some((p, c)) = http.as_ref() {
            if *p == proxy {
                return Some(c.clone());
            }
        }
        let tls = crate::backend::tls_config().ok()?;
        let mut b = reqwest::Client::builder();
        if !proxy.is_empty() {
            b = b.proxy(reqwest::Proxy::all(&proxy).ok()?);
        }
        let c = b
            .use_preconfigured_tls(tls)
            .connect_timeout(Duration::from_secs(20))
            .read_timeout(Duration::from_secs(30))
            .user_agent(aria2::AGENT)
            .build()
            .ok()?;
        *http = Some((proxy, c.clone()));
        Some(c)
    }

    // ---- requests ----------------------------------------------------------------------------------------------

    /// Runs a download request and sends its replies. `own`: it comes from the window of this process.
    async fn request(self: &Arc<Self>, id: u32, req: Request, own: bool, out: &mpsc::Sender<Vec<u8>>) {
        let reply = match req {
            Request::DlAdd { url, folder, send_to, flags, start_at, limit, referrer, options } => {
                self.add(url, folder, send_to, flags, start_at, limit, referrer, &options).await
            }
            Request::DlWatch => return self.watch(id, own, out).await,
            Request::DlCtrl { id: n, op, value } => self.ctrl(n, op, value).await,
            Request::DlDetail { id: n, what } => self.detail(n, what).await,
            Request::DlSet { down, up, active, ffmpeg, options } => self.set(down, up, active, ffmpeg, &options).await,
            Request::DlOptions { id: n, options } => self.options(n, &options).await,
            Request::DlChoose { id: n, urls } => self.choose(n, urls).await,
            _ => err(proto::E_PROTOCOL, "The message is not valid."),
        };
        let _ = out.send(proto::write_reply(id, &reply)).await;
    }

    #[allow(clippy::too_many_arguments)]
    pub async fn add(
        self: &Arc<Self>,
        url: String,
        folder: String,
        send_to: String,
        flags: u32,
        start_at: u64,
        limit: u64,
        referrer: String,
        options: &str,
    ) -> Reply {
        self.ensure();
        let opts = match Opts::parse(options) {
            Ok(o) => o,
            Err(e) => return err(proto::E_INVALID, e),
        };
        let url = url.trim().to_owned();
        if url.is_empty() || url.len() > 8192 {
            return err(proto::E_INVALID, "The link is not valid.");
        }
        let dir = Path::new(&folder);
        if !dir.is_absolute() || !dir.is_dir() {
            return err(proto::E_INVALID, "The download folder doesn't exist.");
        }
        if !local_torrent(&url) {
            match url::Url::parse(url.strip_prefix("ytdlp:").unwrap_or(&url)) {
                Ok(u) if matches!(u.scheme(), "http" | "https" | "ftp" | "sftp" | "magnet") => {}
                _ => return err(proto::E_INVALID, "Conqueror can download http, https, ftp, sftp and magnet links, and .torrent files."),
            }
        }
        let id = {
            let mut st = self.st.lock().unwrap();
            if st.items.len() >= MAX_ITEMS {
                return err(proto::E_INVALID, "The list has 5000 downloads. Clear the finished downloads first.");
            }
            // Two downloads of one link into one folder write the same file.
            let link = url.strip_prefix("ytdlp:").unwrap_or(&url);
            let audio = flags & FL_AUDIO;
            let same = |i: &&Item| {
                i.url == link
                    && (i.folder == folder || opts::type_folder(&i.name).is_some_and(|t| Path::new(&folder).join(t) == Path::new(&i.folder)))
                    // The row of a page is not a download: its video or a file has the same link.
                    && !matches!(i.state, ST_FINISHED | ST_SEEDING | ST_FAILED | ST_CHOOSE)
                    && i.opts.get("name") == opts.get("name")
                    // A video in two sizes, or its sound too, gives two files.
                    && (i.kind != K_VIDEO || (i.opts == opts && i.flags & FL_AUDIO == audio))
            };
            if let Some(i) = st.items.iter().find(same) {
                return err(proto::E_INVALID, format!("{IN_LIST}: {}", i.name));
            }
            let id = st.next_id;
            st.next_id += 1;
            let mut it = Item {
                id,
                folder,
                send_to,
                flags: flags & (FL_AUDIO | FL_PAUSED),
                start_at,
                limit,
                referrer,
                opts,
                added: now_ms(),
                gid0: aria2::new_gid(),
                ..Default::default()
            };
            it.gid = it.gid0.clone();
            it.name = match url::Url::parse(&url) {
                Ok(u) => scan::name_of(&u),
                Err(_) => Path::new(&url).file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default(),
            };
            if let Some(name) = it.opts.get("name").filter(|_| !url.starts_with("magnet:") && !local_torrent(&url)) {
                it.name = name.to_owned();   // the name of the user, also before the download starts
            }
            if let Some(page) = url.strip_prefix("ytdlp:") {
                it.kind = K_VIDEO;
                it.url = page.to_owned();
                it.state = ST_QUEUED;
            } else {
                it.url = url;
                it.state = ST_CHECKING;
            }
            if flags & FL_PAUSED != 0 && it.kind == K_VIDEO {
                it.state = ST_PAUSED;
                it.flags &= !FL_PAUSED;
            }
            if start_at > now_ms() + 1000 {
                it.state = ST_SCHEDULED;
            }
            let check = it.state == ST_CHECKING;
            st.items.push(it);
            st.dirty = true;
            st.saved_at = None;
            (id, check)
        };
        if id.1 {
            self.spawn_check(id.0);
        }
        self.publish();
        Reply::NetStarted { id: id.0 }
    }

    /// The window that learns that a download finished now: it runs the rules and sends the file to a computer, and that must
    /// occur one time. The window of this process (`own`) comes first.
    fn lead(&self) -> Option<u64> {
        let w = self.watchers.lock().unwrap();
        w.iter().find(|x| x.1).or(w.first()).map(|x| x.0)
    }

    /// Sends the list, then each change.
    pub async fn watch(self: &Arc<Self>, id: u32, own: bool, out: &mpsc::Sender<Vec<u8>>) {
        self.ensure();
        let mut rx = self.events.subscribe();
        struct Gone<'a>(&'a Dl, u64);
        impl Drop for Gone<'_> {
            fn drop(&mut self) {
                self.0.watchers.lock().unwrap().retain(|w| w.0 != self.1);
            }
        }
        static NEXT: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1);
        let me = Gone(self, NEXT.fetch_add(1, Ordering::SeqCst));
        self.watchers.lock().unwrap().push((me.1, own));
        // The rows of this window: one that is late missed the events of downloads that are gone.
        let mut has = std::collections::HashSet::new();
        let all = self.snapshot();
        for e in all {
            has.insert(e.id);
            if out.send(proto::write_reply(id, &Reply::DlEvent(e))).await.is_err() {
                return;
            }
        }
        loop {
            match rx.recv().await {
                Ok(mut e) => {
                    if self.lead() != Some(me.1) {
                        e.flags &= !FL_JUST_FINISHED;
                    }
                    if e.state == ST_REMOVED {
                        has.remove(&e.id);
                    } else {
                        has.insert(e.id);
                    }
                    if out.send(proto::write_reply(id, &Reply::DlEvent(e))).await.is_err() {
                        return;
                    }
                }
                Err(broadcast::error::RecvError::Lagged(_)) => {
                    let mut all = self.snapshot();
                    let now = all.iter().map(|e| e.id).collect();
                    all.extend(has.difference(&now).map(|&id| DlEvent { id, state: ST_REMOVED, ..Default::default() }));
                    has = now;
                    for e in all {
                        if out.send(proto::write_reply(id, &Reply::DlEvent(e))).await.is_err() {
                            return;
                        }
                    }
                }
                Err(broadcast::error::RecvError::Closed) => return,
            }
        }
    }

    fn snapshot(&self) -> Vec<DlEvent> {
        let st = self.st.lock().unwrap();
        let mut v = vec![st.global()];
        for (i, it) in st.items.iter().enumerate() {
            let mut e = it.event(i as u32);
            e.flags &= !FL_JUST_FINISHED;
            v.push(e);
        }
        v
    }

    /// New options of one download. aria2 starts a running download again for some of them; so does yt-dlp for all.
    pub async fn options(self: &Arc<Self>, id: u32, options: &str) -> Reply {
        self.ensure();
        let new = match Opts::parse(options) {
            Ok(o) => o,
            Err(e) => return err(proto::E_INVALID, e),
        };
        let (gids, live, opts, picked) = {
            let mut st = self.st.lock().unwrap();
            let all = st.opts.clone();
            let Some(it) = st.find(id) else { return err(proto::E_NOT_FOUND, "The download is not in the list.") };
            if it.state == ST_FINISHED {
                return err(proto::E_INVALID, "This download is complete.");
            }
            let picked = it.picks() && new.get("files").is_some();
            it.lost &= !new.secret();
            it.opts.merge(new);
            if picked {
                it.opts.remove("pick");
            }
            // aria2 refuses new options for a download that failed. Retry gives them to it.
            let live = it.aria() && it.in_aria2 && it.state != ST_FAILED;
            let r = (it.gids(), live, opts::aria2(&it.opts, &all, it.kind == K_TORRENT), picked);
            st.dirty = true;
            st.saved_at = None;
            r
        };
        if live {
            for g in gids {
                if let Err(e) = self.aria_call("aria2.changeOption", vec![json!(g), Value::Object(opts.clone())]).await {
                    return err(proto::E_INVALID, format!("aria2 did not take the options: {e}"));
                }
            }
        }
        if picked {
            self.resume(id).await;
        }
        self.restart_videos(Some(id)).await;
        self.publish();
        Reply::Ok
    }

    pub async fn set(self: &Arc<Self>, down: u64, up: u64, active: u32, ffmpeg: String, options: &str) -> Reply {
        self.ensure();
        let new = match Opts::parse(options) {
            Ok(o) => o,
            Err(e) => return err(proto::E_INVALID, e),
        };
        // yt-dlp reads these at its start. Each window sends the settings, so equal values must not stop a download.
        let restart = {
            let mut st = self.st.lock().unwrap();
            let restart = st.ffmpeg != ffmpeg;   // tick_limits gives a new speed limit to the videos
            st.down_limit = down;
            st.up_limit = up;
            st.active = active.clamp(1, 20);
            st.ffmpeg = ffmpeg;
            st.opts = new;   // the next start of each download reads them
            st.dirty = true;
            st.saved_at = None;
            restart
        };
        let a = self.aria.lock().await;
        if let Some(a) = a.as_ref() {
            let _ = a.call("aria2.changeGlobalOption", vec![json!({ "max-overall-upload-limit": up.to_string() })]).await;
        }
        drop(a);
        self.tick_limits().await;
        if restart {
            self.restart_videos(None).await;
        }
        self.publish();
        Reply::Ok
    }

    pub async fn choose(self: &Arc<Self>, id: u32, urls: Vec<String>) -> Reply {
        self.ensure();
        let (folder, send_to, flags, page, limit, options) = {
            let mut st = self.st.lock().unwrap();
            let Some(it) = st.find(id) else { return err(proto::E_NOT_FOUND, "The download is not in the list.") };
            if it.state != ST_CHOOSE {
                return err(proto::E_INVALID, "This download has no links to select.");
            }
            // Only links that the scan found: a chosen link never comes from anywhere else.
            if urls.iter().any(|u| !it.links.iter().any(|l| &l.url == u)) {
                return err(proto::E_INVALID, "A link is not on the page.");
            }
            (it.folder.clone(), it.send_to.clone(), it.flags, it.url.clone(), it.limit, it.opts.clone())
        };
        let mut bad = None;
        for u in urls {
            let o = options.for_link(&page, &u);
            match self.add(u, folder.clone(), send_to.clone(), flags, 0, limit, page.clone(), &o).await {
                Reply::Error { message, .. } if message.starts_with(IN_LIST) => {}
                r @ Reply::Error { .. } => bad = Some(r),
                _ => {}
            }
        }
        if let Some(r) = bad {
            return r;   // the page stays, so the user can try again
        }
        self.remove_item(id);
        Reply::Ok
    }

    pub async fn ctrl(self: &Arc<Self>, id: u32, op: u8, value: u64) -> Reply {
        self.ensure();
        let ids: Vec<u32> = {
            let st = self.st.lock().unwrap();
            if id == 0 {
                st.items.iter().map(|i| i.id).collect()
            } else if st.items.iter().any(|i| i.id == id) {
                vec![id]
            } else {
                return err(proto::E_NOT_FOUND, "The download is not in the list.");
            }
        };
        match op {
            OP_PAUSE => {
                for i in ids {
                    self.pause(i).await;
                }
            }
            OP_RESUME => {
                // "Resume all" leaves a torrent alone that waits for a selection of its files.
                let wait: Vec<u32> = self.st.lock().unwrap().items.iter().filter(|i| id == 0 && i.picks()).map(|i| i.id).collect();
                for i in ids.into_iter().filter(|i| !wait.contains(i)) {
                    self.resume(i).await;
                }
            }
            OP_REMOVE if id != 0 => self.remove(id, false).await,
            OP_REMOVE_FILES if id != 0 => self.remove(id, true).await,
            OP_STOP_SEEDING => {
                for i in ids {
                    self.stop_seeding(i).await;
                }
            }
            OP_TOP | OP_UP | OP_DOWN | OP_BOTTOM if id != 0 => self.move_item(id, op),
            OP_LIMIT if id != 0 => self.limit(id, value).await,
            OP_RETRY => {
                for i in ids {
                    self.retry(i).await;
                }
            }
            OP_START_NOW if id != 0 => self.start_now(id).await,
            OP_SCHEDULE if id != 0 => self.schedule(id, value).await,
            OP_CLEAR => {
                let gone: Vec<u32> = {
                    let st = self.st.lock().unwrap();
                    st.items
                        .iter()
                        .filter(|i| ids.contains(&i.id) && matches!(i.state, ST_FINISHED | ST_FAILED))
                        .map(|i| i.id)
                        .collect()
                };
                for i in gone {
                    self.remove(i, false).await;
                }
            }
            _ => return err(proto::E_INVALID, "This operation is not valid."),
        }
        self.publish();
        Reply::Ok
    }

    pub async fn detail(self: &Arc<Self>, id: u32, what: u8) -> Reply {
        self.ensure();
        let (gid, in_aria2, files, links, log, kind) = {
            let mut st = self.st.lock().unwrap();
            let Some(it) = st.find(id) else { return err(proto::E_NOT_FOUND, "The download is not in the list.") };
            // A finished download has its files in the list; aria2 forgot it.
            let live = it.in_aria2 && (it.files.is_empty() || what != WHAT_FILES);
            (it.gid.clone(), live, it.files.clone(), it.links.clone(), it.log.clone(), it.kind)
        };
        let mut text = String::new();
        let clean = |s: &str| s.replace(['\t', '\n', '\r'], " ");
        match what {
            WHAT_LINKS => {
                for l in links {
                    text.push_str(&format!("{}\t{}\t{}\n", clean(&l.url), l.kind, clean(&l.name)));
                }
            }
            WHAT_LOG => {
                for l in log {
                    text.push_str(&clean(&l));
                    text.push('\n');
                }
            }
            WHAT_FILES | WHAT_PEERS | WHAT_TRACKERS if in_aria2 && (kind == K_FILE || kind == K_TORRENT) => {
                let a = self.aria.lock().await;
                let Some(a) = a.as_ref() else { return Reply::NetText { text } };
                match what {
                    WHAT_FILES => {
                        if let Ok(Value::Array(fs)) = a.call("aria2.getFiles", vec![json!(gid)]).await {
                            for f in fs {
                                text.push_str(&format!(
                                    "{}\t{}\t{}\t{}\n",
                                    clean(&win_path(s(&f, "path"))),
                                    n(&f, "length"),
                                    n(&f, "completedLength"),
                                    if s(&f, "selected") == "false" { 0 } else { 1 }
                                ));
                            }
                        }
                    }
                    WHAT_PEERS => {
                        let pieces = a
                            .call("aria2.tellStatus", vec![json!(gid), json!(["numPieces"])])
                            .await
                            .map(|v| n(&v, "numPieces"))
                            .unwrap_or(0);
                        if let Ok(Value::Array(ps)) = a.call("aria2.getPeers", vec![json!(gid)]).await {
                            for p in ps {
                                text.push_str(&format!(
                                    "{}:{}\t{}\t{}\t{}\t{}\t{}\n",
                                    s(&p, "ip"),
                                    s(&p, "port"),
                                    clean(&aria2::client_of(s(&p, "peerId"))),
                                    n(&p, "downloadSpeed"),
                                    n(&p, "uploadSpeed"),
                                    aria2::percent_of(s(&p, "bitfield"), pieces),
                                    if s(&p, "seeder") == "true" { 1 } else { 0 }
                                ));
                            }
                        }
                    }
                    _ => {
                        if let Ok(v) = a.call("aria2.tellStatus", vec![json!(gid), json!(["bittorrent"])]).await {
                            let tiers = v.get("bittorrent").and_then(|b| b.get("announceList")).and_then(|l| l.as_array());
                            for (t, tier) in tiers.into_iter().flatten().enumerate() {
                                for u in tier.as_array().into_iter().flatten() {
                                    text.push_str(&format!("{}\t{}\n", clean(u.as_str().unwrap_or("")), t + 1));
                                }
                            }
                        }
                    }
                }
            }
            WHAT_FILES => {
                for f in files {
                    let size = std::fs::metadata(&f).map(|m| m.len()).unwrap_or(0);
                    text.push_str(&format!("{}\t{size}\t{size}\t1\n", clean(&f)));
                }
            }
            WHAT_PEERS | WHAT_TRACKERS => {}
            _ => return err(proto::E_INVALID, "This detail is not valid."),
        }
        Reply::NetText { text }
    }

    /// The work of this process without a window (seeds do not count).
    pub fn busy(self: &Arc<Self>) -> Busy {
        self.ensure();
        let st = self.st.lock().unwrap();
        let soon = now_ms() + 24 * 3_600_000;
        let waits = st.items.iter().any(|i| i.state == ST_SCHEDULED && i.start_at < soon);
        let runs = st.items.iter().any(|i| matches!(i.state, ST_CHECKING | ST_QUEUED | ST_ACTIVE));
        Busy { work: runs || waits, bytes: st.items.iter().map(|i| i.done).sum(), waits, awake: runs && st.opts.get("awake") != Some("0") }
    }

    /// The app closed the pipe: yt-dlp and aria2 stop, and the list is saved.
    pub async fn shutdown(&self) {
        self.stop.store(true, Ordering::SeqCst);
        let pids: Vec<u32> = {
            let mut st = self.st.lock().unwrap();
            let p = st.items.iter_mut().filter_map(|i| {
                i.run += 1;
                i.pid.take()
            });
            p.collect()
        };
        for p in pids {
            crate::win::kill_tree(p).await;
        }
        if let Some(a) = self.aria.lock().await.take() {
            a.stop().await;
        }
        let started = self.started.load(Ordering::SeqCst);
        if started {
            self.save(true);
        }
    }

    // ---- operations ----------------------------------------------------------------------------------------------

    async fn aria_call(&self, method: &str, params: Vec<Value>) -> Result<Value, String> {
        let a = self.aria.lock().await;
        match a.as_ref() {
            Some(a) => a.call(method, params).await,
            None => Err("aria2 does not run.".into()),
        }
    }

    /// One call for each GID of a download.
    async fn aria_each(&self, method: &str, gids: &[String]) {
        for g in gids {
            let _ = self.aria_call(method, vec![json!(g)]).await;
        }
    }

    async fn pause(self: &Arc<Self>, id: u32) {
        let (gids, aria, pid) = {
            let mut st = self.st.lock().unwrap();
            let Some(it) = st.find(id) else { return };
            // A link in the check stops too: its result is ignored (spawn_check), and Resume checks it again.
            if !matches!(it.state, ST_CHECKING | ST_QUEUED | ST_ACTIVE | ST_SCHEDULED | ST_SEEDING) {
                return;
            }
            it.state = ST_PAUSED;
            it.down = 0;
            it.up = 0;
            it.run += 1;
            st.dirty = true;
            let it = st.find(id).unwrap();
            (it.gids(), it.aria() && it.in_aria2, it.pid.take())
        };
        if aria {
            self.aria_each("aria2.forcePause", &gids).await;
        }
        if let Some(p) = pid {
            crate::win::kill_tree(p).await;
        }
    }

    /// The download waits for a place again; the timer starts it (next_up), also when aria2 has it paused.
    async fn resume(self: &Arc<Self>, id: u32) {
        let check = {
            let mut st = self.st.lock().unwrap();
            let Some(it) = st.find(id) else { return };
            if it.state != ST_PAUSED {
                return;
            }
            if it.picks() {
                it.opts.remove("pick");   // all its files: the next start of aria2 must not wait for a selection again
            }
            let check = it.kind == K_UNKNOWN;
            it.state = if check { ST_CHECKING } else { ST_QUEUED };
            it.error.clear();
            it.flags &= !FL_PAUSED;
            st.dirty = true;
            check
        };
        if check {
            self.spawn_check(id);
        }
    }

    /// `files`: also deletes what a download that is not complete wrote until now.
    async fn remove(self: &Arc<Self>, id: u32, files: bool) {
        // The timer gives downloads to aria2 and takes them back. It must not do this between the look at the item and the end
        // of the remove: aria2 then writes files that nothing deletes. The timer holds the same lock.
        let owned = self.st.lock().unwrap().find(id).is_some_and(|it| it.aria() || it.kind == K_UNKNOWN);
        let guard = if owned { Some(self.aria.lock().await) } else { None };
        let a = guard.as_ref().and_then(|g| g.as_ref());
        let (gids, aria, pid, it) = {
            let mut st = self.st.lock().unwrap();
            let Some(it) = st.find(id) else { return };
            it.run += 1;
            (it.gids(), it.aria() && it.in_aria2, it.pid.take(), it.clone())
        };
        let files = files && !matches!(it.state, ST_FINISHED | ST_SEEDING) && it.finished == 0;
        let mut paths = it.parts.clone();
        if let Some(a) = a.filter(|_| files && aria) {
            for g in &gids {
                if let Ok(Value::Array(fs)) = a.call("aria2.getFiles", vec![json!(g)]).await {
                    paths.extend(fs.iter().map(|f| win_path(s(f, "path"))).filter(|p| !p.is_empty()));
                }
            }
        }
        if files && paths.is_empty() && it.kind == K_FILE {
            paths.push(Path::new(&it.folder).join(&it.name).to_string_lossy().into_owned());
        }
        if let Some(a) = a.filter(|_| aria) {
            for g in &gids {
                let _ = a.call("aria2.forceRemove", vec![json!(g)]).await;
            }
        }
        if let Some(p) = pid {
            crate::win::kill_tree(p).await;
        }
        if let Some(a) = a.filter(|_| files && aria) {
            // aria2 writes its control file one more time before it lets a download go.
            let end = Instant::now() + Duration::from_secs(10);
            for g in &gids {
                while Instant::now() < end {
                    match a.call("aria2.tellStatus", vec![json!(g), json!(["status"])]).await {
                        Ok(v) if matches!(s(&v, "status"), "removed" | "complete" | "error") => break,
                        Err(e) if e.contains("GID") => break,   // aria2 does not have it any more
                        _ => {}
                    }
                    tokio::time::sleep(Duration::from_millis(100)).await;
                }
            }
        }
        if files {
            let _ = tokio::task::spawn_blocking(move || {
                for _ in 0..20 {
                    if tools::delete_parts(&it.folder, &it.name, &paths, it.aria(), it.kind == K_FILE, it.added) {
                        break;
                    }
                    std::thread::sleep(Duration::from_millis(150));
                }
            })
            .await;
        }
        self.remove_item(id);
    }

    /// The seeding ends, and the download is finished.
    async fn stop_seeding(self: &Arc<Self>, id: u32) {
        let gids = {
            let mut st = self.st.lock().unwrap();
            let Some(it) = st.find(id) else { return };
            // A paused seed has its files and its end too.
            if !(it.state == ST_SEEDING || (it.state == ST_PAUSED && it.finished != 0)) {
                return;
            }
            let g = it.gids();
            it.state = ST_FINISHED;
            it.down = 0;
            it.up = 0;
            it.forget_aria2();
            st.dirty = true;
            g
        };
        self.aria_each("aria2.forceRemove", &gids).await;
    }

    fn remove_item(&self, id: u32) {
        let mut st = self.st.lock().unwrap();
        st.items.retain(|i| i.id != id);
        st.dirty = true;
        st.saved_at = None;
        let _ = self.events.send(DlEvent { id, state: ST_REMOVED, ..Default::default() });
    }

    fn move_item(self: &Arc<Self>, id: u32, op: u8) {
        let mut st = self.st.lock().unwrap();
        let Some(i) = st.items.iter().position(|x| x.id == id) else { return };
        let it = st.items.remove(i);
        let last = st.items.len();
        let to = match op {
            OP_TOP => 0,
            OP_UP => i.saturating_sub(1),
            OP_DOWN => (i + 1).min(last),
            _ => last,
        };
        st.items.insert(to, it);
        st.dirty = true;
    }

    async fn limit(self: &Arc<Self>, id: u32, value: u64) {
        let (gids, aria) = {
            let mut st = self.st.lock().unwrap();
            let Some(it) = st.find(id) else { return };
            it.limit = value;
            st.dirty = true;
            let it = st.find(id).unwrap();
            (it.gids(), it.aria() && it.in_aria2)
        };
        if aria {
            for g in gids {
                let _ = self.aria_call("aria2.changeOption", vec![json!(g), json!({"max-download-limit": value.to_string()})]).await;
            }
        }
        self.restart_videos(Some(id)).await;
    }

    /// yt-dlp reads its limit at the start: a running download starts again (it continues its .part file).
    async fn restart_videos(self: &Arc<Self>, only: Option<u32>) {
        let pids: Vec<u32> = {
            let mut st = self.st.lock().unwrap();
            let mut p = Vec::new();
            for it in st.items.iter_mut() {
                if it.kind == K_VIDEO && it.state == ST_ACTIVE && only.is_none_or(|o| o == it.id) {
                    it.run += 1;
                    it.state = ST_QUEUED;
                    if let Some(x) = it.pid.take() {
                        p.push(x);
                    }
                }
            }
            p
        };
        for p in pids {
            crate::win::kill_tree(p).await;
        }
    }

    async fn retry(self: &Arc<Self>, id: u32) {
        let (gids, aria, check) = {
            let mut st = self.st.lock().unwrap();
            let Some(it) = st.find(id) else { return };
            if it.state != ST_FAILED || it.lost {
                return;
            }
            it.error.clear();
            it.tries = 0;
            let check = it.kind == K_UNKNOWN || it.kind == K_PAGE;
            it.state = if check { ST_CHECKING } else { ST_QUEUED };
            if check {
                it.kind = K_UNKNOWN;
            }
            let mut gids = it.gids();
            gids.push(it.gid0.clone());
            let r = (gids, it.aria() && it.in_aria2, check);
            it.forget_aria2();
            st.dirty = true;
            r
        };
        if aria {
            for g in gids {
                let _ = self.aria_call("aria2.removeDownloadResult", vec![json!(g)]).await;
            }
        }
        if check {
            self.spawn_check(id);
        }
    }

    async fn start_now(self: &Arc<Self>, id: u32) {
        {
            let mut st = self.st.lock().unwrap();
            let Some(it) = st.find(id) else { return };
            if it.state != ST_SCHEDULED {
                return;
            }
            it.start_at = 0;
            st.dirty = true;
        }
        self.due(id).await;
    }

    async fn schedule(self: &Arc<Self>, id: u32, at: u64) {
        let (gids, aria, pid, failed) = {
            let mut st = self.st.lock().unwrap();
            let Some(it) = st.find(id) else { return };
            if !matches!(it.state, ST_QUEUED | ST_ACTIVE | ST_PAUSED | ST_SCHEDULED | ST_FAILED) {
                return;
            }
            if it.lost {
                return;
            }
            let failed = it.state == ST_FAILED;
            it.start_at = at;
            it.state = ST_SCHEDULED;
            it.run += 1;
            it.down = 0;
            let r = (it.gids(), it.aria() && it.in_aria2, it.pid.take(), failed);
            if failed {
                it.error.clear();
                it.tries = 0;
                it.forget_aria2();
            }
            st.dirty = true;
            r
        };
        if aria && failed {
            for g in &gids {
                let _ = self.aria_call("aria2.removeDownloadResult", vec![json!(g)]).await;
            }
        } else if aria {
            self.aria_each("aria2.forcePause", &gids).await;
        }
        if let Some(p) = pid {
            crate::win::kill_tree(p).await;
        }
    }

    /// A scheduled download whose time came.
    async fn due(self: &Arc<Self>, id: u32) {
        let check = {
            let mut st = self.st.lock().unwrap();
            let Some(it) = st.find(id) else { return };
            let check = it.kind == K_UNKNOWN;
            it.state = if check { ST_CHECKING } else { ST_QUEUED };
            it.error.clear();
            st.dirty = true;
            check
        };
        if check {
            self.spawn_check(id);
        }
    }

    // ---- the check of a link -----------------------------------------------------------------------------------

    fn spawn_check(self: &Arc<Self>, id: u32) {
        let me = self.clone();
        tokio::spawn(async move {
            let (url, ytdlp, opts, all, referrer) = {
                let mut st = me.st.lock().unwrap();
                if st.ytdlp_path.is_none() {
                    // A check can come before the first look of the timer (the list at start).
                    st.ytdlp_path = tools::find("yt-dlp", "CONQUEROR_YTDLP");
                }
                let yt = st.ytdlp_path.clone();
                let all = st.opts.clone();
                let Some(it) = st.find(id) else { return };
                (it.url.clone(), yt, it.opts.clone(), all, it.referrer.clone())
            };
            let found = me.classify(&url, ytdlp.as_deref(), &opts, &all, &referrer).await;
            let mut st = me.st.lock().unwrap();
            let retry = st.opts.get("retry") != Some("0");
            let Some(it) = st.find(id) else { return };
            if it.state != ST_CHECKING {
                return;
            }
            let by_type = all.on("bytype");
            let paused = it.flags & FL_PAUSED != 0;
            if !matches!(found, Found::Fail(..)) {
                it.flags &= !FL_PAUSED;
            }
            match &found {
                Found::File(name) | Found::Torrent(name) if !name.is_empty() => {
                    it.name = it.opts.get("name").filter(|_| matches!(found, Found::File(_))).unwrap_or(name).to_owned()
                }
                _ => {}
            }
            match &found {
                Found::File(_) => {
                    it.kind = K_FILE;
                    // A second check (retry) finds the folder of the type already there.
                    if let Some(t) = opts::type_folder(&it.name).filter(|t| by_type && !Path::new(&it.folder).ends_with(t)) {
                        let to = Path::new(&it.folder).join(t);
                        if std::fs::create_dir_all(&to).is_ok() {
                            it.folder = to.to_string_lossy().into_owned();
                        }
                    }
                    it.state = if paused { ST_PAUSED } else { ST_QUEUED };
                }
                Found::Torrent(_) => {
                    it.kind = K_TORRENT;
                    it.state = if paused { ST_PAUSED } else { ST_QUEUED };
                }
                Found::Video(title) => {
                    it.kind = K_VIDEO;
                    it.state = if paused { ST_PAUSED } else { ST_QUEUED };
                    if !title.is_empty() {
                        it.name = title.clone();
                    }
                }
                Found::Page(links) => {
                    it.kind = K_PAGE;
                    it.state = ST_CHOOSE;
                    if paused {
                        it.flags |= FL_PAUSED;   // for the links that the user selects
                    }
                    it.links = links.clone();
                    it.log(format!("The page has {} links.", links.len()));
                }
                Found::Fail(msg, soft) => it.fail(msg.clone(), *soft && retry),
            }
            st.dirty = true;
            st.saved_at = None;
            drop(st);
            me.publish();
        });
    }

    async fn classify(&self, url: &str, ytdlp: Option<&Path>, opts: &Opts, all: &Opts, referrer: &str) -> Found {
        if local_torrent(url) {
            return Found::Torrent(Path::new(url).file_stem().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default());
        }
        let Ok(u) = url::Url::parse(url) else { return Found::Fail("The link is not valid.".into(), false) };
        match u.scheme() {
            "magnet" => return Found::Torrent(scan::name_of(&u)),
            "ftp" | "sftp" => return Found::File(scan::name_of(&u)),
            _ => {}
        }
        if scan::kind_of(&u) == "torrent" {
            return Found::Torrent(String::new());
        }
        let Some(http) = self.http() else { return Found::File(scan::name_of(&u)) };
        let mut get = http.get(u.clone());
        if let Some(user) = opts.get("user") {
            get = get.basic_auth(user, opts.get("pass"));
        }
        if let Some(c) = opts.get("cookie") {
            get = get.header(reqwest::header::COOKIE, c);
        }
        if let Some((k, v)) = opts.get("header").and_then(|h| h.split_once(':')) {
            get = get.header(k, v.trim());
        }
        if !referrer.is_empty() {
            get = get.header(reqwest::header::REFERER, referrer);
        }
        let resp = match get.send().await {
            Ok(r) => r,
            Err(e) => {
                let why = if e.is_timeout() {
                    "The server did not answer in time."
                } else if e.is_connect() {
                    "Conqueror could not connect to the server."
                } else {
                    "The request failed."
                };
                return Found::Fail(why.into(), true);
            }
        };
        let status = resp.status();
        if status == reqwest::StatusCode::NOT_FOUND || status == reqwest::StatusCode::GONE {
            return Found::Fail(format!("The server has no file at this link ({}).", status.as_u16()), false);
        }
        if status == reqwest::StatusCode::UNAUTHORIZED {
            return Found::Fail("The server asks for a user name and a password. Add the link again with them.".into(), false);
        }
        if matches!(status.as_u16(), 429 | 500 | 502 | 503 | 504) {
            return Found::Fail(format!("The server is busy ({}).", status.as_u16()), true);
        }
        let final_url = resp.url().clone();
        let ctype = resp.headers().get(reqwest::header::CONTENT_TYPE).and_then(|v| v.to_str().ok()).unwrap_or("").to_ascii_lowercase();
        let html = ctype.starts_with("text/html") || ctype.starts_with("application/xhtml");
        if !status.is_success() || !html {
            let name = resp
                .headers()
                .get(reqwest::header::CONTENT_DISPOSITION)
                .and_then(|v| disposition_name(&String::from_utf8_lossy(v.as_bytes())))
                .unwrap_or_else(|| scan::name_of(&final_url));
            // A link such as "download.php?id=3" can give a torrent too. aria2 follows it by the same type.
            if status.is_success() && ctype.starts_with("application/x-bittorrent") {
                return Found::Torrent(String::new());
            }
            return Found::File(name);
        }
        // A page: what yt-dlp knows, then the links.
        let mut body = Vec::new();
        let mut resp = resp;
        while body.len() < MAX_PAGE {
            match resp.chunk().await {
                Ok(Some(c)) => body.extend_from_slice(&c),
                _ => break,
            }
        }
        body.truncate(MAX_PAGE);
        let probe = match ytdlp {
            Some(y) => {
                // Only what the page needs before it shows its video.
                let mut o = opts.clone();
                ["quality", "container", "subs", "autosubs", "sponsor", "meta", "cut", "items"].iter().for_each(|k| o.remove(k));
                let mut more = opts::ytdlp(&o, all, false);
                more.0.extend(ytdlp::runtime());
                let cookies = opts::cookie_file(&o, all).and_then(|f| ytdlp::Cookies::copy(f, &self.dir).ok());
                more.0.extend(cookies.iter().flat_map(|c| c.args()));
                ytdlp::probe(y, url, &more).await
            }
            None => None,
        };
        if let Some(p) = &probe {
            if !p.generic() {
                return Found::Video(p.title.clone());
            }
        }
        let mut links = scan::scan(&String::from_utf8_lossy(&body), &final_url);
        if let Some(p) = probe {
            let name = if p.title.is_empty() { "Video on the page".to_owned() } else { p.title };
            links.insert(0, scan::Link { url: format!("ytdlp:{url}"), kind: "found".into(), name });
            links.truncate(scan::MAX_LINKS);
        }
        if links.is_empty() {
            return Found::Fail("The page has no links to files.".into(), false);
        }
        Found::Page(links)
    }

    // ---- the timer ---------------------------------------------------------------------------------------------

    async fn tick(self: &Arc<Self>) {
        // The tools: look again every 5 s while one is missing (winget can install it now).
        {
            let mut st = self.st.lock().unwrap();
            let stale = st.tools_at.is_none_or(|t| t.elapsed() > Duration::from_secs(5));
            if stale && (st.aria2_path.is_none() || st.ytdlp_path.is_none()) {
                st.aria2_path = tools::find("aria2c", "CONQUEROR_ARIA2");
                st.ytdlp_path = tools::find("yt-dlp", "CONQUEROR_YTDLP");
                st.tools_at = Some(Instant::now());
            }
        }
        // Scheduled downloads whose time came.
        let due: Vec<u32> = {
            let st = self.st.lock().unwrap();
            let now = now_ms();
            st.items.iter().filter(|i| i.state == ST_SCHEDULED && i.start_at <= now).map(|i| i.id).collect()
        };
        for id in due {
            self.due(id).await;
        }
        self.tick_aria2().await;
        self.tick_videos();
        self.tick_limits().await;
        self.publish();
        self.save(false);
    }

    async fn tick_aria2(self: &Arc<Self>) {
        let (needed, exe, dir, down, up) = {
            let st = self.st.lock().unwrap();
            let needed = st.items.iter().any(|i| i.aria() && matches!(i.state, ST_QUEUED | ST_ACTIVE | ST_SEEDING));
            (needed, st.aria2_path.clone(), self.dir.clone(), st.down_limit, st.up_limit)
        };
        let mut guard = self.aria.lock().await;
        if self.stop.load(Ordering::SeqCst) {
            return;   // shutdown stopped aria2 while this waited
        }
        let dead = guard.as_mut().is_some_and(|a| !a.alive());
        if dead {
            *guard = None;
            let mut st = self.st.lock().unwrap();
            st.aria2_error = "aria2 stopped. Conqueror starts it again.".into();
            st.aria2_limit = None;
            st.items.iter_mut().for_each(Item::forget_aria2);
        }
        if guard.is_none() {
            if !needed {
                return;
            }
            let Some(exe) = exe else {
                self.st.lock().unwrap().aria2_error = "aria2 is not installed.".into();
                return;
            };
            let _ = crate::win::private_dir(&dir);
            match Aria2::start(&aria2::Start { exe: &exe, dir: &dir, down, up }).await {
                Ok(a) => {
                    *guard = Some(a);
                    let mut st = self.st.lock().unwrap();
                    st.aria2_error.clear();
                    st.aria2_limit = None;
                    st.items.iter_mut().for_each(Item::forget_aria2);
                }
                Err(e) => {
                    self.st.lock().unwrap().aria2_error = e;
                    return;
                }
            }
        }
        let Some(a) = guard.as_ref() else { return };

        // The downloads that get a place now. aria2 has some of them paused.
        let wake: Vec<String> = {
            let mut st = self.st.lock().unwrap();
            let next = next_up(&st.items, st.active, true, st.ytdlp_path.is_some());
            let mut wake = Vec::new();
            for it in st.items.iter_mut().filter(|i| i.aria() && next.contains(&i.id)) {
                it.state = ST_ACTIVE;
                if it.in_aria2 {
                    wake.extend(it.gids());
                }
            }
            wake
        };
        for g in wake {
            let _ = a.call("aria2.unpause", vec![json!(g)]).await;
        }

        // Give aria2 the downloads that it does not have. One that waits for a place stays here.
        let (adds, all_opts): (Vec<Item>, Opts) = {
            let st = self.st.lock().unwrap();
            let v = st.items
                .iter()
                .filter(|i| i.aria() && !i.in_aria2 && matches!(i.state, ST_ACTIVE | ST_PAUSED | ST_SEEDING))
                .cloned()
                .collect();
            (v, st.opts.clone())
        };
        for it in adds {
            let mut opts = Value::Object(opts::aria2(&it.opts, &all_opts, it.kind == K_TORRENT));
            opts["dir"] = json!(it.folder);
            opts["gid"] = json!(it.gid0);
            if it.kind == K_TORRENT && it.finished != 0 {
                // aria2 deleted its control file at the end. Without this it stops at the files that are there.
                opts["bt-seed-unverified"] = json!("true");
            }
            // A torrent file whose files the user must select: aria2 has it, and it does not run.
            let pick = it.opts.on("pick") && local_torrent(&it.url);
            if it.state == ST_PAUSED || pick {
                opts["pause"] = json!("true");
            }
            if it.single {
                opts["split"] = json!("1");
            }
            if it.limit > 0 {
                opts["max-download-limit"] = json!(it.limit.to_string());
            }
            if !it.referrer.is_empty() {
                opts["referer"] = json!(it.referrer);
            }
            let r = if local_torrent(&it.url) {
                match std::fs::read(&it.url) {
                    Ok(data) => a.call("aria2.addTorrent", vec![json!(aria2::base64(&data)), json!([]), opts]).await,
                    Err(e) => Err(format!("Conqueror could not read the torrent file: {e}")),
                }
            } else {
                a.call("aria2.addUri", vec![json!([it.url]), opts]).await
            };
            // aria2 has it already (the GID is in use): the answer to the first request was lost.
            let r = r.or_else(|e| if e.contains("not unique") { Ok(Value::Null) } else { Err(e) });
            // The user can pause or remove it while aria2 takes it. Nothing told aria2 then.
            let late = {
                let mut st = self.st.lock().unwrap();
                match (st.find(it.id), r) {
                    (Some(x), Ok(_)) => {
                        x.in_aria2 = true;
                        x.gid = x.gid0.clone();
                        if pick {
                            x.state = ST_PAUSED;
                        }
                        (it.state != ST_PAUSED && !pick && matches!(x.state, ST_PAUSED | ST_SCHEDULED)).then_some("aria2.forcePause")
                    }
                    (Some(x), Err(e)) => {
                        x.fail(e, false);
                        None
                    }
                    (None, Ok(_)) => Some("aria2.forceRemove"),
                    (None, Err(_)) => None,
                }
            };
            if let Some(method) = late {
                let _ = a.call(method, vec![json!(it.gid0)]).await;
            }
        }

        // The state of each download.
        let keys = json!(aria2::KEYS);
        let calls = vec![
            ("aria2.tellActive", vec![keys.clone()]),
            ("aria2.tellWaiting", vec![json!(0), json!(1000), keys.clone()]),
            ("aria2.tellStopped", vec![json!(0), json!(1000), keys]),
        ];
        let Ok(res) = a.multi(calls).await else { return };
        let mut all: Vec<Value> = Vec::new();
        for r in res.into_iter().flatten() {
            if let Value::Array(v) = r {
                all.extend(v);
            }
        }
        let mut forget: Vec<String> = Vec::new();
        let mut finish: Vec<u32> = Vec::new();
        let mut name: Vec<(u32, String)> = Vec::new();
        {
            let mut st = self.st.lock().unwrap();
            let retry = st.opts.get("retry") != Some("0");
            for v in &all {
                let gid = s(v, "gid");
                let status = s(v, "status");
                let Some(it) = st.items.iter_mut().find(|i| i.aria() && i.in_aria2 && i.gid == gid) else {
                    let part = st.items.iter().any(|i| i.in_aria2 && i.more.iter().any(|g| g == gid));
                    if !part && matches!(status, "complete" | "error" | "removed") {
                        forget.push(gid.to_owned());
                    }
                    continue;
                };
                if it.more.is_empty() {
                    apply(it, v, status, retry, &mut forget, &mut finish);
                } else {
                    let parts: Vec<&Value> = all.iter().filter(|x| s(x, "gid") == it.gid || it.more.iter().any(|g| g == s(x, "gid"))).collect();
                    let one = join_status(&parts);
                    apply(it, &one, s(&one, "status"), retry, &mut forget, &mut finish);
                }
                if !it.named && it.total > 0 && it.kind == K_FILE {
                    name.push((it.id, it.gid.clone()));
                }
            }
            // Downloads that aria2 does not know (it lost them): add them again at the next tick.
            for it in st.items.iter_mut() {
                if it.aria() && it.in_aria2 && matches!(it.state, ST_QUEUED | ST_ACTIVE | ST_SEEDING) && !all.iter().any(|v| s(v, "gid") == it.gid) {
                    it.forget_aria2();
                }
            }
        }
        for (id, gid) in name {
            if let Ok(Value::Array(fs)) = a.call("aria2.getFiles", vec![json!(gid)]).await {
                let first = fs.first().map(|f| win_path(s(f, "path"))).unwrap_or_default();
                let leaf = Path::new(&first).file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
                let mut st = self.st.lock().unwrap();
                if let Some(it) = st.find(id) {
                    if !leaf.is_empty() && !leaf.starts_with("[METADATA]") {
                        it.name = leaf;
                        it.named = true;
                        it.parts = vec![first];   // a remove deletes it also when aria2 does not have it
                    }
                }
            }
        }
        // The files of each torrent: a remove deletes them also when aria2 does not run.
        let ask: Vec<(u32, String)> = {
            let st = self.st.lock().unwrap();
            st.items.iter().filter(|i| i.kind == K_TORRENT && i.in_aria2 && i.named && i.parts.is_empty()).map(|i| (i.id, i.gid.clone())).collect()
        };
        for (id, gid) in ask {
            if let Ok(Value::Array(fs)) = a.call("aria2.getFiles", vec![json!(gid)]).await {
                let files: Vec<String> = fs.iter().map(|f| win_path(s(f, "path"))).filter(|p| !p.is_empty() && !p.starts_with("[METADATA]")).take(MAX_FILES).collect();
                let mut st = self.st.lock().unwrap();
                if let Some(it) = st.find(id) {
                    it.parts = files;
                    st.dirty = true;
                }
            }
        }
        for id in finish {
            let (gids, url, referrer, torrent, known) = {
                let mut st = self.st.lock().unwrap();
                let Some(it) = st.find(id) else { continue };
                let torrent = it.kind == K_TORRENT;
                (it.gids(), it.url.clone(), it.referrer.clone(), torrent, if torrent { Vec::new() } else { it.parts.clone() })
            };
            let mut files: Vec<(String, bool)> = Vec::new();
            for g in &gids {
                if let Ok(Value::Array(fs)) = a.call("aria2.getFiles", vec![json!(g)]).await {
                    files.extend(fs.iter().map(|f| (win_path(s(f, "path")), s(f, "selected") != "false")));
                }
            }
            let paths: Vec<String> = files.into_iter().filter(|(p, sel)| *sel && !p.is_empty()).map(|(p, _)| p).collect();
            // aria2 gave no answer: the file is known from before.
            let paths = if paths.is_empty() { known } else { paths };
            let marked = tokio::task::spawn_blocking({
                let paths = paths.clone();
                move || tools::mark_all(&paths, &url, &referrer)
            })
            .await
            .unwrap_or(false);
            let mut st = self.st.lock().unwrap();
            let Some(it) = st.find(id) else { continue };
            it.no_mark = !marked;
            it.path = match paths.len() {
                0 => String::new(),
                1 => paths[0].clone(),
                _ if torrent => own_folder(&it.folder, &paths),
                _ => it.folder.clone(),
            };
            it.files = paths.into_iter().take(MAX_FILES).collect();
            if it.state == ST_FINISHED {
                // aria2 can forget it: the list keeps the files.
                it.in_aria2 = false;
                forget.extend(gids.iter().cloned());
            }
            it.finished = now_ms();
            it.just_finished = true;
            it.log(if marked { "Finished. The files have Mark-of-the-Web." } else { "Finished. The disk did not take Mark-of-the-Web." });
            st.saved_at = None;
            st.dirty = true;
        }
        for gid in forget {
            let _ = a.call("aria2.removeDownloadResult", vec![json!(gid)]).await;
        }
    }

    /// Starts the yt-dlp downloads that wait, up to the number of active downloads.
    fn tick_videos(self: &Arc<Self>) {
        let start: Vec<u32> = {
            let st = self.st.lock().unwrap();
            if st.ytdlp_path.is_none() {
                return;
            }
            let next = next_up(&st.items, st.active, st.aria2_path.is_some() && st.aria2_error.is_empty(), true);
            st.items.iter().filter(|i| i.kind == K_VIDEO && next.contains(&i.id)).map(|i| i.id).collect()
        };
        for id in start {
            self.spawn_video(id);
        }
    }

    /// Shares the total download limit: aria2 changes its limit at once. A yt-dlp has the limit of its start, so it starts
    /// again (it continues its .part file) when it has too much, or after a minute with much less than its share.
    async fn tick_limits(self: &Arc<Self>) {
        let (stop, new) = {
            let mut st = self.st.lock().unwrap();
            let total = st.down_limit;
            let files = st.items.iter().any(|i| i.aria() && i.state == ST_ACTIVE);
            let videos = st.items.iter().filter(|i| i.kind == K_VIDEO && i.state == ST_ACTIVE).count();
            let share = video_share(total, videos, files);
            let mut stop = Vec::new();
            for it in st.items.iter_mut().filter(|i| i.kind == K_VIDEO && i.state == ST_ACTIVE) {
                let want = least(it.limit, share);
                let more = it.rate != 0 && (want == 0 || want > it.rate.saturating_mul(3) / 2);
                let less = want != 0 && (it.rate == 0 || it.rate > want);
                if less || (more && it.rate_at.is_none_or(|t| t.elapsed() > Duration::from_secs(60))) {
                    stop.push(it.id);
                }
            }
            let used: Vec<u64> = st
                .items
                .iter()
                .filter(|i| i.kind == K_VIDEO && i.state == ST_ACTIVE)
                .map(|i| if stop.contains(&i.id) { least(i.limit, share) } else { i.rate })
                .collect();
            let aria2 = aria2_share(total, &used);
            let new = (st.aria2_limit != Some(aria2)).then_some(aria2);
            (stop, new)
        };
        for id in stop {
            self.restart_videos(Some(id)).await;
        }
        if let Some(v) = new {
            let a = self.aria.lock().await;
            if let Some(a) = a.as_ref() {
                if a.call("aria2.changeGlobalOption", vec![json!({ "max-overall-download-limit": v.to_string() })]).await.is_ok() {
                    self.st.lock().unwrap().aria2_limit = Some(v);
                }
            }
        }
    }

    fn spawn_video(self: &Arc<Self>, id: u32) {
        let (exe, args, stdin, run, url, referrer, cookies) = {
            let mut st = self.st.lock().unwrap();
            if self.stop.load(Ordering::SeqCst) {
                return;   // shutdown stopped the videos already
            }
            let Some(exe) = st.ytdlp_path.clone() else { return };
            let ffmpeg = st.ffmpeg.clone();
            let all = st.opts.clone();
            let total = st.down_limit;
            let files = st.items.iter().any(|i| i.aria() && i.state == ST_ACTIVE);
            let others = st.items.iter().filter(|i| i.kind == K_VIDEO && i.state == ST_ACTIVE && i.id != id).count();
            let share = video_share(total, others + 1, files);
            let Some(it) = st.find(id) else { return };
            it.state = ST_ACTIVE;
            it.error.clear();
            it.run += 1;
            let limit = least(it.limit, share);
            it.rate = limit;
            it.rate_at = Some(Instant::now());
            let (mut more, stdin) = opts::ytdlp(&it.opts, &all, it.flags & FL_AUDIO != 0);
            if !it.referrer.is_empty() {
                more.extend(["--referer".to_owned(), it.referrer.clone()]);
            }
            more.extend(ytdlp::runtime());
            let cookies = opts::cookie_file(&it.opts, &all).map(|f| ytdlp::Cookies::copy(f, &self.dir)).transpose();
            if let Ok(Some(c)) = &cookies {
                more.extend(c.args());
            }
            let args = ytdlp::args(&it.url, &it.folder, &ffmpeg, limit, &more, it.opts.get("items").is_some());
            (exe, args, stdin, it.run, it.url.clone(), it.referrer.clone(), cookies)
        };
        let me = self.clone();
        tokio::spawn(async move {
            let _cookies = match cookies {
                Ok(c) => c,   // stays until yt-dlp ends
                Err(e) => return me.video_end(id, run, Some(e), &url, &referrer).await,
            };
            let mut c = tokio::process::Command::new(&exe);
            c.args(&args).env("PYTHONIOENCODING", "utf-8").env("PYTHONUTF8", "1");
            crate::win::background(&mut c);
            c.kill_on_drop(true);
            c.stdin(ytdlp::input(&stdin)).stdout(std::process::Stdio::piped()).stderr(std::process::Stdio::piped());
            let mut child = match c.spawn() {
                Ok(ch) => ch,
                Err(e) => {
                    me.video_end(id, run, Some(format!("yt-dlp did not start: {e}")), &url, &referrer).await;
                    return;
                }
            };
            ytdlp::give(&mut child, &stdin).await;
            if let Some(p) = child.id() {
                let stale = {
                    let mut st = me.st.lock().unwrap();
                    match st.find(id) {
                        Some(it) if it.run == run => {
                            it.pid = Some(p);
                            false
                        }
                        _ => true,
                    }
                };
                if stale {
                    crate::win::kill_tree(p).await;
                    return;
                }
            }
            let (tx, mut rx) = mpsc::channel::<String>(64);
            for pipe in [child.stdout.take().map(|o| Box::new(o) as Box<dyn tokio::io::AsyncRead + Unpin + Send>), child.stderr.take().map(|e| Box::new(e) as Box<dyn tokio::io::AsyncRead + Unpin + Send>)].into_iter().flatten() {
                let tx = tx.clone();
                tokio::spawn(async move {
                    let mut r = tokio::io::BufReader::new(pipe);
                    let mut buf = Vec::new();
                    loop {
                        buf.clear();
                        match r.read_until(b'\n', &mut buf).await {
                            Ok(0) | Err(_) => break,
                            Ok(_) => {
                                if tx.send(String::from_utf8_lossy(&buf).into_owned()).await.is_err() {
                                    break;
                                }
                            }
                        }
                    }
                });
            }
            drop(tx);
            let mut last_error = String::new();
            while let Some(line) = rx.recv().await {
                let mut st = me.st.lock().unwrap();
                let Some(it) = st.find(id) else { break };
                if it.run != run {
                    break;
                }
                match ytdlp::parse_line(&line) {
                    ytdlp::Line::Progress { done, total, speed } => {
                        it.done = done;
                        it.total = total.max(done);
                        it.down = speed;
                    }
                    ytdlp::Line::Title(t) => {
                        if !t.is_empty() && t != "NA" {
                            it.name = t;
                        }
                    }
                    ytdlp::Line::File(f) => {
                        it.log(format!("Saved {f}"));
                        if !it.files.contains(&f) && it.files.len() < MAX_FILES {
                            it.files.push(f);
                        }
                    }
                    ytdlp::Line::Part(f) => {
                        it.log(format!("Writes {f}"));
                        if !it.parts.contains(&f) && it.parts.len() < MAX_FILES {
                            it.parts.push(f);
                        }
                    }
                    ytdlp::Line::Error(e) => {
                        it.log(format!("ERROR: {e}"));
                        last_error = e;
                    }
                    ytdlp::Line::Other(o) => {
                        if !o.trim().is_empty() {
                            it.log(o);
                        }
                    }
                }
            }
            let status = child.wait().await;
            let ok = status.map(|s| s.success()).unwrap_or(false);
            let why = if ok {
                None
            } else if last_error.is_empty() {
                Some("yt-dlp stopped with an error.".to_owned())
            } else {
                Some(last_error)
            };
            me.video_end(id, run, why, &url, &referrer).await;
        });
    }

    async fn video_end(self: &Arc<Self>, id: u32, run: u64, error: Option<String>, url: &str, referrer: &str) {
        let files = {
            let mut st = self.st.lock().unwrap();
            let retry = st.opts.get("retry") != Some("0");
            let Some(it) = st.find(id) else { return };
            if it.run != run {
                return;
            }
            it.pid = None;
            it.down = 0;
            // One bad video does not make the others of a playlist bad: yt-dlp continued after it.
            let part = it.opts.get("items").is_some() && !it.files.is_empty();
            if let Some(e) = error.as_ref().filter(|e| part && e.starts_with('[') && !(retry && opts::ytdlp_soft(e))) {
                it.error = format!("Some items of the list failed: {e}");
            } else if let Some(e) = error {
                let soft = opts::ytdlp_soft(&e);
                let help = opts::ytdlp_help(&e);
                it.fail(if help.is_empty() { e } else { format!("{help} ({e})") }, retry && soft);
                let done = it.files.clone();
                st.dirty = true;
                st.saved_at = None;
                drop(st);
                // The videos that are complete get the mark now.
                let (url, referrer) = (url.to_owned(), referrer.to_owned());
                tokio::task::spawn_blocking(move || done.iter().for_each(|f| _ = tools::mark(Path::new(f), &url, &referrer)));
                return;
            }
            it.files.clone()
        };
        let marked = tokio::task::spawn_blocking({
            let (files, url, referrer) = (files.clone(), url.to_owned(), referrer.to_owned());
            move || !files.is_empty() && tools::mark_all(&files, &url, &referrer)
        })
        .await
        .unwrap_or(false);
        let mut st = self.st.lock().unwrap();
        let Some(it) = st.find(id) else { return };
        if it.run != run {
            return;
        }
        it.state = ST_FINISHED;
        it.no_mark = !marked;
        it.path = if files.len() == 1 { files[0].clone() } else { it.folder.clone() };
        if it.total > 0 {
            it.done = it.total;
        }
        it.finished = now_ms();
        it.just_finished = true;
        st.dirty = true;
        st.saved_at = None;
    }

    // ---- events and the file -----------------------------------------------------------------------------------

    /// Sends an event for each download that changed, and for the global state.
    fn publish(&self) {
        let told = self.lead().is_some();
        let mut dirty = false;
        let mut st = self.st.lock().unwrap();
        let g = st.global();
        if st.last_global.as_ref() != Some(&g) {
            let _ = self.events.send(g.clone());
            st.last_global = Some(g);
        }
        for (i, it) in st.items.iter_mut().enumerate() {
            let mut e = it.event(i as u32);
            if !told {
                e.flags &= !FL_JUST_FINISHED;   // the next window learns it
            }
            if it.last.as_ref() != Some(&e) {
                let _ = self.events.send(e.clone());
                let mut keep = e;
                keep.flags &= !FL_JUST_FINISHED;
                it.last = Some(keep);
            }
            if told && it.just_finished {
                it.just_finished = false;
                dirty = true;
            }
        }
        st.dirty |= dirty;
    }

    /// Writes the list when it changed: at once after an add, a remove or an end, else at most every 5 s.
    fn save(&self, now: bool) {
        let mut st = self.st.lock().unwrap();
        if !st.loaded {
            return;
        }
        if !st.dirty && !now {
            return;
        }
        if !now && st.saved_at.is_some_and(|t| t.elapsed() < Duration::from_secs(5)) {
            return;
        }
        let v = json!({
            "next": st.next_id,
            "down": st.down_limit,
            "up": st.up_limit,
            "active": st.active,
            "options": st.opts.saved(),
            "items": st.items.iter().map(Item::to_json).collect::<Vec<_>>(),
        });
        let busy = st.items.iter().any(Item::busy);
        st.dirty = false;
        st.saved_at = Some(Instant::now());
        let marker_changed = st.marker != Some(busy);
        st.marker = Some(busy);
        drop(st);
        let _ = crate::win::private_dir(&self.dir);
        let tmp = self.dir.join("downloads.json.tmp");
        if let Ok(text) = serde_json::to_vec_pretty(&v) {
            let write = || -> std::io::Result<()> {
                use std::io::Write;
                let mut f = std::fs::File::create(&tmp)?;
                f.write_all(&text)?;
                f.sync_all()
            };
            if write().is_ok() {
                // The list before this one stays as a copy (load).
                let _ = std::fs::rename(self.file(), self.dir.join("downloads.json.bak"));
                let _ = std::fs::rename(&tmp, self.file());
            } else {
                self.st.lock().unwrap().dirty = true;   // for example a full drive: the timer tries again
            }
        }
        if marker_changed {
            let m = self.dir.join("active");
            if busy {
                let _ = std::fs::write(m, b"");
            } else {
                let _ = std::fs::remove_file(m);
            }
        }
    }
}

/// Puts one aria2 status into a download.
fn apply(it: &mut Item, v: &Value, status: &str, retry: bool, forget: &mut Vec<String>, finish: &mut Vec<u32>) {
    it.total = n(v, "totalLength");
    it.done = n(v, "completedLength");
    it.down = n(v, "downloadSpeed");
    it.up = n(v, "uploadSpeed");
    it.peers = n(v, "connections") as u32;
    it.seeds = n(v, "numSeeders") as u32;
    let bt = v.get("bittorrent");
    if let Some(name) = bt.and_then(|b| b.get("info")).and_then(|i| i.get("name")).and_then(|x| x.as_str()) {
        if !name.is_empty() {
            it.name = name.to_owned();
            it.named = true;
        }
    }
    if it.state == ST_SCHEDULED {
        return;
    }
    let first_end = it.finished == 0;
    match status {
        "active" if bt.is_some() && s(v, "seeder") == "true" => {
            it.state = ST_SEEDING;
            if first_end {
                finish.push(it.id);
            }
        }
        "active" => it.state = ST_ACTIVE,
        "waiting" => it.state = ST_ACTIVE,
        // A download that waits for a place can be paused in aria2 (resume).
        "paused" if it.state == ST_QUEUED => {}
        "paused" => it.state = ST_PAUSED,
        "complete" => {
            let mut next = v.get("followedBy").and_then(|f| f.as_array()).into_iter().flatten().filter_map(|g| g.as_str());
            if let Some(first) = next.next() {
                // The torrent data of a magnet or a .torrent link: the download goes on with the GID that follows.
                forget.push(it.gid.clone());
                it.gid = first.to_owned();
                it.more = next.map(str::to_owned).collect();   // a Metalink with several files
                it.state = ST_ACTIVE;
                it.log("The torrent data is here. The download of the files starts.");
            } else {
                it.state = ST_FINISHED;
                it.down = 0;
                it.up = 0;
                if first_end {
                    finish.push(it.id);
                }
            }
        }
        "error" if it.state == ST_PAUSED => {
            // It failed while the user paused it: Resume starts it again.
            forget.extend(it.gids());
            it.forget_aria2();
        }
        "error" => {
            if it.state != ST_FAILED {
                let (msg, code) = (s(v, "errorMessage"), s(v, "errorCode"));
                if (code == "8" || msg.starts_with("Invalid range header")) && !it.single && retry {
                    // After Resume, aria2 can ask for a later part first. A server that cannot continue a file then sends all of it, and
                    // aria2 stops. With one connection it starts the file again.
                    it.single = true;
                    forget.extend(it.gids());
                    it.forget_aria2();
                    it.state = ST_QUEUED;
                    it.down = 0;
                    it.log("The server cannot continue the file. The download starts again with one connection.");
                    return;
                }
                let text = match code {
                    "9" => "There is not enough space on the drive.".to_owned(),
                    "24" => "The server asks for a user name and a password. Add the link again with them.".to_owned(),
                    "32" => "The file is not the one of the checksum.".to_owned(),
                    _ if msg.is_empty() => format!("aria2 stopped with error {code}."),
                    _ => msg.to_owned(),
                };
                it.fail(text, retry && opts::aria2_soft(code));
                if it.state == ST_SCHEDULED {
                    // The next try is a new start: aria2 must forget this one.
                    forget.extend(it.gids());
                    it.forget_aria2();
                }
            }
        }
        "removed" => {
            if it.state != ST_FAILED {
                it.error = "aria2 removed the download.".into();
            }
            it.state = ST_FAILED;
        }
        _ => {}
    }
}

/// The file name of a Content-Disposition header ("attachment; filename*=UTF-8''a%20b.zip").
fn disposition_name(h: &str) -> Option<String> {
    let mut plain = None;
    let mut quoted = false;   // a ";" in quotes is a part of the name
    let parts = h.split(|c| {
        quoted ^= c == '"';
        c == ';' && !quoted
    });
    for part in parts.map(str::trim) {
        let lower = part.to_ascii_lowercase();
        if let Some(v) = lower.strip_prefix("filename*=").map(|_| &part[10..]) {
            let enc = v.splitn(3, '\'').nth(2).unwrap_or(v);
            let name = percent_encoding::percent_decode_str(enc.trim_matches('"')).decode_utf8_lossy().into_owned();
            if !name.is_empty() {
                return Some(safe_name(&name));
            }
        } else if let Some(v) = lower.strip_prefix("filename=").map(|_| &part[9..]) {
            plain = Some(safe_name(v.trim_matches('"')));
        }
    }
    plain.filter(|n| !n.is_empty())
}

/// The last part of a name, without folders (a server can send "../x").
fn safe_name(n: &str) -> String {
    n.rsplit(['/', '\\']).next().unwrap_or("").trim().to_owned()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn disposition() {
        assert_eq!(disposition_name("attachment; filename=\"a b.zip\"").as_deref(), Some("a b.zip"));
        assert_eq!(disposition_name("attachment; filename*=UTF-8''%C3%A4.zip; filename=x.zip").as_deref(), Some("ä.zip"));
        assert_eq!(disposition_name("attachment; filename=\"../../evil.exe\"").as_deref(), Some("evil.exe"));
        assert_eq!(disposition_name("inline").as_deref(), None);
        assert_eq!(disposition_name("attachment; filename=\"a; b.pdf\"; size=3").as_deref(), Some("a; b.pdf"));
    }

    /// Many downloads go at once, and the window is slower: it must learn that all are gone.
    #[tokio::test]
    async fn late_window() {
        let dir = std::env::temp_dir().join(format!("cq-dl-late-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let dl = Dl::new(dir.clone());
        dl.ensure();
        dl.st.lock().unwrap().items =
            (1..=900).map(|id| Item { id, url: "https://x/a".into(), kind: K_FILE, state: ST_FINISHED, finished: 1, ..Default::default() }).collect();
        let (out, mut rx) = mpsc::channel(16);
        let watch = tokio::spawn({
            let dl = dl.clone();
            async move { dl.watch(1, true, &out).await }
        });
        let mut rows = std::collections::HashSet::new();
        let mut take = |b: Vec<u8>| {
            let Ok((_, Reply::DlEvent(e))) = proto::parse_reply(&b) else { panic!("not an event") };
            if e.state == ST_REMOVED {
                rows.remove(&e.id);
            } else if e.id != 0 {
                rows.insert(e.id);
            }
            rows.len()
        };
        while take(rx.recv().await.unwrap()) < 900 {}
        dl.ctrl(0, OP_CLEAR, 0).await;
        let end = async { while take(rx.recv().await.unwrap()) > 0 {} };
        assert!(tokio::time::timeout(Duration::from_secs(5), end).await.is_ok(), "rows stay in the window");
        watch.abort();
        dl.shutdown().await;
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn item_round_trip() {
        let it = Item {
            id: 4,
            url: "https://x/a.iso".into(),
            kind: K_FILE,
            state: ST_PAUSED,
            folder: "C:\\D".into(),
            gid0: "1234567890abcdef".into(),
            links: vec![scan::Link { url: "https://x/b".into(), kind: "page".into(), name: "b".into() }],
            files: vec!["C:\\D\\a.iso".into()],
            flags: FL_AUDIO,
            ..Default::default()
        };
        let back = Item::from_json(&it.to_json()).unwrap();
        assert_eq!(back.event(0), it.event(0));
        assert_eq!(back.gid, it.gid0);
        assert_eq!(back.links, it.links);
        assert_eq!(back.files, it.files);
        assert!(Item::from_json(&json!({"id": 0, "url": "x"})).is_none());
    }

    #[test]
    fn aria2_states() {
        let mut it = Item { id: 1, kind: K_TORRENT, state: ST_QUEUED, gid: "a".into(), ..Default::default() };
        let (mut forget, mut finish) = (Vec::new(), Vec::new());
        let meta = json!({"gid": "a", "status": "complete", "followedBy": ["b"], "totalLength": "10", "completedLength": "10"});
        apply(&mut it, &meta, "complete", true, &mut forget, &mut finish);
        assert_eq!((it.gid.as_str(), it.state, forget.len(), finish.len()), ("b", ST_ACTIVE, 1, 0));
        let seed = json!({"gid": "b", "status": "active", "seeder": "true", "bittorrent": {"info": {"name": "Big"}}});
        apply(&mut it, &seed, "active", true, &mut forget, &mut finish);
        assert_eq!((it.state, it.name.as_str(), finish.clone()), (ST_SEEDING, "Big", vec![1]));
        // A paused seed stays paused; one that waits for a place again is still paused in aria2.
        it.state = ST_QUEUED;
        apply(&mut it, &json!({"gid": "b", "status": "paused"}), "paused", true, &mut forget, &mut finish);
        assert_eq!(it.state, ST_QUEUED);
        it.state = ST_ACTIVE;
        apply(&mut it, &json!({"gid": "b", "status": "paused"}), "paused", true, &mut forget, &mut finish);
        assert_eq!(it.state, ST_PAUSED);
        let mut f = Item { id: 2, kind: K_FILE, state: ST_ACTIVE, ..Default::default() };
        apply(&mut f, &json!({"status": "error", "errorCode": "3", "errorMessage": ""}), "error", true, &mut forget, &mut finish);
        let mut g = Item { id: 3, kind: K_FILE, state: ST_ACTIVE, gid: "g".into(), gid0: "g".into(), in_aria2: true, ..Default::default() };
        let whole = json!({"status": "error", "errorCode": "8", "errorMessage": "Invalid range header. Request: 5-9/10, Response: 0-9/10"});
        let mut old = Vec::new();
        apply(&mut g, &whole, "error", true, &mut old, &mut finish);
        assert!(g.state == ST_QUEUED && g.single && !g.in_aria2 && old == ["g"]);
        g.state = ST_ACTIVE;
        apply(&mut g, &whole, "error", true, &mut old, &mut finish);
        assert_eq!(g.state, ST_FAILED);
        assert_eq!((f.state, f.error.as_str()), (ST_FAILED, "aria2 stopped with error 3."));
    }

    #[test]
    fn one_queue_for_all_kinds() {
        let it = |id, kind, state| Item { id, kind, state, ..Default::default() };
        let v = vec![
            it(1, K_VIDEO, ST_ACTIVE),
            it(2, K_TORRENT, ST_SEEDING),
            it(3, K_VIDEO, ST_QUEUED),
            it(4, K_FILE, ST_QUEUED),
            it(5, K_FILE, ST_QUEUED),
            it(6, K_FILE, ST_PAUSED),
        ];
        assert_eq!(next_up(&v, 3, true, true), [3, 4]);
        assert_eq!(next_up(&v, 1, true, true), [0u32; 0]);
        // yt-dlp is missing: the video waits, and the files after it start.
        assert_eq!(next_up(&v, 3, true, false), [4, 5]);
        assert_eq!(next_up(&v, 9, false, true), [3]);
    }

    #[test]
    fn total_limit_is_shared() {
        for (videos, files) in [(1, false), (3, false), (3, true), (1, true)] {
            let one = video_share(900_000, videos, files);
            let rates = vec![one; videos];
            let all = rates.iter().sum::<u64>() + if files { aria2_share(900_000, &rates) } else { 0 };
            assert!(all <= 900_000 && all > 890_000, "{videos} {files} {all}");
        }
        assert_eq!((video_share(0, 3, true), aria2_share(0, &[])), (0, 0));
        assert_eq!((least(0, 5), least(5, 0), least(7, 5), least(0, 0)), (5, 5, 5, 0));
    }

    #[test]
    fn metalink_with_several_files() {
        let mut it = Item { id: 1, kind: K_FILE, state: ST_ACTIVE, gid: "a".into(), gid0: "a".into(), in_aria2: true, ..Default::default() };
        let (mut forget, mut finish) = (Vec::new(), Vec::new());
        apply(&mut it, &json!({"gid": "a", "status": "complete", "followedBy": ["b", "c"]}), "complete", true, &mut forget, &mut finish);
        assert_eq!(it.gids(), ["b", "c"]);
        let b = json!({"gid": "b", "status": "complete", "totalLength": "10", "completedLength": "10"});
        let mut c = json!({"gid": "c", "status": "active", "totalLength": "30", "completedLength": "5"});
        let v = join_status(&[&b, &c]);
        apply(&mut it, &v, s(&v, "status"), true, &mut forget, &mut finish);
        assert_eq!((it.state, it.done, it.total), (ST_ACTIVE, 15, 40));
        c["status"] = json!("complete");
        let v = join_status(&[&b, &c]);
        apply(&mut it, &v, s(&v, "status"), true, &mut forget, &mut finish);
        assert_eq!((it.state, finish.len()), (ST_FINISHED, 1));
        it.forget_aria2();
        assert_eq!(it.gids(), ["a"]);
    }

    #[test]
    fn damaged_list() {
        let dir = std::env::temp_dir().join(format!("cq-dl-bad-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let dl = Dl::new(dir.clone());
        assert!(dl.load().is_none());
        std::fs::write(dir.join("downloads.json.bak"), br#"{"items": [], "next": 7}"#).unwrap();
        std::fs::write(dir.join("downloads.json"), b"{\"items\": [").unwrap();
        assert_eq!(dl.load().unwrap()["next"], 7);
        assert_eq!(std::fs::read(dir.join("downloads.damaged.json")).unwrap(), b"{\"items\": [");
        std::fs::write(dir.join("downloads.json"), br#"{"items": [], "next": 9}"#).unwrap();
        assert_eq!(dl.load().unwrap()["next"], 9);
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
