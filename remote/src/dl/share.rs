//! One list of downloads for all windows. Each window of Conqueror has its own ConquerorRemote, and all of them use the
//! folder of `downloads.json`. Only one process runs the downloads: the owner, which holds a lock on the file `lock`.
//! The others send their download requests to the owner through a pipe, and give its replies to their window. The name
//! of the pipe is in the file `owner`.
//!
//! When the owner ends, the system removes its lock. The next process that has a request (each window that watches the
//! downloads has one) becomes the owner, reads the list and continues the downloads.
//!
//! The pipe has the frames of the protocol (docs/notes/remote-protocol.md): HELLO, then one download request. Only this
//! user can open it.

use std::fs::{File, TryLockError};
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::{Duration, Instant};

use tokio::io::{AsyncRead, AsyncWrite, AsyncWriteExt};
use tokio::sync::mpsc;
use tokio::task::{JoinHandle, JoinSet};

use super::{err, Dl};
use crate::proto::{self, Reply, Request};
use crate::server::read_frame;
use crate::win;

/// The start of the name of the pipe.
const LEAF: &str = "ConquerorDownloads-";
/// The longest wait of a request (not of a watch) for an owner that answers.
const FIND_OWNER: Duration = Duration::from_secs(10);
/// The wait after an owner that was killed: its yt-dlp and aria2 see that it is gone and stop.
const AFTER_CRASH: Duration = Duration::from_secs(2);

/// run_alone ends after this time without a new byte, for example with a torrent that nobody has.
const NO_DATA: Duration = Duration::from_secs(30 * 60);

/// What the owner holds.
struct Own {
    /// None: the folder has no locks (some network folders). Then the process works alone, as if it was the owner.
    _lock: Option<File>,
    /// Accepts the other processes. The end of the task ends its connections.
    clients: Option<JoinHandle<()>>,
}

pub struct Shared {
    dl: Arc<Dl>,
    dir: PathBuf,
    own: tokio::sync::Mutex<Option<Own>>,
}

/// How a request to the owner ended.
enum Sent {
    /// The replies are with the window.
    Done,
    /// The owner did not get the request.
    NoOwner,
    /// The owner got the request and ended before its last reply.
    Lost,
}

impl Shared {
    pub fn new(dir: PathBuf) -> Shared {
        Shared { dl: Dl::new(dir.clone()), dir, own: tokio::sync::Mutex::new(None) }
    }

    fn owner_file(&self) -> PathBuf {
        self.dir.join("owner")
    }

    /// True when this process runs the downloads. It becomes the owner when there is none.
    async fn owner(&self) -> bool {
        let mut own = self.own.lock().await;
        if own.is_some() {
            return true;
        }
        let _ = win::private_dir(&self.dir);
        let lock = match File::options().create(true).truncate(false).read(true).write(true).open(self.dir.join("lock")) {
            Ok(f) => match f.try_lock() {
                Ok(()) => Some(f),
                Err(TryLockError::WouldBlock) => return false,
                Err(TryLockError::Error(_)) => None,
            },
            Err(_) => None,
        };
        if lock.is_some() && self.owner_file().exists() {
            tokio::time::sleep(AFTER_CRASH).await;
        }
        let clients = lock.is_some().then(|| self.listen()).flatten();
        *own = Some(Own { _lock: lock, clients });
        true
    }

    /// Makes the pipe for the other processes and writes its name.
    fn listen(&self) -> Option<JoinHandle<()>> {
        let leaf = format!("{LEAF}{}-{}", std::process::id(), super::aria2::new_gid());
        let mut l = win::listen(&leaf, &self.dir).ok()?;
        let tmp = self.dir.join("owner.tmp");
        std::fs::write(&tmp, l.name()).and_then(|_| std::fs::rename(&tmp, self.owner_file())).ok()?;
        let dl = self.dl.clone();
        Some(tokio::spawn(async move {
            let mut clients = JoinSet::new();
            loop {
                match l.accept().await {
                    Ok(s) => {
                        clients.spawn(client(s, dl.clone()));
                    }
                    Err(_) => tokio::time::sleep(Duration::from_millis(200)).await,
                }
                while clients.try_join_next().is_some() {}
            }
        }))
    }

    /// Runs a download request here or in the process that runs the downloads.
    pub async fn request(&self, id: u32, req: Request, out: &mpsc::Sender<Vec<u8>>) {
        let watch = matches!(req, Request::DlWatch);
        // These can run two times without harm.
        let again = watch || matches!(req, Request::DlDetail { .. } | Request::DlSet { .. } | Request::DlOptions { .. });
        let end = Instant::now() + FIND_OWNER;
        loop {
            if self.owner().await {
                return self.dl.request(id, req, true, out).await;
            }
            match forward(&self.owner_file(), id, &req, out).await {
                Sent::Done => return,
                Sent::Lost if !again => {
                    let r = err(proto::E_INTERNAL, "The window that ran the downloads closed. Look at the list, then try again.");
                    let _ = out.send(proto::write_reply(id, &r)).await;
                    return;
                }
                _ if !watch && Instant::now() > end => {
                    let r = err(proto::E_INTERNAL, "Another window runs the downloads, and it doesn't answer.");
                    let _ = out.send(proto::write_reply(id, &r)).await;
                    return;
                }
                _ => tokio::time::sleep(Duration::from_millis(250)).await,
            }
        }
    }

