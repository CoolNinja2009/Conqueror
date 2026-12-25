//! Builders of small disk images from the on-disk formats, and helpers for the tests.
#![allow(dead_code)]
pub mod apfs;
pub mod btrfs;
pub mod exfat;
pub mod ext;
pub mod fat;
pub mod hfsplus;
pub mod ntfs;
pub mod parts;
pub mod xfs;

use std::collections::BTreeMap;
use std::io::{self, Write};
use std::sync::{Arc, Mutex};

use conqueror_disk::dev::Dev;
use conqueror_disk::fs::{self, Entry, FileSystem, Walk};

/// An image with what a correct reader finds in it.
pub struct Image {
    pub data: Vec<u8>,
    /// Ranges (offset, length) with the structures of the file system.
    pub meta: Vec<(u64, u64)>,
    /// Path and content of each file.
    pub files: Vec<(String, Vec<u8>)>,
    pub folders: Vec<String>,
    pub deleted: Vec<String>,
    pub cluster: u64,
}

pub fn put(b: &mut [u8], at: usize, v: &[u8]) {
    b[at..at + v.len()].copy_from_slice(v);
}
pub fn p16(b: &mut [u8], at: usize, v: u16) {
    put(b, at, &v.to_le_bytes());
}
pub fn p32(b: &mut [u8], at: usize, v: u32) {
    put(b, at, &v.to_le_bytes());
}
pub fn p64(b: &mut [u8], at: usize, v: u64) {
    put(b, at, &v.to_le_bytes());
}
pub fn utf16(s: &str) -> Vec<u8> {
    s.encode_utf16().flat_map(u16::to_le_bytes).collect()
}

/// Bytes that are different for each seed and each place.
pub fn content(seed: u64, len: usize) -> Vec<u8> {
    let mut r = Rng(seed * 2 + 1);
    (0..len).map(|_| r.next() as u8).collect()
}

pub struct Rng(pub u64);
impl Rng {
    pub fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    pub fn below(&mut self, n: u64) -> u64 {
        self.next() % n.max(1)
    }
}

/// An image with some changed bytes, without a copy of the image.
pub struct Patched {
    pub base: Arc<Vec<u8>>,
    pub patches: BTreeMap<u64, u8>,
    pub sector: u32,
}
impl Patched {
    pub fn new(data: Vec<u8>) -> Arc<Patched> {
        Arc::new(Patched { base: Arc::new(data), patches: BTreeMap::new(), sector: 512 })
    }
}
impl Dev for Patched {
    fn size(&self) -> u64 {
        self.base.len() as u64
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let end = offset.checked_add(buf.len() as u64).filter(|e| *e <= self.size()).ok_or(io::ErrorKind::UnexpectedEof)?;
        buf.copy_from_slice(&self.base[offset as usize..end as usize]);
        for (at, v) in self.patches.range(offset..end) {
            buf[(at - offset) as usize] = *v;
        }
        Ok(())
    }
}

pub fn walk(f: &dyn FileSystem, what: Walk) -> Vec<Entry> {
    let mut list = Vec::new();
    f.walk(what, &mut |_, _| Ok(()), &mut |e| {
        list.push(e);
        Ok(())
    })
    .expect("walk");
    list
}

pub fn read_all(f: &dyn FileSystem, e: &Entry) -> Vec<u8> {
    let mut out = vec![0; e.size as usize];
    let mut at = 0;
    // an odd size, so the reads cross clusters and units
    for piece in out.chunks_mut(7001) {
        let n = f.read_file(e, at, piece).expect("read_file");
        assert_eq!(n, piece.len(), "{}", e.path);
        at += n as u64;
    }
    out
}

pub fn used(f: &dyn FileSystem) -> Vec<(u64, u64)> {
    let mut list = Vec::new();
    f.used(&mut |a, n| {
        list.push((a, n));
        Ok(())
    })
    .expect("used");
    list
}

