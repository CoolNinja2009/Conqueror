//! `ConquerorDiskWrite session`: the operations `write_plan` and `write_apply` of docs/notes/disks-write-protocol.md on the standard input
//! and output, and `care` of docs/notes/disks-read-protocol.md. Linux uses it as root (pkexec). On Windows, ConquerorAdmin does this work (src/plat/win/disks_writer.c), with the same rules.
//!
//! The session trusts nothing in a request. It finds each disk by its identity, makes the paths and the `expect` itself, and the engine
//! examines all of it again. One plan is good for one apply. The end of the input is a stop: a job ends at a safe place, never by force.
//! The state of the disks, the unmount and the growth come from `Host`, so the tests can use files and memory.
use std::any::Any;
use std::io::{BufRead, BufReader, Read, Write};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::Path;
use std::sync::atomic::Ordering;
use std::sync::{Arc, Mutex, MutexGuard};
use std::time::Instant;

use serde_json::{json, Map, Value};
use zeroize::Zeroize;

use super::dev::Sys;
use super::care::{self, Care};
use super::{change, event, media, multi, pc_start, plan, pools, request, run, Control};
use super::iscsi::{self, Ask};
use crate::job::{Fail, Out};
use crate::table;

const LINE: u64 = 65536;
/// The longest answer. The client reads lines of at most 64 KiB.
const ANSWER: usize = 60_000;
const TABLE: u64 = 4 << 20;
const MOST_TARGETS: usize = 8;
/// `clear` and `layout` have no source, so more disks can be in work.
const MOST_CHANGED: usize = 16;
const MIB: u64 = 1 << 20;

/// A disk of the system, from facts that need no open.
#[derive(Debug, Clone, Default)]
pub struct Found {
    pub path: String,
    pub serials: Vec<String>,
    pub size: u64,
}

/// The part of a disk that a job needs for itself, as ranges (offset, length).
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Area {
    Disk,
    /// The rest of the disk stays, but no other partition can be mounted: the system must read the new table at once.
    Part(u64, u64),
    /// The other partitions stay in use.
    Shared(Vec<(u64, u64)>),
}

/// What the session needs from the system besides `Sys`.
pub trait Host: Send + Sync {
    fn sys(&self, sector: u32) -> Arc<dyn Sys + Send + Sync>;
    fn disks(&self) -> Result<Vec<Found>, Fail>;
    /// Tests: a usual file can be a disk.
    fn images(&self) -> bool {
        false
    }
    /// A text that is different for each disk that arrives, also in the same place.
    fn stamp(&self, _path: &str) -> String {
        String::new()
    }
    /// While the value lives, the path stays with this disk.
    fn hold(&self, path: &str) -> Result<Box<dyn Any + Send>, Fail>;
    /// The devices on the disk that `release` cannot free.
    fn stuck(&self, path: &str, area: &Area) -> Result<Vec<String>, Fail>;
    /// Unmounts the file systems of the area. An error with the code `locked` when a program uses one of them.
    fn release(&self, path: &str, area: &Area) -> Result<(), Fail>;
    /// One job at a time on the PC.
    fn lock(&self) -> Result<Box<dyn Any + Send>, Fail>;
    /// The charge in percent, when it is too low for a long job.
    fn battery(&self) -> Option<u32> {
        None
    }
    /// The ext file system in this partition gets all of its space.
    fn grow(&self, path: &str, start: u64, length: u64) -> Result<(), Fail>;
    /// RAID, LVM, Btrfs, ZFS and folders (pools/mod.rs). None: this system has none of them.
    fn pools(&self) -> Option<Arc<dyn pools::System>> {
        None
    }
    /// The care of a disk (care.rs). `go` tells about a stop. The result has the members of the answer.
    fn care(&self, _path: &str, _care: &Care, _go: &dyn Fn() -> Result<(), Fail>) -> Result<Value, Fail> {
        Err(Fail::unsupported("This system has no care of disks."))
    }
    /// The disks of a server in the network (iscsi.rs). The result has the members of the answer.
    fn iscsi(&self, _ask: &Ask) -> Result<Value, Fail> {
        Err(Fail::unsupported("This system has no network disks."))
    }
}

/// The identity of a disk in a request.
#[derive(Debug, Clone, Default)]
pub(super) struct Want {
    image: Option<(String, u32)>,
    path: String,
    serial: String,
    size: u64,
    guid: String,
    style: String,
}

/// A disk that the session found.
#[derive(Clone)]
pub(super) struct Known {
    want: Want,
    pub(super) path: String,
    pub(super) stamp: String,
    expect: Value,
}

struct Saved {
    number: u64,
    can_apply: bool,
    writes: bool,
    area: Area,
    sector: u32,
    source: Option<Known>,
    targets: Vec<Known>,
    /// The request without `do` and `plan`. It can have the password of an image.
    body: Map<String, Value>,
    hash: String,
}
impl Drop for Saved {
    fn drop(&mut self) {
        if let Some(Value::String(s)) = self.body.get_mut("source").and_then(|s| s.pointer_mut("/image/password")) {
            s.zeroize();
        }
    }
}

struct Work {
    id: i64,
    turn: u64,
    apply: bool,
    control: Arc<Control>,
}

#[derive(Default)]
struct State {
    plans: u64,
    turns: u64,
    plan: Option<Saved>,
    work: Option<Work>,
}

struct Session {
    host: Arc<dyn Host>,
    out: Out,
    state: Mutex<State>,
    pools: pools::Kept,
}

// ---- small helpers -----------------------------------------------------------------------------------------------------------------

