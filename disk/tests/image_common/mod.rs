//! Runs requests of the images through the loop of `serve`, and makes files for the tests in a temporary folder.
#![allow(dead_code)]
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::{Arc, Mutex};

use conqueror_disk::serve::listen;
use serde_json::{json, Value};

/// A folder of one test. It goes away at the end.
pub struct Tmp(pub PathBuf);
impl Tmp {
    pub fn new() -> Tmp {
        static N: AtomicU32 = AtomicU32::new(0);
        let p = std::env::temp_dir().join(format!("cq-image-{}-{}", std::process::id(), N.fetch_add(1, Ordering::Relaxed)));
        let _ = std::fs::remove_dir_all(&p);
        std::fs::create_dir_all(&p).unwrap();
        Tmp(p)
    }
    pub fn path(&self, name: &str) -> String {
        self.0.join(name).to_string_lossy().into_owned()
    }
    pub fn write(&self, name: &str, data: &[u8]) -> String {
        let p = self.path(name);
        std::fs::write(&p, data).unwrap();
        p
    }
    /// The names of the files in the folder, sorted.
    pub fn names(&self) -> Vec<String> {
        let mut list: Vec<String> = std::fs::read_dir(&self.0).unwrap().map(|e| e.unwrap().file_name().to_string_lossy().into_owned()).collect();
        list.sort();
        list
    }
}
impl Drop for Tmp {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

struct Pipe(Receiver<Vec<u8>>, Vec<u8>);
impl Read for Pipe {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        if self.1.is_empty() {
            match self.0.recv() {
                Ok(v) => self.1 = v,
                Err(_) => return Ok(0),
            }
        }
        let n = buf.len().min(self.1.len());
        buf[..n].copy_from_slice(&self.1[..n]);
        self.1.drain(..n);
        Ok(n)
    }
}

struct Lines(Sender<Value>, Vec<u8>);
impl Write for Lines {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        self.1.extend_from_slice(data);
        while let Some(n) = self.1.iter().position(|c| *c == b'\n') {
            let line: Vec<u8> = self.1.drain(..=n).collect();
            assert!(line.len() <= 60_000, "a line is too long");
            let _ = self.0.send(serde_json::from_slice(&line).unwrap());
        }
        Ok(data.len())
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

/// A running loop: send lines, read events.
pub struct Server {
    input: Option<Sender<Vec<u8>>>,
    pub events: Receiver<Value>,
    thread: Option<std::thread::JoinHandle<()>>,
}
impl Server {
    pub fn start(image_mode: bool) -> Server {
        let (input, rx) = channel();
        let (tx, events) = channel();
        let thread = std::thread::spawn(move || {
            let out: conqueror_disk::job::Out = Arc::new(Mutex::new(Box::new(Lines(tx, Vec::new()))));
            listen(Pipe(rx, Vec::new()), out, true, image_mode);
        });
        let s = Server { input: Some(input), events, thread: Some(thread) };
        assert_eq!(s.events.recv().unwrap()["event"], "ready");
        s
    }
    pub fn send(&self, v: Value) {
        let mut line = v.to_string().into_bytes();
        line.push(b'\n');
        self.input.as_ref().unwrap().send(line).unwrap();
    }
}
impl Drop for Server {
    fn drop(&mut self) {
        self.input = None;
        // the events must go somewhere until the loop ends
        while self.events.recv().is_ok() {}
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
    }
}

pub struct Answer {
    pub rows: Vec<Value>,
    pub last: Value,
}
impl Answer {
    pub fn done(&self) -> &Value {
        assert_eq!(self.last["event"], "done", "{}", self.last);
        &self.last
    }
    pub fn code(&self) -> &str {
        assert_eq!(self.last["event"], "error", "{}", self.last);
        self.last["code"].as_str().unwrap()
    }
}

/// One request, and all its events.
pub fn ask_in(image_mode: bool, op: &str, args: Value) -> Answer {
    let s = Server::start(image_mode);
    s.send(json!({"v": 1, "id": 1, "req": "read", "op": op, "args": args}));
    let mut rows = Vec::new();
    loop {
        let e = s.events.recv().expect("an answer");
        match e["event"].as_str().unwrap() {
            "row" => rows.push(e),
            "progress" => {}
            _ => return Answer { rows, last: e },
        }
    }
}
pub fn ask(op: &str, args: Value) -> Answer {
    ask_in(true, op, args)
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

/// Sparse random content: stretches of zeros, of text that compresses and of noise.
pub fn content(seed: u64, len: usize) -> Vec<u8> {
    let mut r = Rng(seed.wrapping_mul(2654435761) | 1);
    let mut data = vec![0; len];
    let mut at = 0;
    while at < len {
        let n = (1 + r.below(700_000) as usize).min(len - at);
        match r.below(3) {
            0 => {}
            1 => data[at..at + n].iter_mut().enumerate().for_each(|(i, c)| *c = b"Conqueror "[i % 10]),
            _ => data[at..at + n].iter_mut().for_each(|c| *c = r.next() as u8),
        }
        at += n;
    }
    data
}

/// The whole disk of an image file.
pub fn read_image(path: &str, password: Option<&str>) -> Vec<u8> {
    let spec = conqueror_disk::image::Spec { path: Path::new(path).into(), format: None, password: password.map(zeroize_string) };
    let image = conqueror_disk::image::open(&spec, false).expect("open");
    let mut data = vec![0; image.size() as usize];
    for (i, piece) in data.chunks_mut(777_216).enumerate() {
        image.read_at(i as u64 * 777_216, piece).expect("read");
    }
    data
}
fn zeroize_string(p: &str) -> zeroize::Zeroizing<String> {
    zeroize::Zeroizing::new(p.to_string())
}

/// A raw file as the disk of a request.
pub fn disk(path: &str, sector: u32) -> Value {
    json!({"disk": {"image": path, "sector": sector}})
}
