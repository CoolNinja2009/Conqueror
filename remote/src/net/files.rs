//! Shares over the network: the owner side (`serve`: file requests and guest codes) and the client side (`PeerFs`,
//! the backend of peer://<device>/<share>/<path> locations, so that a computer's shares open as tabs).
//!
//! A request names a share and a path inside it. The owner checks the permission of the computer (paired) or the
//! guest (by its key) on the share for each request: read for LIST, STAT and READ, write for the rest. A path that
//! leaves the share through a junction or a link is refused.

use std::net::SocketAddr;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Duration;

use async_trait::async_trait;
use hmac::{Hmac, Mac};
use sha2::Sha256;
use spake2::{Ed25519Group, Identity, Password, Spake2};
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpStream;

use super::peers::{now_secs, Peer};
use super::runtime::{bad_message, hello, link_err, Shared};
use super::shares::{self, PERM_NONE, PERM_READ, PERM_WRITE};
use super::wire::{self, Link, LinkError, Msg, Shook};
use crate::backend::{self, Backend, Loc, RError, Reader, Res};
use crate::proto::{self, Entry};

/// A file session that has no request for this long closes.
const IDLE: Duration = Duration::from_secs(300);

fn denied(text: impl Into<String>) -> RError {
    RError::new(proto::E_DENIED, text)
}

/// One part of a path from another computer: a name, with nothing that Windows reads in a special way.
fn good_part(p: &str) -> bool {
    !p.is_empty() && p != "." && p != ".." && !p.chars().any(|c| c.is_control() || ":\\/".contains(c))
}

fn good_path(p: &str) -> bool {
    p == "/" || (p.starts_with('/') && p.len() <= 4096 && p[1..].split('/').all(good_part))
}

/// Windows removes dots and spaces at the end of a name, so "/..." is the folder itself and "/a." is "/a". A name such
/// as "nul" is a device. No file of a share can have such a name.
fn windows_path(p: &str) -> bool {
    p[1..].split('/').all(|n| !n.ends_with(['.', ' ']) && (n.contains('.') || !wire::reserved_name(n)))
}

/// Refuses a path that leaves root through a junction or a link: the deepest part that exists must be in root.
fn guard(root: &Path, path: &str) -> Res<()> {
    let base = std::fs::canonicalize(root).map_err(|_| RError::not_found())?;
    let mut p = root.to_path_buf();
    for part in path.split('/').filter(|s| !s.is_empty()) {
        p.push(part);
    }
    let mut q: &Path = &p;
    loop {
        if let Ok(c) = std::fs::canonicalize(q) {
            return if c.starts_with(&base) { Ok(()) } else { Err(denied("This item is outside of the share.")) };
        }
        q = q.parent().ok_or_else(|| denied("This item is outside of the share."))?;
    }
}

/// A file that goes when it is dropped, if it still has this name.
pub(super) struct Temp(pub(super) PathBuf);

impl Drop for Temp {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.0);
    }
}

fn confirm(key: &[u8], role: &[u8], hash: &[u8]) -> Vec<u8> {
    let mut m = <Hmac<Sha256> as Mac>::new_from_slice(key).expect("HMAC takes any key length");
    m.update(b"conqueror-guest");
    m.update(role);
    m.update(hash);
    m.finalize().into_bytes().to_vec()
}

// ---- the owner side -------------------------------------------------------------------------------------------------

/// A session of file requests from another computer. guest: the session starts with a guest code.
pub async fn serve(sh: Arc<Shared>, shook: Shook<TcpStream>, addr: SocketAddr, guest: bool) {
    let key = shook.remote_key;
    let hash = shook.hash.clone();
    let name = match &shook.remote {
        Msg::Hello { name, .. } => name.clone(),
        _ => String::new(),
    };
    let mut link = shook.link;
    if guest {
        match guest_answer(&sh, &mut link, &key, &hash, &name).await {
            Ok(share) => sh.log(addr, &format!("guest code for \"{share}\": ok")),
            Err(text) => {
                sh.log(addr, &format!("guest code refused: {text}"));
                let _ = link.send(&Msg::FsErr { code: proto::E_AUTH, text }).await;
                // The other side reads the answer before it closes.
                let _ = link.recv_within(Duration::from_secs(5)).await;
                return;
            }
        }
    }
    let device = sh.book.lock().unwrap().by_key(&key).map(|p| p.device);
    let mut count = 0u32;
    loop {
        let m = match link.recv_within(IDLE).await {
            Ok(m) => m,
            Err(_) => break,
        };
        let Msg::FsReq { op, share, path, path2, a } = m else { break };
        count += 1;
        let r = handle(&sh, &mut link, device.as_ref(), &key, &name, op, &share, &path, &path2, a).await;
        if let Err(e) = r {
            if link.send(&Msg::FsErr { code: e.code, text: e.message }).await.is_err() {
                break;
            }
        }
    }
    if count > 0 {
        sh.log(addr, &format!("file requests: {count}"));
    }
}

