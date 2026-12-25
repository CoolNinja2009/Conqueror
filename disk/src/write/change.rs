//! The operations without a source: `edit`, `serial`, `logical`, `clear`, `layout`, `format_fat32`, `erase`, `purge` and the repairs. This file has the parse of the
//! request, the checks of each target, the plan and the run. `edit.rs`, `layout.rs` and `logical.rs` tell what an operation writes, in stages.
//! `erase` and `purge` have a run of their own (`erase.rs`, `purge.rs`), behind the same checks.
//!
//! The plan and the run call the same function, `make_one`. The plan uses numbers that are not random and keeps only the ranges. The run
//! reads the locked disk again, compares the ranges with the plan, and writes. The fence has the ranges of the plan.
use std::sync::Arc;
use std::time::Instant;

use serde_json::{json, Map, Value};
use sha2::{Digest, Sha256};

use super::dev::{Facts, Fence, Reading, Sys};
use super::plan::{self, Check};
use super::request::{self, list, number, object, text, DiskReq, Op, Request, Source};
use super::run::{Control, Progress, CHUNK};
use super::{edit, erase, event, layout, logical, purge, repair, tables};
use crate::dev::{Aligned, Dev};
use crate::job::{Fail, Out};
use crate::table::{self, Style};

pub const MIB: u64 = 1 << 20;
const MOST_TARGETS: usize = 16;
/// The parts of all targets together, so the plan stays one short line.
const MOST_PARTS: usize = 1024;

#[derive(Debug, Clone)]
pub enum Work {
    Edit(Vec<edit::Edit>),
    /// The new serial number as the user reads it. None: a new one.
    Serial { number: u32, start: Option<u64>, serial: Option<Vec<u8>> },
    /// A primary partition becomes a logical one (true), or a logical one becomes a primary one.
    Logical { number: u32, start: Option<u64>, logical: bool },
    Clear(Style),
    Layout(layout::Wanted),
    Format { number: u32, start: Option<u64>, label: Option<[u8; 11]>, cluster: u64, full: bool },
    Erase(erase::Erase),
    Purge(purge::Purge),
    /// A repair from a copy, with the old bytes in a file.
    Repair(repair::Repair),
}

#[derive(Debug, Clone)]
pub struct Change {
    pub name: &'static str,
    pub work: Work,
    /// The members of the request that only this operation has, for the hash of the plan.
    args: Value,
}
impl Change {
    fn loses_data(&self) -> bool {
        !matches!(self.work, Work::Edit(_) | Work::Serial { .. } | Work::Logical { .. } | Work::Repair(_))
    }
    /// The job owns the full disk, and not only some partitions of it.
    pub fn whole(&self) -> bool {
        match &self.work {
            Work::Clear(_) | Work::Layout(_) => true,
            Work::Erase(e) => e.what == erase::What::Disk,
            Work::Purge(p) => !p.key(),
            _ => false,
        }
    }
}