pub(super) fn text(o: &Map<String, Value>, key: &str) -> Result<String, Fail> {
    o.get(key).and_then(Value::as_str).filter(|s| !s.contains('\0')).map(str::to_string).ok_or_else(|| Fail::protocol(format!("{key} is not a text.")))
}
pub(super) fn object<'a>(v: Option<&'a Value>, what: &str, known: &[&str]) -> Result<&'a Map<String, Value>, Fail> {
    let o = v.and_then(Value::as_object).ok_or_else(|| Fail::protocol(format!("{what} is not an object.")))?;
    match o.keys().find(|k| !known.contains(&k.as_str())) {
        Some(k) => Err(Fail::protocol(format!("Unknown member of {what}: {k}."))),
        None => Ok(o),
    }
}

/// The full path of a file, and never of a device.
fn full_path(p: &str) -> Result<&Path, Fail> {
    let device = ["/dev/", "/proc/", "/sys/", "\\\\.\\", "\\\\?\\"].iter().any(|d| p.starts_with(d));
    Some(Path::new(p)).filter(|f| f.is_absolute() && !device && !p.contains('\0')).ok_or_else(|| Fail::protocol("The file needs a full path, and it can't be a device."))
}

/// Opens a usual file for reading. A link, a pipe or a device in its place is refused, and the open does not wait.
fn usual_file(path: &Path) -> Result<std::fs::File, Fail> {
    let mut o = std::fs::OpenOptions::new();
    o.read(true);
    #[cfg(unix)]
    std::os::unix::fs::OpenOptionsExt::custom_flags(&mut o, libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC);
    let f = o.open(path)?;
    if f.metadata()?.is_file() { Ok(f) } else { Err(Fail::protocol("This is not a usual file.")) }
}

/// The saved table in a file. The plan examines it.
fn saved_table(path: &str) -> Result<Value, Fail> {
    let mut b = Vec::new();
    usual_file(full_path(path)?)?.take(TABLE + 1).read_to_end(&mut b)?;
    let v: Option<Value> = if b.len() as u64 <= TABLE { serde_json::from_slice(&b).ok() } else { None };
    v.filter(|v| v.is_object() && super::tables::load(v).is_ok()).ok_or_else(|| Fail::new("format", "The file has no saved partition table."))
}

/// The object of an image, with the real path of its file.
fn image_of(v: &Value) -> Result<Value, Fail> {
    let o = object(Some(v), "image", &["path", "format", "password"])?;
    let path = text(o, "path")?;
    let path = real_file(&path)?;
    let mut out = Map::new();
    out.insert("path".into(), json!(path));
    for key in ["format", "password"].into_iter().filter(|k| o.contains_key(*k)) {
        out.insert(key.into(), json!(text(o, key)?));
    }
    Ok(Value::Object(out))
}

pub(super) fn want_of(v: Option<&Value>, images: bool) -> Result<Want, Fail> {
    let o = object(v, "disk", &["path", "number", "serial", "model", "size", "guid", "style", "image", "sector"])?;
    if o.contains_key("image") {
        let sector = o.get("sector").map_or(Some(512), Value::as_u64).filter(|s| [512, 4096].contains(s));
        let path = text(o, "image")?;
        return match sector {
            Some(s) if images && full_path(&path).is_ok() => Ok(Want { image: Some((path, s as u32)), ..Default::default() }),
            _ => Err(Fail::protocol("The disk of the request is not valid.")),
        };
    }
    text(o, "model")?;
    let w = Want {
        image: None,
        path: text(o, "path")?,
        serial: text(o, "serial")?,
        size: o.get("size").and_then(Value::as_u64).filter(|s| *s > 0).ok_or_else(|| Fail::protocol("The disk of the request has no size."))?,
        guid: if o.get("guid").is_none_or(Value::is_null) { String::new() } else { text(o, "guid")?.to_ascii_lowercase() },
        style: text(o, "style")?,
    };
    match w.style.as_str() {
        "blank" | "mbr" | "gpt" => Ok(w),
        "other" => Err(Fail::unsupported("Conqueror can't read the layout of this kind of disk.")),
        _ => Err(Fail::protocol("The style of the disk is not valid.")),
    }
}

/// The first difference between the disk of the request and a disk of the system. The model is not a part of it: UDisks2, udev and the
/// kernel give different texts for one disk.
fn other(w: &Want, seen: &Value) -> Option<&'static str> {
    let style = seen["style"].as_str().unwrap_or_default();
    if seen["size"] != w.size {
        return Some("size");
    }
    // Conqueror shows a file system without a table as "mbr" on Linux
    if style != w.style && !(w.style == "mbr" && style == "blank") {
        return Some("partition style");
    }
    (style == "gpt" && !seen["guid"].as_str().unwrap_or_default().eq_ignore_ascii_case(&w.guid)).then_some("disk GUID")
}

fn known(host: &dyn Host, want: Want, path: String, sector: u32) -> Result<Known, Fail> {
    let seen = plan::identify(&*host.sys(sector), &path)?;
    if want.image.is_none() {
        if let Some(what) = other(&want, &seen) {
            return Err(Fail::new("identity", format!("This is not the disk of the request: the {what} is different.")));
        }
    }
    let serials = seen["serials"].as_array().cloned().unwrap_or_default();
    let serial = serials.iter().find(|s| **s == want.serial).or(serials.first()).cloned().unwrap_or_else(|| json!(""));
    let expect = json!({"serial": serial, "model": seen["model"], "size": seen["size"], "sector": seen["sector"], "guid": seen["guid"], "style": seen["style"], "layout": seen["layout"]});
    Ok(Known { stamp: host.stamp(&path), want, path, expect })
}

