//! LocalSend compatibility (protocol v2, HTTP): when the user turns it on, LocalSend apps on phones and other
//! computers see this computer and can send files to it. The user accepts each transfer. LocalSend has no pairing
//! and no verified identity, so the app labels these offers "LocalSend, not verified". Conqueror does not send to
//! LocalSend devices.
//!
//! The announcement goes to the LocalSend multicast group (224.0.0.167:53317). The HTTP server takes
//! /api/localsend/v2/register, /info, /prepare-upload, /upload and /cancel on port 53317. Files go to the
//! Downloads folder, with Mark-of-the-Web.

use std::collections::HashMap;
use std::net::{Ipv4Addr, SocketAddr};
use std::path::PathBuf;
use std::sync::{Arc, Mutex};
use std::time::Duration;

use serde_json::{json, Value};
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::{TcpListener, TcpStream, UdpSocket};

use super::files::Temp;
use super::runtime::{allowed, bind_port, free_name_in, part_name, End, Shared, STOPPED};
use super::wire;
use crate::proto::{self, NetEvent};

pub const GROUP: Ipv4Addr = Ipv4Addr::new(224, 0, 0, 167);
pub const PORT: u16 = 53317;
/// The device of LocalSend offers in EV_OFFER and EV_TRANSFER_DONE.
pub const DEVICE: &str = "localsend";
const MAX_HEAD: usize = 16 * 1024;
const MAX_JSON: usize = 4 * 1024 * 1024;

struct Session {
    id: u32,
    from: String,
    dir: PathBuf,
    /// file id -> (token, relative name, size, done)
    files: HashMap<String, (String, String, u64, bool)>,
}

#[derive(Default)]
struct State {
    sessions: HashMap<String, Session>,
    /// A transfer waits for the user: a second offer at the same time is refused (LocalSend shows "busy").
    busy: bool,
}

fn port() -> u16 {
    std::env::var("CONQUEROR_LOCALSEND_PORT").ok().and_then(|p| p.parse().ok()).unwrap_or(PORT)
}

fn info(sh: &Shared, fingerprint: &str) -> Value {
    json!({
        "alias": sh.me.user,
        "version": "2.1",
        "deviceModel": "Conqueror",
        "deviceType": "desktop",
        "fingerprint": fingerprint,
        "port": port(),
        "protocol": "http",
        "download": false,
    })
}

/// Receives while the network is allowed (as the session listener does: not on a public network, unless the user permits it).
pub async fn run(sh: Arc<Shared>) {
    const CHECK: Duration = Duration::from_secs(15);
    let mut told = false;
    loop {
        if allowed(&sh).await {
            match bind_port(sh.cfg.bind, port()).await {
                Ok(l) => {
                    let not_allowed = async {
                        while allowed(&sh).await {
                            tokio::time::sleep(CHECK).await;
                        }
                    };
                    tokio::select! {
                        _ = serve(&sh, l) => {}
                        _ = not_allowed => {}
                    }
                }
                Err(e) if !told => {
                    told = true;
                    sh.log(SocketAddr::from((Ipv4Addr::LOCALHOST, port())), &format!("LocalSend: the port is in use ({e})"));
                }
                Err(_) => {}
            }
        }
        tokio::time::sleep(CHECK).await;
    }
}

async fn serve(sh: &Arc<Shared>, listener: TcpListener) {
    let mut rnd = [0u8; 16];
    let _ = getrandom::fill(&mut rnd);
    let fingerprint = hex::encode(rnd);
    let st = Arc::new(Mutex::new(State::default()));
    let udp = tokio::spawn(announce(sh.clone(), fingerprint.clone()));
    let _guard = Abort(udp.abort_handle());
    // The requests stop with the listener.
    let mut tasks = tokio::task::JoinSet::new();
    loop {
        // A client that closed too early is an error of accept on Windows: the other transfers go on.
        let Ok((s, addr)) = listener.accept().await else {
            tokio::time::sleep(Duration::from_millis(50)).await;
            continue;
        };
        while tasks.try_join_next().is_some() {}
        let (sh, st, fp) = (sh.clone(), st.clone(), fingerprint.clone());
        tasks.spawn(async move {
            let _ = request(&sh, &st, &fp, s, addr).await;
        });
    }
}

