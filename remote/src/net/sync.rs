//! Sync between paired computers: the clipboard text, watch progress, commands and notices about finished jobs (one
//! message for each session, purpose P_SYNC), and the local stream server that gives a video player a peer's file over HTTP.
//!
//! Each kind is off until the user turns it on for a peer (OPT_* in the peers book). A message from a peer that
//! is not paired, or from a peer for which the kind is off on this computer, is refused: both sides must turn it on.

use std::collections::{HashMap, VecDeque};
use std::net::SocketAddr;
use std::path::Path;
use std::sync::Arc;
use std::time::{Duration, Instant};

use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::{TcpListener, TcpStream};

use super::files;
use super::peers::{good_command, OPT_CLIP, OPT_NOTICES, OPT_PROGRESS};
use super::runtime::{bad_message, dev_hex, link_err, Shared};
use super::wire::{self, Msg, Shook};
use crate::proto::{self, NetEvent};

/// The most watch-progress records that this computer keeps from peers.
const MAX_PROGRESS: usize = 2000;
/// The notices that one computer can show here in NOTICE_WINDOW. The others are dropped.
pub const NOTICE_MOST: usize = 10;
const NOTICE_WINDOW: Duration = Duration::from_secs(60);

/// Counts a notice at `now` when the limit permits it. `times` has the times of the notices that were taken.
fn notice_allowed(times: &mut VecDeque<Instant>, now: Instant) -> bool {
    while times.front().is_some_and(|t| now.duration_since(*t) >= NOTICE_WINDOW) {
        times.pop_front();
    }
    if times.len() >= NOTICE_MOST {
        return false;
    }
    times.push_back(now);
    true
}

#[derive(Default)]
pub struct SyncState {
    /// The last clipboard text that came from a peer: it is not sent back.
    pub clip_from_peer: Option<String>,
    pub clip_seq: u32,
    /// Watch progress from peers, by key: (position, duration, when).
    pub progress: HashMap<String, (u64, u64, u64)>,
    /// The streams that the local server gives: token -> (device, path).
    pub streams: HashMap<String, ([u8; 16], String)>,
    pub stream_port: u16,
    pub stream_task: Option<tokio::task::AbortHandle>,
    /// The times of the last notices that each paired computer showed here.
    pub notices: HashMap<[u8; 16], VecDeque<Instant>>,
}

fn progress_path(sh: &Shared) -> std::path::PathBuf {
    sh.dir.join("progress.txt")
}

pub fn load_progress(dir: &Path) -> HashMap<String, (u64, u64, u64)> {
    let mut m = HashMap::new();
    let Ok(text) = std::fs::read_to_string(dir.join("progress.txt")) else { return m };
    for line in text.lines().skip_while(|l| *l == "conqueror-progress 1").take(MAX_PROGRESS) {
        let v: Vec<&str> = line.split('\t').collect();
        if let [k, p, d, a] = v.as_slice() {
            if let (Ok(p), Ok(d), Ok(a)) = (p.parse(), d.parse(), a.parse()) {
                if !k.is_empty() && k.len() <= 1024 {
                    m.insert(k.to_string(), (p, d, a));
                }
            }
        }
    }
    m
}

fn save_progress(sh: &Shared) {
    let mut s = String::from("conqueror-progress 1\n");
    for (k, (p, d, a)) in sh.sync.lock().unwrap().progress.iter() {
        s += &format!("{k}\t{p}\t{d}\t{a}\n");
    }
    let _ = super::identity::write_atomic(&progress_path(sh), s.as_bytes());
}

/// The EV_PROGRESS_SYNC events of the progress that peers sent (the start of NET_WATCH).
pub fn progress_events(sh: &Shared) -> Vec<NetEvent> {
    sh.sync.lock().unwrap().progress.iter().map(|(k, (p, d, a))| progress_event(k, *p, *d, *a, "", "")).collect()
}

fn progress_event(key: &str, pos: u64, dur: u64, at: u64, device: &str, name: &str) -> NetEvent {
    NetEvent {
        kind: proto::EV_PROGRESS_SYNC,
        device: device.into(),
        name: name.into(),
        text: key.into(),
        extra: at.to_string(),
        a: pos,
        b: dur,
        ..Default::default()
    }
}

fn opts_of(sh: &Shared, key: &[u8; 32]) -> Option<([u8; 16], String, u32, super::peers::Peer)> {
    let book = sh.book.lock().unwrap();
    book.by_key(key).map(|p| (p.device, p.name.clone(), p.opts, p.clone()))
}

// ---- the receiving side ---------------------------------------------------------------------------------------------

