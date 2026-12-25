//! One read: its request, its stop and its output.
use serde_json::{json, Map, Value};
use std::io::Write;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use crate::dev::{Dev, FileDev, Window};
use crate::sys;

/// An error of the protocol: its code and one English sentence.
#[derive(Debug, Clone, PartialEq)]
pub struct Fail {
    pub code: &'static str,
    pub text: String,
}

impl Fail {
    pub fn new(code: &'static str, text: impl Into<String>) -> Fail {
        Fail { code, text: text.into() }
    }
    pub fn protocol(text: impl Into<String>) -> Fail {
        Fail::new("protocol", text)
    }
    pub fn unsupported(text: impl Into<String>) -> Fail {
        Fail::new("unsupported", text)
    }
    /// The answer after `read_stop`: the server changes it into the event `stopped`.
    pub fn stopped() -> Fail {
        Fail::new("stopped", "")
    }
}

impl From<std::io::Error> for Fail {
    fn from(e: std::io::Error) -> Fail {
        let code = match e.kind() {
            std::io::ErrorKind::PermissionDenied => "denied",
            std::io::ErrorKind::Unsupported => "unsupported",
            std::io::ErrorKind::InvalidData => "damaged",
            std::io::ErrorKind::StorageFull => "no_space",
            _ => "io",
        };
        Fail::new(code, e.to_string())
    }
}

/// The disk of a request, as the view knows it.
#[derive(Debug, Clone, Default)]
pub struct DiskRef {
    pub number: i64,
    pub path: String,
    pub serial: String,
    pub model: String,
    pub size: u64,
    /// Tests: a file in the place of the disk, and its sector size.
    pub image: Option<(String, u32)>,
}

#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct PartRef {
    pub number: u32,
    pub start: u64,
    pub length: u64,
}

pub type Out = Arc<Mutex<Box<dyn Write + Send>>>;

/// The words of `read_say` for one request.
#[derive(Debug)]
pub struct Control {
    pub paused: AtomicBool,
    pub first: AtomicBool,
    /// Bytes for each second from the word `limit`. `u64::MAX`: no word came.
    pub limit: AtomicU64,
}
impl Default for Control {
    fn default() -> Control {
        Control { paused: AtomicBool::new(false), first: AtomicBool::new(false), limit: AtomicU64::new(u64::MAX) }
    }
}

pub struct Job {
    pub id: i64,
    pub disk: Option<DiskRef>,
    pub part: Option<PartRef>,
    pub args: Map<String, Value>,
    pub stop: Arc<AtomicBool>,
    pub control: Arc<Control>,
    out: Out,
    said: Mutex<Instant>,
}

impl Job {
    pub fn new(id: i64, disk: Option<DiskRef>, part: Option<PartRef>, args: Map<String, Value>, stop: Arc<AtomicBool>, out: Out) -> Job {
        let long_ago = Instant::now().checked_sub(Duration::from_secs(1)).unwrap_or_else(Instant::now);
        Job { id, disk, part, args, stop, control: Arc::default(), out, said: Mutex::new(long_ago) }
    }

    /// Where the events go, for a job that says more from other places.
    pub fn out(&self) -> Out {
        self.out.clone()
    }

    /// Ends the read when the client asked for it. Call it in each loop.
    pub fn alive(&self) -> Result<(), Fail> {
        if self.stop.load(Ordering::Relaxed) { Err(Fail::stopped()) } else { Ok(()) }
    }

    /// One event. `body` is an object.
    pub fn event(&self, name: &str, body: Value) {
        let mut o = Map::new();
        if let Value::Object(m) = body {
            o.extend(m);
        }
        // after the body: no member of it can take the place of these two
        o.insert("event".into(), json!(name));
        o.insert("id".into(), json!(self.id));
        send(&self.out, &Value::Object(o));
    }
    pub fn row(&self, body: Value) {
        self.event("row", body);
    }
    /// At most ten in one second, so a fast read does not fill the pipe.
    pub fn progress(&self, phase: &str, done: u64, total: u64, rate: u64) {
        let mut said = self.said.lock().unwrap();
        if said.elapsed() < Duration::from_millis(100) && done < total {
            return;
        }
        *said = Instant::now();
        drop(said);
        self.event("progress", json!({"phase": phase, "done": done, "total": total, "rate": rate}));
    }

    /// Refuses a member of `args` that the operation does not know.
    pub fn only(&self, known: &[&str]) -> Result<(), Fail> {
        match self.args.keys().find(|k| !known.contains(&k.as_str())) {
            Some(k) => Err(Fail::protocol(format!("Unknown argument: {k}."))),
            None => Ok(()),
        }
    }
    /// A whole number. A missing member gives `default`; another type is an error.
    pub fn num(&self, key: &str, default: u64) -> Result<u64, Fail> {
        match self.args.get(key) {
            None | Some(Value::Null) => Ok(default),
            Some(v) => v.as_u64().ok_or_else(|| Fail::protocol(format!("{key} is not a whole number."))),
        }
    }
    pub fn text(&self, key: &str) -> Result<&str, Fail> {
        self.args.get(key).and_then(Value::as_str).filter(|s| !s.contains('\0')).ok_or_else(|| Fail::protocol(format!("{key} is missing.")))
    }

    pub fn disk(&self) -> Result<&DiskRef, Fail> {
        self.disk.as_ref().ok_or_else(|| Fail::protocol("The request has no disk."))
    }
    pub fn part(&self) -> Result<PartRef, Fail> {
        self.part.ok_or_else(|| Fail::protocol("The request has no partition."))
    }

    /// The disk, open for reading, past the cache of the system. The identity is compared first.
    pub fn open(&self) -> Result<Arc<dyn Dev>, Fail> {
        let d = self.disk()?;
        if let Some((path, sector)) = &d.image {
            return Ok(Arc::new(FileDev::open(path, *sector)?));
        }
        sys::open_disk(d)
    }
    /// The partition of the request as a device of its own.
    pub fn open_part(&self) -> Result<(Arc<dyn Dev>, PartRef), Fail> {
        let p = self.part()?;
        let disk = self.open()?;
        if p.length == 0 || p.start.checked_add(p.length).is_none_or(|end| end > disk.size()) {
            return Err(Fail::protocol("The partition is not on the disk."));
        }
        Ok((Arc::new(Window::new(disk, p.start, p.length)), p))
    }
}

pub fn send(out: &Out, v: &Value) {
    let mut line = v.to_string();
    debug_assert!(line.len() <= 1_000_000, "a line is too long: {}", line.len());
    line.push('\n');
    let mut o = out.lock().unwrap();
    let _ = o.write_all(line.as_bytes()).and_then(|()| o.flush());
}
