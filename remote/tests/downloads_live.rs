//! Downloads with the real aria2 (it does nothing when aria2 is not on this computer). All data comes from this program:
//! a web server on 127.0.0.1, which is also the tracker, and an aria2 that seeds a private torrent. No internet.

use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use conqueror_remote::dl::{
    tools, Dl, FL_PICK, OP_PAUSE, OP_REMOVE_FILES, OP_RESUME, OP_STOP_SEEDING, ST_ACTIVE, ST_FAILED, ST_FINISHED, ST_PAUSED, ST_REMOVED,
    ST_SCHEDULED, ST_SEEDING, WHAT_FILES,
};
use conqueror_remote::proto::{self, DlEvent, Reply};
use tokio::io::{AsyncReadExt, AsyncWriteExt};

const PIECE: usize = 16384;

fn data(len: usize) -> Vec<u8> {
    (0..len).map(|i| (i * 31 + i / 251) as u8).collect()
}

/// The web server: /slow/<n> is 2 MB in about 2 s (only the odd ones can continue: Range), /m.meta4 has two files, /announce is the tracker,
/// /busy answers 503 the first time, and /auth needs me:pw and the cookie k=v.
async fn serve(l: tokio::net::TcpListener, seed_port: u16) {
    let busy = Arc::new(AtomicUsize::new(0));
    let port = l.local_addr().unwrap().port();
    loop {
        let (mut s, _) = l.accept().await.unwrap();
        let busy = busy.clone();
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
            if path == "/busy" && busy.fetch_add(1, Ordering::SeqCst) == 0 {
                code = "503 Service Unavailable";
            }
            let low = text.to_ascii_lowercase();
            if path == "/auth" && !(low.contains("authorization: basic bwu6chc=") && low.contains("cookie: k=v")) {
                code = "401 Unauthorized";
                more = "WWW-Authenticate: Basic realm=\"x\"\r\n".into();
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

/// A torrent with the file seed.bin, or with the folder `set` and two halves of the data.
fn torrent(port: u16, body: &[u8], two: bool) -> Vec<u8> {
    let mut pieces = Vec::new();
    for p in body.chunks(PIECE) {
        pieces.extend_from_slice(ring::digest::digest(&ring::digest::SHA1_FOR_LEGACY_USE_ONLY, p).as_ref());
    }
    let url = format!("http://127.0.0.1:{port}/announce");
    let what = if two {
        let half = body.len() / 2;
        format!("5:filesld6:lengthi{half}e4:pathl5:a.bineed6:lengthi{}e4:pathl5:b.bineee4:name3:set", body.len() - half)
    } else {
        format!("6:lengthi{}e4:name8:seed.bin", body.len())
    };
    let mut v = format!("d8:announce{}:{url}4:infod{what}12:piece lengthi{PIECE}e6:pieces{}:", url.len(), pieces.len()).into_bytes();
    v.extend_from_slice(&pieces);
    v.extend_from_slice(b"7:privatei1eee");
    v
}

struct Watch(Arc<Mutex<Vec<DlEvent>>>);

impl Watch {
    fn last(&self, id: u32) -> Option<DlEvent> {
        self.0.lock().unwrap().iter().rev().find(|e| e.id == id).cloned()
    }
    async fn failed(&self, id: u32) -> String {
        let end = Instant::now() + Duration::from_secs(60);
        while Instant::now() < end {
            if let Some(e) = self.last(id).filter(|e| e.state == ST_FAILED) {
                return e.error;
            }
            tokio::time::sleep(Duration::from_millis(50)).await;
        }
        panic!("{id} did not fail: {:?}", self.last(id));
    }
    async fn state(&self, id: u32, state: u8) -> DlEvent {
        let end = Instant::now() + Duration::from_secs(120);
        loop {
            let e = self.last(id);
            // The path of a finished download comes some milliseconds after its state.
            if let Some(e) = e.clone().filter(|e| e.state == state && (state != ST_FINISHED || !e.path.is_empty())) {
                return e;
            }
            assert!(Instant::now() < end && !e.as_ref().is_some_and(|e| e.state == ST_FAILED), "{id} did not get the state {state}: {e:?}");
            tokio::time::sleep(Duration::from_millis(50)).await;
        }
    }
}

async fn add(dl: &Arc<Dl>, url: String, folder: &Path) -> u32 {
    add_with(dl, url, folder, "").await
}

async fn add_with(dl: &Arc<Dl>, url: String, folder: &Path, options: &str) -> u32 {
    match dl.add(url, folder.to_string_lossy().into_owned(), String::new(), 0, 0, 0, String::new(), options).await {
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
    std::fs::write(&tor, torrent(port, &body, false)).unwrap();
    let tor2 = dir.join("two.torrent");
    std::fs::write(&tor2, torrent(port, &body, true)).unwrap();
    let _seeder = tokio::process::Command::new(&aria2)
        .args(["--no-conf", "--check-integrity=true", "--seed-ratio=0.0", "--enable-dht=false", "--quiet=true"])
        .arg(format!("--listen-port={seed_port}"))
        .arg(format!("--dir={}", seed.display()))
        .arg(&tor)
        .kill_on_drop(true)
        .stdout(std::process::Stdio::null())
        .spawn()
        .unwrap();

    let dl = Dl::new(dir.join("downloads"));
    dl.set(0, 0, 2, String::new(), "").await;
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

    // Pause after the first complete piece, on a server that can not continue a file.
    let id = add(&dl, format!("http://127.0.0.1:{port}/slow/6.bin"), &out).await;
    w.state(id, ST_ACTIVE).await;
    let end = Instant::now() + Duration::from_secs(20);
    while w.last(id).unwrap().done < 1 << 20 {
        assert!(Instant::now() < end, "{:?}", w.last(id));
        tokio::time::sleep(Duration::from_millis(20)).await;
    }
    dl.ctrl(id, OP_PAUSE, 0).await;
    w.state(id, ST_PAUSED).await;
    dl.ctrl(id, OP_RESUME, 0).await;
    let e = w.state(id, ST_FINISHED).await;
    assert!(std::fs::read(&e.path).unwrap() == data(2 << 20), "{} has wrong bytes", e.path);
    println!("resume from the start: ok");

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
    dl.ctrl(t, OP_STOP_SEEDING, 0).await;
    w.state(t, ST_FINISHED).await;
    println!("torrent: ok");

    // The user selects one file of a torrent.
    let k = add_with(&dl, tor2.to_string_lossy().into_owned(), &out, "pick=1").await;
    let e = w.state(k, ST_PAUSED).await;
    let end = Instant::now() + Duration::from_secs(10);
    while w.last(k).unwrap().flags & FL_PICK == 0 {
        assert!(Instant::now() < end, "no selection: {e:?}");
        tokio::time::sleep(Duration::from_millis(50)).await;
    }
    match dl.detail(k, WHAT_FILES).await {
        Reply::NetText { text } => assert_eq!(text.lines().count(), 2, "{text}"),
        r => panic!("{r:?}"),
    }
    assert!(matches!(dl.options(k, "files=2").await, Reply::Ok));
    let end = Instant::now() + Duration::from_secs(20);
    while w.last(k).unwrap().state != ST_ACTIVE {
        assert!(Instant::now() < end, "it did not start: {:?}", w.last(k));
        tokio::time::sleep(Duration::from_millis(50)).await;
    }
    let e = w.last(k).unwrap();
    // aria2 counts whole pieces.
    assert!((150_000..150_000 + 2 * PIECE as u64).contains(&e.total) && e.flags & FL_PICK == 0, "{e:?}");
    dl.ctrl(k, 3, 0).await;   // remove: nobody has it
    println!("torrent files: ok");

    // A name, a checksum, a sign-in, and a server that is busy one time.
    let hash = |v: &[u8]| ring::digest::digest(&ring::digest::SHA256, v).as_ref().iter().map(|b| format!("{b:02x}")).collect::<String>();
    let url = |p: &str| format!("http://127.0.0.1:{port}{p}");
    let good = add_with(&dl, url("/part/x"), &out, &format!("name=my file.bin\nhash={}", hash(&data(50_000)))).await;
    let bad = add_with(&dl, url("/part/y"), &out, &format!("hash={}", hash(b"other"))).await;
    let no = add_with(&dl, url("/auth"), &out, "").await;
    let yes = add_with(&dl, url("/auth"), &out, "name=auth.bin\nuser=me\npass=pw\ncookie=k=v").await;
    let busy = add(&dl, url("/busy"), &out).await;
    assert_eq!(w.state(good, ST_FINISHED).await.path, out.join("my file.bin").to_string_lossy());
    assert!(w.failed(bad).await.contains("checksum"));
    assert!(w.failed(no).await.contains("password"));
    w.state(yes, ST_FINISHED).await;
    assert!(!std::fs::read_to_string(dir.join("downloads").join("downloads.json")).unwrap().contains("pass="));
    let e = w.state(busy, ST_SCHEDULED).await;
    assert!(e.error.contains("busy"), "{e:?}");
    w.state(busy, ST_FINISHED).await;
    println!("options and retry: ok");

    // Remove with the partial files. A file of the user with the same name stays.
    std::fs::write(out.join("9.bin"), b"mine").unwrap();
    let r = add(&dl, url("/slow/9.bin"), &out).await;
    w.state(r, ST_ACTIVE).await;
    tokio::time::sleep(Duration::from_millis(1200)).await;
    assert!(matches!(dl.add(url("/slow/9.bin"), out.to_string_lossy().into_owned(), String::new(), 0, 0, 0, String::new(), "").await, Reply::Error { .. }));
    let names = || std::fs::read_dir(&out).unwrap().map(|e| e.unwrap().file_name().into_string().unwrap()).filter(|n| n.starts_with("9.")).collect::<Vec<_>>();
    assert!(names().len() > 1, "{:?}", names());
    dl.ctrl(r, OP_REMOVE_FILES, 0).await;
    w.state(r, ST_REMOVED).await;
    assert_eq!(names(), ["9.bin"]);
    assert_eq!(std::fs::read(out.join("9.bin")).unwrap(), b"mine");
    println!("remove: ok");

    let seeds = dir.join("seeds");
    std::fs::create_dir_all(&seeds).unwrap();
    // The app closes in the middle of a download: a process without a window finishes it, and then it ends.
    let r = add(&dl, url("/slow/11.bin"), &out).await;
    dl.ctrl(r, conqueror_remote::dl::OP_LIMIT, 400_000).await;
    w.state(r, ST_ACTIVE).await;
    tokio::time::sleep(Duration::from_millis(500)).await;
    dl.shutdown().await;
    assert!(std::fs::read(out.join("11.bin")).unwrap_or_default() != data(2 << 20));
    let start = || {
        let mut c = tokio::process::Command::new(env!("CARGO_BIN_EXE_ConquerorRemote"));
        c.arg("--downloads").env("CONQUEROR_DL_DIR", dir.join("downloads")).env("CONQUEROR_ARIA2", &aria2).kill_on_drop(true).spawn().unwrap()
    };
    let end = tokio::time::timeout(Duration::from_secs(120), start().wait()).await.unwrap_or_else(|_| {
        let v: serde_json::Value = serde_json::from_slice(&std::fs::read(dir.join("downloads/downloads.json")).unwrap()).unwrap();
        let left: Vec<_> = v["items"].as_array().unwrap().iter().map(|i| (i["url"].clone(), i["state"].clone(), i["error"].clone(), i["done"].clone())).collect();
        panic!("it does not end: {left:?}");
    }).unwrap();
    assert!(end.success());
    assert_eq!(std::fs::read(out.join("11.bin")).unwrap(), data(2 << 20));

    // It told no window about the end, so the next one learns it, one time.
    let dl = Dl::new(dir.join("downloads"));
    let (tx, mut rx) = tokio::sync::mpsc::channel(256);
    let t2 = tokio::spawn({
        let dl = dl.clone();
        async move { dl.watch(1, false, &tx).await }
    });
    let mut told = 0;
    let end = Instant::now() + Duration::from_secs(4);
    while Instant::now() < end {
        if let Ok(Some(b)) = tokio::time::timeout(Duration::from_millis(200), rx.recv()).await {
            if let Ok((_, Reply::DlEvent(e))) = proto::parse_reply(&b) {
                told += u32::from(e.id == r && e.flags & 256 != 0);
            }
        }
    }
    assert_eq!(told, 1, "the end of the download was told {told} times");

    // A complete torrent seeds again after a restart.
    let s2 = add(&dl, tor.to_string_lossy().into_owned(), &seeds).await;
    let state = |dl: &Arc<Dl>| {
        let dl = dl.clone();
        async move {
            let (tx, mut rx) = tokio::sync::mpsc::channel(256);
            let t = tokio::spawn(async move { dl.watch(1, true, &tx).await });
            let end = Instant::now() + Duration::from_secs(30);
            loop {
                assert!(Instant::now() < end, "the torrent does not seed");
                if let Ok(Some(b)) = tokio::time::timeout(Duration::from_millis(200), rx.recv()).await {
                    if let Ok((_, Reply::DlEvent(e))) = proto::parse_reply(&b) {
                        assert!(e.id != s2 || e.state != ST_FAILED, "{e:?}");
                        if e.id == s2 && e.state == ST_SEEDING && e.up + e.done > 0 && e.position < 5000 && e.total > 0 {
                            break;
                        }
                    }
                }
            }
            t.abort();
        }
    };
    state(&dl).await;
    t2.abort();
    dl.shutdown().await;
    let dl = Dl::new(dir.join("downloads"));
    tokio::time::sleep(Duration::from_millis(300)).await;
    let (tx, _keep) = tokio::sync::mpsc::channel(4096);
    let t3 = tokio::spawn({
        let dl = dl.clone();
        async move { dl.watch(1, false, &tx).await }
    });
    tokio::time::sleep(Duration::from_secs(6)).await;
    state(&dl).await;
    dl.ctrl(s2, 3, 0).await;
    t3.abort();
    dl.shutdown().await;
    println!("seeds again: ok");

    // Setup ends it.
    let list = std::fs::read_to_string(dir.join("downloads/downloads.json")).unwrap();
    let mut v: serde_json::Value = serde_json::from_str(&list).unwrap();
    v["items"].as_array_mut().unwrap().iter_mut().for_each(|i| {
        i["state"] = ST_SCHEDULED.into();
        i["start_at"] = (std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_millis() as u64 + 3_600_000).into();
    });
    std::fs::write(dir.join("downloads/downloads.json"), v.to_string()).unwrap();
    let mut p = start();
    tokio::time::sleep(Duration::from_secs(4)).await;
    assert!(p.try_wait().unwrap().is_none(), "it waits for a download that starts in an hour");
    let q = tokio::process::Command::new(env!("CARGO_BIN_EXE_ConquerorRemote")).arg("--state").arg(&dir).arg("--quit").status().await.unwrap();
    assert!(q.success() && p.try_wait().unwrap().is_some());
    println!("after the window: ok");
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
