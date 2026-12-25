//! The safe copy (`ConquerorDisk copy`, docs/notes/disks-copy-protocol.md). It works only through the file system.
//!
//! `plan` decides, `run` does, `file` copies one file. The jobs are folders of the jobs folder (`store`). `wipe_files` and `wipe_free`
//! overwrite files and the free space of a volume.
mod card;
mod check;
mod file;
pub mod hash;
pub(crate) mod meter;
pub(crate) mod plan;
mod report;
pub(crate) mod request;
mod run;
mod store;
pub mod util;
mod wipe_files;
mod wipe_free;

use std::collections::HashMap;
use std::fs::{self, File};
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use serde_json::{json, Value};

use crate::job::{Fail, Job, Out};
use crate::serve::{Program, Run};
use crate::sys::copy::{self as sys, Kind, Volume};
use meter::Meter;
use store::{read_job, read_log, read_plan, write_job, write_whole, Item, What, Writer};
use util::*;

/// The longest request: a selection of thousands of files is one list.
const LINE: u64 = 4 << 20;
const MOST: usize = 32;

pub type ReadFault = Arc<dyn Fn(&Path, u64, usize) -> Option<io::Error> + Send + Sync>;
pub type WriteFault = Arc<dyn Fn(&Path, u64) -> Option<io::Error> + Send + Sync>;
pub type PartHook = Arc<dyn Fn(&Path) + Send + Sync>;
pub type VolumeHook = Arc<dyn Fn(&Path, &mut Volume) + Send + Sync>;

/// Places where a test brings faults in. The program uses none.
#[derive(Clone)]
pub struct Hooks {
    /// The size of one read of a source.
    pub block: usize,
    /// An error for a read of a source: (path, offset, length).
    pub read: Option<ReadFault>,
    /// An error for a write of a part file: (path, offset).
    pub write: Option<WriteFault>,
    /// Runs after the write of a part file, before its check.
    pub written: Option<PartHook>,
    /// Changes what the system tells about the volume of a target.
    pub volume: Option<VolumeHook>,
    /// The bytes that `wipe_free` finds free, so a test never fills a drive, and if the running system is on that volume.
    pub room: Option<(u64, bool)>,
    /// `wipe_files` refuses each item outside of this folder, so a fault in a test can't reach the files of the PC.
    pub fence: Option<PathBuf>,
    /// One more place that the system needs.
    pub protected: Option<PathBuf>,
    /// The size of a pack of a backup, so a test needs little data for many packs.
    pub pack: Option<usize>,
    /// How long a backup looks for a sign of life of another PC that left its lock.
    pub lock_wait: Option<Duration>,
    /// More places where something else is mounted.
    pub mounts: Vec<PathBuf>,
    /// The free space that no program can fill, with `room`.
    pub kept: u64,
}
impl Default for Hooks {
    fn default() -> Hooks {
        Hooks { block: 1 << 20, read: None, write: None, written: None, volume: None, room: None, fence: None, protected: None, pack: None, lock_wait: None, mounts: Vec::new(), kept: 0 }
    }
}

/// The disks that are in work, and the runs that wait for them in their order.
#[derive(Default)]
struct Queue {
    running: Vec<(u64, Vec<String>)>,
    waiting: Vec<(u64, Vec<String>)>,
}

pub struct Copier {
    pub(crate) dir: PathBuf,
    pub hooks: Hooks,
    lock: Mutex<Option<File>>,
    /// The jobs that run in this process, and their state.
    active: Mutex<HashMap<String, &'static str>>,
    queue: Mutex<Queue>,
    tickets: AtomicU64,
    /// The backup that a read opened last.
    pub(crate) opened: Mutex<Option<crate::backup::Opened>>,
}

/// The place of one run: it goes away with this value.
pub struct Ticket<'a> {
    copier: &'a Copier,
    job: String,
    number: u64,
}

