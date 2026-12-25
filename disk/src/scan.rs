//! `scan`: reads a range in blocks, measures the time of each block and finds the exact bad ranges.
//!
//! One request runs at a time, because a queue of requests hides the slow places. After an error the block is read again in smaller
//! pieces, down to one logical sector. A search has a limit, so a dying disk does not take hours in one place.
use std::collections::{BTreeMap, VecDeque};
use std::io;
use std::sync::Arc;
use std::time::{Duration, Instant};

use serde_json::{json, Value};

use crate::dev::{Aligned, Dev};
use crate::job::{Fail, Job};
use crate::smart::{self, Style};

/// The verify command of a disk: the disk reads the range and checks it, but sends no data.
pub trait Verify {
    fn verify(&self, offset: u64, length: u64) -> io::Result<()>;
}

/// An image has no verify command: a read without use of the data takes its place.
struct ReadVerify(Arc<dyn Dev>);
impl Verify for ReadVerify {
    fn verify(&self, offset: u64, length: u64) -> io::Result<()> {
        self.0.read_at(offset, &mut Aligned::new(length as usize))
    }
}

/// The verify command for the disk of a job.
pub fn verifier(job: &Job, dev: &Arc<dyn Dev>) -> Result<Box<dyn Verify>, Fail> {
    if job.disk()?.image.is_some() {
        return Ok(Box::new(ReadVerify(dev.clone())));
    }
    let disk = smart::open(job.disk()?)?;
    if matches!(disk.style, Style::Nvme(_)) {
        return Err(Fail::unsupported("The verify scan is not available for NVMe disks."));
    }
    let v = DiskVerify { disk, sector: u64::from(dev.sector().max(1)) };
    // One range shows whether the disk knows the command, so a disk without it does not look like a disk full of errors.
    v.verify(0, 8 * v.sector).map_err(|_| Fail::unsupported("The verify scan is not available for this disk."))?;
    Ok(Box::new(v))
}

struct DiskVerify {
    disk: smart::Disk,
    sector: u64,
}
impl Verify for DiskVerify {
    fn verify(&self, offset: u64, length: u64) -> io::Result<()> {
        let most = 65536 * self.sector;
        let mut at = offset;
        while at < offset + length {
            let n = most.min(offset + length - at);
            let (lba, count) = (at / self.sector, n.div_ceil(self.sector) as u32);
            match self.disk.style {
                Style::Scsi => self.disk.gate.scsi_verify(lba, count)?,
                _ => self.disk.gate.ata_verify(lba, count).map(|_| ())?,
            }
            at += n;
        }
        Ok(())
    }
}

const KIB: u64 = 1024;
const MIB: u64 = 1024 * KIB;
/// The most values in one row.
const ROW_MOST: usize = 2000;
/// A row goes out when the last one is this old.
const ROW_AGE: Duration = Duration::from_millis(400);
/// The limits of the search in one bad block. After a limit, the rest of the block counts as bad.
const SEARCH_SECTORS: u64 = 256;
const SEARCH_TIME: Duration = Duration::from_secs(30);
/// The upper limits of the time classes, in milliseconds. A sixth class has all longer times.
const CLASSES: [f64; 5] = [5.0, 20.0, 50.0, 150.0, 500.0];

#[derive(Clone, Copy, PartialEq)]
enum Mode {
    Read,
    Butterfly,
    Verify,
}

pub fn run(job: &Job) -> Result<Value, Fail> {
    let mode = mode(job)?;
    let dev = job.open()?;
    let verify = if mode == Mode::Verify { Some(verifier(job, &dev)?) } else { None };
    scan_dev(job, dev.as_ref(), verify.as_deref())
}

fn mode(job: &Job) -> Result<Mode, Fail> {
    job.only(&["mode", "offset", "length", "block"])?;
    match job.args.get("mode").map_or(Some("read"), Value::as_str) {
        Some("read") => Ok(Mode::Read),
        Some("butterfly") => Ok(Mode::Butterfly),
        Some("verify") => Ok(Mode::Verify),
        _ => Err(Fail::protocol("The mode of the scan is not valid.")),
    }
}

