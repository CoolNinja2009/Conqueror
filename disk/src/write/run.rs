//! `apply` and `compare`. The order of rule 1: checks, locks, zeros over the old tables and heads, content, flush, check, then the
//! heads with the new IDs and the table. A stop or a failure before the last part leaves a target without a table.
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::mpsc::{sync_channel, Receiver, SyncSender};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use serde_json::{json, Value};
use sha2::{Digest, Sha256};

use super::content::Piece;
use super::dev::{Fence, Reading, Sys};
use super::plan::{self, Job, NewTable, Plan};
use super::request::{Op, Request};
use super::tables::{self, Entry, Stages};
use super::start::{self, Swaps};
use super::{event, ids};
use crate::dev::Aligned;
use crate::fs::{u16le, Kind};
use crate::job::{Fail, Out};

pub const CHUNK: u64 = 1 << 20;
const WIPE: u64 = 1 << 20;

/// The commands of the caller while a job runs.
#[derive(Default)]
pub struct Control {
    pub stop: AtomicBool,
    pub pause: AtomicBool,
}
impl Control {
    /// Waits while the job is paused. An error when the caller asked for a stop.
    pub fn go(&self) -> Result<(), Fail> {
        while self.pause.load(Ordering::Relaxed) && !self.stop.load(Ordering::Relaxed) {
            std::thread::sleep(Duration::from_millis(20));
        }
        if self.stop.load(Ordering::Relaxed) { Err(Fail::stopped()) } else { Ok(()) }
    }
}

pub(super) struct Progress<'a> {
    out: &'a Out,
    phase: &'static str,
    total: u64,
    target: Option<usize>,
    start: Instant,
    said: Instant,
}
impl<'a> Progress<'a> {
    pub(super) fn new(out: &'a Out, phase: &'static str, total: u64, target: Option<usize>) -> Progress<'a> {
        let now = Instant::now();
        Progress { out, phase, total, target, start: now, said: now.checked_sub(Duration::from_secs(1)).unwrap_or(now) }
    }
    /// The job found more bytes to do.
    pub(super) fn more(&mut self, n: u64) {
        self.total += n;
    }
    pub(super) fn at(&mut self, done: u64) {
        if self.said.elapsed() < Duration::from_millis(200) && done < self.total {
            return;
        }
        self.said = Instant::now();
        let rate = (done as f64 / self.start.elapsed().as_secs_f64().max(0.001)) as u64;
        let mut body = json!({"phase": self.phase, "done": done, "total": self.total, "rate": rate});
        if let Some(t) = self.target {
            body["target"] = json!(t);
        }
        event(self.out, "progress", body);
    }
}

/// The pieces of all jobs, in parts of at most `CHUNK` bytes. The order is always the same: the check walks it again.
fn chunks(jobs: &[Job]) -> impl Iterator<Item = (&Job, Piece)> {
    jobs.iter().flat_map(|job| {
        job.content.pieces.iter().flat_map(move |p| {
            (0..p.len.div_ceil(CHUNK)).map(move |i| {
                let skip = i * CHUNK;
                (job, Piece { at: p.at + skip, len: CHUNK.min(p.len - skip), src: p.src.map(|s| s + skip) })
            })
        })
    })
}

/// A range of the source disk that could not be read.
struct Bad {
    partition: u32,
    offset: u64,
    length: u64,
}

