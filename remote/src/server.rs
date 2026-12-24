//! The server loop: reads requests from the pipe, runs each one as a task, and writes the replies through one
//! writer task. Requests run at the same time; replies carry the request id. CANCEL stops a running request.

use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::{Arc, Mutex};

use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};
use tokio::sync::mpsc;

use crate::backend::{self, Loc, RError};
use crate::open::{self, OpenErr, Target};
use crate::proto::{self, Reply, Request};

struct Location {
    backend: Loc,
    key: String,
    offline: bool,
}

/// An upload that the app sends in chunks. The chunks go to a staging file; W_END gives the file to the backend.
struct Upload {
    file: PathBuf,
    size: u64,
}

pub struct Server {
    locs: Mutex<HashMap<u32, Arc<Location>>>,
    next_loc: AtomicU32,
    running: Mutex<HashMap<u32, tokio::task::AbortHandle>>,
    uploads: tokio::sync::Mutex<HashMap<(u32, String), Upload>>,
    out: mpsc::Sender<Vec<u8>>,
    test_root: Option<PathBuf>,
    net: Arc<crate::net::Net>,
    dl: Arc<crate::dl::Dl>,
    netboot: crate::netboot::Slot,
}

type Out = mpsc::Sender<Vec<u8>>;

async fn send(out: &Out, id: u32, r: Reply) {
    let _ = out.send(proto::write_reply(id, &r)).await;
}

fn error(e: RError) -> Reply {
    Reply::Error { code: e.code, message: e.message }
}

impl Server {
    fn loc(&self, id: u32) -> Result<Arc<Location>, RError> {
        self.locs
            .lock()
            .unwrap()
            .get(&id)
            .cloned()
            .ok_or_else(|| RError::new(proto::E_NO_LOCATION, "The location isn't open."))
    }

    async fn open(&self, url: &str) -> Reply {
        if let Some(rest) = url.strip_prefix("peer://") {
            let device = rest.split('/').next().unwrap_or("");
            return match self.net.peer_open(device) {
                Ok((backend, display)) => {
                    let loc = self.next_loc.fetch_add(1, Ordering::Relaxed);
                    let caps = backend.caps();
                    let key = format!("peer://{}", device.to_ascii_lowercase());
                    self.locs.lock().unwrap().insert(loc, Arc::new(Location { backend, key, offline: false }));
                    Reply::Opened { loc, caps, home: "/".into(), display }
                }
                Err(e) => error(e),
            };
        }
        let t = match Target::parse(url) {
            Ok(t) => t,
            Err(e) => return error(e),
        };
        match open::open(&t, self.test_root.as_ref()).await {
            Ok((backend, offline)) => {
                let loc = self.next_loc.fetch_add(1, Ordering::Relaxed);
                let caps = backend.caps();
                let home = backend.home();
                let display = backend.name().unwrap_or_else(|| t.display());
                self.locs.lock().unwrap().insert(loc, Arc::new(Location { backend, key: t.key(), offline }));
                Reply::Opened { loc, caps, home, display }
            }
            Err(OpenErr::Auth { user }) => Reply::AuthNeeded { user, display: t.display() },
            Err(OpenErr::HostKey { fingerprint, changed }) => Reply::HostKey { fingerprint, changed },
            Err(OpenErr::Fail(e)) => error(e),
        }
    }

    async fn list(&self, id: u32, loc: u32, path: &str) {
        let l = match self.loc(loc) {
            Ok(l) => l,
            Err(e) => return send(&self.out, id, error(e)).await,
        };
        let (entries, offline) = match l.backend.list(path).await {
            Ok(mut v) => {
                v.sort_by(|a, b| a.name.cmp(&b.name));
                open::cache_save(&l.key, path, &v);
                (v, false)
            }
            Err(e) if e.code == proto::E_OFFLINE || l.offline => match open::cache_load(&l.key, path) {
                Some(v) => (v, true),
                None => return send(&self.out, id, error(e)).await,
            },
            Err(e) => return send(&self.out, id, error(e)).await,
        };
        let mut chunks = entries.chunks(proto::PAGE).peekable();
        if chunks.peek().is_none() {
            return send(&self.out, id, Reply::Entries { entries: vec![], more: false, offline }).await;
        }
        while let Some(c) = chunks.next() {
            let more = chunks.peek().is_some();
            send(&self.out, id, Reply::Entries { entries: c.to_vec(), more, offline }).await;
        }
    }

