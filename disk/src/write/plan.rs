//! The plan of one run: the identities (rule 3), the checks, the layout of the target and what each partition gets. It opens nothing
//! for writing. `apply` makes the same plan again and compares its hash.
use std::any::Any;
use std::io;
use std::sync::Arc;

use serde_json::{json, Value};
use sha2::{Digest, Sha256};

use super::content::{Content, Piece, Wanted};
use super::convert::{self, Answer};
use super::dev::{Facts, Sys};
use super::kinds::{self, BASIC};
use super::mkfat;
use super::request::{DiskReq, Expect, Op, Part, Request, Source};
use super::tables::{self, Entry};
use crate::dev::{read_bytes, Dev, Window};
use crate::job::Fail;
use crate::table::{self, Partition, Style};

const MIB: u64 = 1 << 20;
const MOST_PARTS: usize = 256;

#[derive(Debug, Clone)]
pub struct Check {
    pub id: &'static str,
    /// "ok", "warn" or "fail"
    pub status: &'static str,
    pub detail: String,
    pub fix: String,
}

/// One range of the target that gets the content of a partition (or of the gap behind an MBR).
pub struct Job {
    pub from: u32,
    pub number: u32,
    pub start: u64,
    pub length: u64,
    /// The place of the partition on the source.
    pub old_start: u64,
    pub content: Content,
    /// A partition, and not the gap behind an MBR.
    pub partition: bool,
}
impl Job {
    /// The first sector of the partition on the source, for the "hidden sectors" of its boot sector.
    pub fn old_first(&self, plan: &Plan) -> u64 {
        self.old_start / u64::from(plan.old_sector)
    }
}

#[derive(Clone)]
pub enum NewTable {
    /// No table: the source has none.
    None,
    /// The table of the target stays as it is.
    Keep,
    Gpt {
        count: u32,
        size: u32,
        disk_guid: [u8; 16],
        entries: Vec<Entry>,
        boot_code: Vec<u8>,
        /// The target keeps its table and gets one entry: its first and last usable sector.
        change: Option<(u64, u64)>,
    },
    Mbr {
        signature: u32,
        boot_code: Vec<u8>,
        entries: Vec<Entry>,
        /// The sectors of the logical partitions' table, by their offset.
        ebrs: Vec<(u64, Vec<u8>)>,
        change: bool,
    },
}

pub struct Target {
    pub path: String,
    pub size: u64,
}

pub struct Plan {
    /// The sector size of the targets.
    pub sector: u32,
    /// The sector size of the source.
    pub old_sector: u32,
    pub jobs: Vec<Job>,
    pub table: NewTable,
    pub targets: Vec<Target>,
    pub checks: Vec<Check>,
    /// The smallest target (disk) or partition that works, in bytes.
    pub min: u64,
    /// The locks of the mounted file systems of the source. They end with the plan.
    pub locks: Vec<Box<dyn Any + Send + Sync>>,
    /// The identity of the source, for the hash.
    source: Value,
}

impl Plan {
    pub fn can_apply(&self) -> bool {
        self.checks.iter().all(|c| c.status != "fail")
    }
    fn check(&mut self, id: &'static str, status: &'static str, detail: impl Into<String>, fix: &str) {
        self.checks.push(Check { id, status, detail: detail.into(), fix: fix.into() });
    }
    fn fail(&mut self, id: &'static str, detail: impl Into<String>, fix: &str) {
        self.check(id, "fail", detail, fix);
    }

    pub fn loses_data(&self) -> bool {
        true
    }

    pub fn parts_json(&self) -> Value {
        json!(self.jobs.iter().filter(|j| j.partition).map(|j| json!({"from": j.from, "number": j.number, "start": j.start, "length": j.length, "min": j.content.min})).collect::<Vec<_>>())
    }

    pub fn steps_json(&self, req: &Request) -> Value {
        let mut steps: Vec<Value> = Vec::new();
        let mut add = |kind: &str, part: u32, start: u64, length: u64| {
            steps.push(json!({"n": steps.len() + 1, "kind": kind, "partition": part, "to": start, "length": length}));
        };
        if req.op != Op::Compare {
            add("wipe", 0, 0, 0);
        }
        for j in &self.jobs {
            add(if req.op == Op::Compare { "compare" } else { "copy" }, j.from, j.start, j.length);
        }
        if req.op != Op::Compare {
            if req.check && !self.jobs.is_empty() {
                add("check", 0, 0, 0);
            }
            if !matches!(self.table, NewTable::Keep | NewTable::None) {
                add("table", 0, 0, 0);
            }
        }
        json!(steps)
    }

    /// The SHA-256 of the plan with the identities, in a form that depends only on its values.
    pub fn hash(&self, req: &Request) -> String {
        let targets: Vec<Value> = req.targets.iter().map(identity).collect();
        let v = json!({
            "op": req.op.name(),
            "source": self.source,
            "targets": targets,
            "parts": self.jobs.iter().map(|j| json!([j.from, j.number, j.start, j.length])).collect::<Vec<_>>(),
            "options": [req.used, req.clean, req.new_ids, req.check, req.delta, req.skip_bad, req.gpt, req.efi],
        });
        tables::hex(&Sha256::digest(v.to_string().as_bytes()))
    }
}

pub(super) fn identity(d: &DiskReq) -> Value {
    let e = &d.expect;
    json!([d.path, e.serial, e.model, e.size, e.sector, e.guid, e.style, e.layout, d.volumes, d.numbers])
}

/// The `guid` of an identity: the disk ID of a GPT, or the signature of an MBR.
pub fn disk_id(t: &table::Table) -> String {
    match t.style {
        Style::Gpt => t.gpt().map(|g| table::guid_text(&g.header.disk_guid)).unwrap_or_default(),
        Style::Mbr => t.mbr.as_ref().map(|m| format!("{:08x}", m.disk_signature)).unwrap_or_default(),
        Style::None => String::new(),
    }
}
pub fn style_name(t: &table::Table) -> &'static str {
    if t.style == Style::None { "blank" } else { t.style.name() }
}

fn differs(what: &str) -> Fail {
    Fail::new("identity", format!("This is not the disk of the request: the {what} is different."))
}

/// Compares what the caller saw with what the system says about the disk.
pub fn known(f: &Facts, e: &Expect) -> Result<(), Fail> {
    if f.size != e.size {
        return Err(differs("size"));
    }
    if f.sector != e.sector {
        return Err(differs("sector size"));
    }
    if !(f.serials.iter().any(|s| *s == e.serial) || f.serials.is_empty() && e.serial.is_empty()) {
        return Err(differs("serial number"));
    }
    if f.model != e.model {
        return Err(differs("model"));
    }
    Ok(())
}