/// Reads from a source partition. With `skip`, a bad sector becomes zeros and goes into the list.
fn read_source(job: &Job, at: u64, buf: &mut [u8], skip: bool, bad: &mut Vec<Bad>) -> Result<(), Fail> {
    let dev = &job.content.dev;
    let Err(first) = dev.read_at(at, buf) else { return Ok(()) };
    let sector = dev.sector() as usize;
    let place = job.old_start + job.content.origin(at, buf.len() as u64);
    if !skip {
        return Err(Fail::new("read", format!("The source disk can't be read at {place}: {first}")));
    }
    let mut one = Aligned::new(sector);
    for (i, out) in buf.chunks_mut(sector).enumerate() {
        let off = (i * sector) as u64;
        if dev.read_at(at + off, &mut one[..out.len()]).is_ok() {
            out.copy_from_slice(&one[..out.len()]);
            continue;
        }
        out.fill(0);
        let place = job.old_start + job.content.origin(at + off, out.len() as u64);
        match bad.last_mut() {
            Some(b) if b.offset + b.length == place => b.length += out.len() as u64,
            _ => bad.push(Bad { partition: job.from, offset: place, length: out.len() as u64 }),
        }
        if bad.len() > 10_000 {
            return Err(Fail::new("read", "The source disk has too many bad places. Make a rescue copy instead."));
        }
    }
    Ok(())
}

/// The bytes of one chunk as the target gets them.
fn chunk_data(job: &Job, p: Piece, skip: bool, bad: &mut Vec<Bad>) -> Result<Aligned, Fail> {
    let mut buf = Aligned::new(p.len as usize);
    if let Some(src) = p.src {
        read_source(job, src, &mut buf, skip, bad)?;
    }
    job.content.patch(p.at, &mut buf);
    Ok(buf)
}

/// The bytes of one held range.
fn held_data(job: &Job, (at, len): (u64, u64), skip: bool, bad: &mut Vec<Bad>) -> Result<Vec<u8>, Fail> {
    let mut buf = Aligned::new(len as usize);
    let have = job.content.dev.size().saturating_sub(at).min(len) as usize;
    if have > 0 {
        read_source(job, at, &mut buf[..have], skip, bad)?;
    }
    for p in job.content.held_pieces.iter().filter(|p| p.at >= at && p.at < at + len) {
        let to = &mut buf[(p.at - at) as usize..(p.at - at + p.len) as usize];
        match p.src {
            Some(src) if src == p.at => {}
            Some(src) => read_source(job, src, to, skip, bad)?,
            None => to.fill(0),
        }
    }
    job.content.patch(at, &mut buf);
    Ok(buf.to_vec())
}

struct Target {
    path: String,
    index: usize,
    size: u64,
    /// The sectors with a header of a GPT at the start of the job.
    old_gpt: Vec<u64>,
    fence: Fence,
    failed: Mutex<Option<Fail>>,
}
impl Target {
    fn alive(&self) -> bool {
        self.failed.lock().unwrap().is_none()
    }
    fn fail(&self, e: Fail, out: &Out) {
        let mut slot = self.failed.lock().unwrap();
        if slot.is_none() {
            event(out, "warning", json!({"target": self.index, "message": e.text.clone()}));
            *slot = Some(e);
        }
    }
    /// Writes a buffer. With `delta`, only when the target has other bytes.
    /// The bytes that it wrote: none when the target has them already.
    fn put(&self, at: u64, data: &[u8], delta: bool) -> Result<u64, Fail> {
        // a block that cannot be read is simply written
        if delta && self.fence.read(at, data.len()).is_ok_and(|old| old[..] == *data) {
            return Ok(0);
        }
        self.fence.write(at, data).map(|()| data.len() as u64)
    }
    fn verify(&self, at: u64, want: &[u8]) -> Result<(), Fail> {
        if self.fence.read(at, want.len())?[..] != *want {
            return Err(Fail::new("verify", format!("The check failed: the target gives other data at {at}.")));
        }
        Ok(())
    }
}

/// Runs `f` for each live target at the same time. A panic is an error of that target.
fn each(targets: &[Target], out: &Out, f: impl Fn(&Target) -> Result<(), Fail> + Sync) -> Result<(), Fail> {
    let stopped = AtomicBool::new(false);
    std::thread::scope(|s| {
        for t in targets.iter().filter(|t| t.alive()) {
            let (f, stopped) = (&f, &stopped);
            s.spawn(move || {
                let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| f(t))).unwrap_or_else(|_| Err(Fail::new("engine", "The writer had a fault. The target may be incomplete.")));
                match result {
                    Err(e) if e.code == "stopped" => stopped.store(true, Ordering::Relaxed),
                    Err(e) => t.fail(e, out),
                    Ok(()) => {}
                }
            });
        }
    });
    if stopped.load(Ordering::Relaxed) {
        return Err(Fail::stopped());
    }
    match targets.iter().all(|t| !t.alive()) {
        true => Err(targets[0].failed.lock().unwrap().clone().unwrap_or_else(|| Fail::new("engine", "No target is left."))),
        false => Ok(()),
    }
}