    async fn read(&self, id: u32, loc: u32, path: &str, offset: u64, len: u64) -> Result<(), RError> {
        let l = self.loc(loc)?;
        let mut r = l.backend.open_read(path, offset).await?;
        let mut at = offset;
        let mut left = len;
        let mut buf = vec![0u8; proto::CHUNK];
        loop {
            let want = (left.min(proto::CHUNK as u64)) as usize;
            let mut n = 0;
            // Fill the chunk: fewer, larger frames.
            while n < want {
                let got = r.read(&mut buf[n..want]).await?;
                if got == 0 {
                    break;
                }
                n += got;
            }
            left -= n as u64;
            let eof = n < want || left == 0;
            send(&self.out, id, Reply::Data { offset: at, eof, data: buf[..n].to_vec() }).await;
            at += n as u64;
            if eof {
                return Ok(());
            }
        }
    }

    async fn write(&self, loc: u32, path: &str, offset: u64, flags: u8, data: &[u8]) -> Result<Reply, RError> {
        let l = self.loc(loc)?;
        if l.backend.caps() & proto::CAP_WRITE == 0 {
            return Err(RError::unsupported());
        }
        let key = (loc, path.to_string());
        let mut ups = self.uploads.lock().await;
        if flags & proto::W_BEGIN != 0 {
            if offset != 0 {
                return Err(RError::new(proto::E_PROTOCOL, "A new upload starts at offset 0."));
            }
            if let Some(old) = ups.remove(&key) {
                let _ = tokio::fs::remove_file(old.file).await;
            }
            let file = open::data_dir("staging").join(staging_name());
            tokio::fs::write(&file, b"").await?;
            ups.insert(key.clone(), Upload { file, size: 0 });
        }
        let up = ups.get_mut(&key).ok_or_else(|| RError::new(proto::E_PROTOCOL, "No upload for this file."))?;
        if offset != up.size {
            // The app resumes from the size in this reply.
            return Ok(Reply::Written { size: up.size });
        }
        let mut f = tokio::fs::OpenOptions::new().append(true).open(&up.file).await?;
        f.write_all(data).await?;
        f.flush().await?;
        up.size += data.len() as u64;
        if flags & proto::W_END == 0 {
            return Ok(Reply::Written { size: up.size });
        }
        let up = ups.remove(&key).expect("the upload is in the map");
        drop(ups);
        if let Err(e) = l.backend.put(path, &up.file, up.size).await {
            // The staged file stays: the app can send W_END again (an empty chunk at this size) when the
            // location is back. A new W_BEGIN or the end of the connection removes it.
            self.uploads.lock().await.insert(key, up);
            return Err(e);
        }
        let _ = tokio::fs::remove_file(&up.file).await;
        // The upload counts as done only when the location reports the full size.
        let e = l.backend.stat(path).await?;
        if e.size != up.size {
            return Err(RError::new(proto::E_INTERNAL, "The uploaded file does not have the expected size."));
        }
        Ok(Reply::Written { size: up.size })
    }