/// Compares what the caller saw with the disk that opens now. All members must agree.
pub(super) fn prove(sys: &dyn Sys, d: &DiskReq) -> Result<(Facts, Arc<dyn Dev>), Fail> {
    let f = sys.facts(&d.path)?;
    let e = &d.expect;
    known(&f, e)?;
    let dev = sys.open(&d.path, f.sector)?;
    // a read error must not look like a disk without a table
    read_bytes(&*dev, 0, f.sector as usize)?;
    let t = table::read(&*dev);
    if style_name(&t) != e.style {
        return Err(differs("kind of partition table"));
    }
    if disk_id(&t) != e.guid {
        return Err(differs("disk ID"));
    }
    if tables::layout_hash(&*dev)? != e.layout {
        return Err(differs("partition table"));
    }
    Ok((f, dev))
}

/// Why the writer does not understand this table well enough to copy it.
pub(super) fn not_understood(dev: &dyn Dev, t: &table::Table) -> Option<String> {
    let sector = u64::from(dev.sector());
    let sectors = dev.size() / sector;
    let mut ranges: Vec<(u64, u64)> = Vec::new();
    match t.style {
        Style::None => return None,
        Style::Gpt => {
            let Some(g) = t.gpt().filter(|g| g.ok()) else { return Some("Both copies of its GPT are damaged.".into()) };
            if t.mbr.as_ref().is_some_and(|m| m.entries.iter().any(|e| e.used() && e.kind != 0xEE)) {
                return Some("It has a hybrid MBR.".into());
            }
            for e in &g.entries {
                if e.last_lba < e.first_lba || e.first_lba < 2 || e.last_lba >= sectors {
                    return Some(format!("Partition {} is not on the disk.", e.n));
                }
                if matches!(table::guid_name(&e.type_guid), "Storage Spaces" | "Windows dynamic disk data" | "Windows dynamic disk metadata") {
                    return Some("It is a dynamic disk or a Storage Spaces disk.".into());
                }
                ranges.push((e.first_lba, e.last_lba - e.first_lba + 1));
            }
        }
        Style::Mbr => {
            let Some(m) = &t.mbr else { return Some("Its MBR can't be read.".into()) };
            if m.entries.iter().any(|e| e.used() && e.kind == 0x42) {
                return Some("It is a dynamic disk.".into());
            }
            if m.entries.iter().filter(|e| e.used() && e.extended()).count() > 1 {
                return Some("It has two extended partitions.".into());
            }
            let extended = m.entries.iter().find(|e| e.used() && e.extended());
            for e in m.entries.iter().filter(|e| e.used()) {
                let (first, count) = (u64::from(e.first_lba), u64::from(e.sectors));
                if first == 0 || first + count > sectors {
                    return Some("A partition is not on the disk.".into());
                }
                ranges.push((first, count));
            }
            let mut logical: Vec<(u64, u64)> = m.logical.iter().map(|l| (l.first_lba, u64::from(l.entry.sectors))).collect();
            logical.sort_unstable();
            if let Some(x) = extended {
                let (from, to) = (u64::from(x.first_lba), u64::from(x.first_lba) + u64::from(x.sectors));
                let inside = logical.iter().all(|l| l.0 > from && l.0 + l.1 <= to) && logical.windows(2).all(|w| w[0].0 + w[0].1 <= w[1].0);
                if !inside {
                    return Some("Its logical partitions are not in order.".into());
                }
            }
        }
    }
    ranges.sort_unstable();
    if ranges.windows(2).any(|w| w[0].0 + w[0].1 > w[1].0) {
        return Some("Two partitions overlap.".into());
    }
    // a write to such a partition destroys the entries of the other ones
    let over = |p: &&Partition| t.areas(dev).iter().any(|a| super::change::overlap(*a, (p.start, p.length)));
    t.partitions(dev).iter().find(over).map(|p| format!("Partition {} is on top of the table.", p.n))
}

/// The content of a source partition: from a volume where the request names one, and behind the end of the volume from the disk.
struct Overlay {
    volume: Arc<dyn Dev>,
    disk: Window,
}
impl Dev for Overlay {
    fn size(&self) -> u64 {
        self.disk.size()
    }
    fn sector(&self) -> u32 {
        self.disk.sector()
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let have = self.volume.size().saturating_sub(offset).min(buf.len() as u64) as usize;
        if have > 0 {
            self.volume.read_at(offset, &mut buf[..have])?;
        }
        if have < buf.len() {
            self.disk.read_at(offset + have as u64, &mut buf[have..])?;
        }
        Ok(())
    }
}

/// True when a snapshot has the volume of this partition. An unlocked BitLocker volume has another boot sector than its partition.
fn same_volume(disk: &dyn Dev, volume: &dyn Dev) -> Result<bool, Fail> {
    let (a, b) = (read_bytes(disk, 0, 512)?, read_bytes(volume, 0, 512)?);
    let id = |x: &[u8]| super::ids::serial(x).map(|s| (x[3..11].to_vec(), s));
    Ok(a == b || matches!(&a[3..11], b"-FVE-FS-" | b"MSWIN4.1") || id(&a).is_some() && id(&a) == id(&b))
}

/// The source as the plan needs it.
struct Origin {
    dev: Arc<dyn Dev>,
    facts: Option<Facts>,
    table: table::Table,
    /// Each partition, sorted by its start. Without a table: the whole disk as number 0.
    parts: Vec<Partition>,
}

impl Origin {
    fn open(sys: &dyn Sys, req: &Request, plan: &mut Plan) -> Result<Origin, Fail> {
        let (dev, facts) = match &req.source {
            Source::Disk(d) => {
                let (f, dev) = prove(sys, d)?;
                plan.source = identity(d);
                (dev, Some(f))
            }
            Source::Image(v) => {
                let dev = super::source::image(v)?;
                plan.source = json!([v["path"], v["format"], dev.size(), tables::layout_hash(&*dev)?]);
                (dev, None)
            }
            Source::Table(v) => {
                let dev: Arc<dyn Dev> = Arc::new(tables::load(v)?);
                plan.source = v.clone();
                (dev, None)
            }
            Source::Media(_) | Source::PcStart(_) => return Err(Fail::protocol("Start media have their own plan.")),
        };
        read_bytes(&*dev, 0, dev.sector() as usize)?;
        let table = table::read(&*dev);
        let mut parts = table.partitions(&*dev);
        if table.style == Style::None {
            parts.push(Partition { n: 0, start: 0, length: dev.size(), mbr_type: None, type_guid: None, name: String::new() });
        }
        parts.sort_by_key(|p| p.start);
        // the events of a run stay small
        if parts.len() > MOST_PARTS {
            parts.truncate(MOST_PARTS);
            plan.fail("table", format!("The source has more than {MOST_PARTS} partitions."), "");
        }
        if let Some(why) = not_understood(&*dev, &table) {
            plan.fail("table", format!("Conqueror doesn't understand the partition table of the source. {why}"), "Repair the table first.");
        } else if table.style == Style::Gpt && !table.differences(&*dev).is_empty() {
            plan.check("table", "warn", "The two copies of the source's GPT don't agree. Conqueror uses the good one.", "");
        }
        Ok(Origin { dev, facts, table, parts })
    }