async fn send_entries(link: &mut Link<TcpStream>, entries: &[Entry]) -> Res<()> {
    let batches = entries.len().div_ceil(wire::FS_BATCH).max(1);
    for k in 0..batches {
        let part: Vec<Entry> = entries.iter().skip(k * wire::FS_BATCH).take(wire::FS_BATCH).cloned().collect();
        link.send(&Msg::FsEntries { more: k + 1 < batches, entries: part }).await.map_err(RError::offline)?;
    }
    Ok(())
}

/// The folder in a remote location that a URL root names: "sftp://me@host/srv/a" -> "/srv/a". For s3 and smb,
/// the first part is the bucket or the share, which the location itself has.
pub fn url_inner(root: &str) -> String {
    let Ok(u) = url::Url::parse(root) else { return "/".into() };
    let skip = matches!(u.scheme(), "s3" | "s3+http" | "smb") as usize;
    let parts: Vec<String> = u
        .path_segments()
        .map(|p| p.filter(|x| !x.is_empty()).skip(skip).map(|x| percent_encoding::percent_decode_str(x).decode_utf8_lossy().into_owned()).collect())
        .unwrap_or_default();
    format!("/{}", parts.join("/"))
}

/// A path in the share, as a path in the location of the share.
fn rebase(inner: &str, path: &str) -> String {
    match (inner, path) {
        ("/", p) => p.to_string(),
        (i, "/") => i.to_string(),
        (i, p) => format!("{i}{p}"),
    }
}

/// The location of a share's root: a folder of this computer, or one of its remote locations (with the folder in
/// it).
async fn backend_for(sh: &Shared, root: &str) -> Res<(Loc, Option<PathBuf>, String)> {
    if !root.contains("://") {
        let p = PathBuf::from(root);
        return Ok((Arc::new(backend::local::Local::new(p.clone())), Some(p), "/".into()));
    }
    let inner = url_inner(root);
    let mut locs = sh.share_locs.lock().await;
    if let Some(l) = locs.get(root) {
        return Ok((l.clone(), None, inner));
    }
    let t = crate::open::Target::parse(root)?;
    let (loc, _) = crate::open::open(&t, None).await.map_err(|e| match e {
        crate::open::OpenErr::Fail(e) => e,
        _ => RError::new(proto::E_AUTH, "The owner of this share must connect to its location in Conqueror first."),
    })?;
    locs.insert(root.to_string(), loc.clone());
    Ok((loc, None, inner))
}