struct Abort(tokio::task::AbortHandle);

impl Drop for Abort {
    fn drop(&mut self) {
        self.0.abort();
    }
}

/// Announces this computer at the start, and answers the announcements of LocalSend apps.
async fn announce(sh: Arc<Shared>, fingerprint: String) {
    use socket2::{Domain, Protocol, Socket, Type};
    let sock = (|| -> std::io::Result<UdpSocket> {
        let s = Socket::new(Domain::IPV4, Type::DGRAM, Some(Protocol::UDP))?;
        s.set_reuse_address(true)?;
        s.bind(&SocketAddr::from((Ipv4Addr::UNSPECIFIED, port())).into())?;
        s.join_multicast_v4(&GROUP, &Ipv4Addr::UNSPECIFIED)?;
        s.set_nonblocking(true)?;
        UdpSocket::from_std(s.into())
    })();
    let Ok(sock) = sock else { return };
    let to = SocketAddr::from((GROUP, port()));
    let packet = |announce: bool| {
        let mut v = info(&sh, &fingerprint);
        v["announce"] = json!(announce);
        v["announcement"] = json!(announce);
        v.to_string().into_bytes()
    };
    for _ in 0..3 {
        let _ = sock.send_to(&packet(true), to).await;
        tokio::time::sleep(Duration::from_millis(500)).await;
    }
    let mut buf = vec![0u8; 4096];
    loop {
        let Ok((n, _)) = sock.recv_from(&mut buf).await else { continue };
        let Ok(v) = serde_json::from_slice::<Value>(&buf[..n]) else { continue };
        if v["fingerprint"].as_str() == Some(fingerprint.as_str()) {
            continue;
        }
        if v["announce"].as_bool() == Some(true) || v["announcement"].as_bool() == Some(true) {
            let _ = sock.send_to(&packet(false), to).await;
        }
    }
}

struct Req {
    method: String,
    path: String,
    query: HashMap<String, String>,
    length: u64,
}

async fn read_head(s: &mut TcpStream) -> std::io::Result<Option<Req>> {
    let mut head = Vec::new();
    let mut b = [0u8; 1];
    while !head.ends_with(b"\r\n\r\n") {
        if head.len() > MAX_HEAD || s.read(&mut b).await? == 0 {
            return Ok(None);
        }
        head.push(b[0]);
    }
    let text = String::from_utf8_lossy(&head).into_owned();
    let mut lines = text.split("\r\n");
    let first: Vec<&str> = lines.next().unwrap_or("").split(' ').collect();
    let [method, target, _] = first.as_slice() else { return Ok(None) };
    let (path, q) = target.split_once('?').unwrap_or((target, ""));
    let query = url::form_urlencoded::parse(q.as_bytes()).into_owned().collect();
    let mut length = 0;
    for l in lines {
        if let Some((k, v)) = l.split_once(':') {
            let k = k.trim();
            if k.eq_ignore_ascii_case("content-length") {
                length = v.trim().parse().unwrap_or(0);
            } else if k.eq_ignore_ascii_case("transfer-encoding") {
                return Ok(None);
            }
        }
    }
    Ok(Some(Req { method: method.to_string(), path: path.to_string(), query, length }))
}

async fn reply(s: &mut TcpStream, status: &str, body: Option<Value>) -> std::io::Result<()> {
    let body = body.map(|v| v.to_string()).unwrap_or_default();
    let h = format!(
        "HTTP/1.1 {status}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
        body.len()
    );
    s.write_all(h.as_bytes()).await
}

async fn read_json(s: &mut TcpStream, len: u64) -> Option<Value> {
    if len as usize > MAX_JSON {
        return None;
    }
    let mut buf = vec![0u8; len as usize];
    s.read_exact(&mut buf).await.ok()?;
    serde_json::from_slice(&buf).ok()
}