impl<'a> Ticket<'a> {
    pub(crate) fn new(copier: &'a Copier, job: &str) -> Result<Ticket<'a>, Fail> {
        let mut active = copier.active.lock().unwrap();
        if active.contains_key(job) {
            return Err(Fail::new("busy", "This job runs already."));
        }
        active.insert(job.into(), "running");
        Ok(Ticket { copier, job: job.into(), number: copier.tickets.fetch_add(1, Ordering::Relaxed) })
    }
    fn state(&self, s: &'static str) {
        self.copier.active.lock().unwrap().insert(self.job.clone(), s);
    }
    /// Waits until no other run uses one of the disks. False: a stop.
    pub(crate) fn wait(&self, disks: Vec<String>, job: &Job, meter: &mut Meter) -> bool {
        self.copier.queue.lock().unwrap().waiting.push((self.number, disks));
        loop {
            {
                let mut q = self.copier.queue.lock().unwrap();
                let Some(mut at) = q.waiting.iter().position(|w| w.0 == self.number) else { return false };
                if job.control.first.swap(false, Ordering::Relaxed) {
                    let w = q.waiting.remove(at);
                    q.waiting.insert(0, w);
                    at = 0;
                }
                let mine = q.waiting[at].1.clone();
                let taken = |other: &(u64, Vec<String>)| other.1.iter().any(|d| mine.contains(d));
                if !q.running.iter().any(taken) && !q.waiting[..at].iter().any(taken) {
                    let w = q.waiting.remove(at);
                    q.running.push(w);
                    drop(q);
                    self.state("running");
                    return true;
                }
            }
            if job.stop.load(Ordering::Relaxed) {
                return false;
            }
            self.state("waiting");
            meter.say(false);
            std::thread::sleep(Duration::from_millis(20));
        }
    }
}
impl Drop for Ticket<'_> {
    fn drop(&mut self) {
        let mut q = self.copier.queue.lock().unwrap();
        q.running.retain(|w| w.0 != self.number);
        q.waiting.retain(|w| w.0 != self.number);
        drop(q);
        self.copier.active.lock().unwrap().remove(&self.job);
    }
}

pub(crate) type Op = fn(&Copier, &Job) -> Result<Value, Fail>;

impl Drop for Copier {
    fn drop(&mut self) {
        if let Ok(Some(f)) = self.lock.get_mut() {
            sys::unlock(f);
        }
    }
}
impl Copier {
    pub fn new(dir: &Path, hooks: Hooks) -> Arc<Copier> {
        Arc::new(Copier { dir: dir.into(), hooks, lock: Mutex::default(), active: Mutex::default(), queue: Mutex::default(), tickets: AtomicU64::new(1), opened: Mutex::default() })
    }

    /// The function of an operation of the protocol.
    pub fn operation(self: &Arc<Self>, name: &str) -> Option<Run> {
        let op: Op = match name {
            "copy_plan" => plan::run,
            "copy_run" => run::run,
            "copy_jobs" => Copier::jobs,
            "copy_items" => Copier::items,
            "copy_deleted" => Copier::deleted,
            "copy_report" => report::run,
            "copy_forget" => Copier::forget,
            "hash_make" => check::make,
            "hash_check" => check::check,
            "wipe_free" => wipe_free::run,
            "wipe_plan" => wipe_files::plan,
            "wipe_files" => wipe_files::run,
            _ => crate::backup::operation(name)?,
        };
        let copier = self.clone();
        Some(Box::new(move |job: &Job| {
            copier.lock()?;
            op(&copier, job)
        }))
    }

    /// One process at a time uses the jobs folder.
    fn lock(&self) -> Result<(), Fail> {
        let mut lock = self.lock.lock().unwrap();
        if lock.is_none() {
            fs::create_dir_all(&self.dir).map_err(|e| fail_of(&e, "write"))?;
            *lock = Some(sys::lock(&self.dir.join("lock")).map_err(|_| Fail::new("busy", "Another copy program works with these jobs."))?);
            // what a crash left
            wipe_free::clean_up(&self.dir);
            crate::backup::clean_up(&self.dir);
        }
        Ok(())
    }