#[allow(clippy::too_many_arguments)]
async fn handle(
    sh: &Shared,
    link: &mut Link<TcpStream>,
    device: Option<&[u8; 16]>,
    key: &[u8; 32],
    name: &str,
    op: u8,
    share: &str,
    path: &str,
    path2: &str,
    a: u64,
) -> Res<()> {
    if op == wire::FS_SHARES {
        let list = sh.shares.lock().unwrap().visible(device, key);
        if list.is_empty() && device.is_none() {
            return Err(denied("Pair with this computer first, or join one of its shares with a guest code."));
        }
        let entries: Vec<Entry> = list
            .into_iter()
            .map(|(n, p)| Entry {
                name: n,
                kind: proto::KIND_DIR,
                size: 0,
                mtime: 0,
                flags: if p == PERM_READ { proto::F_READONLY } else { 0 },
            })
            .collect();
        return send_entries(link, &entries).await;
    }
    let (root, perm, share) = {
        let b = sh.shares.lock().unwrap();
        let s = b.share(share).ok_or_else(RError::not_found)?;
        (s.root.clone(), b.perm(&s.name, device, key), s.name.clone())
    };
    if perm == PERM_NONE {
        return Err(RError::not_found());
    }
    if !good_path(path) || (op == wire::FS_RENAME && !good_path(path2)) {
        return Err(RError::new(proto::E_PROTOCOL, "The path is not valid."));
    }
    let write = matches!(op, wire::FS_PUT | wire::FS_MKDIR | wire::FS_REMOVE | wire::FS_RENAME);
    if write && perm < PERM_WRITE {
        return Err(denied(format!("{} shares \"{share}\" read-only.", sh.me.user)));
    }
    if write && path == "/" && op != wire::FS_MKDIR {
        return Err(denied("The share itself can not be changed."));
    }
    let (loc, local, inner) = backend_for(sh, &root).await?;
    if let Some(r) = &local {
        if cfg!(windows) && (!windows_path(path) || (op == wire::FS_RENAME && !windows_path(path2))) {
            return Err(RError::new(proto::E_INVALID, "The name is not valid on Windows."));
        }
        guard(r, path)?;
        if op == wire::FS_RENAME {
            guard(r, path2)?;
        }
    }
    let shown = path;
    let (path, path2) = (&rebase(&inner, path)[..], &rebase(&inner, path2)[..]);
    let ok = |a| Msg::FsOk { a };
    let reply = match op {
        wire::FS_LIST => {
            let mut v = loc.list(path).await?;
            v.sort_by(|a, b| a.name.cmp(&b.name));
            return send_entries(link, &v).await;
        }
        wire::FS_STAT => {
            let mut e = loc.stat(path).await?;
            if shown == "/" {
                e.name = share.clone();
            }
            return send_entries(link, &[e]).await;
        }
        wire::FS_READ => {
            let mut r = loc.open_read(path, a).await?;
            let mut buf = vec![0u8; wire::CHUNK];
            loop {
                let n = r.read(&mut buf).await?;
                if n == 0 {
                    break;
                }
                link.send(&Msg::FsData { data: buf[..n].to_vec() }).await.map_err(RError::offline)?;
            }
            Msg::FsEnd
        }
        wire::FS_PUT => {
            let dir = sh.dir.join("incoming");
            tokio::fs::create_dir_all(&dir).await?;
            let mut rnd = [0u8; 8];
            getrandom::fill(&mut rnd).map_err(|e| RError::new(proto::E_INTERNAL, e.to_string()))?;
            let tmp = Temp(dir.join(format!("{}.part", hex::encode(rnd))));
            let mut f = tokio::fs::File::create(&tmp.0).await?;
            // The checks passed: the other side can send the data now.
            link.send(&Msg::FsOk { a: 0 }).await.map_err(RError::offline)?;
            let mut got = 0u64;
            loop {
                match link.recv().await.map_err(RError::offline)? {
                    Msg::FsData { data } => {
                        got += data.len() as u64;
                        if got > a {
                            return Err(RError::new(proto::E_PROTOCOL, "The file is larger than its size."));
                        }
                        f.write_all(&data).await?;
                    }
                    Msg::FsEnd => break,
                    _ => return Err(RError::new(proto::E_PROTOCOL, bad_message())),
                }
            }
            f.flush().await?;
            drop(f);
            if got != a {
                return Err(RError::new(proto::E_PROTOCOL, "The file is smaller than its size."));
            }
            // A task of its own: the whole file arrived, so a lock does not stop the copy and leave a part of it in the share.
            let (to, shown, name) = (path.to_string(), shown.to_string(), name.to_string());
            let copy = tokio::spawn(async move {
                loc.put(&to, &tmp.0, a).await?;
                if let Some(mut p) = local {
                    for part in shown.split('/').filter(|s| !s.is_empty()) {
                        p.push(part);
                    }
                    let _ = crate::win::mark_of_the_web(&p, &name);
                }
                Res::Ok(())
            });
            copy.await.map_err(|e| RError::new(proto::E_INTERNAL, e.to_string()))??;
            ok(got)
        }
        wire::FS_MKDIR => {
            loc.mkdir(path).await?;
            ok(0)
        }
        wire::FS_REMOVE => {
            if a == 2 {
                backend::delete(loc.as_ref(), path, true).await?;
            } else {
                loc.remove(path, a == 1).await?;
            }
            ok(0)
        }
        wire::FS_RENAME => {
            loc.rename(path, path2).await?;
            ok(0)
        }
        _ => return Err(RError::unsupported()),
    };
    link.send(&reply).await.map_err(RError::offline)
}

