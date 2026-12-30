//! `erase`: overwrites a disk, a partition or the unallocated space of a disk, and reads it back. `Work` is the run on one target. `purge.rs`
//! uses it too: it counts what is written and read, keeps the bad places, and gives the values of a certificate.
//!
//! An error of one place does not end the work, and it never disappears: the result is then "not_complete".
use std::collections::BTreeMap;
use std::io;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use chacha20::cipher::{KeyIvInit, StreamCipher, StreamCipherSeek};
use chacha20::ChaCha20;
use serde_json::{json, Map, Value};

use super::change::{self, merge, no, understood, Behind, Change, Made, Out1, Put, Spot, Stage, Stop, MIB};
use super::dev::{Facts, Fence, Sys};
use super::plan::Check;
use super::request::{number, text, DiskReq, Request};
use super::run::Control;
use super::{event, purge, tables};
use crate::dev::{read_bytes, Aligned, Dev, Window};
use crate::ident;
use crate::job::{Fail, Out};
use crate::table::{self, Style};

pub const MOST_TARGETS: usize = 8;
/// One write or read.
const BLOCK: u64 = 4 << 20;
/// A block with an error is tried again in these pieces, and each piece with an error in the small ones. 4096 bytes is one sector inside of
/// most disks, also when they tell 512.
const PIECE: u64 = 64 << 10;
const SMALL: u64 = 4096;
/// Both ends of a range get zeros also with random data. Random bytes there can look like a partition table or a boot sector.
const EDGE: u64 = 64 << 10;
/// Pieces with an error, one after the other, before the work on a target ends.
const ROW: u32 = 100;
const MOST_BAD: usize = 200;
/// The samples of NIST SP 800-88: two places in each of 1000 equal parts, each with 5% of the part. This program also reads both ends.
const PARTS: u64 = 1000;
const ENDS: u64 = 64 * MIB;
/// The table is compared while the work runs next to other partitions.
const WATCH: Duration = Duration::from_secs(2);
const WINDOW: u64 = 64 * MIB;

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum What {
    Disk,
    Partition,
    Gaps,
}
impl What {
    pub fn name(self) -> &'static str {
        match self {
            What::Disk => "disk",
            What::Partition => "partition",
            What::Gaps => "gaps",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Method {
    Zeros,
    Random,
    Test,
}
impl Method {
    pub fn name(self) -> &'static str {
        match self {
            Method::Zeros => "zeros",
            Method::Random => "random",
            Method::Test => "test",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Verify {
    None,
    Sample,
    Full,
}
impl Verify {
    pub fn name(self) -> &'static str {
        match self {
            Verify::None => "none",
            Verify::Sample => "sample",
            Verify::Full => "full",
        }
    }
}

#[derive(Debug, Clone)]
pub struct Erase {
    pub what: What,
    pub method: Method,
    pub passes: u32,
    pub verify: Verify,
    /// Only for a partition.
    pub number: u32,
    pub start: Option<u64>,
}

pub fn passes(o: &Map<String, Value>) -> Result<u32, Fail> {
    match o.get("passes").map_or(Ok(1), |n| number(n, "passes"))? {
        n @ 1..=7 => Ok(n as u32),
        _ => Err(Fail::protocol("`passes` is not 1 to 7.")),
    }
}

/// `number` and `start` of a request that names one partition. Without them: number 0 and no start.
pub fn place(o: &Map<String, Value>, one: bool) -> Result<(u32, Option<u64>), Fail> {
    match (one, o.get("number"), o.get("start")) {
        (true, Some(n), Some(s)) => Ok((change::part_number(n)?, Some(number(s, "start")?))),
        (true, ..) => Err(Fail::protocol("`number` and `start` of the partition are missing.")),
        (false, None, None) => Ok((0, None)),
        (false, ..) => Err(Fail::protocol("`number` and `start` are only for one partition.")),
    }
}

pub fn parse(o: &Map<String, Value>) -> Result<Erase, Fail> {
    let word = |key: &str| o.get(key).map_or_else(|| Err(Fail::protocol(format!("`{key}` is missing."))), |v| text(v, key));
    let what = match word("what")?.as_str() {
        "disk" => What::Disk,
        "partition" => What::Partition,
        "gaps" => What::Gaps,
        _ => return Err(Fail::protocol("`what` is not disk, partition or gaps.")),
    };
    let method = match word("method")?.as_str() {
        "zeros" => Method::Zeros,
        "random" => Method::Random,
        "test" => Method::Test,
        _ => return Err(Fail::protocol("`method` is not zeros, random or test.")),
    };
    let verify = match o.get("verify").map_or(Ok("full".into()), |v| text(v, "verify"))?.as_str() {
        "none" => Verify::None,
        "sample" => Verify::Sample,
        "full" => Verify::Full,
        _ => return Err(Fail::protocol("`verify` is not none, sample or full.")),
    };
    let passes = passes(o)?;
    if method == Method::Test && passes != 1 {
        return Err(Fail::protocol("The test takes one pass."));
    }
    let (number, start) = place(o, what == What::Partition)?;
    Ok(Erase { what, method, passes, verify, number, start })
}

/// The members of `more` in the object `v`.
pub fn with(v: &Value, more: Value) -> Value {
    let mut o = v.as_object().cloned().unwrap_or_default();
    if let Value::Object(m) = more {
        o.extend(m);
    }
    Value::Object(o)
}

/// `list` without the bytes of `holes`. Both have ranges (offset, length), and `holes` is sorted and joined.
fn without(list: &[(u64, u64)], holes: &[(u64, u64)]) -> Vec<(u64, u64)> {
    let mut out = Vec::new();
    for &(at, len) in list {
        let (mut from, end) = (at, at + len);
        for h in holes.iter().filter(|h| h.0 < end && h.0.saturating_add(h.1) > at) {
            if h.0 > from {
                out.push((from, h.0 - from));
            }
            from = from.max(h.0.saturating_add(h.1));
        }
        if from < end {
            out.push((from, end - from));
        }
    }
    out
}

/// The ranges of a disk that belong to no partition and not to the table.
struct Free {
    ranges: Vec<(u64, u64)>,
    /// The space before the first MiB of an MBR disk has data.
    boot: bool,
    /// The disk has an extended partition.
    extended: bool,
}
fn gaps(dev: &dyn Dev, size: u64) -> Result<Free, Stop> {
    let sector = u64::from(dev.sector());
    let t = understood(dev)?;
    // one copy of the table can know a partition that the other does not have
    if !t.differences(dev).is_empty() {
        return no("table", "The two copies of the partition table don't agree.", "Repair the table first.");
    }
    let mbr = t.style == Style::Mbr;
    let (from, to) = match t.gpt().filter(|_| !mbr) {
        // what is before the first usable sector is not free: some boards have their loader there
        Some(g) => (g.header.first_usable.saturating_mul(sector), g.header.last_usable.saturating_add(1).saturating_mul(sector)),
        None => (MIB, size),
    };
    let to = to.min(size);
    let mut holes: Vec<(u64, u64)> = t.partitions(dev).iter().map(|p| (p.start, p.length)).collect();
    holes.extend(t.areas(dev));
    // a damaged link in the chain of logical partitions hides the ones after it, so the full extended partition stays as it is
    let extended = t.mbr.iter().filter(|_| mbr).flat_map(|m| &m.entries).find(|e| e.used() && e.extended());
    holes.extend(extended.map(|e| (u64::from(e.first_lba) * sector, u64::from(e.sectors) * sector)));
    let free = without(&[(from.min(to), to - from.min(to))], &merge(holes));
    let before = without(&[(sector, MIB - sector)], &merge(t.partitions(dev).iter().map(|p| (p.start, p.length)).collect()));
    let boot = mbr && before.iter().any(|r| read_bytes(dev, r.0, r.1 as usize).is_ok_and(|b| !crate::image::is_zero(&b)));
    Ok(Free { ranges: free, boot, extended: extended.is_some() })
}

/// What the operation writes on this disk. It only reads.
pub fn make(dev: &dyn Dev, e: &Erase) -> Result<Made, Stop> {
    let size = super::layout::disk_size(dev)?;
    let ends = |start: u64, length: u64| super::layout::ends(start, length).to_vec();
    let mut made = Made { method: e.method.name(), ..Default::default() };
    let (ranges, number) = match e.what {
        What::Disk => {
            made.first = merge([table::areas(dev), ends(0, size)].concat());
            made.locks = vec![(0, size)];
            made.steps.push(("wipe", 0, 0, 0));
            (vec![(0, size)], 0)
        }
        What::Partition => {
            let t = understood(dev)?;
            let Some(p) = t.partitions(dev).into_iter().find(|p| p.n == e.number) else { return no("number", format!("The disk has no partition {}.", e.number), "") };
            if p.start + p.length > size || p.length % u64::from(dev.sector()) != 0 {
                return no("number", "The partition is not in whole sectors of the disk.", "Repair the table first.");
            }
            made.first = merge(ends(p.start, p.length));
            made.locks = vec![(p.start, p.length)];
            made.steps.push(("wipe", p.n, p.start, p.length));
            made.parts.push(Out1 { number: p.n, start: p.start, length: p.length, ..Default::default() });
            (vec![(p.start, p.length)], p.n)
        }
        What::Gaps => {
            let Free { ranges: list, boot, extended } = gaps(dev, size)?;
            if extended {
                made.notes.push(("extended", "The disk has an extended partition. Conqueror leaves the space inside it as it is.".into()));
            }
            if list.is_empty() {
                return no("size", "The disk has no unallocated space.", "");
            }
            if boot {
                made.notes.push(("boot_area", "The space before the first MiB has data. It can be the loader of a system, so Conqueror leaves it as it is.".into()));
            }
            (list, 0)
        }
    };
    if e.method == Method::Test {
        made.steps.extend(ranges.iter().map(|r| ("test", number, r.0, r.1)));
    }
    made.steps.extend(ranges.iter().map(|r| ("erase", number, r.0, r.1)));
    if e.verify != Verify::None {
        made.steps.push(("check", 0, 0, 0));
    }
    let total: u64 = ranges.iter().map(|r| r.1).sum();
    let check = match e.verify {
        Verify::None => 0,
        Verify::Full => total,
        Verify::Sample => total.min(2 * ENDS + total / 10),
    };
    made.info = json!({"bytes": total, "check_bytes": check, "ranges": ranges.len(), "level": "clear"});
    made.zone = ranges.clone();
    made.stages.push(Stage::of(ranges.into_iter().map(Put::zeros).collect()));
    Ok(made)
}

/// The member `note` of a target: old data can stay in flash memory that an overwrite does not reach.
pub fn note(f: &Facts) -> Option<&'static str> {
    match f.solid {
        Some(true) => Some("ssd"),
        None => Some("maybe_ssd"),
        Some(false) => None,
    }
}

fn check(id: &'static str, status: &'static str, detail: impl Into<String>, fix: &str) -> Check {
    Check { id, status, detail: detail.into(), fix: fix.into() }
}

/// What makes a disk a member of a group of disks. `only`: the partition that the job is for. None: all of the disk.
pub fn pool(dev: &std::sync::Arc<dyn Dev>, only: Option<(u64, u64)>) -> Option<Check> {
    let mut found = Vec::new();
    for p in table::read(&**dev).partitions(&**dev).iter().filter(|p| only.is_none_or(|o| o == (p.start, p.length))) {
        let window = Window::new(dev.clone(), p.start, p.length);
        found.extend(ident::by_type(p).or_else(|| ident::identify(&window).ok()).and_then(group));
    }
    if only.is_none() {
        found.extend(whole_member(dev));
    }
    found.into_iter().next().map(in_pool)
}
/// The group that has the full disk, and not only a partition of it.
fn whole_member(dev: &std::sync::Arc<dyn Dev>) -> Option<String> {
    // the RAID of an Intel chipset is in the second last sector
    let last = dev.size().checked_sub(2 * u64::from(dev.sector()));
    let intel = || last.and_then(|at| read_bytes(&**dev, at, 24).ok()).is_some_and(|b| &b == b"Intel Raid ISM Cfg Sig. ").then(|| "Intel RAID member".to_string());
    ident::identify(&**dev).ok().and_then(group).or_else(intel)
}
fn group(f: ident::Found) -> Option<String> {
    matches!(f.kind, "lvm" | "mdraid" | "zfs" | "spaces" | "ldm").then_some(f.text)
}
fn in_pool(first: String) -> Check {
    check("pool", "fail", format!("The disk is a part of a group of disks: {first}."), "Remove it from its group first. If the group is gone, remove all partitions of this disk first.")
}

/// The checks that need the facts of the system.
pub fn checks(f: &Facts, dev: &std::sync::Arc<dyn Dev>, e: &Erase, made: &mut Made) -> Vec<Check> {
    let part = made.parts.first().map(|p| (p.start, p.length));
    // the job for the gaps writes in no partition, and `make` refused the tables of Storage Spaces and dynamic disks. But a RAID of full
    // disks has its data behind the last partition
    let pool = if e.what == What::Gaps { whole_member(dev).map(in_pool) } else { pool(dev, part) };
    let mut out: Vec<Check> = pool.into_iter().collect();
    match f.solid {
        Some(true) => out.push(check("ssd", "warn", "An SSD can keep old data in places that an overwrite doesn't reach.", "Use the erase command of the disk.")),
        None => out.push(check("ssd", "warn", "Conqueror can't tell if this disk has flash memory. Flash memory can keep old data in places that an overwrite doesn't reach.", "")),
        Some(false) => {}
    }
    if e.verify == Verify::None {
        out.push(check("verify", "warn", "Without a check, nobody knows if the disk took the new data.", "Turn on the check."));
    }
    made.info = with(&made.info, json!({"note": note(f)}));
    out
}

/// "2026-12-24T03:04:05Z" from the seconds since 1970.
pub fn utc(secs: u64) -> String {
    let (days, rest) = (secs / 86400, secs % 86400);
    // the days since 1 March of year 0: a leap day is then the last day of its year
    let z = days + 719_468;
    let (era, doe) = (z / 146_097, z % 146_097);
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let m = (5 * doy + 2) / 153;
    let (day, month) = (doy - (153 * m + 2) / 5 + 1, if m < 10 { m + 3 } else { m - 9 });
    let year = yoe + era * 400 + u64::from(month <= 2);
    format!("{year:04}-{month:02}-{day:02}T{:02}:{:02}:{:02}Z", rest / 3600, rest / 60 % 60, rest % 60)
}
fn now() -> String {
    utc(SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_secs()))
}

/// The bytes that a pass writes. The check makes them again.
pub enum Pattern {
    Zeros,
    /// ChaCha20 with this key. Each MiB of the disk has its own nonce, so the check can start at each place.
    Random([u8; 32]),
    /// The number of the sector in each sector, as eight bytes, and the same with all bits changed.
    Address,
}
impl Pattern {
    /// `at`: the place on the disk. `edges`: ranges that always get zeros.
    fn fill(&self, at: u64, buf: &mut [u8], sector: u64, edges: &[(u64, u64)]) {
        match self {
            Pattern::Zeros => return buf.fill(0),
            Pattern::Random(key) => {
                let mut done = 0;
                while done < buf.len() {
                    let pos = at + done as u64;
                    let n = (MIB - pos % MIB).min((buf.len() - done) as u64) as usize;
                    let mut nonce = [0u8; 12];
                    nonce[..8].copy_from_slice(&(pos / MIB).to_le_bytes());
                    let mut c = ChaCha20::new(&(*key).into(), &nonce.into());
                    c.seek(pos % MIB);
                    let part = &mut buf[done..done + n];
                    part.fill(0);
                    c.apply_keystream(part);
                    done += n;
                }
            }
            Pattern::Address => {
                for (i, s) in buf.chunks_mut(sector as usize).enumerate() {
                    let n = at / sector + i as u64;
                    for (k, w) in s.chunks_exact_mut(8).enumerate() {
                        w.copy_from_slice(&if k % 2 == 0 { n } else { !n }.to_le_bytes());
                    }
                }
            }
        }
        for e in edges {
            let (from, to) = (e.0.max(at), (e.0 + e.1).min(at + buf.len() as u64));
            if from < to {
                buf[(from - at) as usize..(to - at) as usize].fill(0);
            }
        }
    }
}

/// Ranges of a disk as one row of bytes: `v` is a place in the row.
pub struct Space {
    ranges: Vec<(u64, u64)>,
    from: Vec<u64>,
    pub total: u64,
}
impl Space {
    pub fn new(ranges: &[(u64, u64)]) -> Space {
        let mut total = 0;
        let mut from = Vec::with_capacity(ranges.len());
        for r in ranges {
            from.push(total);
            total += r.1;
        }
        Space { ranges: ranges.to_vec(), from, total }
    }
    /// The place on the disk of `v`, and how many bytes from there one read or write takes.
    fn at(&self, v: u64, most: u64) -> (u64, u64) {
        let i = self.from.partition_point(|f| *f <= v).saturating_sub(1);
        let (start, len) = self.ranges[i];
        let skip = v - self.from[i];
        let at = start + skip;
        (at, (len - skip).min(BLOCK - at % BLOCK).min(most))
    }
}

/// The pieces of `len` bytes at `at` that end at multiples of `step` on the disk: (offset in the buffer, length).
fn split(at: u64, len: usize, step: u64) -> impl Iterator<Item = (usize, usize)> {
    let mut off = 0;
    std::iter::from_fn(move || {
        let left = len - off;
        let n = (step - (at + off as u64) % step).min(left as u64) as usize;
        off += n;
        (n > 0).then_some((off - n, n))
    })
}

/// The disk is gone, or it takes no writes at all.
fn lost(e: &io::Error) -> bool {
    let raw = e.raw_os_error().unwrap_or(0);
    #[cfg(windows)]
    return matches!(raw, 2 | 6 | 19 | 21 | 31 | 55 | 433 | 1112 | 1167);
    #[cfg(unix)]
    return matches!(raw, libc::ENODEV | libc::ENXIO | libc::ENOMEDIUM | libc::ESHUTDOWN | libc::EBADF | libc::EROFS | libc::EPERM);
}

/// The places to read of a range with `total` bytes, in units of `unit` bytes: (place, length). The second value: how many samples.
pub fn samples(total: u64, unit: u64, sys: &dyn Sys) -> Result<(Vec<(u64, u64)>, u64), Fail> {
    let part = total / PARTS / unit;
    if total <= 4 * ENDS || part < 40 {
        return Ok((vec![(0, total)], 1));
    }
    let len = part.div_ceil(20);
    let mut raw = vec![0; PARTS as usize * 16];
    sys.random(&mut raw)?;
    let mut list = vec![(0, ENDS), ((total - ENDS) / unit * unit, total - (total - ENDS) / unit * unit)];
    for (i, r) in raw.as_chunks::<16>().0.iter().enumerate() {
        let one = |b: &[u8]| u64::from_le_bytes(b.try_into().unwrap_or_default()) % (part - 2 * len + 1);
        let (a, b) = (one(&r[..8]), one(&r[8..]));
        let base = i as u64 * part;
        list.push(((base + a.min(b)) * unit, len * unit));
        list.push(((base + a.max(b) + len) * unit, len * unit));
    }
    let count = list.len() as u64;
    Ok((merge(list), count))
}

struct Bad {
    /// "write": the disk did not take the write. "read": it can't be read. "data": it gives other bytes.
    kind: &'static str,
    at: u64,
    len: u64,
}

/// How fast the disk was. A pause and the work of the program do not count.
#[derive(Default)]
struct Meter {
    bytes: u64,
    time: Duration,
    window: (u64, Duration),
    slowest: Option<u64>,
}
fn rate(bytes: u64, time: Duration) -> u64 {
    (bytes as f64 / time.as_secs_f64().max(1e-6)) as u64
}
impl Meter {
    fn add(&mut self, bytes: u64, time: Duration) {
        self.bytes += bytes;
        self.time += time;
        self.window.0 += bytes;
        self.window.1 += time;
        if self.window.0 >= WINDOW {
            let r = rate(self.window.0, self.window.1);
            self.slowest = Some(self.slowest.map_or(r, |s| s.min(r)));
            self.window = Default::default();
        }
    }
    fn json(&self) -> Value {
        let all = rate(self.bytes, self.time);
        json!({"average": all, "slowest": self.slowest.unwrap_or(all)})
    }
}

/// What happened on one target.
#[derive(Default)]
pub struct Report {
    pub method: &'static str,
    pub passes: u32,
    pub verify: &'static str,
    pub level: Option<&'static str>,
    pub note: Option<&'static str>,
    serials: Vec<String>,
    start: String,
    /// Bytes that the disk took, and bytes that came back.
    pub written: u64,
    pub read: u64,
    /// Bytes of the range that have other data than before.
    pub erased: u64,
    pub total: u64,
    pub samples: u64,
    pub checked: bool,
    bad: Vec<Bad>,
    /// All bad places without overlap: start and end.
    places: BTreeMap<u64, u64>,
    /// The kind and the end of the last bad range.
    last_bad: Option<(&'static str, u64)>,
    pub bad_count: u64,
    bad_bytes: u64,
    phase: &'static str,
    pass: u32,
    done: u64,
    of: u64,
    speed: Option<(Meter, Meter)>,
    pub reread: Option<bool>,
    /// More members of a purge.
    pub more: Value,
}

impl Report {
    fn bad(&mut self, kind: &'static str, at: u64, len: u64) {
        // a place that did not take the write gives old bytes too, and a later pass finds it again
        let end = at + len;
        let (mut from, mut to, mut known) = (at, end, 0);
        while let Some((&a, &b)) = self.places.range(..=to).next_back().filter(|p| *p.1 >= from) {
            known += b.min(end).saturating_sub(a.max(at));
            (from, to) = (from.min(a), to.max(b));
            self.places.remove(&a);
        }
        self.places.insert(from, to);
        if known == len {
            return;
        }
        self.bad_bytes += len - known;
        // the list has only the first ranges, and the count has all
        if self.last_bad != Some((kind, at)) {
            self.bad_count += 1;
            if self.bad.len() < MOST_BAD {
                self.bad.push(Bad { kind, at, len });
            }
        } else if let Some(b) = self.bad.last_mut().filter(|b| b.kind == kind && b.at + b.len == at) {
            b.len += len;
        }
        self.last_bad = Some((kind, end));
    }
}

/// The work on one target after its lock.
pub struct Work<'a> {
    pub fence: &'a Fence,
    pub sys: &'a dyn Sys,
    pub control: &'a Control,
    pub out: &'a Out,
    pub index: usize,
    pub report: Report,
    sector: u64,
    row: u32,
    said: Option<Instant>,
    phase_start: Instant,
    paused: Duration,
    /// The hash of the table, and the time of the last comparison.
    watch: Option<(String, Instant)>,
}

impl<'a> Work<'a> {
    pub fn phase(&mut self, phase: &'static str, pass: u32, of: u64) {
        let r = &mut self.report;
        (r.phase, r.pass, r.done, r.of) = (phase, pass, 0, of);
        (self.said, self.phase_start, self.paused) = (None, Instant::now(), Duration::ZERO);
    }
    pub fn at(&mut self, done: u64) {
        self.report.done = done;
        if self.said.is_some_and(|s| s.elapsed() < Duration::from_millis(200)) && done < self.report.of {
            return;
        }
        self.said = Some(Instant::now());
        let r = &self.report;
        let rate = rate(done, self.phase_start.elapsed().saturating_sub(self.paused));
        event(self.out, "progress", json!({"phase": r.phase, "target": self.index, "pass": r.pass, "passes": r.passes, "done": done, "total": r.of, "rate": rate, "bad": r.bad_count}));
    }
    /// Waits in a pause. An error after a stop.
    fn go(&mut self) -> Result<(), Fail> {
        let t = Instant::now();
        let r = self.control.go();
        if t.elapsed() > Duration::from_millis(10) {
            self.paused += t.elapsed();
        }
        r?;
        if let Some((hash, last)) = self.watch.as_mut().filter(|w| w.1.elapsed() >= WATCH) {
            *last = Instant::now();
            if tables::layout_hash(&Behind(self.fence))? != *hash {
                return Err(Fail::new("changed", "Another program changed the partition table, so Conqueror stopped."));
            }
        }
        Ok(())
    }
    pub fn bad(&mut self, kind: &'static str, at: u64, len: u64) {
        self.report.bad(kind, at, len);
    }
    /// One piece without one good byte, or one with good bytes.
    fn dead(&mut self, dead: bool) -> Result<(), Fail> {
        self.row = if dead { self.row + 1 } else { 0 };
        match self.row >= ROW {
            true => Err(Fail::new("bad_disk", format!("{ROW} places in a row failed, so Conqueror stopped the work on this disk."))),
            false => Ok(()),
        }
    }

