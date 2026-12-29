//! Downloads with the real aria2 (it does nothing when aria2 is not on this computer). All data comes from this program:
//! a web server on 127.0.0.1, which is also the tracker, and an aria2 that seeds a private torrent. No internet.

use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use conqueror_remote::dl::{tools, Dl, OP_PAUSE, OP_RESUME, ST_ACTIVE, ST_FAILED, ST_FINISHED, ST_PAUSED, ST_SEEDING};
use conqueror_remote::proto::{self, DlEvent, Reply};
use tokio::io::{AsyncReadExt, AsyncWriteExt};

const PIECE: usize = 16384;

fn data(len: usize) -> Vec<u8> {
    (0..len).map(|i| (i * 31 + i / 251) as u8).collect()
}

/// The web server: /slow/<n> is 2 MB in about 2 s (only the odd ones can continue: Range), /m.meta4 has two files, /announce is the tracker.
async fn serve(l: tokio::net::TcpListener, seed_port: u16) {
    let port = l.local_addr().unwrap().port();
    loop {
        let (mut s, _) = l.accept().await.unwrap();
        tokio::spawn(async move {
            let mut head = Vec::new();
            let mut b = [0u8; 2048];
            while !head.windows(4).any(|w| w == b"\r\n\r\n") {
                match s.read(&mut b).await {
                    Ok(n) if n > 0 => head.extend_from_slice(&b[..n]),
                    _ => return,
                }
            }
            let text = String::from_utf8_lossy(&head).into_owned();
            let path = text.split(' ').nth(1).unwrap_or("").to_owned();
            let slow = path.starts_with("/slow/");
            let (kind, body) = if path.starts_with("/announce") {
                let mut v = b"d8:intervali60e5:peers6:".to_vec();
                v.extend_from_slice(&[127, 0, 0, 1]);
                v.extend_from_slice(&seed_port.to_be_bytes());
                v.push(b'e');
                ("text/plain", v)
            } else if path == "/m.meta4" {
                let f = |n: &str| format!("<file name=\"{n}\"><size>50000</size><url>http://127.0.0.1:{port}/part/{n}</url></file>");
                let x = format!("<?xml version=\"1.0\"?><metalink xmlns=\"urn:ietf:params:xml:ns:metalink\">{}{}</metalink>", f("one.bin"), f("two.bin"));
                ("application/metalink4+xml", x.into_bytes())
            } else if slow {
                ("application/octet-stream", data(2 << 20))
            } else {
                ("application/octet-stream", data(50_000))
            };
            let all = body.len();
            let range = text.lines().find_map(|l| l.to_ascii_lowercase().strip_prefix("range: bytes=").map(str::to_owned));
            let (mut code, mut more, mut body) = ("200 OK", String::new(), body);
            if let Some(r) = range.filter(|_| slow && path.trim_end_matches(".bin").ends_with(['1', '3'])) {
                let (a, b) = r.split_once('-').unwrap();
                let a: usize = a.parse().unwrap();
                let b = b.trim().parse().map_or(all, |b: usize| b + 1).min(all);
                code = "206 Partial Content";
                more = format!("Content-Range: bytes {a}-{}/{all}\r\n", b - 1);
                body = body[a..b].to_vec();
            }
            let h = format!("HTTP/1.1 {code}\r\nContent-Type: {kind}\r\n{more}Content-Length: {}\r\nConnection: close\r\n\r\n", body.len());
            if s.write_all(h.as_bytes()).await.is_ok() {
                for c in body.chunks(64 << 10) {
                    if s.write_all(c).await.is_err() {
                        break;
                    }
                    if slow {
                        tokio::time::sleep(Duration::from_millis(60)).await;
                    }
                }
            }
            let _ = s.shutdown().await;
        });
    }
}

fn torrent(port: u16, body: &[u8]) -> Vec<u8> {
    let mut pieces = Vec::new();
    for p in body.chunks(PIECE) {
        pieces.extend_from_slice(ring::digest::digest(&ring::digest::SHA1_FOR_LEGACY_USE_ONLY, p).as_ref());
    }
    let url = format!("http://127.0.0.1:{port}/announce");
    let mut v = format!("d8:announce{}:{url}4:infod6:lengthi{}e4:name8:seed.bin12:piece lengthi{PIECE}e6:pieces{}:", url.len(), body.len(), pieces.len()).into_bytes();
    v.extend_from_slice(&pieces);
    v.extend_from_slice(b"7:privatei1eee");
    v
}

struct Watch(Arc<Mutex<Vec<DlEvent>>>);

impl Watch {
    fn last(&self, id: u32) -> Option<DlEvent> {
        self.0.lock().unwrap().iter().rev().find(|e| e.id == id).cloned()
    }
    async fn state(&self, id: u32, state: u8) -> DlEvent {
        let end = Instant::now() + Duration::from_secs(40);
        loop {
            let e = self.last(id);
            if let Some(e) = e.clone().filter(|e| e.state == state) {
                return e;
            }
            assert!(Instant::now() < end && !e.as_ref().is_some_and(|e| e.state == ST_FAILED), "{id} did not get the state {state}: {e:?}");
            tokio::time::sleep(Duration::from_millis(50)).await;
        }
    }
}

async fn add(dl: &Arc<Dl>, url: String, folder: &Path) -> u32 {
    match dl.add(url, folder.to_string_lossy().into_owned(), String::new(), 0, 0, 0, String::new()).await {
        Reply::NetStarted { id } => id,
        r => panic!("{r:?}"),
    }
}