pub async fn serve(sh: Arc<Shared>, shook: Shook<TcpStream>, addr: SocketAddr) {
    let key = shook.remote_key;
    let mut link = shook.link;
    let answer = match opts_of(&sh, &key) {
        None => Err("Pair with this computer first.".to_string()),
        Some((device, name, opts, peer)) => match link.recv_within(Duration::from_secs(30)).await {
            Err(e) => {
                sh.log(addr, &format!("sync: {}", link_err(e)));
                return;
            }
            Ok(m) => take(&sh, m, &device, &name, opts, &peer).await,
        },
    };
    let reply = match answer {
        Ok(()) => Msg::Done,
        Err(text) => {
            sh.log(addr, &format!("sync refused: {text}"));
            Msg::Error { text }
        }
    };
    let _ = link.send(&reply).await;
}

async fn take(sh: &Arc<Shared>, m: Msg, device: &[u8; 16], name: &str, opts: u32, peer: &super::peers::Peer) -> Result<(), String> {
    let off = |what: &str| format!("{} does not take {what} from {name}. Turn it on in Conqueror network on {}.", sh.me.user, sh.me.user);
    match m {
        Msg::Clip { text } => {
            if opts & OPT_CLIP == 0 {
                return Err(off("the clipboard"));
            }
            sh.sync.lock().unwrap().clip_from_peer = Some(text.clone());
            let ok = tokio::task::spawn_blocking(move || crate::win::clip::set(&text)).await.unwrap_or(false);
            if !ok {
                return Err("The clipboard is busy.".into());
            }
            // The change that this makes is not sent back.
            sh.sync.lock().unwrap().clip_seq = crate::win::clip::seq();
            Ok(())
        }
        Msg::Progress { key, pos, dur, at } => {
            if opts & OPT_PROGRESS == 0 {
                return Err(off("watch progress"));
            }
            if key.is_empty() || key.len() > 1024 || key.contains(['\t', '\n', '\r']) {
                return Err(bad_message());
            }
            {
                let mut s = sh.sync.lock().unwrap();
                if s.progress.get(&key).is_some_and(|x| x.2 >= at) {
                    return Ok(());
                }
                if s.progress.len() >= MAX_PROGRESS && !s.progress.contains_key(&key) {
                    if let Some(old) = s.progress.iter().min_by_key(|x| x.1 .2).map(|x| x.0.clone()) {
                        s.progress.remove(&old);
                    }
                }
                s.progress.insert(key.clone(), (pos, dur, at));
            }
            save_progress(sh);
            sh.emit(progress_event(&key, pos, dur, at, &dev_hex(device), name));
            Ok(())
        }
        Msg::Command { line } => {
            let word = line.trim_start().trim_start_matches(':').split_whitespace().next().unwrap_or("");
            if !good_command(word) || line.len() > 4000 || line.contains(['\n', '\r']) {
                return Err("This is not a command.".into());
            }
            if !peer.allows(word) {
                return Err(format!("{} does not let {name} run \"{word}\".", sh.me.user));
            }
            sh.emit(NetEvent { kind: proto::EV_COMMAND, device: dev_hex(device), name: name.into(), text: line, ..Default::default() });
            Ok(())
        }
        Msg::Notice { text } => {
            if opts & OPT_NOTICES == 0 {
                return Err(off("messages about finished jobs"));
            }
            let allowed = notice_allowed(sh.sync.lock().unwrap().notices.entry(*device).or_default(), Instant::now());
            if !allowed {
                return Err(format!("{} got too many messages from {name}.", sh.me.user));
            }
            sh.emit(NetEvent { kind: proto::EV_NOTICE, device: dev_hex(device), name: name.into(), text, ..Default::default() });
            Ok(())
        }
        _ => Err(bad_message()),
    }
}

// ---- the sending side -----------------------------------------------------------------------------------------------

/// Sends one message to a paired computer and waits for its answer.
pub async fn send_one(sh: &Shared, device: &[u8; 16], m: Msg) -> Result<(), String> {
    let shook = files::connect(sh, device, wire::P_SYNC, true).await.map_err(|e| e.message)?;
    let mut link = shook.link;
    link.send(&m).await.map_err(link_err)?;
    match link.recv_within(Duration::from_secs(30)).await.map_err(link_err)? {
        Msg::Done => Ok(()),
        Msg::Error { text } => Err(text),
        _ => Err(bad_message()),
    }
}

/// The paired computers that are online now and have an option on.
fn online_with(sh: &Shared, opt: u32) -> Vec<[u8; 16]> {
    let list: Vec<[u8; 16]> = sh.book.lock().unwrap().peers.iter().filter(|p| p.opts & opt != 0).map(|p| p.device).collect();
    list.into_iter().filter(|d| sh.address_of(d).is_some()).collect()
}