    fn try_write(&mut self, at: u64, buf: &[u8]) -> Result<bool, Fail> {
        let t = Instant::now();
        match self.fence.put(at, buf)? {
            Ok(()) => {
                self.report.written += buf.len() as u64;
                if let Some((w, _)) = &mut self.report.speed {
                    w.add(buf.len() as u64, t.elapsed());
                }
                Ok(true)
            }
            Err(e) if lost(&e) => Err(Fail::new("io", format!("The disk is gone, or it takes no writes: {e}"))),
            Err(_) => Ok(false),
        }
    }
    pub fn try_read(&mut self, at: u64, buf: &mut [u8]) -> Result<bool, Fail> {
        let t = Instant::now();
        match self.fence.get(at, buf)? {
            Ok(()) => {
                self.report.read += buf.len() as u64;
                if let Some((_, r)) = &mut self.report.speed {
                    r.add(buf.len() as u64, t.elapsed());
                }
                Ok(true)
            }
            Err(e) if lost(&e) => Err(Fail::new("io", format!("The disk is gone: {e}"))),
            Err(_) => Ok(false),
        }
    }

    /// Writes a block, and after an error its pieces. The result: how many bytes the disk took.
    fn write(&mut self, at: u64, data: &Aligned, len: usize) -> Result<u64, Fail> {
        if self.try_write(at, &data[..len])? {
            self.row = 0;
            return Ok(len as u64);
        }
        let mut good = 0;
        for (off, n) in split(at, len, PIECE) {
            self.control.go()?;
            if self.try_write(at + off as u64, &data[off..off + n])? {
                good += n as u64;
                self.dead(false)?;
                continue;
            }
            let before = good;
            // after some pieces without one good byte, the small ones only take time
            let step = if self.row < 8 { SMALL } else { PIECE };
            for (o, m) in split(at + off as u64, n, step) {
                let place = at + (off + o) as u64;
                if step == SMALL && self.try_write(place, &data[off + o..off + o + m])? {
                    good += m as u64;
                } else {
                    self.bad("write", place, m as u64);
                }
            }
            self.dead(good == before)?;
        }
        Ok(good)
    }