/// What the disk is, as a text for the comparison of two plans.
pub(super) fn known_json(k: &Known) -> String {
    format!("{} {}", k.path, k.expect)
}

/// Finds the disk of a request. The path of the request never opens a disk. It is only compared, for a disk without any identity.
pub(super) fn locate(host: &dyn Host, want: &Want, target: bool) -> Result<Known, Fail> {
    if let Some((path, sector)) = &want.image {
        return known(host, want.clone(), path.clone(), *sector);
    }
    let nameless = want.serial.is_empty() && want.guid.is_empty();
    if nameless && target {
        return Err(Fail::new("identity", "The target has no serial number and no GUID, so another disk can look the same."));
    }
    let same = |d: &Found| d.size == want.size && if want.serial.is_empty() { d.serials.is_empty() } else { d.serials.contains(&want.serial) };
    let mut good = Vec::new();
    let mut bad = None;
    for d in host.disks()?.into_iter().filter(|d| same(d) && (!nameless || d.path == want.path)) {
        match known(host, want.clone(), d.path, 512) {
            Ok(k) => good.push(k),
            Err(e) => bad = Some(e),
        }
    }
    match (good.len(), bad) {
        (1, _) => Ok(good.remove(0)),
        (0, Some(e)) => Err(e),
        (0, None) => Err(Fail::new("identity", "The disk of the request isn't connected.")),
        _ => Err(Fail::new("identity", "Two disks have the same identity. Disconnect one of them.")),
    }
}

/// The rules for all disks of a plan, on what the system says now. A plan and its apply both start with it.
fn examine(host: &dyn Host, source: Option<&Want>, targets: &[Want]) -> Result<(Option<Known>, Vec<Known>), Fail> {
    let from = source.map(|w| locate(host, w, false)).transpose()?;
    let mut list: Vec<Known> = Vec::new();
    for w in targets {
        let k = locate(host, w, true)?;
        if from.as_ref().is_some_and(|f| f.path == k.path) {
            return Err(Fail::new("check", "The target is the source."));
        }
        if list.iter().any(|o| o.path == k.path) {
            return Err(Fail::protocol("Two targets are one disk."));
        }
        list.push(k);
    }
    Ok((from, list))
}

fn part_name(all: &[String]) -> String {
    let mut t = all.iter().take(4).cloned().collect::<Vec<_>>().join(", ");
    if all.len() > 4 {
        t.push_str(" and others");
    }
    t
}

// ---- plan --------------------------------------------------------------------------------------------------------------------------

/// What an operation without a source uses of its disk.
#[derive(Clone, Copy, PartialEq)]
enum Scope {
    /// Full disks: up to `MOST_CHANGED`.
    Disks,
    /// The partitions that the request names, on one disk.
    Parts,
    /// The free space between the partitions of one disk.
    Gaps,
    /// A small part of one disk: a repair of its table or its start code.
    One,
}

/// The members of the operations without a source, besides `op` and `targets`.
fn change_of(a: &Value, op: &str) -> Option<(Scope, &'static [&'static str])> {
    let word = |k: &str| a.get(k).and_then(Value::as_str).unwrap_or_default();
    let erased = match (op, word("what"), word("method")) {
        ("erase", "partition", _) | ("purge", _, "bitlocker_key" | "luks_key") => Scope::Parts,
        ("erase", "gaps", _) => Scope::Gaps,
        _ => Scope::Disks,
    };
    Some(match op {
        "edit" => (Scope::Parts, &["edits"]),
        "serial" => (Scope::Parts, &["number", "start", "serial"]),
        "logical" => (Scope::Parts, &["number", "start", "to"]),
        "clear" => (Scope::Disks, &["style"]),
        "layout" => (Scope::Disks, &["style", "parts", "from_table"]),
        "format_fat32" => (Scope::Parts, &["number", "start", "label", "cluster", "full"]),
        "erase" => (erased, &["what", "method", "passes", "verify", "number", "start"]),
        "purge" => (erased, &["method", "passes", "number", "start"]),
        "media_raw" => (Scope::Disks, &["file", "sha256"]),
        "media_files" => (Scope::Disks, &["file", "sha256", "label"]),
        "media_windows" => (Scope::Disks, &["file", "sha256", "label", "scheme", "unattend"]),
        "media_linux" => (Scope::Disks, &["file", "sha256", "persist", "kind"]),
        "media_pi" => (Scope::Disks, &["file", "sha256", "host", "user", "password", "ssid", "psk", "country", "ssh"]),
        "media_multi" => (Scope::Disks, &["items"]),
        "table_add" => (Scope::One, &["start", "length", "type", "undo"]),
        "gpt_repair" => (Scope::One, &["keep", "undo"]),
        "mbr_code" => (Scope::One, &["undo"]),
        "boot_repair" => (Scope::Parts, &["number", "start", "from", "undo"]),
        "mft_mirror" | "fat_repair" | "ext4_super" => (Scope::Parts, &["number", "start", "undo"]),
        "to_basic" => (Scope::One, &["style", "undo"]),
        "undo" => (Scope::One, &["file"]),
        _ => return None,
    })
}

/// The real path of a file in a request.
fn real_file(path: &str) -> Result<String, Fail> {
    let real = std::fs::canonicalize(full_path(path)?)?;
    // Windows gives a path with `\\?\`, and only the tests come here
    let path = if cfg!(windows) { path } else { real.to_str().ok_or_else(|| Fail::protocol("The path of the file is not UTF-8."))? };
    usual_file(full_path(path)?)?;
    Ok(path.to_string())
}