/// Sends watch progress to each online peer with progress sync on.
pub fn progress_put(sh: &Arc<Shared>, key: String, pos: u64, dur: u64, at: u64) {
    for d in online_with(sh, OPT_PROGRESS) {
        let (sh, key) = (sh.clone(), key.clone());
        tokio::spawn(async move {
            let _ = send_one(&sh, &d, Msg::Progress { key, pos, dur, at }).await;
        });
    }
}

/// Sends a notice to each online peer with notices on. An error is not told: the job that the notice is about is
/// finished, and an older version of Conqueror closes the connection for this message.
pub fn notice_send(sh: &Arc<Shared>, text: String) {
    for d in online_with(sh, OPT_NOTICES) {
        let (sh, text) = (sh.clone(), text.clone());
        tokio::spawn(async move {
            let _ = send_one(&sh, &d, Msg::Notice { text }).await;
        });
    }
}

/// Watches the clipboard while a peer has clipboard sync on, and sends new text to those peers.
pub async fn clip_watch(sh: Arc<Shared>) {
    let mut fresh = true;
    loop {
        tokio::time::sleep(Duration::from_millis(700)).await;
        let peers = online_with(&sh, OPT_CLIP);
        // Linux has no counter of clipboard changes: seq reads the text there, so it runs only for a peer that takes it. What
        // the clipboard had before that peer came is not a change.
        if cfg!(unix) && peers.is_empty() {
            fresh = true;
            continue;
        }
        let seq = tokio::task::spawn_blocking(crate::win::clip::seq).await.unwrap_or(0);
        if std::mem::take(&mut fresh) {
            sh.sync.lock().unwrap().clip_seq = seq;
        }
        let changed = {
            let mut s = sh.sync.lock().unwrap();
            let c = seq != s.clip_seq;
            s.clip_seq = seq;
            c
        };
        if !changed || peers.is_empty() {
            continue;
        }
        let Ok(Some(text)) = tokio::task::spawn_blocking(crate::win::clip::text).await else { continue };
        if text.is_empty() || text.len() > wire::MAX_CLIP {
            continue;
        }
        {
            let mut s = sh.sync.lock().unwrap();
            if s.clip_from_peer.as_deref() == Some(text.as_str()) {
                continue;
            }
            // The user copied something new. The text of the peer goes out if the user copies it again after this.
            s.clip_from_peer = None;
        }
        for d in peers {
            let (sh, text) = (sh.clone(), text.clone());
            tokio::spawn(async move {
                let _ = send_one(&sh, &d, Msg::Clip { text }).await;
            });
        }
    }
}

// ---- the stream server ----------------------------------------------------------------------------------------------

/// A URL on 127.0.0.1 that gives a file of a peer's share to a video player, with range requests.
pub async fn stream_url(sh: &Arc<Shared>, device: [u8; 16], path: &str) -> Result<String, String> {
    let port = {
        let s = sh.sync.lock().unwrap();
        s.stream_port
    };
    let port = if port != 0 {
        port
    } else {
        let l = TcpListener::bind("127.0.0.1:0").await.map_err(|e| e.to_string())?;
        let port = l.local_addr().map_err(|e| e.to_string())?.port();
        let task = tokio::spawn(stream_serve(sh.clone(), l)).abort_handle();
        let mut s = sh.sync.lock().unwrap();
        s.stream_port = port;
        s.stream_task = Some(task);
        port
    };
    let mut rnd = [0u8; 16];
    getrandom::fill(&mut rnd).map_err(|e| e.to_string())?;
    let token = hex::encode(rnd);
    {
        let mut s = sh.sync.lock().unwrap();
        if s.streams.len() >= 64 {
            s.streams.clear();
        }
        s.streams.insert(token.clone(), (device, path.to_string()));
    }
    let name = crate::proto::file_name(path);
    let enc = percent_encoding::utf8_percent_encode(name, percent_encoding::NON_ALPHANUMERIC);
    Ok(format!("http://127.0.0.1:{port}/s/{token}/{enc}"))
}

/// Stops the stream server and its streams (a lock). A change of the settings keeps them: a video can play.
pub fn stop_streams(sh: &Shared) {
    let mut s = sh.sync.lock().unwrap();
    s.streams.clear();
    s.stream_port = 0;
    if let Some(t) = s.stream_task.take() {
        t.abort();
    }
}

async fn stream_serve(sh: Arc<Shared>, l: TcpListener) {
    let mut tasks = tokio::task::JoinSet::new();
    loop {
        // A client that closed too early is an error of accept on Windows: the server goes on.
        let Ok((s, peer)) = l.accept().await else {
            tokio::time::sleep(Duration::from_millis(50)).await;
            continue;
        };
        while tasks.try_join_next().is_some() {}
        if !peer.ip().is_loopback() {
            continue;
        }
        let sh = sh.clone();
        tasks.spawn(async move {
            let _ = stream_one(sh, s).await;
        });
    }
}

