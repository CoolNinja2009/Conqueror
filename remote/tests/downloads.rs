//! Two windows of Conqueror and one list of downloads: each window has its own ConquerorRemote, but only one of them
//! runs the downloads (src/dl/share.rs). The test starts the real processes. This program is also their yt-dlp: it
//! writes a line to the file STUB_LOG at each start.

use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use conqueror_remote::dl::{FL_JUST_FINISHED, OP_PAUSE, ST_ACTIVE, ST_FINISHED, ST_PAUSED};
use conqueror_remote::proto::{self, DlEvent, Reply, Request};
use tokio::io::{AsyncReadExt, AsyncWriteExt};

/// The yt-dlp of the test: a download of 60 s, or of 1 s when the link has "short".
fn stub(log: &Path) {
    use std::io::Write;
    let url = std::env::args().next_back().unwrap_or_default();
    let mut f = std::fs::OpenOptions::new().create(true).append(true).open(log).unwrap();
    f.write_all(format!("{url}\n").as_bytes()).unwrap();
    let ticks = if url.contains("short") { 10 } else { 600 };
    for i in 0..ticks {
        if writeln!(std::io::stdout(), "CQP {i} {ticks} NA 10").is_err() {
            return;
        }
        std::thread::sleep(Duration::from_millis(100));
    }
}

/// One window: its process, the end of the pipe and the events that it got.
struct Window {
    child: tokio::process::Child,
    wr: tokio::sync::mpsc::UnboundedSender<Vec<u8>>,
    events: Arc<Mutex<Vec<DlEvent>>>,
    replies: Arc<Mutex<Vec<(u32, Reply)>>>,
    next: u32,
}

impl Window {
    async fn open(dir: &Path, log: &Path, n: u32) -> Window {
        let leaf = format!("ConquerorRemote-dltest-{}-{n}", std::process::id());
        #[cfg(windows)]
        let pipe = format!(r"\\.\pipe\{leaf}");
        #[cfg(unix)]
        let pipe = dir.join(leaf).to_string_lossy().into_owned();
        let me = std::env::current_exe().unwrap();
        let child = tokio::process::Command::new(env!("CARGO_BIN_EXE_ConquerorRemote"))
            .args(["--pipe", &pipe, "--parent", &std::process::id().to_string()])
            .env("CONQUEROR_DL_DIR", dir.join("list"))
            .env("CONQUEROR_STATE_DIR", dir)
            .env("CONQUEROR_YTDLP", &me)
            .env("CONQUEROR_ARIA2", dir.join("none"))
            .env("STUB_LOG", log)
            .kill_on_drop(true)
            .spawn()
            .unwrap();
        let end = Instant::now() + Duration::from_secs(20);
        let stream = loop {
            match conqueror_remote::win::connect_pipe(&pipe).await {
                Ok(s) => break s,
                Err(e) if Instant::now() > end => panic!("no pipe: {e}"),
                Err(_) => tokio::time::sleep(Duration::from_millis(50)).await,
            }
        };
        let (mut rd, mut w) = tokio::io::split(stream);
        let (wr, mut rx) = tokio::sync::mpsc::unbounded_channel::<Vec<u8>>();
        // The end of this task closes the write half; Window::close stops both, so the pipe closes.
        tokio::spawn(async move {
            while let Some(b) = rx.recv().await {
                w.write_all(&(b.len() as u32).to_le_bytes()).await.unwrap();
                w.write_all(&b).await.unwrap();
            }
        });
        let events = Arc::new(Mutex::new(Vec::new()));
        let replies = Arc::new(Mutex::new(Vec::new()));
        let (e2, r2) = (events.clone(), replies.clone());
        tokio::spawn(async move {
            loop {
                let mut n = [0u8; 4];
                if rd.read_exact(&mut n).await.is_err() {
                    return;
                }
                let mut b = vec![0u8; u32::from_le_bytes(n) as usize];
                if rd.read_exact(&mut b).await.is_err() {
                    return;
                }
                match proto::parse_reply(&b).unwrap() {
                    (_, Reply::DlEvent(e)) => e2.lock().unwrap().push(e),
                    r => r2.lock().unwrap().push(r),
                }
            }
        });
        let mut w = Window { child, wr, events, replies, next: 0 };
        w.call(Request::Hello { min: proto::VERSION, max: proto::VERSION, client: "test".into() }).await;
        // As the app: the settings, then the watch.
        w.settings().await;
        w.send(Request::DlWatch);
        w
    }

    fn send(&mut self, r: Request) -> u32 {
        self.next += 1;
        self.wr.send(proto::write_request(self.next, &r)).unwrap();
        self.next
    }