/// The ISO files of a stick with several systems, each with its real path.
fn real_items(v: &Value) -> Result<Value, Fail> {
    let list = v.as_array().filter(|l| (1..=multi::MOST).contains(&l.len())).ok_or_else(|| Fail::protocol("The request has no ISO files, or too many."))?;
    let one = |v: &Value| {
        let mut o = object(Some(v), "item", &["file", "sha256", "persist"])?.clone();
        o.insert("file".into(), json!(real_file(&text(&o, "file")?)?));
        Ok(Value::Object(o))
    };
    list.iter().map(one).collect::<Result<Vec<_>, Fail>>().map(Value::Array)
}

/// The number and the start of a partition in a request. The start is necessary: a number alone can be another partition by now.
fn place(v: &Value) -> Result<(u64, u64), Fail> {
    let n = |k: &str| v.get(k).and_then(Value::as_u64);
    n("number").filter(|n| *n <= u64::from(u32::MAX)).zip(n("start")).ok_or_else(|| Fail::protocol("The request has no partition, or it has no start."))
}

/// What the user saw is what the disk has now.
fn same_places(host: &dyn Host, k: &Known, sector: u32, places: &[(u64, u64)]) -> Result<(), Fail> {
    if places.is_empty() {
        return Ok(());
    }
    let dev = host.sys(sector).open(&k.path, sector)?;
    let t = table::read(&*dev);
    let parts = t.partitions(&*dev);
    let there = |p: &(u64, u64)| parts.iter().any(|q| (u64::from(q.n), q.start) == *p) || t.style == table::Style::None && *p == (0, 0);
    if places.iter().all(there) { Ok(()) } else { Err(Fail::new("identity", "The partition isn't at its place anymore.")) }
}

/// The disk of the running system is never a target of a change, also when the engine permits a small one.
pub(super) fn no_system(host: &dyn Host, k: &Known, sector: u32) -> Result<(), Fail> {
    if host.sys(sector).facts(&k.path)?.system { Err(Fail::new("check", "The running system uses this disk.")) } else { Ok(()) }
}

/// The targets and the body of an operation without a source: the rules of `parse_change` in src/plat/win/disks_writer.c.
fn plan_change(host: &dyn Host, a: &Value, op: &str, scope: Scope, known: &[&str], control: &Control, out: &Out) -> Result<(Saved, Value), Fail> {
    let a = object(Some(a), "args", &[&["op", "targets"], known].concat())?;
    let part = scope == Scope::Parts;
    let most = if scope == Scope::Disks { MOST_CHANGED } else { 1 };
    let wanted = a.get("targets").and_then(Value::as_array).filter(|t| (1..=most).contains(&t.len())).ok_or_else(|| Fail::protocol("The request has no targets, or too many."))?;
    let targets = wanted.iter().map(|t| want_of(Some(t), host.images())).collect::<Result<Vec<_>, _>>()?;
    let places = match (op, part) {
        ("edit", _) => a.get("edits").and_then(Value::as_array).filter(|l| !l.is_empty()).ok_or_else(|| Fail::protocol("The request has no partition."))?.iter().map(place).collect::<Result<Vec<_>, _>>()?,
        (_, true) => vec![place(&Value::Object(a.clone()))?],
        _ => Vec::new(),
    };
    // the old sectors go into this file before the first write
    if known.contains(&"undo") {
        full_path(a.get("undo").and_then(Value::as_str).unwrap_or_default())?;
    }
    let mut body = Map::from_iter([("v".to_string(), json!(1)), ("op".to_string(), json!(op))]);
    for key in known.iter().filter(|k| a.contains_key(**k)) {
        let v = match (*key, a[*key].as_str().unwrap_or_default()) {
            ("from_table", path) => saved_table(path)?,
            ("file", path) => json!(real_file(path)?),
            ("items", _) => real_items(&a[*key])?,
            _ => a[*key].clone(),
        };
        body.insert(key.to_string(), v);
    }

    let (_, targets) = examine(host, None, &targets)?;
    let sector = targets[0].expect["sector"].as_u64().unwrap_or(512) as u32;
    for t in &targets {
        no_system(host, t, sector)?;
        same_places(host, t, sector, &places)?;
    }
    body.insert("targets".into(), targets.iter().map(|k| json!({"path": k.path, "expect": k.expect})).collect());
    let mut saved = Saved { number: 0, can_apply: false, writes: true, area: Area::Disk, sector, source: None, targets, body, hash: String::new() };
    let request = asked(&saved, false)?;
    let sys = host.sys(sector);
    let (mut plan, locks) = match (&request.change, &request.source) {
        (Some(c), _) => change::plan_json(&*sys, &request, c)?,
        (None, request::Source::Media(w)) => (media::plan_json(&*sys, &request, w, control, out)?, Vec::new()),
        _ => return Err(Fail::protocol("The operation isn't known.")),
    };
    plan["event"] = json!("plan");
    if scope != Scope::Disks {
        saved.area = Area::Shared(locks);
    }
    finish_plan(host, &mut saved, &mut plan)?;
    Ok((saved, plan))
}