/// Compares what the reader finds with what the builder wrote.
pub fn check(image: &Image) -> Box<dyn FileSystem> {
    let f = fs::open(Patched::new(image.data.clone())).expect("open");
    let entries = walk(&*f, Walk { deleted: false, system: true });
    let mut files: Vec<&Entry> = entries.iter().filter(|e| !e.folder && !e.system).collect();
    files.sort_by(|a, b| a.path.cmp(&b.path));
    let mut want: Vec<&(String, Vec<u8>)> = image.files.iter().collect();
    want.sort_by(|a, b| a.0.cmp(&b.0));
    let paths: Vec<&str> = files.iter().map(|e| e.path.as_str()).collect();
    assert_eq!(paths, want.iter().map(|w| w.0.as_str()).collect::<Vec<_>>());
    for (e, (path, data)) in files.iter().zip(&want) {
        assert_eq!(e.size, data.len() as u64, "{path}");
        assert!(read_all(&*f, e) == *data, "content of {path}");
    }
    for folder in &image.folders {
        assert!(entries.iter().any(|e| e.folder && &e.path == folder), "folder {folder}");
    }
    // each cluster of a file is in the bitmap
    let layout = f.layout();
    let map = used(&*f);
    for e in &entries {
        for x in &e.extents {
            let Some(o) = x.offset.filter(|o| *o >= layout.first) else { continue };
            let c = (o - layout.first) / layout.cluster_size;
            assert!(map.iter().any(|r| c >= r.0 && c < r.0 + r.1), "{} uses the free cluster {c}", e.path);
        }
    }
    let with_deleted = walk(&*f, Walk { deleted: true, system: false });
    for path in &image.deleted {
        assert!(with_deleted.iter().any(|e| e.deleted && &e.path == path), "deleted {path}: {:?}", with_deleted.iter().filter(|e| e.deleted).map(|e| &e.path).collect::<Vec<_>>());
        assert!(!entries.iter().any(|e| &e.path == path), "{path} is not deleted");
    }
    f
}