    /// Compares one piece that came back. True: at least one sector is correct.
    fn compare(&mut self, at: u64, have: &[u8], want: &[u8]) -> bool {
        let sector = self.sector as usize;
        let mut good = false;
        for (i, (h, w)) in have.chunks(sector).zip(want.chunks(sector)).enumerate() {
            if h == w {
                good = true;
            } else {
                self.bad("data", at + (i * sector) as u64, h.len() as u64);
            }
        }
        good
    }
    /// Reads a block and compares it, and after an error its pieces.
    fn verify(&mut self, at: u64, want: &[u8], buf: &mut Aligned) -> Result<(), Fail> {
        let len = want.len();
        let all = self.try_read(at, &mut buf[..len])?;
        if all && buf[..len] == *want {
            self.row = 0;
            return Ok(());
        }
        for (off, n) in split(at, len, PIECE) {
            self.control.go()?;
            let place = at + off as u64;
            let mut good = false;
            if all || self.try_read(place, &mut buf[off..off + n])? {
                good = self.compare(place, &buf[off..off + n], &want[off..off + n]);
            } else {
                let step = if self.row < 8 { SMALL } else { PIECE };
                for (o, m) in split(place, n, step) {
                    let (from, to) = (off + o, off + o + m);
                    if step == SMALL && self.try_read(at + from as u64, &mut buf[from..to])? {
                        good |= self.compare(at + from as u64, &buf[from..to], &want[from..to]);
                    } else {
                        self.bad("read", at + from as u64, m as u64);
                    }
                }
            }
            self.dead(!good)?;
        }
        Ok(())
    }