    fn entry(&self, p: &Partition) -> Entry {
        let mut e = Entry { n: p.n, start: p.start, length: p.length, mbr_type: p.mbr_type.unwrap_or(0), ..Default::default() };
        match self.table.style {
            Style::Gpt => {
                if let Some(g) = self.table.gpt().and_then(|g| g.entries.iter().find(|g| g.n == p.n)) {
                    (e.type_guid, e.guid, e.attributes, e.name) = (g.type_guid, g.guid, g.attributes, g.name.clone());
                }
            }
            Style::Mbr => {
                e.boot = self.table.mbr.as_ref().and_then(|m| m.entries.get((p.n as usize).wrapping_sub(1))).map_or(0, |m| m.boot);
            }
            Style::None => {}
        }
        e
    }

    /// The bytes of one partition: from its snapshot when the request has one (then the second value is true), or from the disk.
    fn device(&self, sys: &dyn Sys, req: &Request, plan: &mut Plan, p: &Partition) -> Result<(Arc<dyn Dev>, bool), Fail> {
        let disk = Window::new(self.dev.clone(), p.start, p.length);
        if let (Source::Disk(d), Some(f)) = (&req.source, &self.facts) {
            if let Some((_, path)) = d.volumes.iter().find(|v| v.0 == p.n) {
                let volume = sys.open_volume(path, f.sector)?;
                if !same_volume(&disk, &*volume)? && plan.can_apply() {
                    plan.fail("volume", format!("The snapshot is not from partition {}.", p.n), "Make a new plan.");
                }
                return Ok((Arc::new(Overlay { volume, disk }), true));
            }
        }
        Ok((Arc::new(disk), false))
    }

    /// The smallest length of a partition on the target.
    fn min(&self, sys: &dyn Sys, req: &Request, plan: &mut Plan, p: &Partition) -> Result<u64, Fail> {
        let dev = self.device(sys, req, plan, p)?.0;
        match self.convert(dev, &Wanted { length: 0, used: true, clean: false, settled: false }, plan, p)? {
            Answer::Content(c) => Ok(c.min),
            Answer::No(_) => Ok(p.length),
        }
    }

    fn convert(&self, dev: Arc<dyn Dev>, wanted: &Wanted, plan: &Plan, p: &Partition) -> Result<Answer, Fail> {
        // Microsoft reserved and BIOS boot
        let plain = p.type_guid.is_some_and(|g| matches!(table::guid_text(&g).as_str(), "e3c9e316-0b5c-4db8-817d-f92df00215ae" | "21686148-6449-6e6f-744e-656564454649"));
        convert::content(dev, wanted, plan.sector, p.start / u64::from(plan.old_sector), plain)
    }

    /// The content of one partition. Mounted file systems are locked first.
    fn content(&self, sys: &dyn Sys, req: &Request, plan: &mut Plan, p: &Partition, length: u64) -> Result<Content, Fail> {
        let (dev, snapshot) = self.device(sys, req, plan, p)?;
        let mut settled = snapshot;
        if let (Source::Disk(d), Some(f)) = (&req.source, &self.facts) {
            if !snapshot {
                for m in f.mounted.iter().filter(|m| m.start < p.start + p.length && p.start < m.start.saturating_add(m.length)) {
                    match sys.lock_source(&d.path, m) {
                        Ok(lock) => {
                            plan.locks.push(lock);
                            settled = true;
                            plan.check("mounted", "warn", format!("Conqueror locks {} during the copy. Programs can't use it then.", m.name), "");
                        }
                        Err(_) => plan.fail("mounted", format!("{} is in use, so a copy of it would not be consistent.", m.name), "Close the programs that use it, or unmount it."),
                    }
                }
            }
        }
        let wanted = Wanted { length, used: req.used, clean: req.clean, settled };
        match self.convert(dev.clone(), &wanted, plan, p) {
            Ok(Answer::No(why)) => {
                let what = if p.n == 0 { "The disk".into() } else { format!("Partition {}", p.n) };
                plan.fail("sector", format!("{what} {why}"), "Leave this partition out, and copy its files to a new partition of the target.");
                Ok(Content::none(dev, None, p.length))
            }
            Ok(Answer::Content(c)) => {
                if length > 0 && length < c.min {
                    plan.fail("fs_size", format!("Partition {} needs at least {} bytes. Its new place has {length}.", p.n, c.min), "Choose a larger partition.");
                }
                if c.made.is_some() {
                    plan.check("new_fs", "warn", format!("Partition {} gets a new FAT32 file system with the same files, because its old one is for sectors of {} bytes. Deleted files don't come to the copy.", p.n, plan.old_sector), "");
                }
                Ok(c)
            }
            // a refusal to make a volume smaller
            Err(e) if e.code == "check" => {
                plan.fail("fit", e.text, "Fix the volume, or choose a partition that isn't smaller.");
                Content::of(dev, &Wanted { length: 0, ..wanted })
            }
            Err(e) => Err(e),
        }
    }
}

/// The places of a disk layout: (partition of the source, smallest length, start, length).
struct Item {
    part: Partition,
    min: u64,
    start: u64,
    length: u64,
}

fn up(v: u64) -> u64 {
    v.div_ceil(MIB).saturating_mul(MIB)
}

/// Puts each partition at its place of the source, rounded up to 1 MiB. `tight`: without the gaps of the source.
fn pack(items: &mut [Item], tight: bool) -> u64 {
    let mut end = MIB;
    for i in items {
        i.start = up(if tight { end } else { end.max(i.part.start) });
        end = i.start.saturating_add(i.length);
    }
    end
}