/// The scan of an open disk. `verify` is necessary for the mode "verify".
pub fn scan_dev(job: &Job, dev: &dyn Dev, verify: Option<&dyn Verify>) -> Result<Value, Fail> {
    let mode = mode(job)?;
    let verify = match mode {
        Mode::Verify => Some(verify.ok_or_else(|| Fail::unsupported("The verify scan is not available for this disk."))?),
        _ => None,
    };
    let sector = u64::from(dev.sector().max(1));
    let disk_end = dev.size() / sector * sector;
    let (from, to) = match job.part {
        Some(p) => (p.start, p.start.checked_add(p.length).filter(|e| *e <= dev.size() && p.length > 0).ok_or_else(|| Fail::protocol("The partition is not on the disk."))?),
        None => (0, disk_end),
    };
    let start = job.num("offset", from)?;
    let length = job.num("length", to.saturating_sub(start))?;
    let block = job.num("block", MIB)?;
    if !(64 * KIB..=16 * MIB).contains(&block) || block % sector != 0 {
        return Err(Fail::protocol("The block size is not valid."));
    }
    if start % sector != 0 || length % sector != 0 || length == 0 || start.checked_add(length).is_none_or(|e| e > disk_end) {
        return Err(Fail::protocol("The range is not whole sectors on the disk."));
    }

    let mut scan = Scan { job, dev, verify, buf: Aligned::new(block as usize), sector, rows: Rows::new(block), bad: Bad::default(), counts: [0; 6], good: None, done: 0 };
    let began = Instant::now();
    let result = scan.blocks(start, length, block, mode == Mode::Butterfly);
    // also after a stop or a lost disk: the client gets all that the scan found
    scan.rows.flush(job);
    scan.bad.emit(job, u64::MAX);
    result?;
    Ok(json!({
        "read": length - scan.bad.bytes,
        "seconds": tenth(began.elapsed().as_secs_f64()),
        "counts": scan.counts,
        "bad": scan.bad.count,
        "bad_bytes": scan.bad.bytes,
    }))
}

struct Scan<'a> {
    job: &'a Job,
    dev: &'a dyn Dev,
    verify: Option<&'a dyn Verify>,
    buf: Aligned,
    sector: u64,
    rows: Rows,
    bad: Bad,
    counts: [u64; 6],
    /// The offset of the last block without an error.
    good: Option<u64>,
    done: u64,
}

impl Scan<'_> {
    fn blocks(&mut self, start: u64, length: u64, block: u64, butterfly: bool) -> Result<(), Fail> {
        let n = length.div_ceil(block);
        let mut rate = Rate::new();
        for step in 0..n {
            self.job.alive()?;
            // butterfly: the first, the last, the second, the one before the last, and so on
            let back = butterfly && step % 2 == 1;
            let i = match (butterfly, back) {
                (false, _) => step,
                (true, false) => step / 2,
                (true, true) => n - 1 - step / 2,
            };
            let at = start + i * block;
            let len = block.min(start + length - at);
            let began = Instant::now();
            let result = self.attempt(at, len);
            let ms = began.elapsed().as_secs_f64() * 1000.0;
            let value = match result {
                Ok(()) => {
                    self.counts[CLASSES.iter().position(|limit| ms < *limit).unwrap_or(CLASSES.len())] += 1;
                    self.good = Some(at);
                    json!(tenth(ms))
                }
                Err(e) => {
                    fatal(e)?;
                    self.rows.flush(self.job);
                    let found = self.search(at, len)?;
                    if found.iter().map(|r| r.1).sum::<u64>() == len {
                        self.still_there()?;
                    }
                    for (offset, length) in found {
                        self.bad.add(offset, length);
                    }
                    json!(-1)
                }
            };
            self.rows.push(self.job, i, value, back);
            if !butterfly {
                // a range that ends before the end of this block cannot become longer
                self.bad.emit(self.job, at + len);
            }
            self.done += len;
            self.job.progress("scan", self.done, length, rate.add(self.done));
        }
        Ok(())
    }

    fn attempt(&mut self, offset: u64, length: u64) -> io::Result<()> {
        match self.verify {
            Some(v) => v.verify(offset, length),
            None => self.dev.read_at(offset, &mut self.buf[..length as usize]),
        }
    }

    /// The bad ranges of a block that gave an error, in order of their offsets.
    fn search(&mut self, at: u64, len: u64) -> Result<Vec<(u64, u64)>, Fail> {
        let began = Instant::now();
        let mut failed = 0u64;
        let mut found: Vec<(u64, u64)> = Vec::new();
        let mut add = |offset: u64, length: u64| match found.last_mut() {
            Some(l) if l.0 + l.1 == offset => l.1 += length,
            _ => found.push((offset, length)),
        };
        // the next piece is the last one of the list
        let mut pieces = Vec::new();
        let split = |pieces: &mut Vec<(u64, u64)>, offset: u64, length: u64, sector: u64| {
            let half = length / sector / 2 * sector;
            pieces.push((offset + half, length - half));
            pieces.push((offset, half));
        };
        if len > self.sector {
            split(&mut pieces, at, len, self.sector);
        } else {
            add(at, len);
        }
        while let Some((offset, length)) = pieces.pop() {
            self.job.alive()?;
            if failed >= SEARCH_SECTORS || began.elapsed() >= SEARCH_TIME {
                add(offset, length);
                continue;
            }
            let Err(e) = self.attempt(offset, length) else { continue };
            fatal(e)?;
            if length > self.sector {
                split(&mut pieces, offset, length, self.sector);
            } else {
                failed += 1;
                add(offset, length);
            }
        }
        Ok(found)
    }

    /// Nothing of a block could be read. When other places also give no answer, the disk is gone.
    fn still_there(&mut self) -> Result<(), Fail> {
        let sector = self.sector;
        let last = self.dev.size() / sector * sector - sector;
        let places = [self.good, Some(0), Some(last / 2 / sector * sector), Some(last)];
        let mut buf = Aligned::new(sector as usize);
        for place in places.into_iter().flatten() {
            self.job.alive()?;
            if self.dev.read_at(place, &mut buf).is_ok() {
                return Ok(());
            }
        }
        Err(Fail::new("io", "The disk does not answer."))
    }
}