/// Why an operation does not go on: a check that refuses it, or an error.
pub enum Stop {
    No { id: &'static str, detail: String, fix: String },
    Fail(Fail),
}
pub fn no<T>(id: &'static str, detail: impl Into<String>, fix: &str) -> Result<T, Stop> {
    Err(Stop::No { id, detail: detail.into(), fix: fix.into() })
}
impl From<Fail> for Stop {
    fn from(e: Fail) -> Stop {
        Stop::Fail(e)
    }
}
impl From<std::io::Error> for Stop {
    fn from(e: std::io::Error) -> Stop {
        Stop::Fail(e.into())
    }
}
impl From<Stop> for Fail {
    fn from(s: Stop) -> Fail {
        match s {
            Stop::No { id, detail, .. } => Fail::check(id, detail),
            Stop::Fail(e) => e,
        }
    }
}

pub enum Data {
    Bytes(Vec<u8>),
    Zeros(u64),
}
pub struct Put {
    pub at: u64,
    pub data: Data,
}
impl Put {
    pub fn new(at: u64, data: Vec<u8>) -> Put {
        Put { at, data: Data::Bytes(data) }
    }
    pub fn zeros((at, len): (u64, u64)) -> Put {
        Put { at, data: Data::Zeros(len) }
    }
    pub fn len(&self) -> u64 {
        match &self.data {
            Data::Bytes(b) => b.len() as u64,
            Data::Zeros(n) => *n,
        }
    }
}

/// Writes that go to the disk together. The disk saves them, and the engine reads them back, before the next stage starts.
#[derive(Default)]
pub struct Stage {
    pub puts: Vec<Put>,
    /// The job can stop in this stage.
    pub stop: bool,
    /// The system forgets the old partitions after this stage.
    pub forget: bool,
}
impl Stage {
    pub fn of(puts: Vec<Put>) -> Stage {
        Stage { puts, ..Default::default() }
    }
}

/// A partition of the result.
#[derive(Debug, Clone, Default)]
pub struct Out1 {
    pub number: u32,
    pub start: u64,
    pub length: u64,
    pub min: u64,
    pub fs: Option<&'static str>,
    pub fs_size: u64,
}

/// What one operation does to one disk.
#[derive(Default)]
pub struct Made {
    pub stages: Vec<Stage>,
    pub parts: Vec<Out1>,
    /// (kind, partition, start, length)
    pub steps: Vec<(&'static str, u32, u64, u64)>,
    /// The smallest disk or partition that works.
    pub min: u64,
    /// The partitions that the system must not use meanwhile.
    pub locks: Vec<(u64, u64)>,
    /// All writes are in these ranges. The engine compares, so a fault of an operation does not get a permit.
    pub zone: Vec<(u64, u64)>,
    /// Checks that warn.
    pub notes: Vec<(&'static str, String)>,
    /// `erase` and `purge`: the method that runs, and what the event `plan` tells about this target.
    pub method: &'static str,
    pub info: Value,
    /// `erase`: the ranges that get zeros first. A key: all its ranges, and the last one tells where the others are.
    pub first: Vec<(u64, u64)>,
}
impl Made {
    /// The ranges of all writes, sorted and joined.
    pub fn ranges(&self) -> Vec<(u64, u64)> {
        merge(self.stages.iter().flat_map(|s| &s.puts).map(|p| (p.at, p.len())).collect())
    }
}

/// Sorts and joins ranges (offset, length).
pub fn merge(mut list: Vec<(u64, u64)>) -> Vec<(u64, u64)> {
    list.retain(|r| r.1 > 0);
    list.sort_unstable();
    let mut out: Vec<(u64, u64)> = Vec::new();
    for (at, len) in list {
        let end = at.saturating_add(len);
        match out.last_mut() {
            Some(l) if at <= l.0 + l.1 => l.1 = l.1.max(end - l.0),
            _ => out.push((at, len)),
        }
    }
    out
}

pub fn overlap(a: (u64, u64), b: (u64, u64)) -> bool {
    a.0 < b.0.saturating_add(b.1) && b.0 < a.0.saturating_add(a.1)
}

/// The source of random bytes. The plan gives numbers that only count.
pub type Random<'a> = dyn FnMut(&mut [u8]) -> Result<(), Fail> + 'a;

pub fn new_guid(random: &mut Random) -> Result<[u8; 16], Fail> {
    let mut g = [0; 16];
    random(&mut g)?;
    g[7] = g[7] & 0x0F | 0x40;
    g[8] = g[8] & 0x3F | 0x80;
    Ok(g)
}

/// The bytes of a GUID as a table has them, from its usual text form.
pub fn guid_of(text: &str) -> Option<[u8; 16]> {
    let shape = text.len() == 36 && text.bytes().enumerate().all(|(i, c)| if matches!(i, 8 | 13 | 18 | 23) { c == b'-' } else { c.is_ascii_hexdigit() });
    let raw = shape.then(|| bytes_of(&text.replace('-', ""))).flatten()?;
    let mut g: [u8; 16] = raw.try_into().ok()?;
    g[..4].reverse();
    g[4..6].reverse();
    g[6..8].reverse();
    Some(g)
}

/// The bytes of a text of hex digits.
pub fn bytes_of(text: &str) -> Option<Vec<u8>> {
    let ok = !text.is_empty() && text.len().is_multiple_of(2) && text.bytes().all(|c| c.is_ascii_hexdigit());
    ok.then(|| (0..text.len() / 2).filter_map(|i| u8::from_str_radix(&text[i * 2..i * 2 + 2], 16).ok()).collect())
}

/// A part of a disk, or the disk behind a fence, as a `Dev`.
pub struct Part<'a> {
    pub dev: &'a dyn Dev,
    pub start: u64,
    pub length: u64,
}
impl Dev for Part<'_> {
    fn size(&self) -> u64 {
        self.length
    }
    fn sector(&self) -> u32 {
        self.dev.sector()
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> std::io::Result<()> {
        offset.checked_add(buf.len() as u64).filter(|e| *e <= self.length).ok_or(std::io::ErrorKind::UnexpectedEof)?;
        self.dev.read_at(self.start + offset, buf)
    }
}
pub struct Behind<F>(pub F);
impl<F: std::ops::Deref<Target = Fence> + Send + Sync> Dev for Behind<F> {
    fn size(&self) -> u64 {
        self.0.size()
    }
    fn sector(&self) -> u32 {
        self.0.sector()
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> std::io::Result<()> {
        buf.copy_from_slice(&self.0.read(offset, buf.len()).map_err(|e| std::io::Error::other(e.text))?);
        Ok(())
    }
}

pub fn part_number(v: &Value) -> Result<u32, Fail> {
    u32::try_from(number(v, "number")?).map_err(|_| Fail::protocol("A partition number is too large."))
}

/// The cluster size of a request: 0 is automatic.
pub fn cluster(v: Option<&Value>) -> Result<u64, Fail> {
    let n = v.filter(|v| !v.is_null()).map_or(Ok(0), |v| number(v, "cluster"))?;
    match n == 0 || (512..=65536).contains(&n) && n.is_power_of_two() {
        true => Ok(n),
        false => Err(Fail::protocol("`cluster` is not a power of two from 512 to 65536.")),
    }
}

/// The request of one of these operations. None: `op` is another one.
pub fn parse(v: &Value) -> Result<Option<Request>, Fail> {
    let (name, known): (&'static str, &[&str]) = match v["op"].as_str() {
        Some("edit") => ("edit", &["edits"]),
        Some("serial") => ("serial", &["number", "start", "serial"]),
        Some("logical") => ("logical", &["number", "start", "to"]),
        Some("clear") => ("clear", &["style"]),
        Some("layout") => ("layout", &["style", "parts", "from_table"]),
        Some("format_fat32") => ("format_fat32", &["number", "start", "label", "cluster", "full"]),
        Some("erase") => ("erase", &["what", "method", "passes", "verify", "number", "start"]),
        Some("purge") => ("purge", &["method", "passes", "number", "start"]),
        Some(op) => match repair::OPS.iter().find(|o| o.0 == op) {
            Some(o) => *o,
            None => return Ok(None),
        },
        None => return Ok(None),
    };
    let all = [&["v", "do", "op", "targets", "plan"], known].concat();
    let o = object(v, "the request", &all)?;
    if v["v"] != 1 {
        return Err(Fail::protocol("The version of the request is not 1."));
    }
    let apply = match v["do"].as_str() {
        Some("plan") => false,
        Some("apply") => true,
        _ => return Err(Fail::protocol("`do` is not identify, plan or apply.")),
    };
    let erase = if name == "erase" { Some(erase::parse(o)?) } else { None };
    let purge = if name == "purge" { Some(purge::parse(o)?) } else { None };
    let most = match name {
        "clear" | "layout" => MOST_TARGETS,
        _ if erase.as_ref().is_some_and(|e| e.what == erase::What::Disk) || purge.as_ref().is_some_and(|p| !p.key()) => erase::MOST_TARGETS,
        _ => 1,
    };
    let targets = list(&v["targets"], "targets", most)?.iter().map(|t| request::disk(t, false)).collect::<Result<Vec<_>, _>>()?;
    if targets.is_empty() {
        return Err(Fail::protocol("The request has no target."));
    }
    let start = o.get("start").map(|v| number(v, "start")).transpose()?;
    let work = match name {
        "erase" => Work::Erase(erase.ok_or_else(|| Fail::protocol("Unknown operation."))?),
        "purge" => Work::Purge(purge.ok_or_else(|| Fail::protocol("Unknown operation."))?),
        "edit" => Work::Edit(edit::parse(&v["edits"])?),
        "serial" => {
            let serial = match text(&v["serial"], "serial")? {
                s if s == "new" => None,
                s => Some(bytes_of(&s.replace('-', "")).filter(|b| b.len() <= 16).ok_or_else(|| Fail::protocol("`serial` is not \"new\" or hex digits."))?),
            };
            Work::Serial { number: part_number(&v["number"])?, start, serial }
        }
        "logical" => Work::Logical { number: part_number(&v["number"])?, start, logical: logical::parse(&v["to"])? },
        "clear" => Work::Clear(match v["style"].as_str() {
            Some("none") => Style::None,
            Some("gpt") => Style::Gpt,
            Some("mbr") => Style::Mbr,
            _ => return Err(Fail::protocol("`style` is not none, gpt or mbr.")),
        }),
        "layout" => Work::Layout(layout::parse(o)?),
        _ if repair::OPS.iter().any(|r| r.0 == name) => Work::Repair(repair::parse(name, o)?),
        _ => Work::Format { number: part_number(&v["number"])?, start, label: layout::label(o.get("label"))?, cluster: cluster(o.get("cluster"))?, full: request::flag(o, "full", false)? },
    };
    let args: Map<String, Value> = known.iter().filter_map(|k| Some((k.to_string(), o.get(*k)?.clone()))).collect();
    Ok(Some(Request {
        apply,
        op: Op::Change,
        source: Source::Table(Value::Null),
        targets,
        parts: Vec::new(),
        grow: None,
        used: false,
        clean: false,
        new_ids: false,
        check: true,
        delta: false,
        skip_bad: false,
        gpt: false,
        efi: 0,
        plan: o.get("plan").map_or(Ok(String::new()), |p| text(p, "plan"))?,
        change: Some(Change { name, work, args: Value::Object(args) }),
    }))
}

/// The request with the numbers of the table. Windows numbers partitions in its own way, so a caller tells where its partition starts.
fn of_the_table(work: &Work, dev: &dyn Dev) -> Result<Work, Stop> {
    let mut work = work.clone();
    let mut places: Vec<(&mut u32, Option<u64>)> = match &mut work {
        Work::Edit(list) => list.iter_mut().map(|e| (&mut e.number, e.start)).collect(),
        Work::Serial { number, start, .. } | Work::Format { number, start, .. } => vec![(number, *start)],
        Work::Erase(e) => vec![(&mut e.number, e.start)],
        Work::Purge(p) => vec![(&mut p.number, p.start)],
        _ => Vec::new(),
    };
    if places.iter().any(|p| p.1.is_some()) {
        let t = table::read(dev);
        let parts = t.partitions(dev);
        let mut seen = Vec::new();
        for (n, start) in places.iter_mut().filter_map(|(n, s)| Some((n, (*s)?))) {
            if t.style == Style::None && **n == 0 && start == 0 {
                continue;
            }
            let own: Vec<u32> = parts.iter().filter(|p| p.start == start).map(|p| p.n).collect();
            let [one] = own[..] else { return no("number", format!("No partition starts at {start}."), "") };
            if seen.contains(&one) {
                return no("number", format!("Two changes are for the partition at {start}."), "");
            }
            seen.push(one);
            **n = one;
        }
    }
    Ok(work)
}

/// What the operation does to this disk. It only reads.
fn make_one(work: &Work, disk: &Arc<dyn Dev>, random: &mut Random) -> Result<Made, Stop> {
    let dev = &**disk;
    let own = of_the_table(work, dev)?;
    let mut made = match &own {
        Work::Edit(list) => edit::edit(dev, list, random),
        Work::Serial { number, serial, .. } => edit::serial(dev, *number, serial.as_deref(), random),
        Work::Logical { number, start, logical } => logical::make(disk, *number, *start, *logical),
        Work::Clear(style) => layout::clear(dev, *style, random),
        Work::Layout(w) => layout::layout(dev, w, random),
        Work::Format { number, label, cluster, full, .. } => layout::format(dev, *number, *label, *cluster, *full, random),
        Work::Erase(e) => erase::make(dev, e),
        Work::Purge(p) => purge::make(dev, p),
        Work::Repair(r) => repair::make(r, disk, random),
    }?;
    let zone = merge(made.zone.clone());
    if !made.ranges().iter().all(|r| zone.iter().any(|z| z.0 <= r.0 && r.0 + r.1 <= z.0.saturating_add(z.1)) && r.0 + r.1 <= dev.size()) {
        return Err(Fail::new("engine", "The plan has a write at a place that the operation must not change.").into());
    }
    // the answers have the numbers of the caller
    let given: Vec<(u32, u64)> = match work {
        Work::Edit(list) => list.iter().filter_map(|e| Some((e.number, e.start?))).collect(),
        Work::Serial { number, start, .. } | Work::Format { number, start, .. } => start.map(|s| (*number, s)).into_iter().collect(),
        Work::Erase(erase::Erase { number, start, .. }) | Work::Purge(purge::Purge { number, start, .. }) => start.map(|s| (*number, s)).into_iter().collect(),
        _ => Vec::new(),
    };
    for p in &mut made.parts {
        p.number = given.iter().find(|g| g.1 == p.start).map_or(p.number, |g| g.0);
    }
    Ok(made)
}

pub struct Spot {
    pub made: Made,
    pub ranges: Vec<(u64, u64)>,
}

struct Plan {
    /// (target, check)
    checks: Vec<(usize, Check)>,
    /// One for each target. An operation that a check refused has no writes.
    spots: Vec<Spot>,
}
impl Plan {
    fn check(&mut self, target: usize, id: &'static str, status: &'static str, detail: impl Into<String>, fix: &str) {
        self.checks.push((target, Check { id, status, detail: detail.into(), fix: fix.into() }));
    }
    fn hash(&self, req: &Request, c: &Change) -> String {
        let targets: Vec<Value> = req.targets.iter().map(plan::identity).collect();
        let spots: Vec<Value> = self.spots.iter().map(|s| json!([s.ranges, s.made.method, s.made.parts.iter().map(|p| json!([p.number, p.start, p.length, p.fs, p.fs_size])).collect::<Vec<_>>()])).collect();
        tables::hex(&Sha256::digest(json!({"op": c.name, "args": c.args, "targets": targets, "spots": spots}).to_string().as_bytes()))
    }
}

/// The running system uses the disk. Only a change of a partition that it does not use is possible.
fn system(work: &Work, f: &Facts, dev: &dyn Dev, made: Option<&Made>) -> bool {
    let (Ok(Work::Edit(list)), Some(made)) = (of_the_table(work, dev), made) else { return true };
    let Some(used) = f.system_parts.as_ref().filter(|u| !u.is_empty()) else { return true };
    made.locks.iter().any(|l| used.iter().any(|u| overlap(*l, *u))) || edit::starts_the_system(dev, &list)
}

fn make(sys: &dyn Sys, req: &Request, c: &Change) -> Result<Plan, Fail> {
    let mut plan = Plan { checks: Vec::new(), spots: Vec::new() };
    let mut seen: Vec<(&DiskReq, Facts)> = Vec::new();
    for (i, d) in req.targets.iter().enumerate() {
        let (f, dev) = plan::prove(sys, d)?;
        let same = |o: &DiskReq, of: &Facts| sys.same(&o.path, &d.path) || f.serials.iter().any(|s| !s.is_empty() && of.serials.contains(s)) && of.model == f.model && of.size == f.size;
        if seen.iter().any(|(o, of)| same(o, of)) {
            plan.check(i, "twice", "fail", "A target is in the list two times.", "");
        }
        if f.twin {
            plan.check(i, "unique", "fail", "Another disk has the same identity, so Conqueror can't tell them apart.", "Disconnect one of them.");
        }
        if f.read_only {
            plan.check(i, "read_only", "fail", "The disk is write-protected.", "");
        }
        let mut count = 0u64;
        let mut dummy = |b: &mut [u8]| {
            count += 1;
            b.fill(0);
            let n = b.len().min(8);
            b[..n].copy_from_slice(&count.to_le_bytes()[..n]);
            Ok(())
        };
        let made = match make_one(&c.work, &dev, &mut dummy) {
            Ok(m) => Some(m),
            Err(Stop::No { id, detail, fix }) => {
                plan.check(i, id, "fail", detail, &fix);
                None
            }
            Err(Stop::Fail(e)) => return Err(e),
        };
        let refused = f.system && system(&c.work, &f, &*dev, made.as_ref());
        if refused {
            plan.check(i, "system_disk", "fail", "The running system uses this disk or partition.", "Choose another one, or start the rescue system.");
        }
        let known = made.is_some();
        let mut made = made.unwrap_or_default();
        if let Work::Repair(r) = &c.work {
            if let Some(text) = repair::refuse_file(r, sys, &d.path) {
                plan.check(i, "undo", "fail", text, "Choose another place.");
            }
            if let Some(text) = repair::refuse_mounted(&made, &f).filter(|_| !refused) {
                plan.check(i, "online", "fail", text, "Take the disk offline first. In Windows: Disk Management, right-click the disk, Offline.");
            }
        }
        for (id, text) in &made.notes {
            plan.check(i, id, "warn", text.clone(), "");
        }
        let more = match &c.work {
            Work::Erase(e) if known => erase::checks(&f, &dev, e, &mut made),
            Work::Purge(p) if known => purge::checks(sys, d, &f, &dev, p, &mut made)?,
            _ => Vec::new(),
        };
        plan.checks.extend(more.into_iter().map(|c| (i, c)));
        for m in f.mounted.iter().filter(|m| !refused && made.locks.iter().any(|l| overlap(*l, (m.start, m.length)))) {
            match sys.free_target(&d.path, m) {
                Ok(text) => plan.check(i, "mounted", "warn", text, ""),
                Err(_) => plan.check(i, "mounted", "fail", format!("{} is in use.", m.name), "Close the programs that use it, or unmount it."),
            }
        }
        plan.spots.push(Spot { ranges: made.ranges(), made });
        seen.push((d, f));
    }
    if plan.spots.iter().map(|s| s.made.parts.len()).sum::<usize>() > MOST_PARTS {
        plan.check(0, "count", "fail", format!("All disks together would get more than {MOST_PARTS} partitions."), "Use fewer disks or fewer partitions.");
    }
    Ok(plan)
}

fn parts_json(spots: &[Spot]) -> Value {
    let one = |(i, p): (usize, &Out1)| json!({"target": i, "from": 0, "number": p.number, "start": p.start, "length": p.length, "min": p.min});
    json!(spots.iter().enumerate().take(MOST_TARGETS).flat_map(|(i, s)| s.made.parts.iter().map(move |p| (i, p))).take(MOST_PARTS).map(one).collect::<Vec<_>>())
}

/// The event `plan`, and the ranges of the first target that no program can use during the change.
pub fn plan_json(sys: &dyn Sys, req: &Request, c: &Change) -> Result<(Value, Vec<(u64, u64)>), Fail> {
    let plan = make(sys, req, c)?;
    let locks = plan.spots.first().map(|s| s.made.locks.clone()).unwrap_or_default();
    let steps = plan.spots.first().map(|s| &s.made.steps[..]).unwrap_or_default().iter().take(300);
    let mut out = json!({
        "op": c.name,
        "plan": plan.hash(req, c),
        "can_apply": plan.checks.iter().all(|c| c.1.status != "fail"),
        "loses_data": c.loses_data(),
        "steps": steps.enumerate().map(|(i, s)| json!({"n": i + 1, "kind": s.0, "partition": s.1, "to": s.2, "length": s.3})).collect::<Vec<_>>(),
        "parts": parts_json(&plan.spots),
        "min": plan.spots.iter().map(|s| s.made.min).max(),
        "checks": plan.checks.iter().map(|(i, c)| json!({"target": i, "id": c.id, "status": c.status, "detail": c.detail, "fix": c.fix})).collect::<Vec<_>>(),
    });
    let list = || plan.spots.iter().enumerate().map(|(i, s)| erase::with(&s.made.info, json!({"target": i, "method": some(s.made.method)}))).collect::<Vec<_>>();
    match &c.work {
        Work::Erase(e) => out = erase::with(&out, json!({"what": e.what.name(), "method": e.method.name(), "passes": e.passes, "verify": e.verify.name(), "targets": list()})),
        Work::Purge(p) => {
            // "auto" with more than one disk can give each disk another command: the list tells it
            let first = plan.spots.first().map_or("", |s| s.made.method);
            out = erase::with(&out, json!({"what": if p.key() { "key" } else { "disk" }, "method": some(first), "asked": p.method.name(), "passes": p.passes, "verify": if p.key() { "full" } else { "sample" }, "targets": list()}));
        }
        _ => {}
    }
    Ok((out, locks))
}

fn some(text: &str) -> Option<&str> {
    Some(text).filter(|t| !t.is_empty())
}

/// The writes of a stage in parts of at most `CHUNK` bytes: (offset, bytes or zeros, length).
fn chunks(stage: &Stage) -> impl Iterator<Item = (u64, Option<&[u8]>, usize)> {
    stage.puts.iter().flat_map(|p| {
        (0..p.len().div_ceil(CHUNK)).map(move |i| {
            let from = i * CHUNK;
            let n = CHUNK.min(p.len() - from) as usize;
            let bytes = match &p.data {
                Data::Bytes(b) => Some(&b[from as usize..from as usize + n]),
                Data::Zeros(_) => None,
            };
            (p.at + from, bytes, n)
        })
    })
}

/// The writes of one stage, their save and the read of them. `before`: the bytes of the stages before it. The result: the number of bytes.
pub(super) fn write_stage(fence: &Fence, stage: &Stage, control: &Control, copy: &mut Progress, check: &mut Progress, before: u64) -> Result<u64, Fail> {
    let zero = Aligned::new(CHUNK as usize);
    let go = || if stage.stop { control.go() } else { Ok(()) };
    let mut done = 0;
    for (at, bytes, n) in chunks(stage) {
        go()?;
        match bytes {
            Some(b) => {
                let mut a = Aligned::new(n);
                a.copy_from_slice(b);
                fence.write(at, &a)?;
            }
            None => fence.write(at, &zero[..n])?,
        }
        done += n as u64;
        copy.at(before + done);
    }
    fence.flush()?;
    let mut seen = 0;
    for (at, bytes, n) in chunks(stage) {
        go()?;
        let have = fence.read(at, n)?;
        if bytes.map_or(!crate::image::is_zero(&have), |b| have[..] != *b) {
            return Err(Fail::new("verify", format!("The check failed: the target gives other data at {at}.")));
        }
        seen += n as u64;
        check.at(before + seen);
    }
    Ok(done)
}

struct Result1 {
    written: u64,
    /// False: a program uses the disk, so the system reads the new table later.
    reread: bool,
}

/// Opens one target for writing behind its fence, compares it with the request again and locks it. It writes nothing.
pub fn opened(sys: &dyn Sys, d: &DiskReq, c: &Change, spot: &Spot) -> Result<(Arc<Fence>, Made), Fail> {
    let dev = if c.whole() { sys.open_write(&d.path, d.expect.sector)? } else { sys.open_shared(&d.path, d.expect.sector)? };
    if dev.size() != d.expect.size || dev.sector() != d.expect.sector || tables::layout_hash(&Reading(&*dev))? != d.expect.layout {
        return Err(Fail::new("identity", "The target changed while the job started."));
    }
    // two blank disks have the same table, so ask the system again: the open disk keeps its path from here
    let facts = sys.facts(&d.path)?;
    plan::known(&facts, &d.expect)?;
    if facts.twin || facts.system && !matches!(c.work, Work::Edit(_)) {
        return Err(Fail::new("identity", "The target changed while the job started."));
    }
    if let Some(text) = repair::refuse_mounted(&spot.made, &facts).filter(|_| matches!(c.work, Work::Repair(_))) {
        return Err(Fail::check("online", text));
    }
    let fence = Arc::new(Fence::new(dev, spot.ranges.clone()));
    fence.lock(&if c.whole() { vec![(0, fence.size())] } else { spot.made.locks.clone() })?;
    // the disk again: a file system can have saved its last values when it was dismounted
    let behind: Arc<dyn Dev> = Arc::new(Behind(fence.clone()));
    let made = make_one(&c.work, &behind, &mut |b| sys.random(b))?;
    if made.ranges() != spot.ranges {
        return Err(Fail::new("changed", "The disk changed since the plan. Make a new plan."));
    }
    Ok((fence, made))
}

/// The work on one target: open, compare, lock, write.
fn one_target(sys: &dyn Sys, d: &DiskReq, c: &Change, spot: &Spot, index: usize, control: &Control, out: &Out) -> Result<Result1, Fail> {
    let (fence, made) = opened(sys, d, c, spot)?;
    let total = made.stages.iter().flat_map(|s| &s.puts).map(Put::len).sum();
    let mut copy = Progress::new(out, "copy", total, Some(index));
    let mut check = Progress::new(out, "check", total, Some(index));
    control.go()?;
    if let Work::Repair(r) = &c.work {
        repair::keep_old(r, &fence, &made)?;
    }
    let mut written = 0;
    for stage in &made.stages {
        written += write_stage(&fence, stage, control, &mut copy, &mut check, written)?;
        if stage.forget {
            fence.forget()?;
        }
    }
    let reread = match fence.reread() {
        Err(e) if e.code == "busy" => {
            event(out, "warning", json!({"target": index, "message": e.text}));
            false
        }
        r => r.map(|()| true)?,
    };
    Ok(Result1 { written, reread })
}

/// The plan again, then the work, on all targets at the same time. A target that fails leaves the others in work.
pub fn apply(sys: &dyn Sys, req: &Request, c: &Change, control: &Control, out: &Out) -> Result<Value, Fail> {
    let start = Instant::now();
    let plan = make(sys, req, c)?;
    if plan.hash(req, c) != req.plan {
        return Err(Fail::new("changed", "The disks or the choices changed since the plan. Make a new plan."));
    }
    if let Some((_, c)) = plan.checks.iter().find(|c| c.1.status == "fail") {
        return Err(Fail::check(c.id, c.detail.clone()));
    }
    control.go()?;
    if matches!(c.work, Work::Erase(_) | Work::Purge(_)) {
        return erase::apply(sys, req, c, &plan.spots, control, out);
    }
    let results: Vec<Result<Result1, Fail>> = std::thread::scope(|s| {
        let work = |i: usize| {
            let run = std::panic::AssertUnwindSafe(|| one_target(sys, &req.targets[i], c, &plan.spots[i], i, control, out));
            let r = std::panic::catch_unwind(run).unwrap_or_else(|_| Err(Fail::new("engine", "The writer had a fault. The target may be incomplete.")));
            if let Some(e) = r.as_ref().err().filter(|e| e.code != "stopped") {
                event(out, "warning", json!({"target": i, "message": e.text.split('\u{0}').next()}));
            }
            r
        };
        let threads: Vec<_> = (0..req.targets.len()).map(|i| s.spawn(move || work(i))).collect();
        threads.into_iter().map(|t| t.join().unwrap_or_else(|_| Err(Fail::new("engine", "The writer had a fault. The target may be incomplete.")))).collect()
    });
    if results.iter().any(|r| r.as_ref().is_err_and(|e| e.code == "stopped")) {
        return Err(Fail::stopped());
    }
    if let (true, Some(Err(e))) = (results.iter().all(Result::is_err), results.first()) {
        return Err(e.clone());
    }
    let targets: Vec<Value> = results
        .iter()
        .zip(&plan.spots)
        .zip(&req.targets)
        .map(|((r, s), d)| match r {
            Ok(r) => {
                let parts: Vec<Value> = s.made.parts.iter().map(|p| json!({"from": 0, "number": p.number, "start": p.start, "length": p.length, "fs": p.fs, "fs_size": p.fs_size})).collect();
                json!({"path": d.path, "written": true, "checked": true, "parts": parts, "reread": r.reread})
            }
            Err(e) => json!({"path": d.path, "written": false, "checked": false, "failed": {"code": e.code, "message": e.text.split('\u{0}').next()}}),
        })
        .collect();
    let written: u64 = results.iter().flatten().map(|r| r.written).sum();
    Ok(json!({"seconds": start.elapsed().as_secs(), "written": written, "checked": results.iter().all(Result::is_ok), "bad": [], "targets": targets}))
}

/// The partitions of a disk with a table that the writer understands.
pub fn understood(dev: &dyn Dev) -> Result<table::Table, Stop> {
    let t = table::read(dev);
    if t.style == Style::None {
        return no("table", "The disk has no partition table.", "Set up the disk first.");
    }
    match plan::not_understood(dev, &t) {
        Some(why) => no("table", format!("Conqueror doesn't understand the partition table. {why}"), "Repair the table first."),
        None => Ok(t),
    }
}
