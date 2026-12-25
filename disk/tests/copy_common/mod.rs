//! A jobs folder and a tree of files in one temporary folder. No test touches anything outside it.
#![allow(dead_code)]
pub mod program;

use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Arc, Mutex};

use conqueror_disk::copy::{Copier, Hooks};
use conqueror_disk::job::{Job, Out};
use serde_json::{json, Value};

#[derive(Clone, Default)]
pub struct Sink(pub Arc<Mutex<Vec<u8>>>);
impl Write for Sink {
    fn write(&mut self, b: &[u8]) -> std::io::Result<usize> {
        self.0.lock().unwrap().extend_from_slice(b);
        Ok(b.len())
    }
    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}
impl Sink {
    pub fn events(&self) -> Vec<Value> {
        let text = String::from_utf8(self.0.lock().unwrap().clone()).unwrap();
        text.lines().filter_map(|l| serde_json::from_str(l).ok()).collect()
    }
}

pub struct Answer {
    pub events: Vec<Value>,
    pub done: Value,
    pub error: Option<String>,
}
impl Answer {
    pub fn rows(&self) -> Vec<&Value> {
        self.events.iter().filter(|e| e["event"] == "row").collect()
    }
    pub fn codes(&self) -> Vec<String> {
        self.rows().iter().filter_map(|r| r["code"].as_str().or(r["problem"].as_str()).map(str::to_string)).collect()
    }
}

pub struct Env {
    pub dir: PathBuf,
    pub copier: Arc<Copier>,
}

static COUNT: AtomicU32 = AtomicU32::new(0);

pub fn temp(name: &str) -> PathBuf {
    let n = COUNT.fetch_add(1, Ordering::Relaxed);
    let dir = std::env::temp_dir().join(format!("cq-copy-{}-{n}-{name}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    // the real path: a temporary folder can be behind a link or a short name
    let real = fs::canonicalize(&dir).unwrap();
    let text = real.to_string_lossy().into_owned();
    PathBuf::from(text.strip_prefix("\\\\?\\").unwrap_or(&text))
}

impl Env {
    pub fn new(name: &str) -> Env {
        Env::with(name, Hooks::default())
    }
    pub fn with(name: &str, hooks: Hooks) -> Env {
        let dir = temp(name);
        let copier = Copier::new(&dir.join("jobs"), hooks);
        Env { dir, copier }
    }
    /// The same folder with other hooks, as a new process would see it.
    pub fn again(&mut self, hooks: Hooks) {
        self.copier = Copier::new(&self.dir.join("none"), Hooks::default());
        self.copier = Copier::new(&self.dir.join("jobs"), hooks);
    }
    pub fn path(&self, rel: &str) -> PathBuf {
        rel.split('/').fold(self.dir.clone(), |p, n| p.join(n))
    }
    pub fn text(&self, rel: &str) -> String {
        self.path(rel).to_str().unwrap().to_string()
    }
    pub fn write(&self, rel: &str, data: &[u8]) -> PathBuf {
        let p = self.path(rel);
        fs::create_dir_all(p.parent().unwrap()).unwrap();
        fs::write(&p, data).unwrap();
        p
    }
    pub fn read(&self, rel: &str) -> Vec<u8> {
        fs::read(self.path(rel)).unwrap_or_else(|e| panic!("{rel}: {e}"))
    }
    pub fn exists(&self, rel: &str) -> bool {
        fs::symlink_metadata(self.path(rel)).is_ok()
    }

    /// Starts an operation: its job and the place of its events.
    pub fn job(&self, args: Value) -> (Job, Sink) {
        let sink = Sink::default();
        let out: Out = Arc::new(Mutex::new(Box::new(sink.clone())));
        let args = args.as_object().unwrap().clone();
        (Job::new(1, None, None, args, Arc::new(AtomicBool::new(false)), out), sink)
    }
    pub fn run_job(&self, op: &str, job: &Job, sink: &Sink) -> Answer {
        let result = (self.copier.operation(op).unwrap())(job);
        let (done, error) = match result {
            Ok(v) => (v, None),
            Err(e) => (Value::Null, Some(e.code.to_string())),
        };
        Answer { events: sink.events(), done, error }
    }
    pub fn call(&self, op: &str, args: Value) -> Answer {
        let (job, sink) = self.job(args);
        self.run_job(op, &job, &sink)
    }

    /// A plan of `sources` to `targets`, with more members.
    pub fn plan(&self, sources: &[&str], targets: &[&str], more: Value) -> Answer {
        let mut args = json!({"sources": sources.iter().map(|s| self.text(s)).collect::<Vec<_>>(), "targets": targets.iter().map(|s| self.text(s)).collect::<Vec<_>>()});
        for (k, v) in more.as_object().unwrap() {
            args[k] = v.clone();
        }
        self.call("copy_plan", args)
    }
    /// A plan that has a job.
    pub fn planned(&self, sources: &[&str], targets: &[&str], more: Value) -> String {
        let a = self.plan(sources, targets, more);
        a.done["job"].as_str().unwrap_or_else(|| panic!("no job: {:?} {:?}", a.error, a.events)).to_string()
    }
    pub fn run(&self, job: &str) -> Answer {
        self.call("copy_run", json!({"job": job}))
    }
    pub fn copy(&self, sources: &[&str], targets: &[&str], more: Value) -> Answer {
        let job = self.planned(sources, targets, more);
        self.run(&job)
    }
    pub fn items(&self, job: &str, show: &str) -> Vec<Value> {
        self.call("copy_items", json!({"job": job, "show": show})).rows().into_iter().cloned().collect()
    }
    /// The files of the jobs folder that must not stay.
    pub fn parts(&self) -> Vec<PathBuf> {
        let mut all = Vec::new();
        walk(&self.dir, &mut all);
        all.retain(|p| p.file_name().unwrap().to_string_lossy().starts_with(".cq-"));
        all
    }
}

pub fn walk(dir: &Path, out: &mut Vec<PathBuf>) {
    for e in fs::read_dir(dir).into_iter().flatten().flatten() {
        let t = e.file_type().unwrap();
        if t.is_dir() {
            walk(&e.path(), out);
        }
        out.push(e.path());
    }
}

fn writable(dir: &Path) {
    let mut all = Vec::new();
    walk(dir, &mut all);
    for p in all {
        if let Ok(m) = fs::symlink_metadata(&p) {
            let mut perm = m.permissions();
            if perm.readonly() && !m.is_symlink() {
                #[allow(clippy::permissions_set_readonly_false)]
                perm.set_readonly(false);
                let _ = fs::set_permissions(&p, perm);
            }
        }
    }
}
impl Drop for Env {
    fn drop(&mut self) {
        // the lock of the jobs folder is open while the copier lives
        self.copier = Copier::new(&self.dir.join("none"), Hooks::default());
        writable(&self.dir);
        let _ = fs::remove_dir_all(&self.dir);
    }
}

/// Bytes that differ from place to place.
pub fn data(seed: u64, len: usize) -> Vec<u8> {
    let mut x = seed.wrapping_mul(0x9e37_79b9_7f4a_7c15) | 1;
    (0..len)
        .map(|_| {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            (x >> 24) as u8
        })
        .collect()
}

pub fn set_time(p: &Path, secs: u64) {
    let t = std::time::UNIX_EPOCH + std::time::Duration::from_secs(secs);
    let f = fs::OpenOptions::new().write(true).open(p).unwrap();
    f.set_times(fs::FileTimes::new().set_modified(t)).unwrap();
}