    /// One pass over all of the space, and the save of it.
    pub fn pass(&mut self, space: &Space, p: &Pattern, edges: &[(u64, u64)]) -> Result<(), Fail> {
        let mut buf = Aligned::new(BLOCK.min(space.total) as usize);
        let (mut v, mut good) = (0, 0);
        while v < space.total {
            self.go()?;
            let (at, n) = space.at(v, space.total - v);
            p.fill(at, &mut buf[..n as usize], self.sector, edges);
            good += self.write(at, &buf, n as usize)?;
            v += n;
            self.report.erased = self.report.erased.max(good);
            self.at(v);
        }
        self.fence.flush()
    }
    /// Reads these places of the space again.
    pub fn check(&mut self, space: &Space, list: &[(u64, u64)], p: &Pattern, edges: &[(u64, u64)]) -> Result<(), Fail> {
        let mut want = Aligned::new(BLOCK.min(space.total) as usize);
        let mut have = Aligned::new(want.len());
        let mut done = 0;
        for &(from, len) in list {
            let mut v = from;
            while v < from + len {
                self.go()?;
                let (at, n) = space.at(v, from + len - v);
                p.fill(at, &mut want[..n as usize], self.sector, edges);
                self.verify(at, &want[..n as usize], &mut have)?;
                v += n;
                done += n;
                self.at(done);
            }
        }
        Ok(())
    }

