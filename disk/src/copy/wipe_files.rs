//! `wipe_plan` and `wipe_files`: overwrite files at their place on the disk, then remove them. The plan only reads.
//!
//! A file that is not the one of the plan stays. No link is followed. A file whose new data would go to another place of the disk is only
//! deleted, and only when the request says so.
use std::collections::{HashMap, HashSet};
use std::fs::{self, File};
use std::io::{self, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::time::Instant;

use serde_json::{json, Value};

use super::meter::Meter;
use super::util::*;
use super::wipe_free::{go, Fill};
use super::{Copier, Ticket};
use crate::dev::Aligned;
use crate::job::{Fail, Job};
use crate::sys::copy::{self as sys, known_id, Info, Kind};

const BLOCK: usize = 1 << 20;
/// Rows for one kind of problem. The counts are always complete.
const MOST_ROWS: u64 = 1000;

#[derive(PartialEq, Clone, Copy)]
enum What {
    /// Overwrite and remove.
    Wipe,
    /// Remove without an overwrite: the new data would go to another place.
    Delete,
    /// It stays.
    Skip,
}
struct Entry {
    path: PathBuf,
    info: Info,
    what: What,
    /// The names and sizes of the alternate data streams.
    streams: Vec<(std::ffi::OsString, u64)>,
    cluster: u64,
}

struct Request {
    paths: Vec<PathBuf>,
    method: String,
    passes: u64,
    all_links: bool,
    delete_anyway: bool,
}
impl Request {
    fn read(job: &Job) -> Result<Request, Fail> {
        let list = job.args.get("paths").and_then(Value::as_array).filter(|l| !l.is_empty() && l.len() <= 100_000).ok_or_else(|| Fail::protocol("paths is missing."))?;
        let path = |v: &Value| v.as_str().filter(|s| !s.contains('\0')).and_then(sys::long).ok_or_else(|| Fail::protocol("A path is not valid."));
        let flag = |k: &str| match job.args.get(k) {
            None => Ok(false),
            Some(Value::Bool(b)) => Ok(*b),
            _ => Err(Fail::protocol(format!("{k} is not true or false."))),
        };
        let method = job.args.get("method").map_or(Ok("zeros"), |_| job.text("method"))?;
        if !["zeros", "random"].contains(&method) {
            return Err(Fail::protocol("The method is not zeros or random."));
        }
        Ok(Request {
            paths: list.iter().map(path).collect::<Result<_, _>>()?,
            method: method.into(),
            passes: Some(job.num("passes", 1)?).filter(|n| (1..=7).contains(n)).ok_or_else(|| Fail::protocol("passes is not 1 to 7."))?,
            all_links: match job.args.get("links").map_or(Ok("skip"), |_| job.text("links"))? {
                "skip" => false,
                "all" => true,
                _ => return Err(Fail::protocol("links is not skip or all.")),
            },
            delete_anyway: flag("delete_anyway")?,
        })
    }
}

#[derive(Default)]
struct Plan {
    files: Vec<Entry>,
    /// Each folder comes after the folder that holds it.
    folders: Vec<(PathBuf, Info)>,
    links: Vec<(PathBuf, Info)>,
    refused: Vec<(PathBuf, &'static str)>,
    /// (path, code, what a person reads)
    problems: Vec<(PathBuf, &'static str, String)>,
}
impl Plan {
    fn bytes(&self) -> u64 {
        self.files.iter().filter(|f| f.what == What::Wipe).map(|f| f.info.size + f.streams.iter().map(|s| s.1).sum::<u64>()).sum()
    }
    fn count(&self, what: What) -> usize {
        self.files.iter().filter(|f| f.what == what).count()
    }
    fn hash(&self, r: &Request) -> String {
        let mut h = blake3::Hasher::new();
        let mut add = |b: &[u8]| {
            h.update(&(b.len() as u64).to_le_bytes());
            h.update(b);
        };
        add(json!([r.method, r.passes, r.all_links, r.delete_anyway]).to_string().as_bytes());
        for f in &self.files {
            add(f.path.as_os_str().as_encoded_bytes());
            let streams: Vec<Value> = f.streams.iter().map(|s| json!([s.0.to_string_lossy(), s.1])).collect();
            add(json!([f.info.id, f.info.size, f.info.mtime, f.info.links, f.what as u8, streams]).to_string().as_bytes());
        }
        for (p, i) in self.folders.iter().chain(&self.links) {
            add(p.as_os_str().as_encoded_bytes());
            add(json!(i.id).to_string().as_bytes());
        }
        h.finalize().to_hex().to_string()
    }
}

/// The path without a link in its folders. The item itself can be a link: it stays one.
fn real(p: &Path) -> io::Result<(PathBuf, Info)> {
    let i = sys::stat(p)?;
    let path = match (i.kind, p.parent(), p.file_name()) {
        (Kind::Link, Some(up), Some(name)) => fs::canonicalize(up)?.join(name),
        _ => fs::canonicalize(p)?,
    };
    Ok((path, i))
}
/// The form for a comparison.
fn plain(p: &Path) -> PathBuf {
    PathBuf::from(folded(&p.to_string_lossy(), cfg!(windows)))
}

/// Only a test has a fence.
fn inside_fence(copier: &Copier, path: &Path) -> bool {
    copier.hooks.fence.as_ref().is_none_or(|f| fs::canonicalize(f).is_ok_and(|f| path != f && path.starts_with(&f)))
}

/// Why the user can't wipe this item. The list has the real paths of the places that the system needs.
fn refusal(path: &Path, i: &Info, places: &[(PathBuf, bool)], mounts: &HashSet<PathBuf>) -> Option<&'static str> {
    let Some(up) = path.parent().filter(|_| !mounts.contains(path)) else { return Some("root") };
    // another volume can be in a folder
    if i.kind == Kind::Folder && sys::stat(up).is_ok_and(|u| u.id.0 != i.id.0) {
        return Some("root");
    }
    let own = plain(path);
    if i.kind != Kind::Link && places.iter().any(|(p, inside)| p.starts_with(&own) || *inside && own.starts_with(p)) || sys::starts_system(path, i) {
        return Some("system");
    }
    if i.kind == Kind::Link && places.iter().any(|(p, inside)| *inside && own.starts_with(p)) {
        return Some("system");
    }
    None
}

fn scan(copier: &Copier, r: &Request, meter: &mut Meter) -> Result<Plan, Fail> {
    let mut places: Vec<(PathBuf, bool)> = Vec::new();
    for (p, inside) in sys::protected() {
        // both forms: "/bin" is a link to "/usr/bin"
        places.extend(sys::long(&p.to_string_lossy()).map(|p| (plain(&p), inside)));
        places.extend(fs::canonicalize(&p).ok().map(|p| (plain(&p), inside)));
    }
    places.extend(fs::canonicalize(&copier.dir).ok().map(|p| (plain(&p), true)));
    places.extend(std::env::current_exe().ok().and_then(|p| fs::canonicalize(p.parent()?).ok()).map(|p| (plain(&p), true)));
    places.extend(copier.hooks.protected.iter().filter_map(|p| fs::canonicalize(p).ok()).map(|p| (plain(&p), true)));
    // another folder of the same file system has the same volume, so only the list of the system shows it
    let mounts: HashSet<PathBuf> = sys::mount_points().into_iter().chain(copier.hooks.mounts.iter().filter_map(|p| fs::canonicalize(p).ok())).collect();
    let mut plan = Plan::default();
    let mut top: Vec<(PathBuf, Info)> = Vec::new();
    for p in &r.paths {
        match real(p) {
            Ok((path, _)) if !inside_fence(copier, &path) => plan.refused.push((path, "fence")),
            Ok((path, i)) => match refusal(&path, &i, &places, &mounts) {
                Some(why) => plan.refused.push((path, why)),
                None => top.push((path, i)),
            },
            Err(e) => plan.problems.push((p.clone(), code_of(&e), text_of(code_of(&e), "read", &e))),
        }
    }
    // a file can be in the list and also in a folder of the list
    top.sort_by(|a, b| a.0.cmp(&b.0));
    top.dedup_by(|a, b| a.0 == b.0);
    let folders: Vec<PathBuf> = top.iter().filter(|t| t.1.kind == Kind::Folder).map(|t| t.0.clone()).collect();
    top.retain(|t| !t.0.ancestors().skip(1).any(|a| folders.binary_search_by(|f| f.as_path().cmp(a)).is_ok()));
    let mut volumes: HashMap<u64, (u64, bool)> = HashMap::new();
    let mut stack: Vec<(PathBuf, Info)> = top.into_iter().rev().collect();
    let mut hard: HashMap<(u64, u64), u64> = HashMap::new();
    let mut seen = 0u64;
    while let Some((path, info)) = stack.pop() {
        go(meter)?;
        seen += 1;
        if seen % 256 == 0 {
            meter.files = seen;
            meter.say(false);
        }
        let problem = |e: &io::Error| (path.clone(), code_of(e), text_of(code_of(e), "read", e));
        match info.kind {
            Kind::Link => plan.links.push((path, info)),
            Kind::Other => plan.problems.push((path, "other", "This is a device, a pipe or a socket.".into())),
            Kind::Folder => {
                match fs::read_dir(&path) {
                    Err(e) => plan.problems.push(problem(&e)),
                    Ok(list) => {
                        let mut inner = Vec::new();
                        for e in list {
                            let one = e.and_then(|e| Ok((sys::stat(&e.path())?, e.path())));
                            match one {
                                // another file system starts here
                                Ok((i, p)) if i.kind != Kind::Link && i.id.0 != info.id.0 || mounts.contains(&p) => plan.refused.push((p, "root")),
                                Ok((i, p)) => inner.push((p, i)),
                                Err(e) => plan.problems.push(problem(&e)),
                            }
                        }
                        inner.sort_by(|a, b| b.0.cmp(&a.0));
                        stack.extend(inner);
                    }
                }
                plan.folders.push((path, info));
            }
            Kind::File => {
                let (cluster, moves) = match volumes.get(&info.id.0) {
                    Some(v) => *v,
                    None => {
                        let mut v = sys::volume(&path).map_err(|e| fail_of(&e, "read"))?;
                        if let Some(f) = &copier.hooks.volume {
                            f(&path, &mut v);
                        }
                        *volumes.entry(info.id.0).or_insert((v.cluster, sys::always_moves(&v.fs)))
                    }
                };
                let moves = if moves { Ok(Some("copy_on_write")) } else { sys::moves(&path, &info) };
                let what = match moves {
                    Ok(None) => What::Wipe,
                    Ok(Some(why)) => {
                        plan.problems.push((path.clone(), "not_in_place", format!("The file is {}, so new data goes to another place of the disk.", why.replace('_', " "))));
                        if r.delete_anyway { What::Delete } else { What::Skip }
                    }
                    Err(e) => {
                        plan.problems.push(problem(&e));
                        What::Skip
                    }
                };
                let streams = if cfg!(windows) && what == What::Wipe {
                    match sys::extras(&path, false) {
                        Ok(l) => l.into_iter().map(|x| (x.name, x.size)).collect(),
                        Err(e) => {
                            plan.problems.push(problem(&e));
                            plan.files.push(Entry { path, info, what: What::Skip, streams: Vec::new(), cluster });
                            continue;
                        }
                    }
                } else {
                    Vec::new()
                };
                if info.links > 1 {
                    *hard.entry(info.id).or_default() += 1;
                }
                plan.files.push(Entry { path, info, what, streams, cluster });
            }
        }
    }
    // the data of a file that has names outside of the list
    for f in plan.files.iter_mut().filter(|f| f.info.links > 1) {
        let inside = hard.get(&f.info.id).copied().unwrap_or(0);
        if inside >= f.info.links && known_id(f.info.id) {
            continue;
        }
        plan.problems.push((f.path.clone(), "hard_link", format!("The file has {} more names. They are the same data.", f.info.links.saturating_sub(inside))));
        if !r.all_links {
            f.what = What::Skip;
        }
    }
    Ok(plan)
}

fn rows(job: &Job, plan: &Plan) {
    for (p, why) in plan.refused.iter().take(MOST_ROWS as usize) {
        job.row(clip(json!({"path": sys::show(p), "problem": "refused", "why": why})));
    }
    let mut counts: HashMap<&str, u64> = HashMap::new();
    for (p, code, text) in &plan.problems {
        let n = counts.entry(code).or_default();
        *n += 1;
        if *n <= MOST_ROWS {
            job.row(clip(json!({"path": sys::show(p), "problem": code, "text": text})));
        }
    }
}

fn of_code(plan: &Plan, code: &str) -> usize {
    plan.problems.iter().filter(|p| p.1 == code).count()
}

pub fn plan(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["paths", "method", "passes", "links", "delete_anyway"])?;
    let r = Request::read(job)?;
    let _seen = sys::Placeholders::seen();
    let mut meter = Meter::new(job, 0);
    meter.phase = "scan";
    let p = scan(copier, &r, &mut meter)?;
    rows(job, &p);
    let (hard, moved) = (of_code(&p, "hard_link"), of_code(&p, "not_in_place"));
    let work = p.count(What::Wipe) + p.count(What::Delete) + p.folders.len() + p.links.len();
    Ok(json!({
        "plan": p.hash(&r), "can_run": p.refused.is_empty() && work > 0,
        "files": p.count(What::Wipe), "folders": p.folders.len(), "links": p.links.len(), "bytes": p.bytes(),
        "delete_only": p.count(What::Delete), "skipped": p.count(What::Skip),
        "refused": p.refused.len(), "hard_links": hard, "not_in_place": moved, "errors": p.problems.len() - hard - moved,
        "method": r.method, "passes": r.passes,
    }))
}

/// Writes `len` bytes over the start of the file, once for each pass.
fn overwrite(copier: &Copier, path: &Path, f: &mut File, len: u64, r: &Request, meter: &mut Meter) -> Result<(), Fail> {
    let mut buf = Aligned::new(BLOCK.min(len.max(1) as usize).next_multiple_of(4096));
    for _ in 0..r.passes {
        let mut fill = Fill::new(&r.method)?;
        f.seek(SeekFrom::Start(0)).map_err(|e| fail_of(&e, "write"))?;
        let mut done = 0;
        while done < len {
            go(meter)?;
            let n = (len - done).min(buf.len() as u64) as usize;
            fill.next(&mut buf[..n]);
            let fault = copier.hooks.write.as_ref().and_then(|w| w(path, done));
            fault.map_or_else(|| f.write_all(&buf[..n]), Err).map_err(|e| fail_of(&e, "write"))?;
            done += n as u64;
            meter.add(n as u64);
        }
        // the system must not join two passes
        f.sync_all().map_err(|e| fail_of(&e, "write"))?;
    }
    Ok(())
}

/// A random name with about the same length, so the old name goes away in the folder too. Then the item goes.
fn vanish(path: &Path, folder: bool) -> io::Result<()> {
    let old = path.file_name().map_or(8, |n| n.to_string_lossy().chars().count());
    let mut raw = [0u8; 32];
    let mut at = path.to_path_buf();
    for _ in 0..3 {
        if crate::image::random(&mut raw).is_err() {
            break;
        }
        let new = path.with_file_name(&crate::image::hex(&raw)[..old.clamp(8, 64)]);
        // the name is not worth a stop: the data is gone
        if sys::rename(path, &new, false).is_ok() {
            at = new;
            break;
        }
    }
    if folder { sys::remove_folder(&at) } else { fs::remove_file(&at) }
}

/// What happened to the data of a file when its work ended with an error.
struct Broken {
    fail: Fail,
    changed: bool,
}
impl From<Fail> for Broken {
    fn from(fail: Fail) -> Broken {
        Broken { fail, changed: false }
    }
}

fn wipe(copier: &Copier, e: &Entry, r: &Request, meter: &mut Meter) -> Result<(), Broken> {
    let say = |e: io::Error| fail_of(&e, "write");
    let attrs = sys::writable(&e.path);
    let begin = meter.done;
    let mut work = || -> Result<(), Fail> {
        // the open for a write already moves the data of a compressed system file
        if sys::moves(&e.path, &sys::stat(&e.path).map_err(say)?).map_err(say)?.is_some() {
            return Err(Fail::new("changed", "The file changed after the plan, so it stays."));
        }
        // no other program can write it from here
        let mut f = sys::open_part(&e.path, false).map_err(say)?;
        let i = sys::stat_file(&f).map_err(say)?;
        // a new name of the file is one that the user did not see
        if i.kind != Kind::File || i.id != e.info.id || i.size != e.info.size || i.mtime != e.info.mtime || i.links != e.info.links {
            return Err(Fail::new("changed", "The file changed after the plan, so it stays."));
        }
        let slack = if e.info.size > 0 { sys::slack(e.info.size, e.cluster) } else { 0 };
        for (name, size) in e.streams.iter().filter(|s| s.1 > 0) {
            let mut s = sys::open_part(&sys::stream_path(&e.path, name), false).map_err(say)?;
            overwrite(copier, &e.path, &mut s, *size, r, meter)?;
            s.set_len(0).and_then(|()| s.sync_all()).map_err(say)?;
        }
        overwrite(copier, &e.path, &mut f, e.info.size + slack, r, meter)?;
        f.set_len(0).and_then(|()| f.sync_all()).map_err(say)
    };
    work().map_err(|fail| {
        let changed = meter.done > begin;
        if let Some(a) = attrs.filter(|_| !changed) {
            restore(&e.path, a);
        }
        Broken { fail, changed }
    })
}
/// A folder can have data streams too.
fn folder_streams(copier: &Copier, path: &Path, r: &Request, meter: &mut Meter) -> Result<(), Fail> {
    if !cfg!(windows) {
        return Ok(());
    }
    for x in sys::extras(path, false).map_err(|e| fail_of(&e, "read"))? {
        let mut s = sys::open_part(&sys::stream_path(path, &x.name), false).map_err(|e| fail_of(&e, "write"))?;
        overwrite(copier, path, &mut s, x.size, r, meter)?;
        s.set_len(0).and_then(|()| s.sync_all()).map_err(|e| fail_of(&e, "write"))?;
    }
    Ok(())
}

#[cfg(windows)]
fn restore(p: &Path, attrs: u32) {
    let _ = sys::set_attrs(p, attrs);
}
#[cfg(not(windows))]
fn restore(_: &Path, _: u32) {}

pub fn run(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["paths", "method", "passes", "links", "delete_anyway", "plan"])?;
    let started = Instant::now();
    let want = job.text("plan")?.to_string();
    let r = Request::read(job)?;
    let _seen = sys::Placeholders::seen();
    let mut meter = Meter::new(job, 0);
    meter.phase = "scan";
    let p = scan(copier, &r, &mut meter)?;
    if p.hash(&r) != want {
        return Err(Fail::new("changed", "The files or the choices changed since the plan. Make a new plan."));
    }
    if let Some((path, _)) = p.refused.first() {
        return Err(Fail::new("refused", format!("Conqueror doesn't erase {}.", sys::show(path))));
    }
    let mut all = p.files.iter().map(|f| &f.path).chain(p.folders.iter().chain(&p.links).map(|f| &f.0));
    if copier.hooks.fence.is_some() && !all.all(|p| inside_fence(copier, p)) {
        return Err(Fail::new("refused", "An item is outside of the folder of the test."));
    }
    let mut disks: Vec<String> = Vec::new();
    for v in r.paths.iter().filter_map(|p| p.parent()).filter_map(|p| sys::volume(p).ok()) {
        if !disks.contains(&v.disk) {
            disks.push(v.disk);
        }
    }
    let mut raw = [0; 8];
    crate::image::random(&mut raw)?;
    let ticket = Ticket::new(copier, &format!("wipe-{}", crate::image::hex(&raw)))?;
    meter.phase = "waiting";
    if !ticket.wait(disks, job, &mut meter) {
        return Err(Fail::stopped());
    }
    meter.phase = "wipe";
    meter.files = 0;
    meter.total = p.bytes().saturating_mul(r.passes);
    let (mut files, mut folders, mut links, mut deleted, mut errors, mut bytes) = (0u64, 0u64, 0u64, 0u64, 0u64, 0u64);
    let mut stopped = false;
    let mut problem = |path: &Path, code: &str, text: &str, partial: bool| {
        errors += 1;
        if errors <= MOST_ROWS {
            job.row(clip(json!({"path": sys::show(path), "problem": code, "text": text, "partial": partial})));
        }
    };
    // a file with two names in the list: its data goes once
    let mut done: HashMap<(u64, u64), bool> = HashMap::new();
    for e in p.files.iter().filter(|e| e.what != What::Skip) {
        if go(&mut meter).is_err() {
            stopped = true;
            break;
        }
        meter.file = sys::show(&e.path);
        let again = e.info.links > 1 && known_id(e.info.id);
        let base = meter.done;
        let result = match (e.what, again.then(|| done.get(&e.info.id)).flatten()) {
            (What::Wipe, None) => wipe(copier, e, &r, &mut meter),
            (What::Wipe, Some(false)) => Err(Fail::new("io", "The data of this file is still there under another name.").into()),
            _ => match sys::stat(&e.path) {
                Ok(i) if i.kind == Kind::File && i.id == e.info.id => {
                    sys::writable(&e.path);
                    Ok(())
                }
                _ => Err(Fail::new("changed", "The file changed after the plan, so it stays.").into()),
            },
        };
        if again {
            done.entry(e.info.id).or_insert(result.is_ok());
        }
        bytes += meter.done - base;
        match result {
            Ok(()) => match vanish(&e.path, false) {
                Ok(()) if e.what == What::Wipe => files += 1,
                Ok(()) => deleted += 1,
                Err(x) => problem(&e.path, code_of(&x), &text_of(code_of(&x), "write", &x), e.what == What::Wipe),
            },
            Err(b) if b.fail.code == "stopped" => {
                if b.changed {
                    problem(&e.path, "stopped", "A part of this file is overwritten.", true);
                }
                stopped = true;
                break;
            }
            Err(b) => problem(&e.path, b.fail.code, &b.fail.text, b.changed),
        }
        meter.files = files + deleted;
    }
    for (path, i) in p.links.iter().filter(|_| !stopped) {
        match sys::stat(path) {
            Ok(n) if n.kind == Kind::Link && n.id == i.id => match sys::remove_link(path) {
                Ok(()) => links += 1,
                Err(x) => problem(path, code_of(&x), &text_of(code_of(&x), "write", &x), false),
            },
            _ => problem(path, "changed", "The link changed after the plan, so it stays.", false),
        }
    }
    for (path, i) in p.folders.iter().rev().filter(|_| !stopped) {
        // a folder with a file that stays is not a problem of its own
        let empty = fs::read_dir(path).is_ok_and(|mut l| l.next().is_none());
        if !empty || !sys::stat(path).is_ok_and(|n| n.kind == Kind::Folder && n.id == i.id) {
            continue;
        }
        if let Err(f) = folder_streams(copier, path, &r, &mut meter) {
            problem(path, f.code, &f.text, true);
            continue;
        }
        match vanish(path, true) {
            Ok(()) => folders += 1,
            Err(x) => problem(path, code_of(&x), &text_of(code_of(&x), "write", &x), false),
        }
    }
    let skipped = p.count(What::Skip) as u64;
    let left = p.folders.len() as u64 - folders;
    let word = if stopped {
        "stopped"
    } else if errors + skipped + left > 0 {
        "not_complete"
    } else {
        "complete"
    };
    Ok(json!({
        "result": word, "files": files, "folders": folders, "links": links, "delete_only": deleted, "skipped": skipped, "folders_left": left,
        "errors": errors, "written": bytes, "method": r.method, "passes": r.passes, "seconds": started.elapsed().as_secs(),
    }))
}