/// An error that is not a bad place on the disk ends the scan.
fn fatal(e: io::Error) -> Result<(), Fail> {
    if matches!(e.kind(), io::ErrorKind::PermissionDenied | io::ErrorKind::Unsupported) || gone(&e) {
        return Err(e.into());
    }
    Ok(())
}

/// The error codes of the system for a device that is not there.
fn gone(e: &io::Error) -> bool {
    // ERROR_INVALID_HANDLE, ERROR_NOT_READY, ERROR_DEV_NOT_EXIST, ERROR_NO_SUCH_DEVICE, ERROR_NO_MEDIA_IN_DRIVE,
    // ERROR_DEVICE_NOT_CONNECTED, ERROR_DEVICE_REMOVED
    #[cfg(windows)]
    const CODES: &[i32] = &[6, 21, 55, 433, 1112, 1167, 1617];
    // ENXIO, ENODEV, ENOMEDIUM
    #[cfg(not(windows))]
    const CODES: &[i32] = &[6, 19, 123];
    e.raw_os_error().is_some_and(|c| CODES.contains(&c))
}

fn tenth(x: f64) -> f64 {
    (x * 10.0).round() / 10.0
}

/// Values of blocks that follow each other. The butterfly scan has a second list that grows towards lower indices.
struct Rows {
    block: u64,
    lists: [(u64, VecDeque<Value>); 2],
    sent: Instant,
}
impl Rows {
    fn new(block: u64) -> Rows {
        Rows { block, lists: Default::default(), sent: Instant::now() }
    }
    fn push(&mut self, job: &Job, i: u64, value: Value, back: bool) {
        let (at, ms) = &self.lists[usize::from(back)];
        let next = if back { i + 1 == *at } else { *at + ms.len() as u64 == i };
        if !ms.is_empty() && (!next || ms.len() >= ROW_MOST) {
            self.flush(job);
        }
        let (at, ms) = &mut self.lists[usize::from(back)];
        if back {
            *at = i;
            ms.push_front(value);
        } else {
            if ms.is_empty() {
                *at = i;
            }
            ms.push_back(value);
        }
        if self.sent.elapsed() >= ROW_AGE {
            self.flush(job);
        }
    }
    fn flush(&mut self, job: &Job) {
        for (at, ms) in &mut self.lists {
            if !ms.is_empty() {
                job.row(json!({"at": *at, "block": self.block, "ms": std::mem::take(ms)}));
            }
        }
        self.sent = Instant::now();
    }
}

/// The bad ranges that did not go to the client. Ranges that touch become one.
#[derive(Default)]
struct Bad {
    open: BTreeMap<u64, u64>,
    count: u64,
    bytes: u64,
}
impl Bad {
    fn add(&mut self, mut offset: u64, mut length: u64) {
        self.bytes += length;
        if let Some((&o, &l)) = self.open.range(..offset).next_back() {
            if o + l == offset {
                offset = o;
                length += l;
            }
        }
        if let Some(l) = self.open.remove(&(offset + length)) {
            length += l;
        }
        self.open.insert(offset, length);
    }
    /// Sends the ranges that end before `limit`.
    fn emit(&mut self, job: &Job, limit: u64) {
        while let Some((&offset, &length)) = self.open.first_key_value() {
            if offset + length >= limit {
                break;
            }
            self.open.pop_first();
            self.count += 1;
            job.row(json!({"bad": {"offset": offset, "length": length}}));
        }
    }
}

/// The rate in bytes for each second, as a moving average of about two seconds.
pub(crate) struct Rate(VecDeque<(Instant, u64)>);
impl Rate {
    pub(crate) fn new() -> Rate {
        Rate(VecDeque::from([(Instant::now(), 0)]))
    }
    /// `done` is the total of bytes until now.
    pub(crate) fn add(&mut self, done: u64) -> u64 {
        let now = Instant::now();
        if self.0.back().is_none_or(|b| now - b.0 >= Duration::from_millis(100)) {
            self.0.push_back((now, done));
        }
        while self.0.len() > 2 && now - self.0[0].0 > Duration::from_secs(2) {
            self.0.pop_front();
        }
        let (then, before) = self.0[0];
        let seconds = (now - then).as_secs_f64();
        if seconds > 0.0 { (done.saturating_sub(before) as f64 / seconds) as u64 } else { 0 }
    }
}