/// The new IDs of one target, and its table with them. Each target has its own: Windows takes a disk offline when another one has its ID.
struct Ids {
    table: NewTable,
    disk: Option<[u8; 16]>,
    signature: Option<u32>,
    /// One for each job.
    serials: Vec<Option<[u8; 8]>>,
    /// The values that the start files of a copy of a full disk need.
    swaps: Swaps,
}

fn random<const N: usize>(sys: &dyn Sys) -> Result<[u8; N], Fail> {
    let mut b = [0; N];
    sys.random(&mut b)?;
    Ok(b)
}

fn guid(sys: &dyn Sys) -> Result<[u8; 16], Fail> {
    Ok(as_guid(random(sys)?))
}

/// The version and the variant of a GUID in these bytes.
fn as_guid(mut g: [u8; 16]) -> [u8; 16] {
    g[7] = g[7] & 0x0F | 0x40;
    g[8] = g[8] & 0x3F | 0x80;
    g
}

/// The table of one target with its IDs.
fn new_ids(sys: &dyn Sys, req: &Request, plan: &Plan) -> Result<Ids, Fail> {
    let fresh = req.new_ids && req.op != Op::TableWrite;
    let mut out = Ids { table: plan.table.clone(), disk: None, signature: None, serials: vec![None; plan.jobs.len()], swaps: Swaps::default() };
    if fresh {
        for (i, job) in plan.jobs.iter().enumerate() {
            if job.partition {
                out.serials[i] = Some(random(sys)?);
            }
        }
    }
    match &mut out.table {
        NewTable::Gpt { entries, disk_guid, change, .. } => {
            let added = if change.is_some() { entries.len().saturating_sub(1) } else { 0 };
            // an MBR disk has no GUID that the GPT of its copy can keep
            if (fresh || req.gpt) && change.is_none() {
                let new = guid(sys)?;
                out.swaps.guid(*disk_guid, new);
                out.disk = Some(new);
                *disk_guid = new;
            }
            for i in added..entries.len() {
                let old = entries[i].guid;
                if fresh || old == [0; 16] {
                    entries[i].guid = guid(sys)?;
                    if change.is_none() {
                        out.swaps.guid(old, entries[i].guid);
                    }
                } else if entries[..i].iter().any(|e| e.guid == old) {
                    // the same ID in each run, so a run after a stop gives the same disk
                    entries[i].guid = as_guid(Sha256::new().chain_update(old).chain_update(*disk_guid).chain_update(entries[i].n.to_le_bytes()).finalize()[..16].try_into().unwrap_or_default());
                }
            }
        }
        NewTable::Mbr { signature, change, .. } if !*change && req.op != Op::TableWrite => {
            let old = *signature;
            if fresh {
                *signature = u32::from_le_bytes(random(sys)?).max(1);
                out.signature = Some(*signature);
            }
            out.swaps.mbr((old, *signature), plan.jobs.iter().filter(|j| j.partition).map(|j| (j.old_start, j.start)).collect());
        }
        _ => {}
    }
    Ok(out)
}