    /// The job of the request and its folder.
    fn job_dir(&self, job: &Job) -> Result<(String, PathBuf), Fail> {
        let id = job.text("job")?;
        if id.len() != 16 || !id.bytes().all(|c| c.is_ascii_hexdigit()) {
            return Err(Fail::protocol("The job is not valid."));
        }
        let dir = self.dir.join(id);
        if !dir.join("job.json").is_file() {
            return Err(Fail::new("gone", "This job is not there."));
        }
        Ok((id.into(), dir))
    }

    /// Writes a new job.
    fn create(&self, request: &serde_json::Map<String, Value>, targets: &[Value], sources: &[Value], totals: &Value, items: &[Item]) -> Result<String, Fail> {
        let write = |e: io::Error| fail_of(&e, "write");
        let mut plan = Vec::new();
        for i in items {
            writeln!(plan, "{}", i.to_json()).map_err(write)?;
        }
        for _ in 0..100 {
            let n = self.tickets.fetch_add(1, Ordering::Relaxed);
            let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_nanos() as u64);
            let id = format!("{:016x}", xxhash_rust::xxh64::xxh64(&[now.to_le_bytes(), n.to_le_bytes()].concat(), u64::from(std::process::id())));
            let dir = self.dir.join(&id);
            match fs::create_dir(&dir) {
                Ok(()) => {}
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
                Err(e) => return Err(write(e)),
            }
            write_whole(&dir.join("plan.jsonl"), &plan).map_err(write)?;
            let meta = json!({"v": 1, "job": id, "state": "planned", "made": now_ms(), "ended": null, "request": request, "targets": targets, "sources": sources, "totals": totals});
            write_job(&dir, &meta).map_err(write)?;
            return Ok(id);
        }
        Err(fail("io"))
    }

    fn jobs(&self, job: &Job) -> Result<Value, Fail> {
        job.only(&[])?;
        let mut all = Vec::new();
        for e in fs::read_dir(&self.dir).map_err(|e| fail_of(&e, "read"))?.flatten() {
            if let Some(meta) = read_job(&e.path()) {
                all.push((meta["made"].as_u64().unwrap_or(0), e.file_name().to_string_lossy().into_owned(), meta));
            }
        }
        all.sort_by(|a, b| a.0.cmp(&b.0).then(a.1.cmp(&b.1)));
        for (made, id, meta) in &all {
            job.alive()?;
            let dir = self.dir.join(id);
            let stored = meta["state"].as_str().unwrap_or("");
            let state = match self.active.lock().unwrap().get(id) {
                Some(s) => s.to_string(),
                None if stored == "running" => "interrupted".into(),
                None => stored.into(),
            };
            let log = read_log(&dir).unwrap_or_default();
            let (mut done_files, mut done_bytes, mut failed, mut in_use) = (0u64, 0u64, 0u64, 0u64);
            for i in read_plan(&dir).unwrap_or_default().iter().filter(|i| i.what != What::Delete) {
                let writes = i.dest.iter().enumerate().filter(|(_, d)| d.action.writes());
                if (0..i.dest.len()).any(|t| log.of(i.n, t).is_some_and(|s| s.state == "failed")) {
                    failed += 1;
                    in_use += u64::from((0..i.dest.len()).any(|t| log.of(i.n, t).is_some_and(|s| s.state == "failed" && s.code == "in_use")));
                } else if i.what != What::Folder && writes.clone().count() > 0 && writes.clone().all(|(t, _)| log.done(i.n, t)) {
                    done_files += 1;
                    done_bytes += i.size;
                }
            }
            let r = &meta["request"];
            let text = |k: &str, d: &str| r[k].as_str().unwrap_or(d).to_string();
            // The whole request comes back. A long list goes in more rows, so that each line stays short.
            let mut request = r.as_object().cloned().unwrap_or_default();
            let mut more = Vec::new();
            let sources = first_part(request.remove("sources"), "sources", &mut more);
            let targets = request.remove("targets").unwrap_or_default();
            for name in ["include", "exclude"] {
                if let Some(v) = request.remove(name) {
                    let first = first_part(Some(v), name, &mut more);
                    request.insert(name.into(), first);
                }
            }
            job.row(json!({"job": id, "title": clip(json!(text("title", ""))), "mode": text("mode", "copy"), "state": state, "sources": sources,
                "targets": targets, "request": request, "files": meta["totals"]["files"], "bytes": meta["totals"]["bytes"], "done_files": done_files,
                "done_bytes": done_bytes, "failed": failed, "in_use": in_use, "deletes": meta["totals"]["deletes"], "made": made, "ended": meta["ended"],
                "eject": r["eject"] == true, "check": if r["mode"] == "move" { "read_back".into() } else { text("check", "read_back") },
                "hash_file": r["hash_file"] == true}));
            for (name, values) in more {
                job.row(json!({"job": id, "list": name, "values": values}));
            }
        }
        Ok(json!({"count": all.len()}))
    }

    fn items(&self, job: &Job) -> Result<Value, Fail> {
        job.only(&["job", "from", "count", "show"])?;
        let (_, dir) = self.job_dir(job)?;
        let from = job.num("from", 0)?;
        let count = job.num("count", 1000)?.min(1000);
        let show = job.args.get("show").and_then(Value::as_str).unwrap_or("all");
        if !["all", "failed", "conflict", "same", "delete", "remove"].contains(&show) {
            return Err(Fail::protocol("show is not valid."));
        }
        let meta = read_job(&dir).ok_or_else(|| fail("gone"))?;
        let roots: Vec<String> = meta["targets"].as_array().into_iter().flatten().map(|t| t["path"].as_str().unwrap_or("").to_string()).collect();
        let log = read_log(&dir).map_err(|e| fail_of(&e, "read"))?;
        let mut total = 0u64;
        for i in read_plan(&dir).map_err(|e| fail_of(&e, "read"))? {
            job.alive()?;
            let ts: Vec<usize> = if i.what == What::Delete { vec![i.target] } else { (0..i.dest.len()).collect() };
            let dest = |t: usize| if i.what == What::Delete { &i.dest[0] } else { &i.dest[t] };
            let failed = ts.iter().find_map(|&t| log.of(i.n, t).filter(|s| s.state == "failed"));
            let planned = i.dest.iter().find_map(|d| d.code.as_deref());
            let writes: Vec<usize> = ts.iter().copied().filter(|&t| dest(t).action.writes()).collect();
            let wanted = match show {
                "failed" => failed.is_some() || planned.is_some(),
                "conflict" => i.dest.iter().any(|d| matches!(d.action.name(), "replace" | "keep_both") || (d.action.name() == "skip" && d.code.is_none())),
                "same" => i.dest.iter().any(|d| d.action.name() == "same") && i.what != What::Folder,
                "delete" => i.what == What::Delete,
                // what the end of a mirror run proved: only these go
                "remove" => i.what == What::Delete && log.of(i.n, i.target).is_some_and(|s| s.state == "confirmed"),
                _ => true,
            };
            if !wanted {
                continue;
            }
            total += 1;
            if total <= from || total > from + count {
                continue;
            }
            let t = writes.first().copied().unwrap_or(ts.first().copied().unwrap_or(0));
            let state = if failed.is_some() {
                "failed"
            } else if i.what == What::Delete {
                if log.of(i.n, t).is_some_and(|s| s.state == "deleted") { "deleted" } else { "" }
            } else if !writes.is_empty() && writes.iter().all(|&t| log.of(i.n, t).is_some_and(|s| s.state == "checked")) {
                "checked"
            } else if !writes.is_empty() && writes.iter().all(|&t| log.done(i.n, t)) {
                "copied"
            } else {
                ""
            };
            let logged = log.of(i.n, t);
            let rel = logged.map(|s| s.to.as_str()).filter(|s| !s.is_empty()).unwrap_or(&dest(t).to);
            let root = roots.get(t).map_or("", String::as_str).trim_end_matches(['\\', '/']);
            let to = format!("{root}{}{}", std::path::MAIN_SEPARATOR, rel.replace('/', std::path::MAIN_SEPARATOR_STR));
            let code = failed.map(|s| s.code.clone()).or_else(|| planned.map(str::to_string)).unwrap_or_default();
            job.row(clip(json!({"n": i.n, "kind": i.what.name(), "path": i.path, "to": to, "size": i.size, "time": i.mtime.div_euclid(1_000_000),
                "action": dest(t).action.name(), "state": state, "code": code, "hash": logged.map_or("", |s| s.hash.as_str()), "folder": i.folder || i.what == What::Folder})));
        }
        Ok(json!({"total": total}))
    }

    /// Conqueror tells what went to the Recycle Bin.
    fn deleted(&self, job: &Job) -> Result<Value, Fail> {
        job.only(&["job", "items"])?;
        let (id, dir) = self.job_dir(job)?;
        let _ticket = Ticket::new(self, &id)?;
        let list = job.args.get("items").and_then(Value::as_array).ok_or_else(|| Fail::protocol("items is missing."))?;
        let targets: HashMap<u64, usize> = read_plan(&dir).map_err(|e| fail_of(&e, "read"))?.iter().filter(|i| i.what == What::Delete).map(|i| (u64::from(i.n), i.target)).collect();
        let mut log = Writer::open(&dir).map_err(|e| fail_of(&e, "write"))?;
        let mut count = 0;
        for x in list {
            let (Some(n), Some(ok)) = (x["n"].as_u64(), x["ok"].as_bool()) else {
                return Err(Fail::protocol("An item is not valid."));
            };
            let Some(&t) = targets.get(&n) else { continue };
            let state = if ok { "deleted" } else { "failed" };
            let code = if ok { "" } else { "io" };
            log.line(json!({"n": n, "t": t, "state": state, "code": code, "text": x["text"].as_str().unwrap_or("")})).map_err(|e| fail_of(&e, "write"))?;
            count += 1;
        }
        log.flush().map_err(|e| fail_of(&e, "write"))?;
        Ok(json!({"count": count}))
    }

    /// Removes the job and its part files. It removes no other file of a target.
    fn forget(&self, job: &Job) -> Result<Value, Fail> {
        job.only(&["job"])?;
        let (id, dir) = self.job_dir(job)?;
        let _ticket = Ticket::new(self, &id)?;
        let meta = read_job(&dir).ok_or_else(|| fail("gone"))?;
        let roots: Vec<Option<PathBuf>> = meta["targets"].as_array().into_iter().flatten().map(|t| t["path"].as_str().and_then(sys::long)).collect();
        let items = read_plan(&dir).map_err(|e| fail_of(&e, "read"))?;
        // the names first: the job stays until each source has its own name again
        give_back(&meta, &dir, &id, &items)?;
        let mut parts = 0u64;
        for i in items.iter().filter(|i| matches!(i.what, What::File | What::Link)) {
            for (t, d) in i.dest.iter().enumerate() {
                let Some(Some(root)) = roots.get(t) else { continue };
                let Ok(to) = safe_path(root, &d.to, false) else { continue };
                let part = beside(&to, &id, i.n, "part");
                if sys::stat(&part).is_ok_and(|s| s.kind != Kind::Folder) {
                    file::remove_part(&part);
                    parts += u64::from(sys::stat(&part).is_err());
                }
            }
        }
        for root in roots.iter().flatten() {
            file::remove_part(&root.join(format!(".cq-{id}-0.part")));
        }
        for name in ["job.json", "job.json.tmp", "plan.jsonl", "plan.jsonl.tmp", "log.jsonl"] {
            match fs::remove_file(dir.join(name)) {
                Err(e) if e.kind() != io::ErrorKind::NotFound => return Err(fail_of(&e, "write")),
                _ => {}
            }
        }
        let _ = fs::remove_dir(&dir);
        Ok(json!({"parts": parts}))
    }
}

