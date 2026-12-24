//! `image_make`: a disk or an image goes into a new image. One thread reads, more threads hash and pack, one writes in
//! order. The memory has a limit, because a block must be written before the next one can be read.
use std::collections::BTreeMap;
use std::path::Path;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::mpsc::sync_channel;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use serde_json::json;

use super::chain::Base;
use super::cqimg::{self, Codec, CqWriter, Packed, BLOCK};
use super::out::{space, Outputs};
use super::{is_zero, vhd, vhdx, Hole, Shared};
use crate::dev::{Aligned, Dev, Window};
use crate::fs;
use crate::job::{Fail, Job};
use crate::table;

/// A writer of a virtual disk or a raw image. It gets only data that is not zeros, in rising order.
pub trait DiskWriter: Send {
    fn write(&mut self, offset: u64, data: &[u8]) -> Result<(), Fail>;
    fn finish(self: Box<Self>) -> Result<(), Fail>;
}

/// What the image is made from.
pub struct Source {
    pub dev: Arc<dyn Dev>,
    pub image: Option<Shared>,
    /// Ranges (start, end) that no file system uses or that the request left out: sorted, without overlap.
    pub unused: Vec<(u64, u64)>,
}

impl Source {
    pub fn image(image: Shared) -> Source {
        Source { dev: Arc::new(Same(image.clone())), image: Some(image), unused: Vec::new() }
    }

    /// The device alone.
    pub fn dev_of(self) -> Arc<dyn Dev> {
        self.dev
    }

    pub fn hole(&self, offset: u64, len: u64) -> Option<Hole> {
        if let Some(h) = self.image.as_ref().and_then(|i| i.hole(offset, len)) {
            return Some(h);
        }
        let n = self.unused.partition_point(|r| r.0 <= offset);
        let inside = n > 0 && self.unused[n - 1].1 >= offset.saturating_add(len);
        inside.then_some(Hole::Unused)
    }

    /// The bytes that have data, in whole blocks.
    fn used_bytes(&self) -> u64 {
        let size = self.dev.size();
        let block = u64::from(BLOCK);
        (0..size.div_ceil(block)).filter(|i| self.hole(i * block, (size - i * block).min(block)).is_none()).map(|i| (size - i * block).min(block)).sum()
    }
}