/// The layout of the source on a disk that ends for partitions at `limit`. False: it does not fit.
fn arrange(items: &mut [Item], limit: u64, grow: Option<u32>) -> bool {
    if pack(items, false) > limit && pack(items, true) > limit {
        // take the space from the partitions that have the most of it to spare
        let mut order: Vec<usize> = (0..items.len()).collect();
        order.sort_by_key(|i| std::cmp::Reverse(items[*i].length.saturating_sub(items[*i].min)));
        for i in order {
            let over = pack(items, true).saturating_sub(limit);
            if over == 0 {
                break;
            }
            let shorter = items[i].length.saturating_sub(up(over)) / MIB * MIB;
            items[i].length = shorter.max(up(items[i].min)).min(items[i].length);
        }
        if pack(items, true) > limit {
            return false;
        }
    }
    if let Some(at) = grow.and_then(|n| items.iter().position(|i| i.part.n == n)) {
        // the partitions behind it go to the end of the disk
        let mut end = limit;
        for i in items[at + 1..].iter_mut().rev() {
            i.start = end.saturating_sub(i.length) / MIB * MIB;
            end = i.start;
        }
        let room = end.saturating_sub(items[at].start) / MIB * MIB;
        items[at].length = items[at].length.max(room);
    }
    true
}

/// The reserve at the end of a disk for the backup of a GPT.
fn reserve(count: u32, size: u32, sector: u64) -> u64 {
    (tables::Gpt::list_sectors(count, size, sector) + 1) * sector
}

fn gpt_shape(t: &table::Table) -> (u32, u32) {
    t.gpt().map_or((128, 128), |g| (g.header.entry_count.max(128), g.header.entry_size.clamp(128, 4096)))
}

fn boot_code(from: &Origin) -> Vec<u8> {
    read_bytes(&*from.dev, 0, 440.min(from.dev.size() as usize)).unwrap_or_default()
}