/// The owner side of a guest code: SPAKE2 with the code, bound to this Noise session, then a grant on the share.
async fn guest_answer(sh: &Shared, link: &mut Link<TcpStream>, key: &[u8; 32], hash: &[u8], name: &str) -> Result<String, String> {
    let wrong = "The code is not right, or it expired. Ask for a new code.".to_string();
    let Msg::Pake { data } = link.recv().await.map_err(link_err)? else { return Err(bad_message()) };
    if data.len() < 4 || !data[..3].iter().all(|b| b.is_ascii_digit()) {
        return Err(bad_message());
    }
    let slot = String::from_utf8_lossy(&data[..3]).into_owned();
    let (code, share, perm) = {
        let mut c = sh.codes.lock().unwrap();
        let g = c.find(&slot).ok_or_else(|| wrong.clone())?;
        let found = (g.code.clone(), g.share.clone(), g.perm);
        // The try counts before the answer: our confirmation tells the other side if its code is right, so it can close
        // the connection after a wrong one.
        c.wrong(&slot);
        found
    };
    let (s, mut out) = Spake2::<Ed25519Group>::start_b(&Password::new(code.as_bytes()), &Identity::new(key), &Identity::new(&sh.me.public));
    let Ok(k) = s.finish(&data[3..]) else { return Err(wrong) };
    out.extend(confirm(&k, b"B", hash));
    link.send(&Msg::Pake { data: out }).await.map_err(link_err)?;
    let answer = link.recv_within(Duration::from_secs(60)).await.map_err(link_err)?;
    if answer != (Msg::Pake { data: confirm(&k, b"A", hash) }) {
        return Err(wrong);
    }
    if !sh.codes.lock().unwrap().used(&code) {
        return Err(wrong);
    }
    sh.shares.lock().unwrap().allow(&share, &shares::who_key(key), name, perm)?;
    sh.save_shares()?;
    link.send(&Msg::FsOk { a: 0 }).await.map_err(link_err)?;
    sh.emit(crate::proto::NetEvent {
        kind: crate::proto::EV_GUEST,
        name: name.to_string(),
        text: share.clone(),
        ..Default::default()
    });
    Ok(share)
}

// ---- the client side ------------------------------------------------------------------------------------------------

/// A Noise session to a computer for a purpose. check: the key must be the paired key or a guest host's key.
pub async fn connect(sh: &Shared, device: &[u8; 16], purpose: u8, check: bool) -> Res<Shook<TcpStream>> {
    let (addr, name) = sh.address_of(device).ok_or_else(|| RError::new(proto::E_OFFLINE, "The other computer isn't on the network."))?;
    let stream = tokio::time::timeout(Duration::from_secs(5), TcpStream::connect(addr))
        .await
        .map_err(|_| RError::new(proto::E_OFFLINE, "Couldn't connect to the other computer."))?
        .map_err(RError::offline)?;
    let _ = stream.set_nodelay(true);
    let shook = wire::initiate(stream, &sh.me.key, &hello(sh, purpose)).await.map_err(RError::offline)?;
    if check && sh.trusted_key(device) != Some(shook.remote_key) {
        return Err(denied(format!(
            "The key of {name} changed. Another computer can pretend to be {name}. If {name} reset the network, forget the computer and pair again."
        )));
    }
    Ok(shook)
}