    async fn call(&mut self, r: Request) -> Reply {
        let id = self.send(r);
        let end = Instant::now() + Duration::from_secs(20);
        loop {
            if let Some((_, r)) = self.replies.lock().unwrap().iter().find(|r| r.0 == id) {
                return r.clone();
            }
            assert!(Instant::now() < end, "no reply");
            tokio::time::sleep(Duration::from_millis(20)).await;
        }
    }

    async fn settings(&mut self) {
        let r = self.call(Request::DlSet { down: 0, up: 0, active: 3, ffmpeg: String::new(), options: String::new() }).await;
        assert!(matches!(r, Reply::Ok), "{r:?}");
    }

    async fn add(&mut self, url: &str, folder: &Path) -> u32 {
        let r = self
            .call(Request::DlAdd {
                url: format!("ytdlp:{url}"),
                folder: folder.to_string_lossy().into_owned(),
                send_to: String::new(),
                flags: 0,
                start_at: 0,
                limit: 0,
                referrer: String::new(),
                options: String::new(),
            })
            .await;
        match r {
            Reply::NetStarted { id } => id,
            r => panic!("add: {r:?}"),
        }
    }

    /// Waits until the last event of a download has this state.
    async fn state(&self, id: u32, state: u8) {
        let end = Instant::now() + Duration::from_secs(20);
        while self.events.lock().unwrap().iter().rev().find(|e| e.id == id).map(|e| e.state) != Some(state) {
            assert!(Instant::now() < end, "download {id} did not get the state {state}");
            tokio::time::sleep(Duration::from_millis(50)).await;
        }
    }

    fn finished(&self, id: u32) -> usize {
        self.events.lock().unwrap().iter().filter(|e| e.id == id && e.flags & FL_JUST_FINISHED != 0).count()
    }
}

fn starts(log: &Path, url: &str) -> usize {
    std::fs::read_to_string(log).unwrap_or_default().lines().filter(|l| *l == url).count()
}

async fn run(dir: PathBuf) {
    let log = dir.join("starts.txt");
    let (list, other, short) = ("https://example.com/playlist?list=SS", "https://example.com/other", "https://example.com/short");

    let mut a = Window::open(&dir, &log, 1).await;
    let first = a.add(list, &dir).await;
    a.state(first, ST_ACTIVE).await;

    // A second window opens during the download: it shows the download and does not start it again.
    let mut b = Window::open(&dir, &log, 2).await;
    b.state(first, ST_ACTIVE).await;
    tokio::time::sleep(Duration::from_secs(4)).await;
    assert_eq!(starts(&log, list), 1, "a second window started the download again");

    // Both windows use the same list.
    let second = b.add(other, &dir).await;
    assert_ne!(first, second);
    a.state(second, ST_ACTIVE).await;
    let end = Instant::now() + Duration::from_secs(20);
    while starts(&log, other) < 1 {          // a pause before this line in the log would hide the start
        assert!(Instant::now() < end, "the second download did not start");
        tokio::time::sleep(Duration::from_millis(50)).await;
    }
    assert!(matches!(b.call(Request::DlCtrl { id: second, op: OP_PAUSE, value: 0 }).await, Reply::Ok));
    a.state(second, ST_PAUSED).await;
    b.state(second, ST_PAUSED).await;

    // One window alone runs the rules and the messages at the end of a download.
    let third = b.add(short, &dir).await;
    a.state(third, ST_FINISHED).await;
    b.state(third, ST_FINISHED).await;
    assert_eq!((a.finished(third), b.finished(third)), (1, 0));

    // The first window ends: the second one continues the downloads.
    a.child.kill().await.unwrap();
    let end = Instant::now() + Duration::from_secs(20);
    while starts(&log, list) < 2 {
        assert!(Instant::now() < end, "the second window did not continue the download");
        tokio::time::sleep(Duration::from_millis(100)).await;
    }
    b.settings().await;
    tokio::time::sleep(Duration::from_secs(3)).await;
    assert_eq!((starts(&log, list), starts(&log, other), starts(&log, short)), (2, 1, 1));
    b.state(first, ST_ACTIVE).await;
    let fourth = b.add(short, &dir).await;
    b.state(fourth, ST_FINISHED).await;
    assert_eq!(b.finished(fourth), 1);

    b.child.kill().await.unwrap();
}

fn main() {
    if let Some(log) = std::env::var_os("STUB_LOG") {
        return stub(Path::new(&log));
    }
    let dir = std::env::temp_dir().join(format!("cq-dl-{}", std::process::id()));
    #[cfg(unix)]
    std::os::unix::fs::DirBuilderExt::mode(&mut std::fs::DirBuilder::new(), 0o700).create(&dir).unwrap();
    #[cfg(windows)]
    std::fs::create_dir(&dir).unwrap();
    tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build().unwrap().block_on(run(dir.clone()));
    let _ = std::fs::remove_dir_all(&dir);
    println!("downloads: ok");
}