/// The hash, and the check of the devices on the targets that a job cannot free.
fn finish_plan(host: &dyn Host, saved: &mut Saved, plan: &mut Value) -> Result<(), Fail> {
    saved.hash = plan["plan"].as_str().unwrap_or_default().to_string();
    let mut can = plan["can_apply"] == true;
    for (i, t) in saved.targets.iter().enumerate().filter(|_| saved.writes) {
        let stuck = host.stuck(&t.path, &saved.area)?;
        if !stuck.is_empty() {
            can = false;
            let check = json!({"target": i, "id": "mounted", "status": "fail", "detail": format!("{} on the target is in use.", part_name(&stuck)), "fix": "Unmount it, or lock it when it's encrypted."});
            plan["checks"].as_array_mut().map(|c| c.push(check));
        }
    }
    plan["can_apply"] = json!(can);
    saved.can_apply = can;
    Ok(())
}

/// `start_entries` has no disk. `win_start` is only on Windows, where ConquerorAdmin has the session.
fn plan_entries(host: &dyn Host, a: &Value) -> Result<(Saved, Value), Fail> {
    let a = object(Some(a), "args", &["op", "change", "restore", "undo"])?;
    let mut body = a.clone();
    body.insert("v".into(), json!(1));
    let mut saved = Saved { number: 0, can_apply: false, writes: true, area: Area::Disk, sector: 512, source: None, targets: Vec::new(), body, hash: String::new() };
    let request = asked(&saved, false)?;
    let request::Source::PcStart(w) = &request.source else { return Err(Fail::protocol("The operation isn't known.")) };
    let mut plan = pc_start::plan_json(&*host.sys(512), &request, w)?;
    finish_plan(host, &mut saved, &mut plan)?;
    Ok((saved, plan))
}

/// `newpc` changes files of one partition that stays mounted, so no disk is released and no sector is written.
fn plan_newpc(host: &dyn Host, a: &Value) -> Result<(Saved, Value), Fail> {
    let a = object(Some(a), "args", &["op", "targets", "number", "start", "drivers", "undo"])?;
    let wanted = a.get("targets").and_then(Value::as_array).filter(|t| t.len() == 1).ok_or_else(|| Fail::protocol("The request has no targets, or too many."))?;
    let targets = wanted.iter().map(|t| want_of(Some(t), host.images())).collect::<Result<Vec<_>, _>>()?;
    let spot = place(&Value::Object(a.clone()))?;
    let (_, targets) = examine(host, None, &targets)?;
    let sector = targets[0].expect["sector"].as_u64().unwrap_or(512) as u32;
    no_system(host, &targets[0], sector)?;
    same_places(host, &targets[0], sector, &[spot])?;
    let mut body = a.clone();
    body.insert("v".into(), json!(1));
    body.insert("targets".into(), targets.iter().map(|k| json!({"path": k.path, "expect": k.expect})).collect());
    let mut saved = Saved { number: 0, can_apply: false, writes: false, area: Area::Disk, sector, source: None, targets, body, hash: String::new() };
    let request = asked(&saved, false)?;
    let request::Source::PcStart(w) = &request.source else { return Err(Fail::protocol("The operation isn't known.")) };
    let mut plan = pc_start::plan_json(&*host.sys(sector), &request, w)?;
    finish_plan(host, &mut saved, &mut plan)?;
    Ok((saved, plan))
}

/// The request for the engine, with its checks. The `plan` event of the engine is in the answer.
fn make_plan(host: &dyn Host, args: Option<&Value>, control: &Control, out: &Out) -> Result<(Saved, Value), Fail> {
    if let Some((a, op)) = args.and_then(|a| Some((a, a.get("op")?.as_str()?))) {
        if op == "start_entries" {
            return plan_entries(host, a);
        }
        if op == "newpc" {
            return plan_newpc(host, a);
        }
        if op == "win_start" || op == "rescue_menu" {
            return Err(Fail::unsupported("Only Windows makes the start files of Windows."));
        }
        if op == "win_usb" {
            return Err(Fail::unsupported("Only Windows puts Windows on a disk."));
        }
        if let Some((scope, known)) = change_of(a, op) {
            return plan_change(host, a, op, scope, known, control, out);
        }
    }
    let a = object(args, "args", &["op", "source", "targets", "parts", "grow", "options"])?;
    let op = text(a, "op")?;
    let source = object(a.get("source"), "source", &["disk", "image", "table"])?;
    let kind = Some(source.keys().next().map_or("", String::as_str)).filter(|_| source.len() == 1).unwrap_or_default();
    let fits = match op.as_str() {
        "clone" | "clone_part" => kind == "disk",
        "restore" | "restore_part" => kind == "image",
        "compare" => matches!(kind, "disk" | "image"),
        "table_write" => kind == "table",
        _ => return Err(Fail::protocol("The operation isn't known.")),
    };
    if !fits {
        return Err(Fail::protocol("The source doesn't agree with the operation."));
    }
    if object(a.get("options"), "options", &["mode", "new_ids", "check", "delta", "skip_bad", "clean", "style", "efi"])?.get("mode").is_none() {
        return Err(Fail::protocol("The mode of the request isn't valid."));
    }
    let wanted = a.get("targets").and_then(Value::as_array).filter(|t| (1..=MOST_TARGETS).contains(&t.len())).ok_or_else(|| Fail::protocol("The request has no targets, or too many."))?;
    let targets = wanted.iter().map(|t| want_of(Some(t), host.images())).collect::<Result<Vec<_>, _>>()?;
    let from = if kind == "disk" { Some(want_of(source.get("disk"), host.images())?) } else { None };
    let file = match kind {
        "image" => Some(("image", image_of(&source["image"])?)),
        "table" => Some(("table", saved_table(source["table"].as_str().unwrap_or_default())?)),
        _ => None,
    };

    let (source, targets) = examine(host, from.as_ref(), &targets)?;
    let sector = targets[0].expect["sector"].as_u64().unwrap_or(512) as u32;
    let disk = |k: &Known| json!({"path": k.path, "expect": k.expect});
    let mut body = Map::new();
    body.insert("v".into(), json!(1));
    body.insert("op".into(), json!(op));
    body.insert("source".into(), match (&source, file) {
        (Some(k), _) => disk(k),
        (None, Some((key, v))) => json!({key: v}),
        (None, None) => Value::Null,
    });
    body.insert("targets".into(), targets.iter().map(disk).collect());
    for key in ["parts", "grow", "options"] {
        if let Some(v) = a.get(key) {
            body.insert(key.into(), v.clone());
        }
    }
    let mut saved = Saved { number: 0, can_apply: false, writes: op != "compare", area: Area::Disk, sector, source, targets, body, hash: String::new() };
    let request = asked(&saved, false)?;
    if request.op.one_part() {
        saved.area = request.parts.first().map_or(Area::Disk, |p| Area::Part(p.start, p.length));
    }
    let mut plan = super::plan_event(&*host.sys(sector), &request)?;
    finish_plan(host, &mut saved, &mut plan)?;
    Ok((saved, plan))
}