/// The writes of the table of one target.
/// `old_gpt`: the sectors of the target with a header of a GPT.
fn stages(plan: &Plan, table: &NewTable, req: &Request, size: u64, old_gpt: &[u64]) -> Stages {
    let sector = u64::from(plan.sector);
    let size = size / sector * sector;
    match table {
        NewTable::None | NewTable::Keep => Vec::new(),
        NewTable::Gpt { count, size: entry, disk_guid, entries, boot_code, change } => {
            let list = tables::Gpt::list_sectors(*count, *entry, sector);
            let (first, last) = change.unwrap_or((2 + list, size / sector - 2 - list));
            let gpt = tables::Gpt { disk_guid: *disk_guid, count: *count, size: *entry, first, last, entries: entries.clone() };
            if change.is_some() { gpt.change(size, sector) } else { gpt.new_disk(size, sector, boot_code) }
        }
        NewTable::Mbr { signature, boot_code, entries, ebrs, change } => {
            let mut before = ebrs.clone();
            // an old GPT must not stay behind an MBR. Other bytes there can be a loader (GRUB).
            if req.op == Op::TableWrite && !change {
                for &at in old_gpt {
                    if !entries.iter().any(|e: &Entry| e.start <= at && at < e.start + e.length) {
                        before.push((at, vec![0; sector as usize]));
                    }
                }
            }
            vec![before, vec![(0, tables::mbr_sector(sector, boot_code, *signature, entries))]]
        }
    }
}

fn aligned(data: &[u8]) -> Aligned {
    let mut a = Aligned::new(data.len());
    a.copy_from_slice(data);
    a
}

fn zeros(t: &Target, at: u64, mut len: u64) -> Result<(), Fail> {
    let zero = Aligned::new(CHUNK as usize);
    let mut at = at;
    while len > 0 {
        let n = len.min(CHUNK);
        t.fence.write(at, &zero[..n as usize])?;
        (at, len) = (at + n, len - n);
    }
    Ok(())
}

/// Reads the source once and writes each chunk to all live targets. The result: the hash of each chunk.
fn copy(plan: &Plan, req: &Request, targets: &[Target], control: &Control, out: &Out, bad: &mut Vec<Bad>, written: &AtomicU64) -> Result<Vec<[u8; 32]>, Fail> {
    let total = plan.jobs.iter().flat_map(|j| &j.content.pieces).map(|p| p.len).sum();
    let mut hashes = Vec::new();
    std::thread::scope(|s| {
        let mut queues: Vec<(&Target, SyncSender<(u64, Arc<Aligned>)>)> = Vec::new();
        for t in targets.iter().filter(|t| t.alive()) {
            let (send, receive): (_, Receiver<(u64, Arc<Aligned>)>) = sync_channel(4);
            queues.push((t, send));
            s.spawn(move || {
                // a failed target takes the rest of the queue and writes nothing
                for (at, data) in receive {
                    if t.alive() && !control.stop.load(Ordering::Relaxed) {
                        match t.put(at, &data, req.delta) {
                            Ok(n) => _ = written.fetch_add(n, Ordering::Relaxed),
                            Err(e) => t.fail(e, out),
                        }
                    }
                }
            });
        }
        let mut progress = Progress::new(out, "copy", total, None);
        let mut done = 0;
        for (job, piece) in chunks(&plan.jobs) {
            control.go()?;
            if queues.iter().all(|q| !q.0.alive()) {
                break;
            }
            let data = Arc::new(chunk_data(job, piece, req.skip_bad, bad)?);
            if req.check {
                hashes.push(Sha256::digest(&data[..]).into());
            }
            for (_, q) in &queues {
                // the writer ends only when the queue closes
                let _ = q.send((job.start + piece.at, data.clone()));
            }
            done += piece.len;
            progress.at(done);
        }
        Ok::<(), Fail>(())
    })?;
    Ok(hashes)
}