    /// Zeros over these ranges, which tell the system what the disk has. No stop between them. A disk that keeps none of them does not
    /// keep the rest either.
    pub fn heads(&mut self, ranges: &[(u64, u64)]) -> Result<(), Fail> {
        let total: u64 = ranges.iter().map(|r| r.1).sum();
        self.phase("wipe", 0, total);
        let mut zero = Aligned::new(MIB as usize);
        let list = || ranges.iter().flat_map(|r| split(r.0, r.1 as usize, MIB).map(|(o, n)| (r.0 + o as u64, n)));
        let mut old = Vec::new();
        for (at, n) in list() {
            let mut b = Aligned::new(n);
            old.push(self.try_read(at, &mut b)?.then_some(b));
        }
        let mut done = 0;
        for (at, n) in list() {
            // an error shows again in the first pass
            self.try_write(at, &zero[..n])?;
            done += n as u64;
            self.at(done);
        }
        self.fence.flush()?;
        // sectors that had data: gone, and still there
        let (mut gone, mut kept) = (0u64, 0u64);
        for ((at, n), old) in list().zip(&old) {
            let Some(old) = old else { continue };
            if !self.try_read(at, &mut zero[..n])? {
                continue;
            }
            for (a, b) in old.chunks(self.sector as usize).zip(zero[..n].chunks(self.sector as usize)).filter(|(a, _)| !crate::image::is_zero(a)) {
                if a == b { kept += 1 } else { gone += 1 }
            }
        }
        match kept > 0 && gone == 0 {
            true => Err(Fail::new("verify", "The disk doesn't keep what Conqueror writes.")),
            false => Ok(()),
        }
    }