    async fn run(self: Arc<Self>, id: u32, req: Request) {
        let out = self.out.clone();
        let reply = match req {
            Request::Open { url } => self.open(&url).await,
            Request::Close { loc } => {
                self.locs.lock().unwrap().remove(&loc);
                Reply::Ok
            }
            Request::List { loc, path } => return self.list(id, loc, &path).await,
            Request::Stat { loc, path } => match self.loc(loc) {
                Ok(l) => l.backend.stat(&path).await.map(Reply::StatOk).unwrap_or_else(error),
                Err(e) => error(e),
            },
            Request::Read { loc, path, offset, len } => match self.read(id, loc, &path, offset, len).await {
                Ok(()) => return,
                Err(e) => error(e),
            },
            Request::Write { loc, path, offset, flags, data } => {
                self.write(loc, &path, offset, flags, &data).await.unwrap_or_else(error)
            }
            Request::Mkdir { loc, path } => match self.loc(loc) {
                Ok(l) => l.backend.mkdir(&path).await.map(|_| Reply::Ok).unwrap_or_else(error),
                Err(e) => error(e),
            },
            Request::Delete { loc, path, recursive } => match self.loc(loc) {
                Ok(l) => backend::delete(l.backend.as_ref(), &path, recursive).await.map(|_| Reply::Ok).unwrap_or_else(error),
                Err(e) => error(e),
            },
            Request::Rename { loc, from, to } => match self.loc(loc) {
                Ok(l) => l.backend.rename(&from, &to).await.map(|_| Reply::Ok).unwrap_or_else(error),
                Err(e) => error(e),
            },
            Request::SetCredential { url, user, secret, save } => {
                // The credential is saved in either case: OPEN reads it from Credential Manager. Without save,
                // the app sends FORGET_CREDENTIAL when the location has connected.
                let _ = save;
                match Target::parse(&url) {
                    Ok(t) => open::save_credential(&t, &user, &secret)
                        .map(|_| Reply::Ok)
                        .unwrap_or_else(|e| error(e.into())),
                    Err(e) => error(e),
                }
            }
            Request::ForgetCredential { url } => match Target::parse(&url) {
                Ok(t) => open::forget_credential(&t).map(|_| Reply::Ok).unwrap_or_else(|e| error(e.into())),
                Err(e) => error(e),
            },
            Request::TrustHostKey { url, fingerprint } => match Target::parse(&url) {
                Ok(t) => open::trust_key(&t, &fingerprint).map(|_| Reply::Ok).unwrap_or_else(error),
                Err(e) => error(e),
            },
            Request::Devices => Reply::NetText { text: crate::open::devices().await },
            Request::Netboot { op, a, b, c } => match crate::netboot::request(&self.netboot, op, &a, &b, &c).await {
                Ok(text) => Reply::NetText { text },
                Err(e) => error(RError::new(proto::E_INVALID, e)),
            },
            Request::NetStatus => self.net.status().await,
            Request::NetSetup { user, password, visibility, private_only, hello } => {
                self.net.setup(user, password, visibility, private_only, hello).await
            }
            Request::NetUnlock { password } => self.net.unlock(password).await,
            Request::NetLock => self.net.lock().await,
            Request::NetConfirm { password } => self.net.confirm(password).await,
            Request::NetSet { visibility, private_only, hello } => self.net.set(visibility, private_only, hello).await,
            Request::NetRecovery { path } => self.net.recovery(path).await,
            Request::NetRestore { path, code, password } => self.net.restore(path, code, password).await,
            Request::NetReset => self.net.reset().await,
            Request::NetWatch => {
                self.net.watch(id, &out).await;
                return;
            }
            Request::NetPair { device } => self.net.pair(device).await,
            Request::NetPairAnswer { id: n, ok } => self.net.pair_answer(n, ok).await,
            Request::NetSend { device, paths } => self.net.send(device, paths).await,
            Request::NetOfferAnswer { id: n, ok } => self.net.offer_answer(n, ok).await,
            Request::NetForget { device } => self.net.forget(device).await,
            Request::NetTransferCancel { id: n } => self.net.transfer_cancel(n).await,
            Request::NetShares => self.net.shares().await,
            Request::NetShareSet { name, root } => self.net.share_set(name, root).await,
            Request::NetShareAllow { share, who, name, perm } => self.net.share_allow(share, who, name, perm).await,
            Request::NetGuestCode { share, perm } => self.net.guest_code(share, perm).await,
            Request::NetGuestJoin { device, code } => self.net.guest_join(device, code).await,
            Request::NetSyncSet { device, opts, allow } => self.net.sync_set(device, opts, allow).await,
            Request::NetProgressPut { key, pos, dur, at } => self.net.progress_put(key, pos, dur, at).await,
            Request::NetCommand { device, line } => self.net.command(device, line).await,
            Request::NetNotice { text } => self.net.notice(text).await,
            Request::NetStream { device, path } => self.net.stream(device, path).await,
            Request::NetAddAddress { address } => self.net.add_address(address).await,
            Request::NetLocalSend { on } => self.net.localsend(on).await,
            Request::DlAdd { url, folder, send_to, flags, start_at, limit, referrer } => {
                self.dl.add(url, folder, send_to, flags, start_at, limit, referrer).await
            }
            Request::DlWatch => {
                self.dl.watch(id, &out).await;
                return;
            }
            Request::DlCtrl { id: n, op, value } => self.dl.ctrl(n, op, value).await,
            Request::DlDetail { id: n, what } => self.dl.detail(n, what).await,
            Request::DlSet { down, up, active, ffmpeg } => self.dl.set(down, up, active, ffmpeg).await,
            Request::DlChoose { id: n, urls } => self.dl.choose(n, urls).await,
            Request::Hello { .. } | Request::Ping | Request::Cancel { .. } => Reply::Ok,
        };
        send(&out, id, reply).await;
    }
}

/// A staging file name: unique in this process (not a secret).
fn staging_name() -> String {
    static NEXT: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    format!("{}-{}.part", std::process::id(), NEXT.fetch_add(1, Ordering::Relaxed))
}

/// Reads one frame body; None at the end of the pipe or for a frame with a bad length.
async fn read_frame<R: AsyncRead + Unpin>(r: &mut R) -> Option<Vec<u8>> {
    let mut len = [0u8; 4];
    r.read_exact(&mut len).await.ok()?;
    let n = u32::from_le_bytes(len) as usize;
    if !(6..=proto::MAX_FRAME).contains(&n) {
        return None;
    }
    let mut body = vec![0u8; n];
    r.read_exact(&mut body).await.ok()?;
    Some(body)
}