fn run_targets(sys: &dyn Sys, req: &Request, plan: &Plan, targets: &[Target], control: &Control, out: &Out) -> Result<Value, Fail> {
    let start = Instant::now();
    let sector = u64::from(plan.sector);
    let whole = !req.op.one_part() && req.op != Op::TableWrite;
    let ids: Vec<Ids> = targets.iter().map(|_| new_ids(sys, req, plan)).collect::<Result<_, _>>()?;
    control.go()?;
    each(targets, out, |t| {
        if req.op.one_part() {
            let ranges: Vec<(u64, u64)> = plan.jobs.iter().map(|j| (j.start, j.length)).collect();
            t.fence.lock(&ranges)
        } else {
            t.fence.lock(&[(0, t.size)])
        }
    })?;
    control.go()?;
    if req.op != Op::TableWrite {
        each(targets, out, |t| {
            if whole {
                let size = t.size / sector * sector;
                let n = WIPE.min(size);
                zeros(t, 0, n)?;
                zeros(t, size - n, n)?;
            }
            // no old file system shows while the copy is not complete
            for job in plan.jobs.iter().filter(|j| j.partition) {
                if let Some(head) = job.content.held.first() {
                    zeros(t, job.start + head.0, head.1)?;
                }
            }
            t.fence.flush()?;
            if whole { t.fence.forget() } else { Ok(()) }
        })?;
    } else {
        each(targets, out, |t| t.fence.forget())?;
    }

    let mut bad = Vec::new();
    let written = AtomicU64::new(0);
    // the held ranges stay in memory until the end
    let mut held: Vec<Vec<Vec<u8>>> = Vec::new();
    for job in &plan.jobs {
        control.go()?;
        held.push(job.content.held.iter().map(|h| held_data(job, *h, req.skip_bad, &mut bad)).collect::<Result<_, _>>()?);
    }
    let hashes = copy(plan, req, targets, control, out, &mut bad, &written)?;
    control.go()?;
    each(targets, out, |t| t.fence.flush())?;
    if req.check {
        let total = chunks(&plan.jobs).map(|c| c.1.len).sum();
        each(targets, out, |t| {
            let mut progress = Progress::new(out, "check", total, Some(t.index));
            let mut done = 0;
            for ((job, piece), hash) in chunks(&plan.jobs).zip(&hashes) {
                control.go()?;
                let at = job.start + piece.at;
                let data = t.fence.read(at, piece.len as usize)?;
                if Sha256::digest(&data[..])[..] != hash[..] {
                    return Err(Fail::new("verify", format!("The check failed: the target gives other data at {at}.")));
                }
                done += piece.len;
                progress.at(done);
            }
            Ok(())
        })?;
    }
    control.go()?;

    // from here the job does not stop: the heads and the table take a moment
    let start_files: Mutex<Vec<Option<start::Done>>> = Mutex::new(targets.iter().map(|_| None).collect());
    each(targets, out, |t| {
        let ids = &ids[t.index];
        let mut swaps = ids.swaps.clone();
        for ((job, parts), serial) in plan.jobs.iter().zip(&held).zip(&ids.serials) {
            let mut parts = parts.clone();
            if let (true, Some((head, rest))) = (job.partition && req.op != Op::TableWrite, parts.split_first_mut()) {
                let tail = rest.first_mut().filter(|_| job.content.kind == Some(Kind::Ntfs));
                if let (Some(new), Some(old)) = (serial, ids::serial(head)) {
                    swaps.serial(old, *new, job.content.kind == Some(Kind::Ntfs));
                }
                ids::apply(head, tail.map(Vec::as_mut_slice), *serial, (job.old_first(plan), job.start / sector));
            }
            for ((at, _), data) in job.content.held.iter().zip(&parts) {
                let data = aligned(data);
                written.fetch_add(t.put(job.start + at, &data, req.delta)?, Ordering::Relaxed);
            }
            t.fence.flush()?;
            if req.check {
                for ((at, _), data) in job.content.held.iter().zip(&parts) {
                    t.verify(job.start + at, data)?;
                }
            }
        }
        if whole && !swaps.is_empty() {
            let disk = sys.open(&t.path, plan.sector)?;
            let mut done = start::Done::default();
            for job in plan.jobs.iter().filter(|j| j.partition && j.content.kind.is_some()) {
                // the copy is complete without this: a volume that cannot be read here stays as it is
                if let Err(e) = start::correct(disk.clone(), job.start, job.length, &swaps, &start::start_file, &t.fence, &mut done) {
                    if matches!(e.code, "io" | "verify" | "engine") {
                        return Err(e);
                    }
                    done.left.push(format!("partition {}", job.number));
                }
            }
            t.fence.flush()?;
            start_files.lock().unwrap()[t.index] = Some(done);
        }
        let stages = stages(plan, &ids.table, req, t.size, &t.old_gpt);
        for stage in &stages {
            for (at, data) in stage {
                t.fence.write(*at, &aligned(data))?;
            }
            t.fence.flush()?;
        }
        for (at, data) in stages.iter().flatten() {
            t.verify(*at, data)?;
        }
        t.fence.reread()
    })?;

    let bad_list: Vec<Value> = bad.iter().take(1000).map(|b| json!({"partition": b.partition, "offset": b.offset, "length": b.length})).collect();
    // what each partition has now, so the caller can let its file system grow
    let parts: Vec<Value> = plan
        .jobs
        .iter()
        .filter(|j| j.partition && req.op != Op::TableWrite)
        .map(|j| json!({"from": j.from, "number": j.number, "start": j.start, "length": j.length, "fs": j.content.kind.map(Kind::name), "fs_size": j.content.volume.min(j.length)}))
        .collect();
    let results: Vec<Value> = targets
        .iter()
        .map(|t| match t.failed.lock().unwrap().as_ref() {
            None => {
                let start = start_files.lock().unwrap()[t.index].take().map(|d| json!({"changed": d.files, "left": d.left}));
                json!({"path": t.path, "written": true, "checked": req.check && bad.is_empty(), "parts": parts, "start_files": start})
            }
            Some(e) => json!({"path": t.path, "written": false, "checked": false, "failed": {"code": e.code, "message": e.text}}),
        })
        .collect();
    let all = targets.iter().all(Target::alive);
    Ok(json!({"seconds": start.elapsed().as_secs(), "written": written.load(Ordering::Relaxed), "checked": req.check && all && bad.is_empty(), "bad": bad_list, "targets": results}))
}