/// Joins a share of a computer with a guest code. Returns the name of the computer.
pub async fn guest_join(sh: &Shared, device: &[u8; 16], code: &str) -> Result<String, String> {
    let code = shares::normalize_code(code).ok_or("Type the 9 digits of the code.")?;
    let shook = connect(sh, device, wire::P_GUEST, false).await.map_err(|e| e.message)?;
    let name = match &shook.remote {
        Msg::Hello { name, .. } => name.clone(),
        _ => String::new(),
    };
    let (key, hash) = (shook.remote_key, shook.hash.clone());
    let mut link = shook.link;
    let (s, msg_a) = Spake2::<Ed25519Group>::start_a(&Password::new(code.as_bytes()), &Identity::new(&sh.me.public), &Identity::new(&key));
    let mut first = code.as_bytes()[..3].to_vec();
    first.extend(msg_a);
    link.send(&Msg::Pake { data: first }).await.map_err(link_err)?;
    let wrong = "The code is not right, or it expired. Ask for a new code.".to_string();
    let data = match link.recv_within(Duration::from_secs(60)).await.map_err(link_err)? {
        Msg::Pake { data } if data.len() > 32 => data,
        Msg::FsErr { text, .. } => return Err(text),
        _ => return Err(bad_message()),
    };
    let (msg_b, cb) = data.split_at(data.len() - 32);
    let k = s.finish(msg_b).map_err(|_| wrong.clone())?;
    if cb != confirm(&k, b"B", &hash).as_slice() {
        let _ = link.send(&Msg::Error { text: wrong.clone() }).await;
        return Err(wrong);
    }
    link.send(&Msg::Pake { data: confirm(&k, b"A", &hash) }).await.map_err(link_err)?;
    match link.recv_within(Duration::from_secs(30)).await.map_err(link_err)? {
        Msg::FsOk { .. } => {}
        Msg::FsErr { text, .. } => return Err(text),
        _ => return Err(bad_message()),
    }
    {
        let mut hosts = sh.hosts.lock().unwrap();
        hosts.upsert(Peer { device: *device, public: key, name: name.clone(), since: now_secs(), ..Default::default() });
        let _ = hosts.save(&sh.dir.join("hosts.txt"));
    }
    sh.emit_peer(device);
    Ok(name)
}

enum Ex {
    Link(LinkError),
    Remote(RError),
}

async fn exchange(link: &mut Link<TcpStream>, req: &Msg) -> Result<Vec<Msg>, Ex> {
    link.send(req).await.map_err(Ex::Link)?;
    // A folder with many files takes long to delete.
    let tree = matches!(req, Msg::FsReq { op: wire::FS_REMOVE, a: 2, .. });
    let wait = Duration::from_secs(if tree { 1800 } else { 120 });
    let mut out = Vec::new();
    loop {
        match link.recv_within(wait).await.map_err(Ex::Link)? {
            Msg::FsErr { code, text } => return Err(Ex::Remote(RError::new(code, text))),
            m @ Msg::FsOk { .. } => {
                out.push(m);
                return Ok(out);
            }
            Msg::FsEntries { more, entries } => {
                out.push(Msg::FsEntries { more, entries });
                if !more {
                    return Ok(out);
                }
            }
            _ => return Err(Ex::Remote(RError::new(proto::E_PROTOCOL, bad_message()))),
        }
    }
}

/// The backend of peer://<device>/: the shares of the computer are the folders of the root.
pub struct PeerFs {
    now: Now,
    device: [u8; 16],
    ctrl: tokio::sync::Mutex<Option<(Arc<Shared>, Link<TcpStream>)>>,
}

/// Gives the runtime that runs now, or E_LOCKED: an open tab lives longer than a lock or a change of the settings.
pub type Now = Box<dyn Fn() -> Res<Arc<Shared>> + Send + Sync>;

impl PeerFs {
    pub fn new(now: Now, device: [u8; 16]) -> PeerFs {
        PeerFs { now, device, ctrl: tokio::sync::Mutex::new(None) }
    }

    async fn link(&self) -> Res<Link<TcpStream>> {
        Ok(connect(&*(self.now)()?, &self.device, wire::P_FILES, true).await?.link)
    }

    /// A request on the session that the backend keeps; a kept session that closed is opened again one time. After a
    /// timeout the request does not go again: the other computer can still work on it.
    async fn call(&self, req: Msg) -> Res<Vec<Msg>> {
        let mut g = self.ctrl.lock().await;
        loop {
            // The session is back in its place only after a complete answer: a request that is canceled drops it. A session
            // of a runtime that stopped is not used.
            let sh = (self.now)()?;
            let (mut link, kept) = match g.take() {
                Some((s, l)) if Arc::ptr_eq(&s, &sh) => (l, true),
                _ => (connect(&sh, &self.device, wire::P_FILES, true).await?.link, false),
            };
            let r = exchange(&mut link, &req).await;
            match r {
                Ok(v) => {
                    *g = Some((sh, link));
                    return Ok(v);
                }
                Err(Ex::Remote(e)) => {
                    *g = Some((sh, link));
                    return Err(e);
                }
                Err(Ex::Link(e)) if !kept || matches!(e, LinkError::Timeout) => return Err(RError::offline(e)),
                Err(Ex::Link(_)) => {}
            }
        }
    }