struct Same(Shared);
impl Dev for Same {
    fn size(&self) -> u64 {
        self.0.size()
    }
    fn sector(&self) -> u32 {
        self.0.sector()
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> std::io::Result<()> {
        self.0.read_at(offset, buf)
    }
}

/// The ranges that an image of `dev` can leave out: the free clusters of each file system that the program reads (with
/// `by_use`), and the partitions that are not in `only`. `settled`: the partitions whose content is from a snapshot or has a lock.
pub fn unused_ranges(job: &Job, dev: &Arc<dyn Dev>, only: Option<&[u32]>, settled: &[u32], by_use: bool) -> Result<Vec<(u64, u64)>, Fail> {
    let table = table::read(&**dev);
    let mut parts: Vec<(u32, u64, u64)> = table.partitions(&**dev).iter().map(|p| (p.n, p.start, p.length)).collect();
    if table.style == table::Style::None {
        parts = vec![(0, 0, dev.size())];
    }
    if let Some(only) = only {
        if let Some(n) = only.iter().find(|n| !parts.iter().any(|p| p.0 == **n)) {
            return Err(Fail::protocol(format!("The source has no partition {n}.")));
        }
    }
    let mut sorted = parts.clone();
    sorted.sort_by_key(|p| p.1);
    // a table with partitions on top of each other: nothing is sure, so all stays
    if sorted.windows(2).any(|w| w[0].1.saturating_add(w[0].2) > w[1].1) {
        return Ok(Vec::new());
    }
    let mut list = Vec::new();
    for (n, start, length) in sorted {
        job.alive()?;
        if only.is_some_and(|o| !o.contains(&n)) {
            list.push((start, start + length));
            continue;
        }
        if !by_use {
            continue;
        }
        let part = Arc::new(Window::new(dev.clone(), start, length));
        let Ok(f) = fs::open(part.clone()) else { continue };
        // an old file system below a RAID, a volume group or a pool does not say what is free
        if crate::ident::over(&*part).is_some() || !f.clean() || f.log_open() && !settled.contains(&n) {
            continue;
        }
        let l = f.layout();
        let mut free = Vec::new();
        let mut at = 0u64;
        let ok = f.used(&mut |first, count| {
            job.alive()?;
            if first > at {
                free.push((at, first));
            }
            at = at.max(first.saturating_add(count));
            Ok(())
        });
        match ok {
            Err(e) if e.code == "stopped" => return Err(e),
            // a bitmap that can't be read: the whole partition stays
            Err(_) => continue,
            Ok(()) => {}
        }
        if at < l.clusters {
            free.push((at, l.clusters));
        }
        for (a, b) in free {
            let byte = |c: u64| c.min(l.clusters).saturating_mul(l.cluster_size).saturating_add(l.first).min(length);
            if byte(a) < byte(b) {
                list.push((start + byte(a), start + byte(b)));
            }
        }
    }
    Ok(list)
}

pub enum Sink {
    Cq(CqWriter),
    Disk(Box<dyn DiskWriter>),
}

/// The new image of a job.
pub struct Target<'a> {
    pub path: &'a Path,
    pub format: &'static str,
    pub fixed: bool,
    pub password: Option<&'a str>,
    pub level: i32,
    pub part_size: u64,
    /// The earlier image of an incremental image.
    pub base: Option<&'a Base>,
}

impl Target<'_> {
    /// The checks before the start: the size is possible, and the folder has room.
    fn room(&self, size: u64, used: u64) -> Result<(), Fail> {
        let folder = self.path.parent().filter(|p| !p.as_os_str().is_empty()).ok_or_else(|| Fail::protocol("The target has no folder."))?;
        let (free, fat32) = space(folder)?;
        let need = match self.format {
            _ if self.fixed => size,
            // nobody knows how much changed before the read
            _ if self.base.is_some() => 1 << 20,
            // compression is not known before: a third is the least that is likely
            "cqimg" if self.level > 0 => used / 3,
            "vhd" | "vhdx" => used.saturating_add(4 << 20),
            _ => used,
        };
        if need > free {
            return Err(Fail::new("no_space", "There isn't enough free space for the image."));
        }
        // FAT32 has no holes, so a raw image has its full length
        let one_file = if self.format == "raw" { size } else { need };
        if fat32 && self.part_size == 0 && one_file > u64::from(u32::MAX) {
            return Err(Fail::new("too_large", "The target is FAT32, which can't hold a file of 4 GB or more."));
        }
        if self.part_size > 0 && need / self.part_size >= u64::from(cqimg::MOST_PARTS) {
            return Err(Fail::new("too_large", "The image needs too many parts."));
        }
        Ok(())
    }

    fn sink(&self, out: &mut Outputs, size: u64, sector: u32, meta: &serde_json::Value) -> Result<Sink, Fail> {
        if self.format == "cqimg" {
            let source = super::chain::source_id(&meta["disk"]);
            let origin = self.base.map_or_else(|| cqimg::Origin { source, ..Default::default() }, |b| b.origin(source));
            let o = cqimg::Options { size, sector, level: self.level, part_size: self.part_size, password: self.password, meta, origin };
            return Ok(Sink::Cq(CqWriter::new(out, self.path, &o)?));
        }
        let w: Box<dyn DiskWriter> = match self.format {
            "raw" => Box::new(RawWriter::new(out.create(self.path)?, size)?),
            "vhd" => {
                vhd::possible(size, sector)?;
                Box::new(vhd::Writer::new(out.create(self.path)?, size, self.fixed)?)
            }
            "vhdx" => {
                vhdx::possible(size, sector)?;
                Box::new(vhdx::Writer::new(out.create(self.path)?, size, sector, self.fixed)?)
            }
            _ => return Err(Fail::unsupported("Conqueror can't write this format.")),
        };
        Ok(Sink::Disk(w))
    }
}