    pub fn reread(&mut self) {
        let r = self.fence.reread();
        self.report.reread = Some(r.is_ok());
        if let Err(e) = r {
            event(self.out, "warning", json!({"target": self.index, "message": e.text}));
        }
    }

    fn overwrite(&mut self, e: &Erase, made: &Made) -> Result<(), Fail> {
        let space = Space::new(&made.ranges());
        self.report.total = space.total;
        self.control.go()?;
        if !made.first.is_empty() {
            self.heads(&made.first)?;
            if e.what == What::Disk {
                self.fence.forget()?;
            }
        }
        if e.what != What::Disk {
            self.watch = Some((tables::layout_hash(&Behind(self.fence))?, Instant::now()));
        }
        let edges = match (e.what, space.ranges.as_slice()) {
            (What::Disk | What::Partition, [(at, len)]) => {
                let n = EDGE.min(len / 4 / self.sector * self.sector).max(self.sector).min(*len);
                vec![(*at, n), (at + len - n, n)]
            }
            _ => Vec::new(),
        };
        let everything = [(0, space.total)];
        if e.method == Method::Test {
            self.report.speed = Some(Default::default());
            self.phase("test_write", 1, space.total);
            self.pass(&space, &Pattern::Address, &[])?;
            self.phase("test_read", 1, space.total);
            self.check(&space, &everything, &Pattern::Address, &[])?;
        }
        let speed = self.report.speed.take();
        let mut last = Pattern::Zeros;
        for n in 1..=e.passes {
            if e.method == Method::Random {
                let mut key = [0; 32];
                self.sys.random(&mut key)?;
                last = Pattern::Random(key);
            }
            self.phase("erase", n, space.total);
            self.pass(&space, &last, &edges)?;
        }
        self.report.speed = speed;
        if e.verify != Verify::None {
            let list = match e.verify {
                Verify::Sample => {
                    let (list, count) = samples(space.total, self.sector.max(SMALL), self.sys)?;
                    self.report.samples = count;
                    list
                }
                _ => everything.to_vec(),
            };
            let speed = self.report.speed.take();
            self.phase("check", e.passes, list.iter().map(|l| l.1).sum());
            let result = self.check(&space, &list, &last, &edges);
            self.report.speed = speed;
            result?;
            self.report.checked = self.report.bad_count == 0;
        }
        if e.what != What::Gaps {
            self.reread();
        }
        if self.report.bad_count == 0 {
            self.report.level = Some("clear");
        }
        Ok(())
    }
}

/// The values of one target in the event `done`.
fn target_json(d: &DiskReq, r: &Report, result: &'static str, failed: Option<&Fail>, end: &str) -> Value {
    let bad: Vec<Value> = r.bad.iter().map(|b| json!({"kind": b.kind, "offset": b.at, "length": b.len})).collect();
    let mut o = json!({
        "path": d.path, "serial": d.expect.serial, "serials": r.serials, "model": d.expect.model, "size": d.expect.size, "sector": d.expect.sector,
        "method": Some(r.method).filter(|m| !m.is_empty()), "passes": r.passes, "verify": r.verify, "level": r.level.filter(|_| result == "complete"), "note": r.note, "result": result,
        "bytes": r.total, "erased": r.erased, "bytes_written": r.written, "bytes_read": r.read, "samples": r.samples,
        "written": result == "complete", "checked": r.checked && result == "complete",
        "phase": Some(r.phase).filter(|p| !p.is_empty()), "pass": r.pass, "phase_done": r.done, "phase_total": r.of,
        "bad": bad, "bad_count": r.bad_count, "bad_bytes": r.bad_bytes, "start": r.start, "end": end, "reread": r.reread,
    });
    if let Some((w, x)) = &r.speed {
        o["speed"] = json!({"write": w.json(), "read": x.json()});
    }
    if let Some(e) = failed {
        o["failed"] = json!({"code": e.code, "message": e.text.split('\u{0}').next()});
    }
    with(&o, r.more.clone())
}

/// One target from its open to its result. `Err`: nothing was written on it.
fn one(sys: &dyn Sys, d: &DiskReq, c: &Change, spot: &Spot, index: usize, control: &Control, out: &Out) -> Result<(Value, &'static str), Fail> {
    let facts = sys.facts(&d.path)?;
    let (fence, made) = change::opened(sys, d, c, spot)?;
    control.go()?;
    let (passes, verify) = match &c.work {
        change::Work::Erase(e) => (e.passes, e.verify.name()),
        change::Work::Purge(p) => (p.passes, if p.key() { "full" } else { "sample" }),
        _ => return Err(Fail::new("engine", "This is not an erase.")),
    };
    let report = Report { method: spot.made.method, passes, verify, note: note(&facts), serials: facts.serials.clone(), start: now(), ..Default::default() };
    let sector = u64::from(fence.sector());
    let mut w = Work { fence: &fence, sys, control, out, index, report, sector, row: 0, said: None, phase_start: Instant::now(), paused: Duration::ZERO, watch: None };
    let result = match &c.work {
        change::Work::Erase(e) => w.overwrite(e, &made),
        change::Work::Purge(p) => purge::run(&mut w, d, &facts, p, &made),
        _ => Ok(()),
    };
    let untouched = !fence.tried() && w.report.written == 0 && w.report.erased == 0 && w.report.more.is_null();
    let (word, failed) = match result {
        Ok(()) if w.report.bad_count == 0 => ("complete", None),
        Ok(()) => ("not_complete", None),
        Err(e) if untouched => return Err(e),
        Err(e) if e.code == "stopped" => ("stopped", None),
        Err(e) => ("not_complete", Some(e)),
    };
    Ok((target_json(d, &w.report, word, failed.as_ref(), &now()), word))
}

/// The run on all targets at the same time. Each one has its own result, also after a stop.
pub fn apply(sys: &dyn Sys, req: &Request, c: &Change, spots: &[Spot], control: &Control, out: &Out) -> Result<Value, Fail> {
    let start = Instant::now();
    let begin = now();
    type Answer = Result<(Value, &'static str), Fail>;
    let results: Vec<Answer> = std::thread::scope(|s| {
        let work = |i: usize| -> Answer {
            let run = std::panic::AssertUnwindSafe(|| one(sys, &req.targets[i], c, &spots[i], i, control, out));
            let r = std::panic::catch_unwind(run).unwrap_or_else(|_| Err(Fail::new("engine", "The writer had a fault. The erase of this disk is not complete.")));
            let failed = match &r {
                Ok((v, _)) => v["failed"]["message"].as_str().map(str::to_string),
                Err(e) if e.code == "stopped" => None,
                Err(e) => e.text.split('\u{0}').next().map(str::to_string),
            };
            if let Some(m) = failed {
                event(out, "warning", json!({"target": i, "message": m}));
            }
            r
        };
        let threads: Vec<_> = (0..req.targets.len()).map(|i| s.spawn(move || work(i))).collect();
        threads.into_iter().map(|t| t.join().unwrap_or_else(|_| Err(Fail::new("engine", "The writer had a fault. The erase of this disk is not complete.")))).collect()
    });
    if results.iter().all(Result::is_err) {
        let mut errors = results.into_iter().filter_map(Result::err).collect::<Vec<_>>();
        let i = errors.iter().position(|e| e.code == "stopped").unwrap_or(0);
        return Err(errors.swap_remove(i));
    }
    let mut words = Vec::new();
    let mut targets = Vec::new();
    for ((r, d), spot) in results.into_iter().zip(&req.targets).zip(spots) {
        let (v, word) = r.unwrap_or_else(|e| {
            let word = if e.code == "stopped" { "stopped" } else { "not_complete" };
            let report = Report { method: spot.made.method, start: begin.clone(), ..Default::default() };
            (target_json(d, &report, word, Some(&e).filter(|e| e.code != "stopped"), &begin), word)
        });
        words.push(word);
        targets.push(v);
    }
    let result = ["stopped", "not_complete"].into_iter().find(|w| words.contains(w)).unwrap_or("complete");
    let written: u64 = targets.iter().filter_map(|t| t["bytes_written"].as_u64()).sum();
    Ok(json!({
        "op": c.name, "result": result, "program": concat!("ConquerorDiskWrite ", env!("CARGO_PKG_VERSION")), "start": begin, "end": now(),
        "seconds": start.elapsed().as_secs(), "written": written, "checked": targets.iter().all(|t| t["checked"] == true), "bad": [], "targets": targets,
    }))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn dates() {
        assert_eq!(utc(0), "1970-01-01T00:00:00Z");
        assert_eq!(utc(951_782_399), "2000-02-28T23:59:59Z");
        assert_eq!(utc(951_782_400), "2000-02-29T00:00:00Z");
        assert_eq!(utc(1_798_081_445), "2026-12-24T03:04:05Z");
        assert_eq!(utc(4_107_542_400), "2100-03-01T00:00:00Z");
    }

    /// More bad ranges than the list has: the totals still count each place one time.
    #[test]
    fn the_totals_of_many_bad_places() {
        let mut r = Report::default();
        for _pass in 0..2 {
            for i in 0..300 {
                for piece in 0..2 {
                    r.bad("write", i * MIB + piece * SMALL, SMALL);
                }
            }
        }
        // a larger piece over a known place
        r.bad("read", 0, PIECE);
        assert_eq!((r.bad.len(), r.bad_count, r.bad_bytes), (MOST_BAD, 301, 600 * SMALL + PIECE - 2 * SMALL));
        assert!(r.bad.iter().all(|b| b.len == 2 * SMALL));
    }

    #[test]
    fn holes_and_pieces() {
        assert_eq!(without(&[(10, 90)], &[(0, 20), (30, 10), (95, 50)]), vec![(20, 10), (40, 55)]);
        assert_eq!(without(&[(10, 10)], &[(0, 100)]), vec![]);
        assert_eq!(without(&[(10, 10)], &[(20, 5), (0, 10)]), vec![(10, 10)]);
        assert_eq!(split(3072, 10240, 4096).collect::<Vec<_>>(), vec![(0, 1024), (1024, 4096), (5120, 4096), (9216, 1024)]);
        let s = Space::new(&[(100 * MIB, 512), (0, 5 * MIB), (9 * MIB, MIB)]);
        assert_eq!(s.at(0, u64::MAX), (100 * MIB, 512));
        assert_eq!(s.at(512, u64::MAX), (0, 4 * MIB));
        assert_eq!(s.at(512 + 4 * MIB, u64::MAX), (4 * MIB, MIB));
        assert_eq!(s.at(512 + 5 * MIB, 100), (9 * MIB, 100));
        assert_eq!(s.total, 6 * MIB + 512);
    }

    /// The stream is ChaCha20 of RFC 8439, and each place gives the same bytes in each read.
    #[test]
    fn the_random_stream() {
        let p = Pattern::Random([0; 32]);
        let mut b = vec![0; 64];
        p.fill(0, &mut b, 512, &[]);
        // RFC 8439, A.1, test vector 1: key 0, nonce 0, counter 0
        assert_eq!(b[..16], [0x76, 0xb8, 0xe0, 0xad, 0xa0, 0xf1, 0x3d, 0x90, 0x40, 0x5d, 0x6a, 0xe5, 0x53, 0x86, 0xbd, 0x28]);
        let mut all = vec![0; 3 * MIB as usize];
        p.fill(5 * MIB + 512, &mut all, 512, &[(5 * MIB, 1024)]);
        assert!(all[..512].iter().all(|b| *b == 0) && all[512..1024].iter().any(|b| *b != 0));
        for at in [1024usize, 40_960, MIB as usize - 1024, 2 * MIB as usize] {
            let mut one = vec![0xFF; 4096];
            p.fill(5 * MIB + 512 + at as u64, &mut one, 512, &[]);
            assert_eq!(one[..], all[at..at + 4096]);
        }
        assert_ne!(all[MIB as usize - 512..MIB as usize], all[2 * MIB as usize - 512..2 * MIB as usize]);
    }
}