/// Opens each target for writing, behind its fence. The identity is compared once more on the open disk.
fn open_targets(sys: &dyn Sys, req: &Request, plan: &Plan) -> Result<Vec<Target>, Fail> {
    let sector = u64::from(plan.sector);
    let mut list = Vec::new();
    for (index, (t, d)) in plan.targets.iter().zip(&req.targets).enumerate() {
        let dev = sys.open_write(&t.path, plan.sector)?;
        if dev.size() != d.expect.size || dev.sector() != d.expect.sector || tables::layout_hash(&Reading(&*dev))? != d.expect.layout {
            return Err(Fail::new("identity", "The target changed while the job started."));
        }
        // two blank disks have the same table, so ask the system again: the open disk keeps its path from here
        let facts = sys.facts(&t.path)?;
        plan::known(&facts, &d.expect)?;
        if facts.system || facts.twin {
            return Err(Fail::new("identity", "The target changed while the job started."));
        }
        let size = t.size / sector * sector;
        let mut old_gpt = Vec::new();
        for at in [sector, size - sector] {
            let mut b = Aligned::new(sector as usize);
            dev.read_at(at, &mut b)?;
            if b.starts_with(b"EFI PART") {
                old_gpt.push(at);
            }
        }
        let mut permits: Vec<(u64, u64)> = plan.jobs.iter().map(|j| (j.start, j.length)).collect();
        if !req.op.one_part() && req.op != Op::TableWrite {
            let n = WIPE.min(size);
            permits.extend([(0, n), (size - n, n)]);
        }
        permits.extend(stages(plan, &plan.table, req, t.size, &old_gpt).iter().flatten().map(|(at, data)| (*at, data.len() as u64)));
        permits.retain(|p| p.0.checked_add(p.1).is_some_and(|e| e <= size));
        list.push(Target { path: t.path.clone(), index, size: t.size, old_gpt, fence: Fence::new(dev, permits), failed: Mutex::new(None) });
    }
    Ok(list)
}