/// The layout and the jobs of `clone` and `restore`.
fn whole_disk(sys: &dyn Sys, req: &Request, from: &Origin, plan: &mut Plan) -> Result<(), Fail> {
    let sector = u64::from(plan.sector);
    let smallest = plan.targets.iter().map(|t| t.size).min().unwrap_or(0);
    if from.table.style == Style::None {
        if !req.parts.is_empty() || req.grow.is_some() {
            plan.fail("table", "The source has no partition table, so there are no partitions to choose.", "");
        }
        if req.gpt {
            plan.fail("style", "The source has no partition table, so it can't become a GPT disk.", "Copy it as it is.");
        }
        let size = from.dev.size() / sector * sector;
        plan.min = size;
        let content = from.content(sys, req, plan, &from.parts[0].clone(), size)?;
        plan.jobs.push(Job { from: 0, number: 0, start: 0, length: size, old_start: 0, content, partition: true });
        if smallest < size {
            plan.fail("size", "The target is too small.", "Use a larger disk.");
        }
        return Ok(());
    }
    let (count, size) = gpt_shape(&from.table);
    let gpt = from.table.style == Style::Gpt || req.gpt;
    let converts = req.gpt && from.table.style != Style::Gpt;
    if req.gpt && !converts {
        plan.fail("style", "The source is a GPT disk already.", "Copy it as it is.");
        return Ok(());
    }
    let mixed = plan.sector != plan.old_sector;
    let kept = if gpt { reserve(count, size, sector) } else { 0 };
    let limit = smallest.saturating_sub(kept);
    let mbr_limit = u64::from(u32::MAX) * sector;
    // the place of a new EFI partition: the end of the disk, so the space behind the last partition stays in one piece
    let mut efi = limit.saturating_sub(req.efi) / MIB * MIB;
    let logical = from.table.mbr.as_ref().is_some_and(|m| !gpt && m.entries.iter().any(|e| e.used() && e.extended()));

    let mut chosen: Vec<(Partition, Option<Part>)> = Vec::new();
    if req.parts.is_empty() {
        chosen.extend(from.parts.iter().map(|p| (p.clone(), None)));
    } else {
        for w in &req.parts {
            let p = from.parts.iter().find(|p| p.n == w.from).ok_or_else(|| Fail::protocol(format!("The source has no partition {}.", w.from)))?;
            if chosen.iter().any(|c| c.0.n == p.n) {
                return Err(Fail::protocol("A partition is in `parts` two times."));
            }
            chosen.push((p.clone(), Some(*w)));
        }
        chosen.sort_by_key(|c| c.1.map_or(0, |w| w.start));
    }
    if req.grow.is_some_and(|g| !chosen.iter().any(|c| c.0.n == g)) {
        return Err(Fail::protocol("The partition of `grow` is not in the source."));
    }

    if let Some(m) = from.table.mbr.as_ref().filter(|m| from.table.style == Style::Mbr && (m.broken || m.entries.iter().any(|e| e.odd()))) {
        let what = if m.broken { "The chain of the logical partitions on the source is damaged, or another program made it." } else { "An entry of the source's partition table has no length." };
        if gpt || mixed {
            plan.fail("table", format!("{what} A partition could be missing in the copy."), "Repair the table first, or copy the disk as it is.");
        } else {
            plan.check("table", "warn", format!("{what} Partitions that Conqueror can't see don't come to the copy."), "");
        }
    }
    if logical && mixed {
        plan.fail("logical", "The table of logical partitions counts in sectors, so Conqueror can't copy it to a disk with another sector size.", "Choose GPT for the copy.");
        return Ok(());
    }

    let mut items = Vec::new();
    for (part, _) in &chosen {
        // the smallest length first: the layout needs it
        let min = if logical { part.length } else { from.min(sys, req, plan, part)? };
        items.push(Item { part: part.clone(), min, start: part.start, length: part.length.next_multiple_of(sector).max(min) });
    }
    if logical {
        if !req.parts.is_empty() || req.grow.is_some() {
            plan.fail("logical", "A disk with logical partitions can only be copied as it is.", "Remove `parts` and `grow`.");
        }
        let end = items.iter().map(|i| i.part.start + i.part.length).max().unwrap_or(MIB);
        plan.min = end;
        if end > smallest {
            plan.fail("size", "The target is too small. Logical partitions keep their places.", "Use a larger disk.");
        }
    } else if req.parts.is_empty() {
        plan.min = up(items.iter().fold(MIB, |end, i| up(end).saturating_add(i.min)).saturating_add(kept).saturating_add(req.efi));
        // an entry of an MBR can't tell a place behind 2 TB
        let end = if gpt { limit } else { limit.min(mbr_limit) };
        if !arrange(&mut items, if req.efi > 0 { efi } else { end }, req.grow) {
            plan.fail("size", format!("The target is too small. It needs at least {} bytes.", plan.min), "Use a larger disk.");
            pack(&mut items, true);
        }
    } else {
        let mut end = MIB;
        for (item, (_, w)) in items.iter_mut().zip(&chosen) {
            let w = w.unwrap_or(Part { from: 0, start: 0, length: 0 });
            (item.start, item.length) = (w.start, w.length);
            if w.start % MIB != 0 || w.length == 0 || w.length % sector != 0 {
                plan.fail("alignment", format!("Partition {} must start at a whole MiB and have whole sectors.", item.part.n), "");
            }
            if w.start < end {
                plan.fail("overlap", format!("Partition {} overlaps the one before it, or the table.", item.part.n), "");
            }
            end = w.start.saturating_add(w.length);
        }
        plan.min = up(end.saturating_add(kept));
        if end > limit {
            plan.fail("size", "The partitions don't fit on the target.", "Use a larger disk or smaller partitions.");
        } else if req.efi > 0 && end > efi {
            // the first space between two partitions that is large enough
            let mut from = MIB;
            let hole = items.iter().find_map(|i| {
                let at = from;
                from = up(i.start.saturating_add(i.length));
                (i.start >= at && i.start - at >= req.efi).then_some(at)
            });
            match hole {
                Some(at) => efi = at,
                None => plan.fail("efi", "The partitions leave no space for the EFI partition.", "Make a partition smaller, or use a larger disk."),
            }
        }
    }
    if req.efi > 0 {
        let least = mkfat::smallest(sector, 0);
        if req.efi < least {
            plan.fail("efi", format!("An EFI partition needs at least {least} bytes on this disk."), "Choose a larger EFI partition.");
        }
        if items.iter().any(|i| i.part.mbr_type == Some(0xEF)) {
            plan.fail("efi", "The source has an EFI partition already.", "Copy it without a new one.");
        }
    }
    if gpt && (2 + tables::Gpt::list_sectors(count, size, sector)) * sector > MIB {
        plan.fail("table", "The list of partitions in the source's GPT is too long for the space before the first partition.", "");
    }
    if !gpt && items.iter().any(|i| i.start.saturating_add(i.length) > mbr_limit) {
        plan.fail("size", "An MBR disk can't have a partition that ends behind 2 TB (with 512-byte sectors).", "");
    }

    let mut entries = Vec::new();
    for i in &items {
        let mut e = from.entry(&i.part);
        (e.start, e.length) = (i.start, i.length);
        entries.push(e);
    }
    let fits = plan.can_apply();
    for i in &items {
        let content = from.content(sys, req, plan, &i.part, if fits { i.length } else { 0 })?;
        plan.jobs.push(Job { from: i.part.n, number: i.part.n, start: i.start, length: i.length, old_start: i.part.start, content, partition: true });
    }
    if converts {
        for (e, j) in entries.iter_mut().zip(&plan.jobs) {
            let old = e.mbr_type;
            if !kinds::change_style(e, j.content.kind) {
                plan.checks.push(Check { id: "style", status: "fail", detail: format!("Partition {} has the type 0x{old:02X}, and Conqueror doesn't know its type for a GPT disk.", e.n), fix: "Leave this partition out.".into() });
            }
        }
        plan.check("boot", "warn", "A PC starts from the copy only with UEFI. Windows needs new start files on it.", "Make the start files of Windows after the copy.");
    } else if mixed && !gpt {
        for (e, j) in entries.iter_mut().zip(&plan.jobs).filter(|(_, j)| j.content.made.is_some()) {
            e.mbr_type = kinds::fat32(e.mbr_type);
            debug_assert_eq!(e.n, j.number);
        }
        plan.check("boot", "warn", format!("The start code of the source is for sectors of {} bytes, so it doesn't come to the copy. A PC can't start from the copy.", plan.old_sector), "");
    }
    if req.efi > 0 && plan.can_apply() {
        let n = (1..).find(|n| !entries.iter().any(|e| e.n == *n)).unwrap_or(0);
        let mut serial = [0; 4];
        sys.random(&mut serial)?;
        let content = convert::efi(plan.sector, efi, req.efi, serial)?;
        plan.jobs.push(Job { from: 0, number: n, start: efi, length: req.efi, old_start: 0, content, partition: true });
        entries.push(Entry { n, start: efi, length: req.efi, type_guid: kinds::EFI, name: "EFI system partition".into(), ..Default::default() });
    }
    plan.table = match from.table.style {
        _ if gpt => NewTable::Gpt {
            count: count.max(entries.iter().map(|e| e.n).max().unwrap_or(0)),
            size,
            disk_guid: from.table.gpt().map(|g| g.header.disk_guid).unwrap_or_default(),
            entries,
            boot_code: if converts || mixed { Vec::new() } else { boot_code(from) },
            change: None,
        },
        _ => {
            let m = from.table.mbr.clone().unwrap_or_default();
            let mut ebrs = Vec::new();
            // the extended partition keeps its entry, and the sectors of its chain
            for (i, x) in m.entries.iter().enumerate().filter(|(_, x)| x.used() && x.extended()) {
                let (start, length) = (u64::from(x.first_lba) * sector, u64::from(x.sectors) * sector);
                entries.push(Entry { n: i as u32 + 1, start, length, mbr_type: x.kind, boot: x.boot, ..Default::default() });
                // a sector of the chain without a partition is a link too
                let mut at = m.chain.clone();
                at.push(u64::from(x.first_lba));
                at.sort_unstable();
                at.dedup();
                for lba in at {
                    ebrs.push((lba * sector, read_bytes(&*from.dev, lba * sector, sector as usize)?));
                }
            }
            // the loader behind the MBR, before the first partition
            let first = entries.iter().map(|e| e.start).chain(m.entries.iter().filter(|e| e.used()).map(|e| u64::from(e.first_lba) * sector)).min().unwrap_or(MIB).min(MIB);
            if first > sector && !mixed {
                let content = Content::plain(Arc::new(Window::new(from.dev.clone(), sector, first - sector)));
                plan.jobs.insert(0, Job { from: 0, number: 0, start: sector, length: first - sector, old_start: sector, content, partition: false });
            }
            NewTable::Mbr { signature: m.disk_signature, boot_code: if mixed { Vec::new() } else { boot_code(from) }, entries, ebrs, change: false }
        }
    };
    Ok(())
}