async fn request(sh: &Arc<Shared>, st: &Arc<Mutex<State>>, fp: &str, mut s: TcpStream, addr: SocketAddr) -> std::io::Result<()> {
    let Some(r) = read_head(&mut s).await? else {
        return reply(&mut s, "400 Bad Request", None).await;
    };
    let api = r.path.trim_start_matches("/api/localsend/v2");
    match (r.method.as_str(), api) {
        ("POST", "/register") | ("GET", "/info") => {
            let _ = read_json(&mut s, r.length).await;
            reply(&mut s, "200 OK", Some(info(sh, fp))).await
        }
        ("POST", "/prepare-upload") => {
            let Some(v) = read_json(&mut s, r.length).await else { return reply(&mut s, "400 Bad Request", None).await };
            prepare(sh, st, &mut s, v, addr).await
        }
        ("POST", "/upload") => upload(sh, st, &mut s, &r).await,
        ("POST", "/cancel") => {
            let sid = r.query.get("sessionId").cloned().unwrap_or_default();
            let gone = st.lock().unwrap().sessions.remove(&sid);
            if let Some(g) = gone {
                done(sh, &g, false, "The other device canceled the transfer.");
            }
            reply(&mut s, "200 OK", None).await
        }
        _ => reply(&mut s, "404 Not Found", None).await,
    }
}

/// The name for a LocalSend device in the app: never the same as a paired computer.
fn label(alias: &str) -> String {
    let a: String = alias.chars().filter(|c| !c.is_control()).take(64).collect();
    format!("{} (LocalSend, not verified)", if a.is_empty() { "Unknown device" } else { &a })
}

/// Waits until the other side closes the connection.
async fn closed(s: &TcpStream) {
    let mut b = [0u8; 1];
    while s.peek(&mut b).await.is_ok_and(|n| n > 0) {
        tokio::time::sleep(Duration::from_secs(1)).await;
    }
}

async fn prepare(sh: &Arc<Shared>, st: &Arc<Mutex<State>>, s: &mut TcpStream, v: Value, addr: SocketAddr) -> std::io::Result<()> {
    let from = label(v["info"]["alias"].as_str().unwrap_or(""));
    let Some(map) = v["files"].as_object() else { return reply(s, "400 Bad Request", None).await };
    if map.is_empty() || map.len() > wire::MAX_FILES {
        return reply(s, "400 Bad Request", None).await;
    }
    let mut files = Vec::new();
    let mut names = std::collections::HashSet::new();
    for (k, f) in map {
        let name = f["fileName"].as_str().unwrap_or("").replace('\\', "/");
        let size = f["size"].as_u64().unwrap_or(u64::MAX);
        let ok = k.len() <= 128 && wire::safe_path(&name).is_some_and(|(_, folder)| !folder) && names.insert(name.to_lowercase());
        if !ok || size == u64::MAX {
            return reply(s, "400 Bad Request", None).await;
        }
        files.push((k.clone(), name, size));
    }
    let busy = {
        let mut g = st.lock().unwrap();
        std::mem::replace(&mut g.busy, true)
    };
    if busy {
        return reply(s, "409 Conflict", None).await;
    }
    let id = sh.id();
    let total = files.iter().fold(0u64, |n, f| n.saturating_add(f.2));
    let tops: std::collections::HashSet<&str> = files.iter().filter_map(|f| f.1.split('/').next()).collect();
    let first = files[0].1.split('/').next().unwrap_or("").to_string();
    let rx = sh.wait_for(id);
    sh.emit(NetEvent {
        kind: proto::EV_OFFER,
        id,
        device: DEVICE.into(),
        name: from.clone(),
        text: first,
        extra: if files[0].1.contains('/') { "folder".into() } else { String::new() },
        flags: tops.len() as u32,
        a: total,
        b: files.len() as u64,
    });
    let ended = |text: &str| done_event(&Session { id, from: from.clone(), dir: PathBuf::new(), files: HashMap::new() }, false, text);
    let mut end = End { sh: sh.clone(), id, event: Some(ended(STOPPED)) };
    // Err: the offer ended without an answer of the user, so the app must take it away.
    let answer = tokio::select! {
        r = rx => Ok(matches!(r, Ok(true))),
        _ = closed(s) => Err("The other device canceled the transfer."),
        _ = tokio::time::sleep(Duration::from_secs(120)) => Err("There was no answer in time."),
    };
    end.event = answer.err().map(ended);
    drop(end);
    st.lock().unwrap().busy = false;
    let ok = answer == Ok(true);
    sh.log(addr, &format!("LocalSend offer from {from}: {}", if ok { "accepted" } else { "declined" }));
    if !ok {
        return reply(s, "403 Forbidden", None).await;
    }
    let dir = match sh.cfg.receive_dir.clone().or_else(crate::win::downloads_dir) {
        Some(d) => d,
        None => return reply(s, "500 Internal Server Error", None).await,
    };
    let mut rnd = [0u8; 16];
    let _ = getrandom::fill(&mut rnd);
    let sid = hex::encode(rnd);
    let mut tokens = serde_json::Map::new();
    let mut sfiles = HashMap::new();
    for (k, name, size) in files {
        let _ = getrandom::fill(&mut rnd);
        let t = hex::encode(rnd);
        tokens.insert(k.clone(), json!(t));
        sfiles.insert(k, (t, name, size, false));
    }
    st.lock().unwrap().sessions.insert(sid.clone(), Session { id, from, dir, files: sfiles });
    reply(s, "200 OK", Some(json!({ "sessionId": sid, "files": tokens }))).await
}