/// The request of a run from the parts that the session made.
fn asked(s: &Saved, apply: bool) -> Result<request::Request, Fail> {
    let mut body = s.body.clone();
    body.insert("do".into(), json!(if apply { "apply" } else { "plan" }));
    if apply {
        body.insert("plan".into(), json!(s.hash));
    }
    let mut line = Value::Object(body).to_string();
    let request = request::parse(&line);
    line.zeroize();
    request
}

// ---- apply -------------------------------------------------------------------------------------------------------------------------

/// Gives each event of the engine the number of the request. A `warning` becomes a row, as ConquerorAdmin does it.
struct Relay {
    to: Out,
    id: i64,
    line: Vec<u8>,
}
impl Write for Relay {
    fn write(&mut self, b: &[u8]) -> std::io::Result<usize> {
        self.line.extend_from_slice(b);
        while let Some(end) = self.line.iter().position(|c| *c == b'\n') {
            let line: Vec<u8> = self.line.drain(..=end).collect();
            let Ok(Value::Object(mut o)) = serde_json::from_slice(&line) else { continue };
            if o.get("event").is_some_and(|e| e == "warning") {
                o = Map::from_iter([("warning".to_string(), o.get("message").cloned().unwrap_or(Value::Null))]);
                o.insert("event".into(), json!("row"));
            }
            tell(&self.to, self.id, Value::Object(o));
        }
        Ok(b.len())
    }
    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

/// One event with the number of its request.
pub(super) fn tell(out: &Out, id: i64, mut v: Value) {
    v["id"] = json!(id);
    let name = v["event"].as_str().unwrap_or_default().to_string();
    event(out, &name, v);
}

fn relay(out: &Out, id: i64) -> Out {
    Arc::new(Mutex::new(Box::new(Relay { to: out.clone(), id, line: Vec::new() })))
}

fn run_apply(host: &dyn Host, s: &Saved, id: i64, control: &Control, out: &Out) -> Result<Value, Fail> {
    if !s.can_apply {
        return Err(Fail::new("check", "The plan has a failed check."));
    }
    let _lock = if s.writes { Some(host.lock()?) } else { None };
    if let Some(p) = host.battery() {
        return Err(Fail::new("check", format!("The battery has {p}%. Connect the power supply.")));
    }
    let wants: Vec<Want> = s.targets.iter().map(|t| t.want.clone()).collect();
    let (source, targets) = examine(host, s.source.as_ref().map(|k| &k.want), &wants)?;
    let mut held = Vec::new();
    for (was, is) in s.source.iter().chain(&s.targets).zip(source.iter().chain(&targets)) {
        held.push(host.hold(&is.path)?);
        let what = if was.path != is.path || was.stamp != host.stamp(&is.path) {
            Some("place")
        } else {
            ["serial", "model", "size", "sector", "guid", "style", "layout"].into_iter().find(|k| was.expect[*k] != is.expect[*k])
        };
        if let Some(what) = what {
            return Err(Fail::new("identity", format!("The disk changed after the plan: the {what} is different. Nothing was written.")));
        }
    }
    let request = asked(s, true)?;
    let made = matches!(request.source, request::Source::Media(_));
    for t in targets.iter().filter(|_| made || request.change.is_some()) {
        no_system(host, t, s.sector)?;
    }
    control.go()?;
    if s.writes {
        for t in &s.targets {
            host.release(&t.path, &s.area)?;
        }
    }
    let start = Instant::now();
    let relay = relay(out, id);
    let sys = host.sys(s.sector);
    let mut result = match (&request.change, &request.source) {
        (Some(c), _) => change::apply(&*sys, &request, c, control, &relay)?,
        (None, request::Source::Media(w)) => media::apply(&*sys, &request, w, control, &relay)?,
        (None, request::Source::PcStart(w)) => pc_start::apply(&*sys, &request, w, control, &relay)?,
        _ => run::job(&*sys, &request, control, &relay)?,
    };
    if s.writes && !made && request.change.is_none() {
        grow_all(host, &result, id, out);
    }
    result["event"] = json!("done");
    Ok(json!({"seconds": start.elapsed().as_secs(), "result": result}))
}

/// A file system that came to a larger partition gets all of it, when the session can do this. The copy is complete without it, so a
/// failure is only a warning.
fn grow_all(host: &dyn Host, result: &Value, id: i64, out: &Out) {
    let none = Vec::new();
    for t in result["targets"].as_array().unwrap_or(&none) {
        for p in t["parts"].as_array().unwrap_or(&none) {
            let n = |k: &str| p[k].as_u64().unwrap_or(0);
            if n("start") == 0 || n("fs_size").saturating_add(MIB) > n("length") {
                continue;
            }
            let why = match p["fs"].as_str() {
                Some(fs) if fs.starts_with("ext") => host.grow(t["path"].as_str().unwrap_or_default(), n("start"), n("length")).err().map(|e| e.text),
                _ => Some(String::new()),
            };
            if let Some(why) = why {
                let line = format!("The copy is complete, but partition {} doesn't use all of its space yet. Use Resize to give it the space. {why}", p["number"]);
                tell(out, id, json!({"event": "row", "warning": line.trim_end()}));
            }
        }
    }
}

// ---- care ---------------------------------------------------------------------------------------------------------------------------

/// The rules of `work` in src/plat/win/disks_care.c. There is no plan: the care changes no file and no partition.
fn run_care(host: &dyn Host, o: &Map<String, Value>, control: &Control) -> Result<Value, Fail> {
    let care = care::parse(o.get("args"), o.get("part"))?;
    let want = want_of(o.get("disk"), host.images())?;
    let _lock = if care.reads() { None } else { Some(host.lock()?) };
    let k = locate(host, &want, matches!(care, Care::ReadOnly(_)))?;
    let _held = host.hold(&k.path)?;
    if k.stamp != host.stamp(&k.path) {
        return Err(Fail::new("identity", "The disk was replaced. Nothing changed."));
    }
    let facts = host.sys(512).facts(&k.path)?;
    if facts.system && !care.for_the_system() {
        return Err(Fail::new("check", "The running system uses this disk."));
    }
    if facts.twin && matches!(care, Care::ReadOnly(_)) {
        return Err(Fail::new("identity", "Two disks have the same identity. Disconnect one of them."));
    }
    control.go()?;
    host.care(&k.path, &care, &|| control.go())
}

/// A connect or a disconnect. A usual job of a disk doesn't run next to it.
fn run_iscsi(host: &dyn Host, ask: &Ask) -> Result<Value, Fail> {
    let _lock = if ask.reads() { None } else { Some(host.lock()?) };
    host.iscsi(ask)
}

// ---- the requests --------------------------------------------------------------------------------------------------------------------

fn fail_line(out: &Out, id: i64, e: &Fail) {
    if e.code == "stopped" {
        return tell(out, id, json!({"event": "stopped"}));
    }
    let (message, check) = e.text.split_once('\0').map_or((e.text.as_str(), None), |(m, c)| (m, Some(c)));
    let mut v = json!({"event": "error", "code": e.code, "message": message.chars().take(500).collect::<String>()});
    if let Some(c) = check {
        v["check"] = json!(c);
    }
    tell(out, id, v);
}

/// Makes an answer short enough: a list of bad ranges can be very long.
fn shorten(v: &mut Value) {
    while v.to_string().len() > ANSWER {
        let mut less = false;
        for key in ["bad", "ranges"] {
            if let Some(list) = v.pointer_mut(&format!("/result/{key}")).and_then(Value::as_array_mut).filter(|l| !l.is_empty()) {
                list.truncate(list.len() / 2);
                less = true;
            }
        }
        if !less {
            break;
        }
    }
}

/// The work of one request.
enum Task {
    Plan(Option<Value>),
    Apply(Saved),
    Care(Map<String, Value>),
    Pools(String, Option<Value>),
    Iscsi(Ask),
}

impl Session {
    fn state(&self) -> MutexGuard<'_, State> {
        self.state.lock().unwrap_or_else(|e| e.into_inner())
    }