pub fn apply(sys: &dyn Sys, req: &Request, plan: Plan, control: &Control, out: &Out) -> Result<Value, Fail> {
    if plan.hash(req) != req.plan {
        return Err(Fail::new("changed", "The disks or the choices changed since the plan. Make a new plan."));
    }
    if let Some(c) = plan.checks.iter().find(|c| c.status == "fail") {
        return Err(Fail::check(c.id, c.detail.clone()));
    }
    control.go()?;
    let targets = open_targets(sys, req, &plan)?;
    run_targets(sys, req, &plan, &targets, control, out)
}

/// Reads the source and the target and tells where they differ. It writes nothing.
pub fn compare(sys: &dyn Sys, req: &Request, plan: &Plan, control: &Control, out: &Out) -> Result<Value, Fail> {
    if let Some(c) = plan.checks.iter().find(|c| c.status == "fail") {
        return Err(Fail::check(c.id, c.detail.clone()));
    }
    let sector = u64::from(plan.sector);
    let target = sys.open(&req.targets[0].path, plan.sector)?;
    let total = chunks(&plan.jobs).map(|c| c.1.len).sum::<u64>() + plan.jobs.iter().flat_map(|j| &j.content.held).map(|h| h.1).sum::<u64>();
    let mut progress = Progress::new(out, "check", total, None);
    let (mut done, mut different, mut bad) = (0u64, 0u64, Vec::new());
    let mut ranges: Vec<(u64, u64)> = Vec::new();
    let mut one = |at: u64, want: &[u8]| -> Result<(), Fail> {
        control.go()?;
        let mut have = Aligned::new(want.len());
        target.read_at(at, &mut have).map_err(|e| Fail::new("io", format!("The target disk can't be read at {at}: {e}")))?;
        for (i, (a, b)) in have.chunks(sector as usize).zip(want.chunks(sector as usize)).enumerate() {
            if a != b {
                different += a.len() as u64;
                let place = at + i as u64 * sector;
                match ranges.last_mut() {
                    Some(r) if r.0 + r.1 == place => r.1 += a.len() as u64,
                    _ => ranges.extend((ranges.len() < 1000).then_some((place, a.len() as u64))),
                }
            }
        }
        done += want.len() as u64;
        progress.at(done);
        Ok(())
    };
    for job in &plan.jobs {
        for (i, (at, len)) in job.content.held.iter().enumerate() {
            let mut want = held_data(job, (*at, *len), req.skip_bad, &mut bad)?;
            // the IDs that a clone changes are not a difference
            let mut head = Aligned::new(*len as usize);
            if i == 0 && job.partition && target.read_at(job.start + at, &mut head).is_ok() {
                ids::apply(&mut want, None, ids::serial(&head), (job.old_first(plan), job.start / sector));
            } else if job.content.kind == Some(Kind::Ntfs) && want.len() >= 512 && u16le(&want, 510) == 0xAA55 {
                if let Ok(()) = target.read_at(job.start + at, &mut head) {
                    want[0x1C..0x20].copy_from_slice(&head[0x1C..0x20]);
                    want[0x48..0x50].copy_from_slice(&head[0x48..0x50]);
                }
            }
            one(job.start + at, &want)?;
        }
    }
    for (job, piece) in chunks(&plan.jobs) {
        let data = chunk_data(job, piece, req.skip_bad, &mut bad)?;
        one(job.start + piece.at, &data)?;
    }
    let ranges: Vec<Value> = ranges.iter().map(|r| json!({"offset": r.0, "length": r.1})).collect();
    Ok(json!({"same": different == 0 && bad.is_empty(), "different": different, "ranges": ranges}))
}

/// The plan again, then the work.
pub fn job(sys: &dyn Sys, req: &Request, control: &Control, out: &Out) -> Result<Value, Fail> {
    let plan = plan::make(sys, req)?;
    if req.op == Op::Compare { compare(sys, req, &plan, control, out) } else { apply(sys, req, plan, control, out) }
}