    /// The last window closed, and the user wants the downloads to continue (`--downloads`). This process takes the list when
    /// the old owner gives it, and ends when there is no more work. A window that opens later talks to it.
    pub async fn run_alone(&self) {
        let end = Instant::now() + Duration::from_secs(60);
        while !self.owner().await {
            if Instant::now() > end {
                return; // another window has them
            }
            tokio::time::sleep(Duration::from_millis(250)).await;
        }
        let mut idle = 0;
        let mut last = (0, Instant::now());
        let quit = self.dir.join("quit");
        let _ = std::fs::remove_file(&quit);
        while idle < 5 && !quit.exists() {
            win::keep_awake(true);
            let (busy, bytes, waits) = self.dl.busy();
            if bytes != last.0 || waits {
                last = (bytes, Instant::now());
            }
            if last.1.elapsed() > NO_DATA {
                break;
            }
            idle = if busy { 0 } else { idle + 1 };
            tokio::time::sleep(Duration::from_secs(2)).await;
        }
        win::keep_awake(false);
        self.shutdown().await;
        let _ = std::fs::remove_file(&quit);
    }

    /// The app closed the pipe. The owner stops its downloads and saves the list before another process can have it.
    pub async fn shutdown(&self) {
        let own = self.own.lock().await.take();
        if let Some(c) = own.as_ref().and_then(|o| o.clients.as_ref()) {
            c.abort();
        }
        self.dl.shutdown().await;
        if own.as_ref().is_some_and(|o| o._lock.is_some()) {
            let _ = std::fs::remove_file(self.owner_file());
        }
        drop(own);
    }
}

/// Asks the process of run_alone to end, and waits until its list is free (15 s at most).
pub fn quit_alone(dir: &Path) {
    let Ok(f) = File::options().write(true).open(dir.join("lock")) else { return };
    let end = Instant::now() + Duration::from_secs(15);
    while matches!(f.try_lock(), Err(TryLockError::WouldBlock)) && Instant::now() < end {
        let _ = std::fs::write(dir.join("quit"), b"");
        std::thread::sleep(Duration::from_millis(200));
    }
    let _ = std::fs::remove_file(dir.join("quit"));
}

async fn write_frame<W: AsyncWrite + Unpin>(w: &mut W, body: &[u8]) -> std::io::Result<()> {
    let mut f = Vec::with_capacity(body.len() + 4);
    f.extend_from_slice(&(body.len() as u32).to_le_bytes());
    f.extend_from_slice(body);
    w.write_all(&f).await?;
    w.flush().await
}

/// Sends a request to the owner, and its replies to the window. The request keeps its ID.
async fn forward(owner: &Path, id: u32, req: &Request, out: &mpsc::Sender<Vec<u8>>) -> Sent {
    let Ok(name) = std::fs::read_to_string(owner) else { return Sent::NoOwner };
    if !win::good_listener(&name, LEAF) {
        return Sent::NoOwner;
    }
    let Ok(mut s) = win::connect_pipe(&name).await else { return Sent::NoOwner };
    let hello = Request::Hello { min: proto::VERSION, max: proto::VERSION, client: "ConquerorRemote".into() };
    if write_frame(&mut s, &proto::write_request(id, &hello)).await.is_err() {
        return Sent::NoOwner;
    }
    match tokio::time::timeout(Duration::from_secs(5), read_frame(&mut s)).await {
        Ok(Some(b)) if matches!(proto::parse_reply(&b), Ok((_, Reply::HelloOk { .. }))) => {}
        _ => return Sent::NoOwner,
    }
    if write_frame(&mut s, &proto::write_request(id, req)).await.is_err() {
        return Sent::Lost;
    }
    while let Some(b) = read_frame(&mut s).await {
        if out.send(b).await.is_err() || !matches!(req, Request::DlWatch) {
            return Sent::Done;
        }
    }
    Sent::Lost
}

/// The owner's side: one request of another process.
async fn client<S: AsyncRead + AsyncWrite + Send + 'static>(s: S, dl: Arc<Dl>) {
    let (mut rd, mut wr) = tokio::io::split(s);
    let Some(Ok((id, Request::Hello { min, max, .. }))) = read_frame(&mut rd).await.map(|b| proto::parse_request(&b)) else { return };
    if !(min..=max).contains(&proto::VERSION) {
        return;
    }
    let server = format!("ConquerorRemote {}", env!("CARGO_PKG_VERSION"));
    let hello = Reply::HelloOk { version: proto::VERSION, server, pid: std::process::id() };
    if write_frame(&mut wr, &proto::write_reply(id, &hello)).await.is_err() {
        return;
    }
    let Some(Ok((id, req))) = read_frame(&mut rd).await.map(|b| proto::parse_request(&b)) else { return };
    if !is_download(&req) {
        return;
    }
    let (out, mut rx) = mpsc::channel::<Vec<u8>>(16);
    let run = async move { dl.request(id, req, false, &out).await }; // `out` ends with the request
    let write = async {
        while let Some(b) = rx.recv().await {
            if write_frame(&mut wr, &b).await.is_err() {
                return;
            }
        }
    };
    let work = async { tokio::join!(run, write) };
    tokio::select! {
        _ = work => {
            // The other process reads the reply, then it closes the pipe. A pipe that closes here can lose the reply.
            let _ = tokio::time::timeout(Duration::from_secs(5), read_frame(&mut rd)).await;
        }
        _ = read_frame(&mut rd) => {} // the other process is gone, or its window stopped the watch
    }
}

pub fn is_download(r: &Request) -> bool {
    matches!(
        r,
        Request::DlAdd { .. }
            | Request::DlWatch
            | Request::DlCtrl { .. }
            | Request::DlDetail { .. }
            | Request::DlSet { .. }
            | Request::DlChoose { .. }
            | Request::DlOptions { .. }
    )
}