struct RawWriter(std::fs::File);
impl RawWriter {
    fn new(f: std::fs::File, size: u64) -> Result<RawWriter, Fail> {
        sparse(&f);
        f.set_len(size)?;
        Ok(RawWriter(f))
    }
}
impl DiskWriter for RawWriter {
    fn write(&mut self, offset: u64, data: &[u8]) -> Result<(), Fail> {
        Ok(super::write_at(&self.0, offset, data)?)
    }
    fn finish(self: Box<Self>) -> Result<(), Fail> {
        Ok(self.0.sync_all()?)
    }
}

/// Permits holes in the file. On Linux a file has them without a request.
pub(crate) fn sparse(_f: &std::fs::File) {
    #[cfg(windows)]
    {
        use std::os::windows::io::AsRawHandle;
        let mut got = 0u32;
        // SAFETY: the call has no buffers. A file system without holes refuses it, which is fine.
        unsafe {
            windows_sys::Win32::System::IO::DeviceIoControl(
                _f.as_raw_handle(),
                windows_sys::Win32::System::Ioctl::FSCTL_SET_SPARSE,
                std::ptr::null(),
                0,
                std::ptr::null_mut(),
                0,
                &mut got,
                std::ptr::null_mut(),
            )
        };
    }
}

/// The threads for hashes and compression: half of the processors at most.
pub fn threads() -> usize {
    (std::thread::available_parallelism().map_or(2, |n| n.get()) / 2).clamp(1, 16)
}

/// Progress of one phase, at most ten times in a second.
pub struct Meter<'a> {
    job: &'a Job,
    phase: &'static str,
    total: u64,
    start: Instant,
    said: Option<Instant>,
}
impl<'a> Meter<'a> {
    pub fn new(job: &'a Job, phase: &'static str, total: u64) -> Meter<'a> {
        Meter { job, phase, total, start: Instant::now(), said: None }
    }
    pub fn at(&mut self, done: u64) {
        if done < self.total && self.said.is_some_and(|t| t.elapsed() < Duration::from_millis(100)) {
            return;
        }
        self.said = Some(Instant::now());
        let rate = (done as f64 / self.start.elapsed().as_secs_f64().max(0.001)) as u64;
        let left = self.total.saturating_sub(done).saturating_mul(1000).checked_div(rate).unwrap_or(0);
        self.job.event("progress", json!({"phase": self.phase, "done": done, "total": self.total, "rate": rate, "left_ms": left}));
    }
}

/// Runs `work(i)` for each number below `count` on the threads, and tells the progress. The first failure ends all.
pub fn each_block(job: &Job, meter: &mut Meter, count: u64, work: impl Fn(u64) -> Result<u64, Fail> + Sync) -> Result<(), Fail> {
    let next = AtomicU64::new(0);
    let abort = AtomicBool::new(false);
    let (tx, rx) = sync_channel::<Result<u64, Fail>>(64);
    std::thread::scope(|s| {
        for _ in 0..threads() {
            let (tx, next, abort, work) = (tx.clone(), &next, &abort, &work);
            s.spawn(move || loop {
                let i = next.fetch_add(1, Ordering::Relaxed);
                if i >= count || abort.load(Ordering::Relaxed) {
                    break;
                }
                if tx.send(work(i)).is_err() {
                    break;
                }
            });
        }
        drop(tx);
        let mut done = 0;
        let mut first = None;
        for r in &rx {
            match r.and_then(|n| job.alive().map(|()| n)) {
                Ok(n) => {
                    done += n;
                    meter.at(done);
                }
                Err(e) => {
                    abort.store(true, Ordering::Relaxed);
                    first.get_or_insert(e);
                }
            }
        }
        first.map_or(Ok(()), Err)
    })
}