    /// The work of one request, on its own thread.
    fn work(&self, id: i64, turn: u64, task: Task, control: &Control) {
        let host = &*self.host;
        let result = catch_unwind(AssertUnwindSafe(|| match &task {
            Task::Apply(s) => run_apply(host, s, id, control, &self.out).map(|v| (None, v)),
            Task::Plan(args) => make_plan(host, args.as_ref(), control, &relay(&self.out, id)).map(|(s, plan)| (Some(s), plan)),
            Task::Care(o) => run_care(host, o, control).map(|v| (None, v)),
            Task::Pools(op, args) => pools::work(host, &self.pools, op, args.as_ref(), id, control, &self.out).map(|v| (None, v)),
            Task::Iscsi(a) => run_iscsi(host, a).map(|v| (None, v)),
        }));
        let result = result.unwrap_or_else(|_| Err(Fail::new("engine", "The writer had a fault and stopped. The target may be incomplete.")));
        let mut state = self.state();
        // a plan that the user stopped has its answer already
        if state.work.as_ref().is_none_or(|w| w.turn != turn) {
            return;
        }
        state.work = None;
        let answer = match result {
            Ok((None, v)) => Ok(v),
            Ok((Some(mut s), plan)) => {
                state.plans += 1;
                s.number = state.plans;
                let battery = host.battery();
                s.can_apply &= battery.is_none();
                let v = json!({"write": s.number, "can_apply": s.can_apply, "battery": battery.map_or(-1, i64::from), "plan": plan});
                if v.to_string().len() > ANSWER {
                    Err(Fail::new("engine", "The plan is too long."))
                } else {
                    state.plan = Some(s);
                    Ok(v)
                }
            }
            Err(e) => Err(e),
        };
        drop(state);
        match answer {
            Ok(mut v) => {
                shorten(&mut v);
                v["event"] = json!("done");
                tell(&self.out, id, v);
            }
            Err(e) => fail_line(&self.out, id, &e),
        }
    }