    async fn entries(&self, op: u8, share: &str, path: &str) -> Res<Vec<Entry>> {
        let msgs = self.call(req(op, share, path, "", 0)).await?;
        // A name from the other computer must not lead to a different folder. A stat gives the name that we asked for.
        let stat = op == wire::FS_STAT;
        Ok(msgs
            .into_iter()
            .flat_map(|m| match m {
                Msg::FsEntries { entries, .. } => entries,
                _ => vec![],
            })
            .map(|mut e| {
                if stat {
                    e.name = proto::file_name(if path == "/" { share } else { path }).to_string();
                }
                e
            })
            .filter(|e| backend::good_name(&e.name))
            .collect())
    }
}

fn req(op: u8, share: &str, path: &str, path2: &str, a: u64) -> Msg {
    Msg::FsReq { op, share: share.into(), path: path.into(), path2: path2.into(), a }
}

/// "/" -> None; "/Photos" -> ("Photos", "/"); "/Photos/a/b" -> ("Photos", "/a/b").
fn split(path: &str) -> Option<(String, String)> {
    let rest = path.trim_start_matches('/');
    if rest.is_empty() {
        return None;
    }
    match rest.split_once('/') {
        Some((s, p)) => Some((s.to_string(), format!("/{p}"))),
        None => Some((rest.to_string(), "/".into())),
    }
}

fn in_share(path: &str) -> Res<(String, String)> {
    split(path).ok_or_else(|| denied("Open a share first: the top folder has only the shares."))
}

#[async_trait]
impl Backend for PeerFs {
    fn caps(&self) -> u32 {
        proto::CAP_READ | proto::CAP_WRITE | proto::CAP_MKDIR | proto::CAP_DELETE | proto::CAP_RENAME | proto::CAP_READ_RANGE | proto::CAP_MTIME
    }

    async fn list(&self, path: &str) -> Res<Vec<Entry>> {
        match split(path) {
            None => self.entries(wire::FS_SHARES, "", "/").await,
            Some((s, p)) => self.entries(wire::FS_LIST, &s, &p).await,
        }
    }

    async fn stat(&self, path: &str) -> Res<Entry> {
        let Some((s, p)) = split(path) else {
            return Ok(Entry { name: String::new(), kind: proto::KIND_DIR, size: 0, mtime: 0, flags: 0 });
        };
        self.entries(wire::FS_STAT, &s, &p).await?.into_iter().next().ok_or_else(RError::not_found)
    }

    async fn open_read(&self, path: &str, offset: u64) -> Res<Reader> {
        let (s, p) = in_share(path)?;
        let mut link = self.link().await?;
        link.send(&req(wire::FS_READ, &s, &p, "", offset)).await.map_err(RError::offline)?;
        let first = match link.recv_within(Duration::from_secs(60)).await.map_err(RError::offline)? {
            Msg::FsData { data } => Some(bytes::Bytes::from(data)),
            Msg::FsEnd => return Ok(Box::pin(tokio::io::empty())),
            Msg::FsErr { code, text } => return Err(RError::new(code, text)),
            _ => return Err(RError::new(proto::E_PROTOCOL, bad_message())),
        };
        let st = futures::stream::unfold((Some(link), first), |(link, first)| async move {
            if let Some(b) = first {
                return Some((Ok(b), (link, None)));
            }
            let mut link = link?;
            let item = match link.recv().await {
                Ok(Msg::FsData { data }) => Ok(bytes::Bytes::from(data)),
                Ok(Msg::FsEnd) => return None,
                Ok(Msg::FsErr { text, .. }) => Err(std::io::Error::other(text)),
                Ok(_) => Err(std::io::Error::other(bad_message())),
                Err(e) => Err(std::io::Error::other(e.to_string())),
            };
            let keep = item.is_ok();
            Some((item, (keep.then_some(link), None)))
        });
        Ok(Box::pin(tokio_util::io::StreamReader::new(st)))
    }