/// The job of `clone_part` and `restore_part`, and the entry of the target when the partition is new.
fn one_part(sys: &dyn Sys, req: &Request, from: &Origin, target: &Arc<dyn Dev>, plan: &mut Plan) -> Result<(), Fail> {
    let sector = u64::from(plan.sector);
    let want = req.parts[0];
    let part = from.parts.iter().find(|p| p.n == want.from).ok_or_else(|| Fail::protocol(format!("The source has no partition {}.", want.from)))?.clone();
    let end = want.start.checked_add(want.length).filter(|e| *e <= target.size() && want.length > 0);
    let Some(end) = end.filter(|_| want.start % sector == 0 && want.length % sector == 0) else {
        return Err(Fail::protocol("The partition of the target is not on the disk or not in whole sectors."));
    };
    let t = table::read(&**target);
    if t.style == Style::None {
        plan.fail("table", "The target has no partition table.", "Set up the disk first.");
        return Ok(());
    }
    if let Some(why) = not_understood(&**target, &t) {
        plan.fail("table", format!("Conqueror doesn't understand the partition table of the target. {why}"), "");
        return Ok(());
    }
    let parts = t.partitions(&**target);
    let existing = parts.iter().find(|p| p.start == want.start && p.length == want.length);
    let torn = !t.differences(&**target).is_empty() && torn(&t, want.start / sector, end / sector - 1);
    let mut fixed = !torn && !t.differences(&**target).is_empty();
    if let Some(g) = t.gpt() {
        // the writer puts the lists at sector 2 and at the end of the disk. Some boards have their loader at sector 2.
        let h = &g.header;
        let list = tables::Gpt::list_sectors(h.entry_count, h.entry_size, sector);
        let backup = (target.size() / sector - 1).saturating_sub(list);
        let moved = t.main.as_ref().is_some_and(|m| m.ok() && m.header.entries_lba != 2);
        let unusual = moved || h.first_usable < 2 + list || g.entries.iter().any(|e| e.first_lba < 2 + list || e.last_lba >= backup);
        fixed = fixed || unusual;
        if unusual && (existing.is_none() || torn) {
            plan.fail("table", "The list of the target's GPT is not at its usual place.", "Choose a partition that is there already, or another disk.");
            return Ok(());
        }
    }
    let number = match existing {
        Some(p) => {
            plan.table = NewTable::Keep;
            // an earlier run stopped between the two copies of the GPT: write both again
            if let Some(g) = t.gpt().filter(|_| torn) {
                let h = &g.header;
                let mut entries: Vec<Entry> = g.entries.iter().map(|e| old_entry(e, sector)).collect();
                // the entry of this run goes last, where a new one is
                entries.sort_by_key(|e| e.n == p.n);
                plan.table = NewTable::Gpt { count: h.entry_count, size: h.entry_size, disk_guid: h.disk_guid, entries, boot_code: Vec::new(), change: Some((h.first_usable, h.last_usable)) };
            }
            p.n
        }
        None => new_entry(from, &part, target, &t, torn, want, end, plan),
    };
    plan.min = from.min(sys, req, plan, &part)?;
    let content = from.content(sys, req, plan, &part, want.length)?;
    let source = Some(from.entry(&part)).filter(|_| from.table.style == t.style);
    if !kinds::correct(&mut plan.table, &t, &**target, number, source.as_ref(), content.kind, fixed) {
        plan.check("type", "warn", "The partition keeps its type, which is not for this file system, because Conqueror can't change this partition table.", "Repair the table first.");
    }
    plan.jobs.push(Job { from: part.n, number, start: want.start, length: want.length, old_start: part.start, content, partition: true });
    Ok(())
}

/// True when the two copies of a GPT differ only as a stopped change of one partition leaves them: one copy is damaged, or only
/// the entry of the sectors `first` to `last` is not in both.
fn torn(t: &table::Table, first: u64, last: u64) -> bool {
    let Some(good) = t.gpt().filter(|g| g.ok()) else { return false };
    [&t.main, &t.copy].into_iter().flatten().filter(|g| g.ok()).all(|g| {
        let (a, b) = (&good.header, &g.header);
        let only = |x: &table::Gpt, y: &table::Gpt| x.entries.iter().filter(|e| !y.entries.contains(e)).all(|e| (e.first_lba, e.last_lba) == (first, last));
        (a.disk_guid, a.first_usable, a.last_usable, a.entry_count, a.entry_size) == (b.disk_guid, b.first_usable, b.last_usable, b.entry_count, b.entry_size) && only(good, g) && only(g, good)
    })
}

pub fn old_entry(e: &table::GptEntry, sector: u64) -> Entry {
    Entry { n: e.n, start: e.first_lba * sector, length: (e.last_lba - e.first_lba + 1) * sector, type_guid: e.type_guid, guid: e.guid, attributes: e.attributes, name: e.name.clone(), ..Default::default() }
}

pub fn old_mbr_entry(n: u32, e: &table::MbrEntry, sector: u64) -> Entry {
    Entry { n, start: u64::from(e.first_lba) * sector, length: u64::from(e.sectors) * sector, mbr_type: e.kind, boot: e.boot, ..Default::default() }
}