/// The first part of a list of texts. The other parts go to `more`. A row of the protocol must stay below 64 KiB.
fn first_part(list: Option<Value>, name: &'static str, more: &mut Vec<(&'static str, Vec<Value>)>) -> Value {
    const PART: usize = 12 * 1024;
    let mut parts: Vec<Vec<Value>> = vec![Vec::new()];
    let mut size = 0;
    for v in list.as_ref().and_then(Value::as_array).into_iter().flatten() {
        let n = v.to_string().len() + 1;
        if size + n > PART && size > 0 {
            parts.push(Vec::new());
            size = 0;
        }
        size += n;
        parts.last_mut().unwrap().push(v.clone());
    }
    let mut parts = parts.into_iter();
    let first = parts.next().unwrap_or_default();
    more.extend(parts.map(|p| (name, p)));
    Value::Array(first)
}

/// A move that a stop or a crash cut can have left a source with the name `.cq-<job>-<n>.moved`. It gets its name back. An
/// error when that is not possible now: the source or its drive is away, or the name is taken.
fn give_back(meta: &Value, dir: &Path, id: &str, items: &[Item]) -> Result<(), Fail> {
    // a run that never started and a run that came to its end left no source with another name
    if meta["request"]["mode"] != "move" || meta["state"] == "planned" || meta["state"] == "done" {
        return Ok(());
    }
    let log = read_log(dir).map_err(|e| fail_of(&e, "read"))?;
    let away = || Fail::new("gone", "A source or its drive isn't there. The copy stays in the list until it is back.");
    let marks: Vec<(PathBuf, Option<u64>)> =
        meta["sources"].as_array().into_iter().flatten().filter_map(|m| Some((m["path"].as_str().and_then(sys::long)?, m["serial"].as_u64()))).collect();
    for i in items.iter().filter(|i| matches!(i.what, What::File | What::Link)) {
        let Some(source) = sys::long(&i.path) else { continue };
        let Some((_, serial)) = marks.iter().find(|m| source.starts_with(&m.0)) else { continue };
        let there = source.ancestors().skip(1).find(|a| sys::stat(a).is_ok()).and_then(|a| sys::volume(a).ok());
        if serial.is_some() && there.map(|v| v.serial) != *serial {
            return Err(away());
        }
        let aside = beside(&source, id, i.n, "moved");
        match (sys::stat(&source).is_ok(), sys::stat(&aside).is_ok()) {
            (false, true) => sys::rename(&aside, &source, false).map_err(|e| {
                let f = fail_of(&e, "write");
                Fail::new(f.code, format!("The source has the name {} and can't get its name back: {}", sys::show(&aside), f.text))
            })?,
            (true, true) => return Err(Fail::new("changed", format!("A new file has the name of a source. The source is {}.", sys::show(&aside)))),
            // the move removes a source only after all its copies
            (false, false) if !i.dest.iter().enumerate().all(|(t, d)| !d.action.writes() || log.done(i.n, t)) => return Err(away()),
            _ => {}
        }
    }
    Ok(())
}

/// The loop of `ConquerorDisk copy`.
pub fn serve(input: impl Read, out: Out, copier: Arc<Copier>) {
    let find = Box::new(move |name: &str| copier.operation(name));
    crate::serve::run_loop(input, out, false, &Program { find, line: LINE, most: MOST, say: true });
}

pub fn run(jobs: &Path) -> ExitCode {
    let Ok(jobs) = std::path::absolute(jobs) else {
        eprintln!("the jobs folder is not valid");
        return ExitCode::from(2);
    };
    serve(std::io::stdin().lock(), Arc::new(Mutex::new(Box::new(std::io::stdout()))), Copier::new(&jobs, Hooks::default()));
    ExitCode::SUCCESS
}