pub struct Made {
    pub size: u64,
    pub file_size: u64,
    pub parts: u32,
    pub checked: bool,
    /// Ranges (offset, length) of the source that could not be read.
    pub bad: Vec<(u64, u64)>,
    pub hash: String,
    /// A Conqueror image: its UUID, and the bytes of the source that it took from the earlier image.
    pub uuid: Option<[u8; 16]>,
    pub same: u64,
}

/// One block on its way: its number, its kind and its data.
type Read = (u64, u8, Option<Vec<u8>>);
/// The same after the work: what goes into the file, and the hash of the plain block.
type Done = (u64, [u8; 32], Result<Body, Fail>);
/// The hash of each block, and the ranges that could not be read.
type Blocks = (Vec<[u8; 32]>, Vec<(u64, u64)>);
type Waiting = ([u8; 32], Result<Body, Fail>);
enum Body {
    Cq(Packed),
    Plain(Option<Vec<u8>>),
}

/// Reads one block. With `salvage`, the sectors that can be read stay, and the others are zeros.
fn read_block(dev: &dyn Dev, offset: u64, len: usize, salvage: bool, bad: &Mutex<Vec<(u64, u64)>>) -> std::io::Result<Vec<u8>> {
    let mut a = Aligned::new(len);
    let first = dev.read_at(offset, &mut a).or_else(|_| dev.read_at(offset, &mut a));
    if let Err(e) = first {
        if !salvage {
            return Err(e);
        }
        let sector = (dev.sector().max(512) as usize).min(len);
        let mut one = Aligned::new(sector);
        a.fill(0);
        let mut bad = bad.lock().unwrap_or_else(|p| p.into_inner());
        for (i, chunk) in a.chunks_mut(sector).enumerate() {
            let at = offset + (i * sector) as u64;
            if dev.read_at(at, &mut one[..chunk.len()]).is_ok() {
                chunk.copy_from_slice(&one[..chunk.len()]);
                continue;
            }
            add_range(&mut bad, at, chunk.len() as u64);
        }
    }
    Ok(a.to_vec())
}

pub(crate) fn add_range(list: &mut Vec<(u64, u64)>, at: u64, len: u64) {
    match list.last_mut() {
        Some(l) if l.0 + l.1 == at => l.1 += len,
        _ => list.push((at, len)),
    }
}

fn read_failure(offset: u64, e: std::io::Error) -> Fail {
    if e.kind() == std::io::ErrorKind::InvalidData {
        return e.into();
    }
    Fail::new("read", format!("A part of the source can't be read, at byte {offset}: {e}."))
}

struct Pipe<'a> {
    job: &'a Job,
    source: &'a Source,
    skip_bad: bool,
    base: Option<&'a Base>,
    paused: &'a (dyn Fn() -> bool + Sync),
}