/// Adds one entry to the table of the target. The result is its number.
#[allow(clippy::too_many_arguments)]
fn new_entry(from: &Origin, part: &Partition, target: &Arc<dyn Dev>, t: &table::Table, torn: bool, want: Part, end: u64, plan: &mut Plan) -> u32 {
    let sector = u64::from(plan.sector);
    let mut entry = from.entry(part);
    (entry.start, entry.length) = (want.start, want.length);
    if want.start % MIB != 0 {
        plan.fail("alignment", "The new partition must start at a whole MiB.", "");
    }
    let overlaps = |start: u64, length: u64| want.start < start.saturating_add(length) && start < end;
    match t.style {
        Style::Gpt => {
            if !torn && !t.differences(&**target).is_empty() {
                plan.fail("table", "The two copies of the target's GPT don't agree.", "Repair the table first.");
            }
            let Some(g) = t.gpt() else { return 0 };
            let h = &g.header;
            if want.start / sector < h.first_usable || (end - 1) / sector > h.last_usable || g.entries.iter().any(|e| overlaps(e.first_lba.saturating_mul(sector), (e.last_lba - e.first_lba + 1).saturating_mul(sector))) {
                plan.fail("overlap", "The new partition doesn't fit into free space.", "");
            }
            let n = (1..=h.entry_count).find(|n| !g.entries.iter().any(|e| e.n == *n)).unwrap_or(0);
            if n == 0 {
                plan.fail("table", "The target's table is full.", "");
                return 0;
            }
            if from.table.style != Style::Gpt {
                entry.type_guid = BASIC;
                (entry.guid, entry.attributes) = ([0; 16], 0);
            }
            entry.n = n;
            let mut entries: Vec<Entry> = g.entries.iter().map(|e| old_entry(e, sector)).collect();
            entries.push(entry);
            plan.table = NewTable::Gpt { count: h.entry_count, size: h.entry_size, disk_guid: h.disk_guid, entries, boot_code: Vec::new(), change: Some((h.first_usable, h.last_usable)) };
            n
        }
        _ => {
            let m = t.mbr.clone().unwrap_or_default();
            if want.start < sector || end / sector > u64::from(u32::MAX) || m.entries.iter().any(|e| e.used() && overlaps(u64::from(e.first_lba) * sector, u64::from(e.sectors) * sector)) {
                plan.fail("overlap", "The new partition doesn't fit into free space outside the extended partition.", "");
            }
            let Some(slot) = m.entries.iter().position(|e| !e.used()) else {
                plan.fail("table", "The target's MBR has no free place for a primary partition.", "");
                return 0;
            };
            entry.n = slot as u32 + 1;
            entry.boot = 0;
            if from.table.style != Style::Mbr {
                entry.mbr_type = 0x07;
            }
            let entries = m
                .entries
                .iter()
                .enumerate()
                .filter(|(_, e)| e.used())
                .map(|(i, e)| old_mbr_entry(i as u32 + 1, e, sector))
                .chain([entry.clone()])
                .collect();
            let boot_code = read_bytes(&**target, 0, 440).unwrap_or_default();
            plan.table = NewTable::Mbr { signature: m.disk_signature, boot_code, entries, ebrs: Vec::new(), change: true };
            entry.n
        }
    }
}

/// The jobs of `compare`: each partition of the source against its place on the target.
fn compare(sys: &dyn Sys, req: &Request, from: &Origin, target: &Arc<dyn Dev>, plan: &mut Plan) -> Result<(), Fail> {
    let sector = u64::from(plan.sector);
    let theirs = table::read(&**target).partitions(&**target);
    let wanted: Vec<(Partition, u64, u64)> = if req.parts.is_empty() {
        from.parts
            .iter()
            .filter_map(|p| match theirs.iter().find(|t| t.n == p.n) {
                Some(t) => Some((p.clone(), t.start, t.length)),
                None if from.table.style == Style::None => Some((p.clone(), 0, p.length.min(target.size()))),
                None => {
                    plan.fail("table", format!("The target has no partition {}.", p.n), "");
                    None
                }
            })
            .collect()
    } else {
        let mut list = Vec::new();
        for w in &req.parts {
            let p = from.parts.iter().find(|p| p.n == w.from).ok_or_else(|| Fail::protocol(format!("The source has no partition {}.", w.from)))?;
            if w.start.checked_add(w.length).is_none_or(|e| e > target.size()) || w.start % sector != 0 || w.length % sector != 0 {
                return Err(Fail::protocol("A part is not on the target."));
            }
            list.push((p.clone(), w.start, w.length));
        }
        list
    };
    for (p, start, length) in wanted {
        let mut content = from.content(sys, req, plan, &p, p.length)?;
        if length < content.volume {
            plan.fail("fit", format!("Partition {} became smaller, so its blocks can't be compared.", p.n), "");
        }
        // only what is on both sides
        let end = length.min(p.length);
        let clip = |list: &mut Vec<Piece>| {
            list.retain_mut(|x| {
                x.len = x.len.min(end.saturating_sub(x.at));
                x.len > 0
            })
        };
        clip(&mut content.pieces);
        clip(&mut content.held_pieces);
        content.held.retain_mut(|h| {
            h.1 = h.1.min(end.saturating_sub(h.0));
            h.1 > 0
        });
        plan.jobs.push(Job { from: p.n, number: p.n, start, length, old_start: p.start, content, partition: true });
    }
    Ok(())
}

/// `table_write`: the saved table on each target.
fn saved_table(from: &Origin, plan: &mut Plan) -> Result<(), Fail> {
    let sector = u64::from(plan.sector);
    let smallest = plan.targets.iter().map(|t| t.size).min().unwrap_or(0);
    if from.table.style == Style::None {
        plan.fail("table", "The saved table has no partitions.", "");
        return Ok(());
    }
    let mut entries: Vec<Entry> = from.parts.iter().map(|p| from.entry(p)).collect();
    let end = entries.iter().map(|e| e.start + e.length).max().unwrap_or(0);
    let (count, size) = gpt_shape(&from.table);
    let kept = if from.table.style == Style::Gpt { reserve(count, size, sector) } else { 0 };
    plan.min = end + kept;
    if plan.min > smallest {
        plan.fail("size", "The partitions of the saved table don't fit on the target.", "Use a larger disk.");
    }
    plan.table = if from.table.style == Style::Gpt {
        let g = from.table.gpt();
        let list = (2 + tables::Gpt::list_sectors(count, size, sector)) * sector;
        if entries.iter().any(|e| e.start < list) {
            plan.fail("table", "A partition of the saved table starts inside the place of the table.", "");
        }
        NewTable::Gpt { count, size, disk_guid: g.map(|g| g.header.disk_guid).unwrap_or_default(), entries, boot_code: boot_code(from), change: None }
    } else {
        let m = from.table.mbr.clone().unwrap_or_default();
        let mut ebrs = Vec::new();
        if m.broken {
            plan.fail("table", "The saved table misses a part of its logical partitions.", "");
        } else if m.logical.is_empty() && m.entries.iter().any(|x| x.used() && x.extended()) {
            plan.check("table", "warn", "The saved table has an extended partition without logical partitions.", "");
        }
        entries.retain(|e| e.n <= 4);
        for (i, x) in m.entries.iter().enumerate().filter(|(_, x)| x.used() && x.extended()) {
            entries.push(Entry { n: i as u32 + 1, start: u64::from(x.first_lba) * sector, length: u64::from(x.sectors) * sector, mbr_type: x.kind, boot: x.boot, ..Default::default() });
            for at in m.chain.iter().map(|at| at * sector) {
                ebrs.push((at, read_bytes(&*from.dev, at, sector as usize)?));
            }
        }
        NewTable::Mbr { signature: m.disk_signature, boot_code: boot_code(from), entries, ebrs, change: false }
    };
    Ok(())
}