#[derive(Clone, Default)]
struct Sink(Arc<Mutex<Vec<u8>>>);
impl Write for Sink {
    fn write(&mut self, b: &[u8]) -> io::Result<usize> {
        self.0.lock().unwrap().extend_from_slice(b);
        Ok(b.len())
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

/// Runs one request through the server, and gives its events.
pub fn serve(request: &str) -> Vec<serde_json::Value> {
    let sink = Sink::default();
    let out: conqueror_disk::job::Out = Arc::new(Mutex::new(Box::new(sink.clone())));
    // the end of the input stops all reads, so the input stays open until the last event
    let (input, feed) = Pipe::new();
    let server = std::thread::spawn(move || conqueror_disk::serve::serve(input, out, true));
    feed.send(format!("{request}\n").into_bytes()).unwrap();
    let start = std::time::Instant::now();
    loop {
        let text = String::from_utf8(sink.0.lock().unwrap().clone()).unwrap_or_default();
        let events: Vec<serde_json::Value> = text.split_inclusive('\n').filter(|l| l.ends_with('\n')).map(|l| serde_json::from_str(l).unwrap()).collect();
        if events.last().is_some_and(|e| matches!(e["event"].as_str(), Some("done" | "error" | "stopped"))) {
            drop(feed);
            server.join().unwrap();
            return events;
        }
        assert!(start.elapsed().as_secs() < 20, "no answer: {text}");
        std::thread::sleep(std::time::Duration::from_millis(1));
    }
}

struct Pipe {
    from: std::sync::mpsc::Receiver<Vec<u8>>,
    have: Vec<u8>,
}
impl Pipe {
    fn new() -> (Pipe, std::sync::mpsc::Sender<Vec<u8>>) {
        let (to, from) = std::sync::mpsc::channel();
        (Pipe { from, have: Vec::new() }, to)
    }
}
impl io::Read for Pipe {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        if self.have.is_empty() {
            self.have = self.from.recv().unwrap_or_default();
        }
        let n = self.have.len().min(buf.len());
        buf[..n].copy_from_slice(&self.have[..n]);
        self.have.drain(..n);
        Ok(n)
    }
}

/// An image in a temporary file, for the requests of the server. The file goes with the value.
pub struct TempImage(pub std::path::PathBuf);
impl TempImage {
    pub fn new(name: &str, data: &[u8]) -> TempImage {
        let path = std::env::temp_dir().join(format!("cq-disk-{}-{name}.img", std::process::id()));
        std::fs::write(&path, data).expect("write the image");
        TempImage(path)
    }
    pub fn disk(&self) -> String {
        serde_json::json!({"image": self.0.to_str().unwrap(), "sector": 512}).to_string()
    }
    /// A request for the whole image as one partition.
    pub fn request(&self, op: &str, args: &str) -> Vec<serde_json::Value> {
        let len = std::fs::metadata(&self.0).unwrap().len();
        serve(&format!(r#"{{"v":1,"id":1,"req":"read","op":"{op}","disk":{},"part":{{"number":1,"start":0,"length":{len}}},"args":{args}}}"#, self.disk()))
    }
}
impl Drop for TempImage {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.0);
    }
}

/// Changes random bytes in the structures, many times, and reads all. No panic, and no read takes long.
pub fn hostile(image: &Image, seed: u64, rounds: u32, one: fn(Arc<Patched>)) {
    hostile_with(image, seed, rounds, one, |_| {});
}

/// As `hostile`. `fix` changes the damaged image before the read, for example to make the checksums right again.
pub fn hostile_with(image: &Image, seed: u64, rounds: u32, one: fn(Arc<Patched>), fix: fn(&mut Patched)) {
    let base = Arc::new(image.data.clone());
    let meta = image.meta.clone();
    let total: u64 = meta.iter().map(|m| m.1).sum();
    let (tell, done) = std::sync::mpsc::channel();
    let worker = std::thread::spawn(move || {
        let mut r = Rng(seed);
        for round in 0..rounds {
            let mut patches = BTreeMap::new();
            for _ in 0..=r.below(if round % 4 == 0 { 40 } else { 6 }) {
                let mut at = r.below(total);
                let Some(m) = meta.iter().find(|m| {
                    let inside = at < m.1;
                    if !inside {
                        at -= m.1;
                    }
                    inside
                }) else {
                    continue;
                };
                let at = m.0 + at;
                // large and small values are the ones that break arithmetic
                match r.below(4) {
                    0 => patches.extend((0..8).map(|i| (at + i, 0xFF))),
                    1 => patches.extend((0..4).map(|i| (at + i, 0))),
                    _ => patches.extend([(at, r.next() as u8)]),
                }
            }
            patches.retain(|at, _| *at < base.len() as u64);
            tell.send(Some(round)).unwrap();
            let mut damaged = Patched { base: base.clone(), patches, sector: 512 };
            fix(&mut damaged);
            one(Arc::new(damaged));
        }
        tell.send(None).unwrap();
    });
    let mut last = 0;
    loop {
        match done.recv_timeout(std::time::Duration::from_secs(10)) {
            Ok(Some(n)) => last = n,
            Ok(None) => break,
            Err(e) => panic!("variant {last} of seed {seed} hung or panicked: {e}"),
        }
    }
    worker.join().unwrap();
}

/// All that a later stage does with a file system.
pub fn read_everything(dev: Arc<Patched>) {
    let Ok(f) = fs::open(dev) else { return };
    let mut used = 0u64;
    let _ = f.used(&mut |a, n| {
        used += n;
        assert!(a + n <= f.layout().clusters);
        Ok(())
    });
    let mut count = 0u32;
    let mut buf = vec![0; 8192];
    let _ = f.walk(Walk { deleted: true, system: true }, &mut |_, _| Ok(()), &mut |e| {
        count += 1;
        assert!(count < 100_000);
        let _ = e.pieces();
        for at in [0, e.size / 2, e.size.saturating_sub(100)] {
            let _ = f.read_file(&e, at, &mut buf);
        }
        Ok(())
    });
}