/// Serves one connection until the app closes the pipe or breaks the protocol.
pub async fn serve<S: AsyncRead + AsyncWrite + Send + 'static>(stream: S, test_root: Option<PathBuf>) {
    let (mut rd, mut wr) = tokio::io::split(stream);
    let (out, mut rx) = mpsc::channel::<Vec<u8>>(16);
    let writer = tokio::spawn(async move {
        while let Some(body) = rx.recv().await {
            let mut frame = Vec::with_capacity(body.len() + 4);
            frame.extend_from_slice(&(body.len() as u32).to_le_bytes());
            frame.extend_from_slice(&body);
            if wr.write_all(&frame).await.is_err() || wr.flush().await.is_err() {
                break;
            }
        }
    });

    // The first request must be HELLO with a version range that includes ours.
    let Some(body) = read_frame(&mut rd).await else { return };
    match proto::parse_request(&body) {
        Ok((id, Request::Hello { min, max, .. })) if min <= proto::VERSION && proto::VERSION <= max => {
            let server = format!("ConquerorRemote {}", env!("CARGO_PKG_VERSION"));
            send(&out, id, Reply::HelloOk { version: proto::VERSION, server, pid: std::process::id() }).await;
        }
        Ok((id, _)) => {
            send(&out, id, error(RError::new(proto::E_PROTOCOL, "This version of the protocol is not supported."))).await;
            drop(out);
            let _ = writer.await;
            return;
        }
        Err(_) => return,
    }

    let srv = Arc::new(Server {
        locs: Mutex::new(HashMap::new()),
        next_loc: AtomicU32::new(1),
        running: Mutex::new(HashMap::new()),
        uploads: tokio::sync::Mutex::new(HashMap::new()),
        out: out.clone(),
        test_root,
        net: Arc::new(crate::net::Net::new(crate::net::default_dir())),
        dl: crate::dl::Dl::new(crate::dl::default_dir()),
        netboot: Default::default(),
    });

    while let Some(body) = read_frame(&mut rd).await {
        let (id, req) = match proto::parse_request(&body) {
            Ok(x) => x,
            Err(_) => {
                let id = proto::header(&body).map(|h| h.1).unwrap_or(0);
                send(&out, id, error(RError::new(proto::E_PROTOCOL, "The message is not valid."))).await;
                continue;
            }
        };
        if let Some(bad) = path_of(&req).filter(|p| !proto::check_path(p)) {
            send(&out, id, error(RError::new(proto::E_PROTOCOL, format!("The path is not valid: {bad}")))).await;
            continue;
        }
        let at_root = match &req {
            Request::Delete { path, .. } => path == "/",
            Request::Rename { from, to, .. } => from == "/" || to == "/",
            _ => false,
        };
        if at_root {
            send(&out, id, error(RError::new(proto::E_DENIED, "The root of a location can not be deleted or renamed."))).await;
            continue;
        }
        match req {
            Request::Ping => send(&out, id, Reply::Ok).await,
            Request::Cancel { target } => {
                if let Some(h) = srv.running.lock().unwrap().remove(&target) {
                    h.abort();
                    send(&out, target, error(RError::new(proto::E_CANCELLED, "Canceled."))).await;
                }
                send(&out, id, Reply::Ok).await;
            }
            req => {
                let s = srv.clone();
                let task = tokio::spawn(async move {
                    s.clone().run(id, req).await;
                    s.running.lock().unwrap().remove(&id);
                });
                // A task that ended already has removed nothing; remove its handle again after the insert.
                srv.running.lock().unwrap().insert(id, task.abort_handle());
                if task.is_finished() {
                    srv.running.lock().unwrap().remove(&id);
                }
            }
        }
    }
    // The app closed the pipe: stop the running requests and the writer, and remove the staged uploads.
    for (_, h) in srv.running.lock().unwrap().drain() {
        h.abort();
    }
    for (_, up) in srv.uploads.lock().await.drain() {
        let _ = tokio::fs::remove_file(up.file).await;
    }
    // The start over the network ends with the app.
    if let Some(n) = srv.netboot.lock().await.take() {
        n.stop().await;
    }
    // The downloads stop and their list is saved; they continue at the next start.
    srv.dl.shutdown().await;
    drop(srv);
    drop(out);
    let _ = writer.await;
}

/// Every path in a request, so the loop checks them all before a backend sees them.
fn path_of(r: &Request) -> Option<&str> {
    match r {
        Request::List { path, .. }
        | Request::Stat { path, .. }
        | Request::Read { path, .. }
        | Request::Write { path, .. }
        | Request::Mkdir { path, .. }
        | Request::Delete { path, .. } => Some(path),
        Request::Rename { from, to, .. } => [from.as_str(), to.as_str()].into_iter().find(|p| !proto::check_path(p)).or(Some(from)),
        _ => None,
    }
}