impl Pipe<'_> {
    /// Writes all blocks into `sink`. The hashes of the blocks and the unreadable ranges.
    fn run(&self, sink: &mut Sink, out: &mut Outputs) -> Result<Blocks, Fail> {
        let size = self.source.dev.size();
        let block = u64::from(BLOCK);
        let count = size.div_ceil(block);
        let length = |i: u64| (size - i * block).min(block) as usize;
        let zeros = vec![0; BLOCK as usize];
        let full = *blake3::hash(&zeros).as_bytes();
        let last = if count > 0 { *blake3::hash(&zeros[..length(count - 1)]).as_bytes() } else { full };
        let zero_hash = |i: u64| if length(i) == BLOCK as usize { full } else { last };
        let codec: Option<Arc<Codec>> = match sink {
            Sink::Cq(w) => Some(w.codec()),
            Sink::Disk(_) => None,
        };
        let workers = threads();
        // the number of blocks in the memory
        let most = workers * 2 + 2;
        let (token, tokens) = sync_channel::<()>(most);
        let (to_work, work) = sync_channel::<Read>(most);
        let (to_write, written) = sync_channel::<Done>(most);
        let work = Arc::new(Mutex::new(work));
        let bad: Mutex<Vec<(u64, u64)>> = Mutex::default();
        let failure: Mutex<Option<Fail>> = Mutex::default();
        let salvage = self.skip_bad && codec.is_none();
        let mut hashes = Vec::new();
        std::thread::scope(|s| {
            let (bad, failure, zero_hash, codec) = (&bad, &failure, &zero_hash, &codec);
            s.spawn(move || {
                let fail = |e: Fail| {
                    failure.lock().unwrap_or_else(|p| p.into_inner()).get_or_insert(e);
                };
                for i in 0..count {
                    while (self.paused)() && self.job.alive().is_ok() {
                        std::thread::sleep(Duration::from_millis(50));
                    }
                    if let Err(e) = self.job.alive() {
                        return fail(e);
                    }
                    if token.send(()).is_err() {
                        return;
                    }
                    let (offset, len) = (i * block, length(i));
                    let item = match self.source.hole(offset, len as u64) {
                        Some(Hole::Unused) => (i, cqimg::UNUSED, None),
                        Some(Hole::Zero) => (i, cqimg::ZEROS, None),
                        None => match read_block(&*self.source.dev, offset, len, salvage, bad) {
                            Ok(data) => (i, cqimg::kind_of_data(&data), Some(data)),
                            Err(_) if self.skip_bad => {
                                add_range(&mut bad.lock().unwrap_or_else(|p| p.into_inner()), offset, len as u64);
                                (i, cqimg::UNREAD, None)
                            }
                            Err(e) => return fail(read_failure(offset, e)),
                        },
                    };
                    if to_work.send(item).is_err() {
                        return;
                    }
                }
            });
            for _ in 0..workers {
                let (work, to_write) = (work.clone(), to_write.clone());
                s.spawn(move || loop {
                    let item = work.lock().unwrap_or_else(|p| p.into_inner()).recv();
                    let Ok((i, mut kind, data)) = item else { break };
                    let hash = match (&data, kind) {
                        (Some(d), cqimg::DATA) => *blake3::hash(d).as_bytes(),
                        (_, cqimg::UNREAD) => [0; 32],
                        _ => zero_hash(i),
                    };
                    if kind == cqimg::DATA && self.base.is_some_and(|b| b.has(i, &hash)) {
                        kind = cqimg::PARENT;
                    }
                    let body = match codec {
                        Some(c) => c.pack(i, kind, data.as_deref(), hash).map(Body::Cq),
                        None => Ok(Body::Plain(data.filter(|d| !is_zero(d)))),
                    };
                    if to_write.send((i, hash, body)).is_err() {
                        break;
                    }
                });
            }
            drop(work);
            drop(to_write);
            // the writer: blocks come in any order and go out in the right one
            let mut waiting: BTreeMap<u64, Waiting> = BTreeMap::new();
            let mut meter = Meter::new(self.job, "write", size);
            let mut next = 0;
            let result: Result<(), Fail> = (|| {
                for (i, hash, body) in &written {
                    waiting.insert(i, (hash, body));
                    while let Some((hash, body)) = waiting.remove(&next) {
                        self.job.alive()?;
                        match (&mut *sink, body?) {
                            (Sink::Cq(w), Body::Cq(p)) => w.block(out, p)?,
                            (Sink::Disk(w), Body::Plain(Some(d))) => w.write(next * block, &d)?,
                            _ => {}
                        }
                        hashes.push(hash);
                        next += 1;
                        meter.at((next * block).min(size));
                        let _ = tokens.recv();
                    }
                }
                Ok(())
            })();
            // closes the channels, so no thread waits for this one
            drop(tokens);
            drop(written);
            result
        })?;
        if let Some(e) = failure.into_inner().unwrap_or_else(|p| p.into_inner()) {
            return Err(e);
        }
        if hashes.len() as u64 != count {
            return Err(Fail::new("engine", "The image is not complete."));
        }
        let mut bad = bad.into_inner().unwrap_or_else(|p| p.into_inner());
        bad.sort_unstable();
        Ok((hashes, bad))
    }
}