    /// One request. The result: the thread of a new work, and true when it is an apply.
    fn take(self: &Arc<Self>, o: &mut Map<String, Value>, id: i64) -> Result<Option<(std::thread::JoinHandle<()>, bool)>, Fail> {
        if o.get("v").and_then(Value::as_i64) != Some(1) {
            return Err(Fail::protocol("The version is not 1."));
        }
        if let Some(k) = o.keys().find(|k| !["v", "id", "req", "op", "args", "word", "value", "disk", "part"].contains(&k.as_str())) {
            return Err(Fail::protocol(format!("Unknown member: {k}.")));
        }
        let word = |o: &Map<String, Value>, k: &str| o.get(k).and_then(Value::as_str).unwrap_or_default().to_string();
        let mut state = self.state();
        match word(o, "req").as_str() {
            "read" => {}
            "read_stop" => {
                match state.work.as_ref().filter(|w| w.id == id) {
                    Some(w) if w.apply => w.control.stop.store(true, Ordering::Relaxed),
                    // a plan writes nothing, so nobody has to wait for its end
                    Some(_) => {
                        state.work = None;
                        drop(state);
                        tell(&self.out, id, json!({"event": "stopped"}));
                    }
                    None => {}
                }
                return Ok(None);
            }
            "read_say" => {
                if let Some(w) = state.work.as_ref().filter(|w| w.id == id && w.apply) {
                    match word(o, "word").as_str() {
                        "pause" => w.control.pause.store(true, Ordering::Relaxed),
                        "resume" => w.control.pause.store(false, Ordering::Relaxed),
                        _ => {}
                    }
                }
                return Ok(None);
            }
            _ => return Err(Fail::protocol("Unknown request.")),
        }
        if state.work.is_some() {
            return Err(Fail::new("busy", "Another clone or restore is in work."));
        }
        let op = word(o, "op");
        if op != "care" && (o.contains_key("disk") || o.contains_key("part")) {
            return Err(Fail::protocol("The disks of this operation are in `args`."));
        }
        let args = if op == "care" { None } else { o.remove("args") };
        let task = match op.as_str() {
            "care" => Task::Care(std::mem::take(o)),
            "pool_state" | "pool_plan" | "pool_apply" => Task::Pools(op, args),
            "iscsi" => {
                let ask = iscsi::parse(args.as_ref());
                iscsi::wipe(args);
                Task::Iscsi(ask?)
            }
            "write_plan" => {
                state.plan = None;      // also when this plan fails, the one before is not the newest
                Task::Plan(args)
            }
            "write_apply" => {
                let number = object(args.as_ref(), "args", &["write"])?.get("write").and_then(Value::as_u64);
                match state.plan.take_if(|p| Some(p.number) == number) {
                    Some(p) => Task::Apply(p),
                    None => return Err(Fail::protocol("The plan isn't the newest plan, or it was used.")),
                }
            }
            _ => return Err(Fail::protocol("Unknown operation.")),
        };
        state.turns += 1;
        // these change nothing, so a stop has its answer at once
        let reads = match &task { Task::Plan(_) => true, Task::Pools(op, _) => op != "pool_apply", _ => false };
        let (turn, apply, control) = (state.turns, !reads, Arc::new(Control::default()));
        state.work = Some(Work { id, turn, apply, control: control.clone() });
        drop(state);
        let me = self.clone();
        Ok(Some((std::thread::spawn(move || me.work(id, turn, task, &control)), apply)))
    }
}

/// Reads requests until `close` or the end of the input. A job in work stops at a safe place before it returns.
pub fn serve(input: impl Read, out: Out, host: Arc<dyn Host>) {
    event(&out, "ready", json!({"v": 1, "engine": concat!("ConquerorDiskWrite ", env!("CARGO_PKG_VERSION"))}));
    let session = Arc::new(Session { host, out: out.clone(), state: Mutex::default(), pools: Default::default() });
    let mut last = None;
    let mut input = BufReader::new(input);
    let mut line = Vec::new();
    loop {
        line.clear();
        if !matches!(input.by_ref().take(LINE).read_until(b'\n', &mut line), Ok(n) if n > 0) {
            break;
        }
        if line.last() != Some(&b'\n') && line.len() as u64 == LINE {
            fail_line(&out, 0, &Fail::protocol("The request is too long."));
            break;
        }
        if line.trim_ascii().is_empty() {
            continue;
        }
        let parsed: Option<Value> = serde_json::from_slice(&line).ok();
        line.zeroize();      // a request can have a password
        let Some(Value::Object(mut o)) = parsed else {
            fail_line(&out, 0, &Fail::protocol("The request is not a JSON object."));
            continue;
        };
        if o.get("req").is_some_and(|r| r == "close") {
            break;
        }
        let Some(id) = o.get("id").and_then(Value::as_i64).filter(|i| *i > 0) else {
            fail_line(&out, 0, &Fail::protocol("The request has no id."));
            continue;
        };
        match session.take(&mut o, id) {
            Ok(Some(thread)) => last = Some(thread),
            Ok(None) => {}
            Err(e) => fail_line(&out, id, &e),
        }
    }
    if let Some(w) = session.state().work.as_ref() {
        w.control.stop.store(true, Ordering::Relaxed);
    }
    // a plan writes nothing: the end of the program ends it
    if let Some((thread, true)) = last {
        let _ = thread.join();
    }
}