async fn run(dir: PathBuf, aria2: PathBuf) {
    let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let port = l.local_addr().unwrap().port();
    let seed_port = std::net::TcpListener::bind("127.0.0.1:0").unwrap().local_addr().unwrap().port();
    tokio::spawn(serve(l, seed_port));

    // The seeder has the file.
    let (seed, out) = (dir.join("seed"), dir.join("out"));
    std::fs::create_dir_all(&seed).unwrap();
    std::fs::create_dir_all(&out).unwrap();
    let body = data(300_000);
    std::fs::write(seed.join("seed.bin"), &body).unwrap();
    let tor = dir.join("t.torrent");
    std::fs::write(&tor, torrent(port, &body)).unwrap();
    let _seeder = tokio::process::Command::new(&aria2)
        .args(["--no-conf", "--check-integrity=true", "--seed-ratio=0.0", "--enable-dht=false", "--quiet=true"])
        .arg(format!("--listen-port={seed_port}"))
        .arg(format!("--dir={}", seed.display()))
        .arg(&tor)
        .kill_on_drop(true)
        .stdout(std::process::Stdio::null())
        .spawn()
        .unwrap();

    let dl = Dl::new(dir.join("list"));
    dl.set(0, 0, 2, String::new()).await;
    let (tx, mut rx) = tokio::sync::mpsc::channel(256);
    let w = Watch(Arc::new(Mutex::new(Vec::new())));
    let (d2, ev) = (dl.clone(), w.0.clone());
    tokio::spawn(async move { d2.watch(1, true, &tx).await });
    tokio::spawn(async move {
        while let Some(b) = rx.recv().await {
            if let Ok((_, Reply::DlEvent(e))) = proto::parse_reply(&b) {
                ev.lock().unwrap().push(e);
            }
        }
    });

    // Four files and two places: never more than two run. Each new watch starts with the whole list at one moment.
    let most = Arc::new(AtomicUsize::new(0));
    let (d3, m3) = (dl.clone(), most.clone());
    let counter = tokio::spawn(async move {
        loop {
            let (tx, mut rx) = tokio::sync::mpsc::channel(64);
            let d = d3.clone();
            let t = tokio::spawn(async move { d.watch(1, false, &tx).await });
            let mut seen = std::collections::HashMap::new();   // the first event of each download is the list
            while let Ok(Some(b)) = tokio::time::timeout(Duration::from_millis(30), rx.recv()).await {
                if let Ok((_, Reply::DlEvent(e))) = proto::parse_reply(&b) {
                    seen.entry(e.id).or_insert(e.id != 0 && e.state == ST_ACTIVE);
                }
            }
            t.abort();
            m3.fetch_max(seen.values().filter(|v| **v).count(), Ordering::SeqCst);
        }
    });
    let mut ids = Vec::new();
    for i in 0..4 {
        ids.push(add(&dl, format!("http://127.0.0.1:{port}/slow/{i}.bin"), &out).await);
    }
    w.state(ids[0], ST_ACTIVE).await;
    w.state(ids[1], ST_ACTIVE).await;
    tokio::time::sleep(Duration::from_millis(700)).await;
    for id in &ids[..2] {
        dl.ctrl(*id, OP_PAUSE, 0).await;
    }
    for id in &ids[..2] {
        w.state(*id, ST_PAUSED).await;
        dl.ctrl(*id, OP_RESUME, 0).await;
    }
    for id in &ids {
        let e = w.state(*id, ST_FINISHED).await;
        assert!(std::fs::read(&e.path).unwrap() == data(2 << 20), "{} has wrong bytes", e.path);
    }
    counter.abort();
    assert!((1..=2).contains(&most.load(Ordering::SeqCst)), "{} files at the same time", most.load(Ordering::SeqCst));
    println!("queue: ok");

    // A Metalink with two files is one row with both.
    let m = add(&dl, format!("http://127.0.0.1:{port}/m.meta4"), &out).await;
    let e = w.state(m, ST_FINISHED).await;
    assert_eq!(e.total, 100_000, "{e:?}");
    assert!(out.join("one.bin").is_file() && out.join("two.bin").is_file());
    println!("metalink: ok");

    // A torrent: download, seed, pause the seed, resume it.
    let t = add(&dl, tor.to_string_lossy().into_owned(), &out).await;
    w.state(t, ST_SEEDING).await;
    assert_eq!(std::fs::read(out.join("seed.bin")).unwrap(), body);
    dl.ctrl(t, OP_PAUSE, 0).await;
    w.state(t, ST_PAUSED).await;
    tokio::time::sleep(Duration::from_secs(3)).await;
    assert_eq!(w.last(t).unwrap().state, ST_PAUSED, "the seed did not stay paused");
    dl.ctrl(t, OP_RESUME, 0).await;
    w.state(t, ST_SEEDING).await;
    println!("torrent: ok");
    dl.shutdown().await;
}

fn main() {
    let Some(aria2) = tools::find("aria2c", "CONQUEROR_ARIA2") else {
        println!("downloads_live: aria2 is not on this computer");
        return;
    };
    let dir = std::env::temp_dir().join(format!("cq-dl-live-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    tokio::runtime::Builder::new_multi_thread().worker_threads(4).enable_all().build().unwrap().block_on(run(dir.clone(), aria2));
    let _ = std::fs::remove_dir_all(&dir);
    println!("downloads_live: ok");
}