fn done(sh: &Shared, g: &Session, ok: bool, text: &str) {
    sh.emit(done_event(g, ok, text));
}

fn done_event(g: &Session, ok: bool, text: &str) -> NetEvent {
    NetEvent {
        kind: proto::EV_TRANSFER_DONE,
        id: g.id,
        device: DEVICE.into(),
        name: g.from.clone(),
        text: if ok { g.dir.to_string_lossy().into_owned() } else { text.into() },
        flags: if ok { proto::PF_OK } else { 0 },
        ..Default::default()
    }
}

async fn upload(sh: &Arc<Shared>, st: &Arc<Mutex<State>>, s: &mut TcpStream, r: &Req) -> std::io::Result<()> {
    let q = |k: &str| r.query.get(k).cloned().unwrap_or_default();
    let (sid, fid, token) = (q("sessionId"), q("fileId"), q("token"));
    let found = {
        let g = st.lock().unwrap();
        g.sessions.get(&sid).and_then(|x| x.files.get(&fid).map(|f| (f.clone(), x.dir.clone(), x.from.clone())))
    };
    let ok = found.as_ref().is_some_and(|((t, _, size, was_done), _, _)| *t == token && !was_done && r.length == *size);
    let Some(((_, name, size, _), dir, from)) = found.filter(|_| ok) else {
        // The body is read first: a socket that closes with data that it did not read resets the connection.
        let mut sink = tokio::io::sink();
        let _ = tokio::io::copy(&mut (&mut *s).take(r.length.min(1 << 20)), &mut sink).await;
        return reply(s, "403 Forbidden", None).await;
    };
    let (parts, _) = wire::safe_path(&name).unwrap_or_default();
    let mut at = dir.clone();
    for p in &parts[..parts.len().saturating_sub(1)] {
        at.push(p);
    }
    tokio::fs::create_dir_all(&at).await?;
    // The part goes on each way out: an error of the disk or the connection too.
    let part = Temp(at.join(part_name(parts.last().copied().unwrap_or("file"), &sid[..8])));
    let mut f = tokio::fs::File::create(&part.0).await?;
    let mut left = size;
    const BUF: usize = 256 * 1024;
    let mut buf = vec![0u8; BUF];
    while left > 0 {
        let n = s.read(&mut buf[..(left.min(BUF as u64) as usize)]).await?;
        if n == 0 {
            return Ok(());
        }
        f.write_all(&buf[..n]).await?;
        left -= n as u64;
    }
    f.flush().await?;
    drop(f);
    let target = free_name_in(&at, parts.last().copied().unwrap_or("file"));
    tokio::fs::rename(&part.0, &target).await?;
    let _ = crate::win::mark_of_the_web(&target, &from);
    let finished = {
        let mut g = st.lock().unwrap();
        let all = g.sessions.get_mut(&sid).map(|x| {
            if let Some(f) = x.files.get_mut(&fid) {
                f.3 = true;
            }
            x.files.values().all(|f| f.3)
        });
        if all == Some(true) {
            g.sessions.remove(&sid)
        } else {
            None
        }
    };
    if let Some(g) = finished {
        done(sh, &g, true, "");
    }
    reply(s, "200 OK", None).await
}