/// What `expect` compares, read from the disk itself. It opens the disk for reading only.
pub fn identify(sys: &dyn Sys, path: &str) -> Result<Value, Fail> {
    let f = sys.facts(path)?;
    let dev = sys.open(path, f.sector)?;
    read_bytes(&*dev, 0, f.sector as usize)?;
    let t = table::read(&*dev);
    let guid = Some(disk_id(&t)).filter(|g| !g.is_empty());
    Ok(json!({"serials": f.serials, "model": f.model, "size": f.size, "sector": f.sector, "guid": guid, "style": style_name(&t), "layout": tables::layout_hash(&*dev)?}))
}

/// The request with the numbers of the table: the caller names each partition with its own number, and tells where it starts.
fn by_table(req: &Request, from: &Origin) -> Result<Request, Fail> {
    let mut out = req.clone();
    let Source::Disk(d) = &mut out.source else { return Ok(out) };
    if d.numbers.is_empty() {
        return Ok(out);
    }
    let numbers = d.numbers.clone();
    let real = |n: u32| {
        let start = numbers.iter().find(|x| x.0 == n).map(|x| x.1);
        let part = from.parts.iter().find(|p| Some(p.start) == start);
        part.map(|p| p.n).ok_or_else(|| Fail::new("identity", format!("The disk has no partition at the place of partition {n}.")))
    };
    for v in &mut d.volumes {
        v.0 = real(v.0)?;
    }
    for p in &mut out.parts {
        p.from = real(p.from)?;
    }
    if let Some(g) = &mut out.grow {
        *g = real(*g)?;
    }
    Ok(out)
}

pub fn make(sys: &dyn Sys, req: &Request) -> Result<Plan, Fail> {
    let mut plan = Plan { sector: 512, old_sector: 512, jobs: Vec::new(), table: NewTable::None, targets: Vec::new(), checks: Vec::new(), min: 0, locks: Vec::new(), source: Value::Null };
    if (req.op.one_part() || req.op == Op::Compare) && req.targets.len() > 1 {
        return Err(Fail::protocol("This operation takes one target."));
    }
    let mut targets = Vec::new();
    for d in &req.targets {
        let (facts, dev) = prove(sys, d)?;
        targets.push((d, facts, dev));
    }
    let from = Origin::open(sys, req, &mut plan)?;
    plan.old_sector = from.dev.sector();
    plan.sector = targets.first().map_or(plan.old_sector, |t| t.1.sector);
    let converts = matches!(req.op, Op::Clone | Op::Restore | Op::ClonePart | Op::RestorePart) && matches!(plan.old_sector, 512 | 4096);
    let translated = by_table(req, &from)?;
    let req = &translated;

    let writes = req.op != Op::Compare;
    for (i, (d, f, _)) in targets.iter().enumerate() {
        let same = |path: &str, other: &Facts| {
            sys.same(path, &d.path) || f.serials.iter().any(|s| !s.is_empty() && other.serials.contains(s)) && other.model == f.model && other.size == f.size
        };
        if let (Source::Disk(s), Some(sf)) = (&req.source, &from.facts) {
            if same(&s.path, sf) || s.volumes.iter().any(|v| sys.same(&v.1, &d.path)) {
                plan.fail("same_disk", "The target is the source.", "Choose another disk.");
            }
        }
        if let Source::Image(v) = &req.source {
            let path = v["path"].as_str().unwrap_or_default();
            // one partition can come from an image that is on another partition of the same disk
            let hit = |r: &(u64, u64)| req.op != Op::RestorePart || req.parts.iter().any(|p| p.start < r.0.saturating_add(r.1) && r.0 < p.start.saturating_add(p.length));
            if sys.same(path, &d.path) || writes && sys.holds(path, &d.path).iter().any(hit) {
                plan.fail("image_here", "The image is on the target.", "Copy the image to another disk first.");
            }
        }
        if targets[..i].iter().any(|(o, of, _)| same(&o.path, of)) {
            plan.fail("twice", "A target is in the list two times.", "");
        }
        if writes && f.system {
            plan.fail("system_disk", "This is the disk of the running system, or it has its page file.", "Choose another disk.");
        }
        if writes && f.twin {
            plan.fail("unique", "Another disk has the same identity, so Conqueror can't tell them apart.", "Disconnect one of them.");
        }
        if writes && f.read_only {
            plan.fail("read_only", "The target is write-protected.", "");
        }
        if f.sector != plan.sector {
            plan.fail("sector", "The targets have different sector sizes.", "Use a separate copy for each sector size.");
        } else if f.sector != plan.old_sector && !converts {
            plan.fail("sector", format!("The source has sectors of {} bytes and the target of {}.", plan.old_sector, f.sector), "Use a disk with the same sector size.");
        }
        plan.targets.push(Target { path: d.path.clone(), size: f.size });
    }
    // a table that nobody understands gives no layout
    if !plan.can_apply() && plan.checks.iter().any(|c| matches!(c.id, "table" | "sector") && c.status == "fail") {
        return Ok(plan);
    }
    match req.op {
        Op::Clone | Op::Restore => whole_disk(sys, req, &from, &mut plan)?,
        Op::ClonePart | Op::RestorePart => one_part(sys, req, &from, &targets[0].2, &mut plan)?,
        Op::Compare => compare(sys, req, &from, &targets[0].2, &mut plan)?,
        Op::TableWrite => saved_table(&from, &mut plan)?,
        Op::Identify | Op::Change | Op::Media | Op::StartEntries | Op::WinStart | Op::RescueMenu | Op::NewPc | Op::WinUsb => return Err(Fail::protocol("This operation has no plan here.")),
    }
    // the answers have the numbers of the caller
    if let Source::Disk(DiskReq { numbers, .. }) = &req.source {
        for j in plan.jobs.iter_mut().filter(|j| j.partition && !numbers.is_empty()) {
            j.from = numbers.iter().find(|n| n.1 == j.old_start).map_or(0, |n| n.0);
        }
    }
    if writes && req.op != Op::TableWrite {
        if !req.new_ids && matches!(req.op, Op::Clone | Op::Restore) && from.table.style != Style::None {
            plan.check("same_ids", "warn", "The copy has the same IDs as the source. Don't connect both disks at the same time.", "Turn on new IDs.");
        }
        if from.facts.as_ref().is_some_and(|f| f.system) {
            let detail = if req.new_ids { "The copy gets the new IDs in its start files. Try a start from it before you erase this disk." } else { "The copy of a system disk may need a repair of its start files." };
            plan.check("boot", "warn", detail, "");
        }
    }
    Ok(plan)
}