/// Makes the image, checks it when `check` is true, and gives the files their names.
pub fn make(job: &Job, source: &Source, target: &Target, meta: &serde_json::Value, check: bool, skip_bad: bool, paused: &(dyn Fn() -> bool + Sync)) -> Result<Made, Fail> {
    let size = source.dev.size();
    let sector = source.dev.sector();
    if size == 0 {
        return Err(Fail::unsupported("The source is empty."));
    }
    // a virtual disk has whole sectors
    let virtual_size = if matches!(target.format, "vhd" | "vhdx") { size.div_ceil(u64::from(sector.max(512))) * u64::from(sector.max(512)) } else { size };
    target.room(virtual_size, source.used_bytes())?;
    let mut out = Outputs::default();
    let mut sink = target.sink(&mut out, virtual_size, sector, meta)?;
    let (hashes, bad) = Pipe { job, source, skip_bad, base: target.base, paused }.run(&mut sink, &mut out)?;
    let (uuid, same) = match &sink {
        Sink::Cq(w) => (Some(w.uuid()), w.same()),
        Sink::Disk(_) => (None, 0),
    };
    let parts = match sink {
        Sink::Cq(w) => w.finish(&mut out)?,
        Sink::Disk(w) => {
            w.finish()?;
            1
        }
    };
    if check {
        verify_new(job, &out, target, &hashes, size)?;
    }
    let file_size = out.bytes();
    job.alive()?;
    if let Some(b) = target.base {
        b.still()?;
    }
    out.commit()?;
    let mut all = blake3::Hasher::new();
    hashes.iter().for_each(|h| {
        all.update(h);
    });
    Ok(Made { size, file_size, parts, checked: check, bad, hash: all.finalize().to_hex().to_string(), uuid, same })
}

/// Reads the new files again, past the cache of the system, and compares each block.
fn verify_new(job: &Job, out: &Outputs, target: &Target, hashes: &[[u8; 32]], size: u64) -> Result<(), Fail> {
    let block = u64::from(BLOCK);
    let paths = out.parts();
    let different = |i: u64| Fail::new("damaged", format!("The check failed: block {i} of the new image is different."));
    let count = hashes.len() as u64;
    let mut meter = Meter::new(job, "check", size);
    let length = |i: u64| (size - i * block).min(block);
    if target.format == "cqimg" {
        let image = cqimg::CqImage::open_paths(&paths, target.password, true)?;
        if image.size() != size || image.blocks() != count {
            return Err(different(0));
        }
        return each_block(job, &mut meter, count, |i| {
            if image.hash_of(i) != hashes[i as usize] {
                return Err(different(i));
            }
            // a block of the earlier image was compared by its hash: it is not in the new file
            if !matches!(image.kind_of(i), cqimg::UNREAD | cqimg::PARENT) {
                image.load(i)?;
            }
            Ok(length(i))
        });
    }
    let path = paths.first().ok_or_else(|| different(0))?;
    let image = super::open_as(path, target.format, None, true)?;
    if image.size() < size {
        return Err(different(count.saturating_sub(1)));
    }
    each_block(job, &mut meter, count, |i| {
        let mut data = vec![0; length(i) as usize];
        image.read_at(i * block, &mut data)?;
        if *blake3::hash(&data).as_bytes() != hashes[i as usize] {
            return Err(different(i));
        }
        Ok(length(i))
    })
}