/// The range of a "Range: bytes=a-b" header, for a file of size n.
pub fn parse_range(h: Option<&str>, n: u64) -> Option<(u64, u64)> {
    let Some(h) = h else { return Some((0, n.saturating_sub(1))) };
    let r = h.trim().strip_prefix("bytes=")?;
    let (a, b) = r.split_once('-')?;
    let (a, b) = match (a.trim(), b.trim()) {
        ("", s) => {
            let k: u64 = s.parse().ok()?;
            (n.saturating_sub(k), n.saturating_sub(1))
        }
        (s, "") => (s.parse().ok()?, n.saturating_sub(1)),
        (s, t) => (s.parse().ok()?, t.parse::<u64>().ok()?.min(n.saturating_sub(1))),
    };
    (a <= b && a < n).then_some((a, b))
}

async fn stream_one(sh: Arc<Shared>, mut s: TcpStream) -> std::io::Result<()> {
    let mut head = Vec::new();
    let mut b = [0u8; 1];
    while !head.ends_with(b"\r\n\r\n") {
        if head.len() > 16 * 1024 || s.read(&mut b).await? == 0 {
            return Ok(());
        }
        head.push(b[0]);
    }
    let text = String::from_utf8_lossy(&head).into_owned();
    let mut lines = text.split("\r\n");
    let first: Vec<&str> = lines.next().unwrap_or("").split(' ').collect();
    let (method, target) = match first.as_slice() {
        [m, t, _] => (*m, *t),
        _ => return Ok(()),
    };
    let range = lines.find_map(|l| l.split_once(':').filter(|(k, _)| k.trim().eq_ignore_ascii_case("range")).map(|(_, v)| v.to_string()));
    let token = target.strip_prefix("/s/").and_then(|t| t.split('/').next()).unwrap_or("");
    let found = sh.sync.lock().unwrap().streams.get(token).cloned();
    let Some((device, path)) = found else {
        return s.write_all(b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n").await;
    };
    let loc = files::open(sh.clone(), device);
    let size = match loc.stat(&path).await {
        Ok(e) => e.size,
        Err(_) => return s.write_all(b"HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n").await,
    };
    let Some((a, z)) = parse_range(range.as_deref(), size) else {
        let h = format!("HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */{size}\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return s.write_all(h.as_bytes()).await;
    };
    let len = if size == 0 { 0 } else { z - a + 1 };
    let status = if range.is_some() { format!("206 Partial Content\r\nContent-Range: bytes {a}-{z}/{size}") } else { "200 OK".into() };
    let h = format!(
        "HTTP/1.1 {status}\r\nContent-Type: application/octet-stream\r\nAccept-Ranges: bytes\r\nContent-Length: {len}\r\nConnection: close\r\n\r\n"
    );
    s.write_all(h.as_bytes()).await?;
    if method == "HEAD" || len == 0 {
        return Ok(());
    }
    // The session of the stat closes first: the other computer takes only a few sessions from one address.
    drop(loc);
    let r = match files::open(sh.clone(), device).open_read(&path, a).await {
        Ok(r) => r,
        Err(_) => return Ok(()),
    };
    let mut r = r.take(len);
    tokio::io::copy(&mut r, &mut s).await?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ranges() {
        assert_eq!(parse_range(None, 10), Some((0, 9)));
        assert_eq!(parse_range(Some("bytes=2-"), 10), Some((2, 9)));
        assert_eq!(parse_range(Some("bytes=2-4"), 10), Some((2, 4)));
        assert_eq!(parse_range(Some("bytes=2-40"), 10), Some((2, 9)));
        assert_eq!(parse_range(Some("bytes=-3"), 10), Some((7, 9)));
        assert_eq!(parse_range(Some("bytes=10-"), 10), None);
        assert_eq!(parse_range(Some("items=1-2"), 10), None);
        assert_eq!(parse_range(Some("bytes=5-2"), 10), None);
    }

    #[test]
    fn notice_limit() {
        let mut q = VecDeque::new();
        let t = Instant::now();
        for i in 0..NOTICE_MOST {
            assert!(notice_allowed(&mut q, t + Duration::from_secs(i as u64)));
        }
        // A dropped notice does not count.
        for _ in 0..100 {
            assert!(!notice_allowed(&mut q, t + Duration::from_secs(59)));
        }
        assert_eq!(q.len(), NOTICE_MOST);
        // One minute after the first one, one more is permitted.
        assert!(notice_allowed(&mut q, t + Duration::from_secs(60)));
        assert!(!notice_allowed(&mut q, t + Duration::from_secs(60)));
        assert!(notice_allowed(&mut q, t + Duration::from_secs(600)));
        assert_eq!(q.len(), 1);
    }
}