    async fn put(&self, path: &str, src: &Path, size: u64) -> Res<()> {
        let (s, p) = in_share(path)?;
        let mut link = self.link().await?;
        link.send(&req(wire::FS_PUT, &s, &p, "", size)).await.map_err(RError::offline)?;
        match link.recv_within(Duration::from_secs(60)).await.map_err(RError::offline)? {
            Msg::FsOk { .. } => {}
            Msg::FsErr { code, text } => return Err(RError::new(code, text)),
            _ => return Err(RError::new(proto::E_PROTOCOL, bad_message())),
        }
        let mut f = tokio::fs::File::open(src).await?;
        let mut buf = vec![0u8; wire::CHUNK];
        let mut sent = 0u64;
        while sent < size {
            let n = f.read(&mut buf[..((size - sent).min(wire::CHUNK as u64) as usize)]).await?;
            if n == 0 {
                return Err(RError::new(proto::E_INTERNAL, "The file changed while it was sent."));
            }
            link.send(&Msg::FsData { data: buf[..n].to_vec() }).await.map_err(RError::offline)?;
            sent += n as u64;
        }
        link.send(&Msg::FsEnd).await.map_err(RError::offline)?;
        // The other computer copies the file to its place now: a second for each MiB more.
        match link.recv_within(Duration::from_secs(300 + (size >> 20))).await.map_err(RError::offline)? {
            Msg::FsOk { .. } => Ok(()),
            Msg::FsErr { code, text } => Err(RError::new(code, text)),
            _ => Err(RError::new(proto::E_PROTOCOL, bad_message())),
        }
    }

    async fn mkdir(&self, path: &str) -> Res<()> {
        let (s, p) = in_share(path)?;
        self.call(req(wire::FS_MKDIR, &s, &p, "", 0)).await.map(|_| ())
    }

    async fn remove(&self, path: &str, is_dir: bool) -> Res<()> {
        let (s, p) = in_share(path)?;
        self.call(req(wire::FS_REMOVE, &s, &p, "", is_dir as u64)).await.map(|_| ())
    }

    async fn rename(&self, from: &str, to: &str) -> Res<()> {
        let (s, p) = in_share(from)?;
        let (s2, p2) = in_share(to)?;
        if !s.eq_ignore_ascii_case(&s2) {
            return Err(RError::unsupported());
        }
        self.call(req(wire::FS_RENAME, &s, &p, &p2, 0)).await.map(|_| ())
    }

    async fn remove_tree(&self, path: &str) -> Option<Res<()>> {
        let (s, p) = match in_share(path) {
            Ok(x) => x,
            Err(e) => return Some(Err(e)),
        };
        // A session of its own: it can take long, and the tab lists other folders during that time.
        let mut link = match self.link().await {
            Ok(l) => l,
            Err(e) => return Some(Err(e)),
        };
        Some(exchange(&mut link, &req(wire::FS_REMOVE, &s, &p, "", 2)).await.map(|_| ()).map_err(|e| match e {
            Ex::Link(e) => RError::offline(e),
            Ex::Remote(e) => e,
        }))
    }
}

/// The location of peer://<device>/ in one runtime.
pub fn open(sh: Arc<Shared>, device: [u8; 16]) -> Loc {
    Arc::new(PeerFs::new(Box::new(move || Ok(sh.clone())), device))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn url_roots() {
        assert_eq!(url_inner("sftp://me@host/srv/a%20b"), "/srv/a b");
        assert_eq!(url_inner("sftp://me@host/"), "/");
        assert_eq!(url_inner("smb://server/share/docs"), "/docs");
        assert_eq!(url_inner("s3://minio:9000/bucket"), "/");
        assert_eq!(rebase("/srv", "/"), "/srv");
        assert_eq!(rebase("/srv", "/a"), "/srv/a");
        assert_eq!(rebase("/", "/a"), "/a");
    }

    #[test]
    fn paths() {
        assert_eq!(split("/"), None);
        assert_eq!(split("/Photos"), Some(("Photos".into(), "/".into())));
        assert_eq!(split("/Photos/a/b"), Some(("Photos".into(), "/a/b".into())));
        for ok in ["/", "/a", "/a/b c/ä.txt"] {
            assert!(good_path(ok), "{ok}");
        }
        for bad in ["", "a", "/a/../b", "/a/./b", "/a//b", "/a:b", "/a\\b", "/a/\u{1}"] {
            assert!(!good_path(bad), "{bad}");
        }
        for ok in ["/", "/a", "/a b/.git/nul.txt", "/a..b"] {
            assert!(windows_path(ok), "{ok}");
        }
        for bad in ["/...", "/a.", "/a /b", "/a/NUL", "/com1"] {
            assert!(!windows_path(bad), "{bad}");
        }
    }
}
