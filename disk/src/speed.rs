//! `speed` reads a disk and measures the rate and the response time. `speed_file` does a test with one temporary file in a folder.
//!
//! `speed` never writes. `speed_file` writes through the file system, into a file that it creates and that goes away in all cases.
use std::fs::{self, File, OpenOptions};
use std::io;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use serde_json::{json, Value};

use crate::dev::{read_exact_at, Aligned, Dev};
use crate::job::{Fail, Job};
use crate::scan::Rate;

const KIB: u64 = 1024;
const MIB: u64 = 1024 * KIB;
const GIB: u64 = 1024 * MIB;
/// The most memory for the buffers of one test.
const MEMORY: u64 = 256 * MIB;
const SLOWEST: usize = 20;

pub fn run(job: &Job) -> Result<Value, Fail> {
    check_args(job)?;
    let dev = job.open()?;
    speed_dev(job, dev.as_ref())
}

fn check_args(job: &Job) -> Result<(), Fail> {
    job.only(&["kind", "seconds", "block", "depth", "points"])
}

fn limited(job: &Job, key: &str, default: u64, least: u64, most: u64) -> Result<u64, Fail> {
    let v = job.num(key, default)?;
    if (least..=most).contains(&v) { Ok(v) } else { Err(Fail::protocol(format!("{key} is not between {least} and {most}."))) }
}

/// The speed test of an open disk, or of the partition of the request.
pub fn speed_dev(job: &Job, dev: &dyn Dev) -> Result<Value, Fail> {
    check_args(job)?;
    let kind = match job.args.get("kind").map_or(Some("sequential"), Value::as_str) {
        Some(k @ ("sequential" | "random" | "curve" | "response")) => k,
        _ => return Err(Fail::protocol("The kind of the speed test is not valid.")),
    };
    let sector = u64::from(dev.sector().max(1));
    let (start, length) = match job.part {
        Some(p) => {
            if p.length == 0 || p.start % sector != 0 || p.start.checked_add(p.length).is_none_or(|e| e > dev.size()) {
                return Err(Fail::protocol("The partition is not on the disk."));
            }
            (p.start, p.length)
        }
        None => (0, dev.size()),
    };
    let (def_block, def_depth, most_depth) = match kind {
        "random" => (4 * KIB, 1, 64),
        "response" => (4 * KIB, 1, 1),
        _ => (MIB, 8, 64),
    };
    let seconds = limited(job, "seconds", 5, 1, 60)?;
    let block = limited(job, "block", def_block.max(sector), sector, 16 * MIB)?;
    let depth = limited(job, "depth", def_depth, 1, most_depth)?;
    let points = limited(job, "points", 64, 1, 256)?;
    if block % sector != 0 || block * depth > MEMORY {
        return Err(Fail::protocol("The block size is not valid."));
    }
    let blocks = length / block;
    if blocks == 0 {
        return Err(Fail::protocol("The range is smaller than one block."));
    }
    let time = Duration::from_secs(seconds);
    let plan = Plan { job, dev, block: block as usize, depth: depth as usize };

    let total = match kind {
        "curve" => curve(&plan, start, length, points, time)?,
        "sequential" => plan.measure("", warm(time), time, &|n, _| start + n % blocks * block)?,
        _ => plan.measure("", warm(time), time, &|_, rng| start + rng.below(blocks) * block)?,
    };
    Ok(total.done())
}

fn warm(time: Duration) -> Duration {
    (time / 5).min(Duration::from_secs(1))
}

/// Short reads at places over the full range: the rate at each place.
fn curve(plan: &Plan, start: u64, length: u64, points: u64, time: Duration) -> Result<Stats, Fail> {
    let block = plan.block as u64;
    let sector = u64::from(plan.dev.sector().max(1));
    let each = (time / points as u32).clamp(Duration::from_millis(20), Duration::from_secs(1));
    let mut total = Stats::default();
    let mut rate = Rate::new();
    for i in 0..points {
        plan.job.alive()?;
        let place = if points == 1 { 0 } else { u128::from(length - block) * u128::from(i) / u128::from(points - 1) };
        let place = place as u64 / sector * sector;
        // a place near the end has less room, so its reads start again sooner
        let room = ((length - place) / block).max(1);
        let one = plan.measure("curve", Duration::ZERO, each, &|n, _| start + place + n % room * block)?;
        plan.job.row(json!({"offset": start + place, "rate": one.rate()}));
        total.add(one);
        plan.job.progress("curve", i + 1, points, rate.add(total.bytes));
    }
    Ok(total)
}

struct Plan<'a> {
    job: &'a Job,
    dev: &'a dyn Dev,
    block: usize,
    depth: usize,
}

/// The offset of read number `n`.
type Next<'a> = dyn Fn(u64, &mut Rng) -> u64 + Sync + 'a;

impl Plan<'_> {
    /// `depth` threads read for `warm` and then for `time`. Only the reads that start in `time` count.
    /// A `phase` that is not empty stops the progress events of this function.
    fn measure(&self, phase: &str, warm: Duration, time: Duration, next: &Next) -> Result<Stats, Fail> {
        let count = AtomicU64::new(0);
        let bytes = AtomicU64::new(0);
        let failed = AtomicBool::new(false);
        let began = Instant::now();
        let from = began + warm;
        let until = from + time;
        let worker = |thread: usize| -> io::Result<Stats> {
            let mut rng = Rng::new(thread as u64);
            let mut buf = Aligned::new(self.block);
            let mut s = Stats::default();
            while !self.job.stop.load(Ordering::Relaxed) && !failed.load(Ordering::Relaxed) {
                let start = Instant::now();
                // at least one read counts, also when a read takes longer than the full time
                if start >= until && (s.reads > 0 || thread > 0) {
                    break;
                }
                let offset = next(count.fetch_add(1, Ordering::Relaxed), &mut rng);
                if let Err(e) = self.dev.read_at(offset, &mut buf) {
                    failed.store(true, Ordering::Relaxed);
                    return Err(e);
                }
                let end = Instant::now();
                bytes.fetch_add(self.block as u64, Ordering::Relaxed);
                if start >= from {
                    s.record(offset, end - start, self.block as u64);
                    s.span = end - from;
                }
            }
            Ok(s)
        };
        let results: Vec<io::Result<Stats>> = std::thread::scope(|scope| {
            let worker = &worker;
            let threads: Vec<_> = (0..self.depth).map(|t| scope.spawn(move || worker(t))).collect();
            let mut rate = Rate::new();
            while !threads.iter().all(|t| t.is_finished()) {
                std::thread::sleep(Duration::from_millis(5));
                if phase.is_empty() {
                    let now = Instant::now();
                    let (name, since, total) = if now < from { ("warmup", began, warm) } else { ("measure", from, time) };
                    let total = total.as_millis() as u64;
                    let done = (now.saturating_duration_since(since).as_millis() as u64).min(total.saturating_sub(1));
                    self.job.progress(name, done, total, rate.add(bytes.load(Ordering::Relaxed)));
                }
            }
            threads.into_iter().map(|t| t.join().unwrap_or_else(|p| std::panic::resume_unwind(p))).collect()
        });
        self.job.alive()?;
        let mut total = Stats::default();
        for r in results {
            let mut s = r?;
            // the threads run at the same time: the span is the longest one, not the sum
            let span = total.span.max(s.span);
            s.span = Duration::ZERO;
            total.add(s);
            total.span = span;
        }
        Ok(total)
    }
}

/// The response times of reads, in a histogram with an error of at most 4 percent. The unit is 0.1 microseconds.
pub struct Histogram {
    buckets: Vec<u64>,
    count: u64,
    sum: u64,
    max: u64,
}
impl Default for Histogram {
    fn default() -> Histogram {
        Histogram { buckets: vec![0; 64 + 58 * 32], count: 0, sum: 0, max: 0 }
    }
}
impl Histogram {
    pub fn record(&mut self, v: u64) {
        let i = if v < 64 {
            v as usize
        } else {
            let e = 63 - v.leading_zeros() as usize;
            64 + (e - 6) * 32 + ((v >> (e - 5)) & 31) as usize
        };
        self.buckets[i] += 1;
        self.count += 1;
        self.sum = self.sum.saturating_add(v);
        self.max = self.max.max(v);
    }
    /// The value that `percent` of all values do not exceed: the upper limit of its bucket.
    pub fn percentile(&self, percent: u64) -> Option<u64> {
        let want = (self.count * percent).div_ceil(100).max(1);
        let mut seen = 0;
        for (i, n) in self.buckets.iter().enumerate() {
            seen += n;
            if seen >= want {
                let upper = if i < 64 {
                    i as u64
                } else {
                    let (e, sub) = ((i - 64) / 32 + 6, ((i - 64) % 32) as u128);
                    (((33 + sub) << (e - 5)) - 1) as u64
                };
                return Some(upper.min(self.max));
            }
        }
        None
    }
    fn add(&mut self, other: &Histogram) {
        for (a, b) in self.buckets.iter_mut().zip(&other.buckets) {
            *a += b;
        }
        self.count += other.count;
        self.sum = self.sum.saturating_add(other.sum);
        self.max = self.max.max(other.max);
    }
}

#[derive(Default)]
struct Stats {
    times: Histogram,
    /// (tenths of microseconds, offset), the slowest first.
    slowest: Vec<(u64, u64)>,
    reads: u64,
    bytes: u64,
    span: Duration,
}
impl Stats {
    fn record(&mut self, offset: u64, took: Duration, bytes: u64) {
        let t = (took.as_nanos() / 100) as u64;
        self.times.record(t);
        self.reads += 1;
        self.bytes += bytes;
        self.slow(t, offset);
    }
    fn slow(&mut self, t: u64, offset: u64) {
        if self.slowest.len() < SLOWEST || self.slowest.last().is_some_and(|l| t > l.0) {
            let at = self.slowest.partition_point(|s| s.0 >= t);
            self.slowest.insert(at, (t, offset));
            self.slowest.truncate(SLOWEST);
        }
    }
    /// Joins the result of a test that ran after this one.
    fn add(&mut self, other: Stats) {
        self.times.add(&other.times);
        for (t, offset) in other.slowest {
            self.slow(t, offset);
        }
        self.reads += other.reads;
        self.bytes += other.bytes;
        self.span += other.span;
    }
    fn rate(&self) -> Option<u64> {
        per_second(self.bytes, self.span)
    }
    fn done(&self) -> Value {
        let us = |t: Option<u64>| t.map(|t| t as f64 / 10.0);
        let p = |n| us(self.times.percentile(n));
        json!({
            "rate": self.rate(),
            "iops": per_second(self.reads, self.span),
            "us_avg": us(self.times.sum.checked_div(self.times.count)),
            "us_50": p(50),
            "us_95": p(95),
            "us_99": p(99),
            "us_max": us((self.times.count > 0).then_some(self.times.max)),
            "slowest": self.slowest.iter().map(|(t, o)| json!({"offset": o, "us": *t as f64 / 10.0})).collect::<Vec<_>>(),
        })
    }
}

fn per_second(n: u64, span: Duration) -> Option<u64> {
    (n > 0 && !span.is_zero()).then(|| (n as f64 / span.as_secs_f64()) as u64)
}

/// A small generator of numbers (splitmix64). It is not for secrets.
struct Rng(u64);
impl Rng {
    fn new(salt: u64) -> Rng {
        let time = SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_nanos() as u64);
        let mut r = Rng(time ^ u64::from(std::process::id()).rotate_left(32) ^ salt.wrapping_mul(0xd134_2543_de82_ef95));
        r.next();
        r
    }
    fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9e37_79b9_7f4a_7c15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
        z ^ (z >> 31)
    }
    fn below(&mut self, n: u64) -> u64 {
        self.next() % n
    }
    /// Data that a disk cannot compress.
    fn fill(&mut self, buf: &mut [u8]) {
        for chunk in buf.chunks_mut(8) {
            let v = self.next().to_le_bytes();
            chunk.copy_from_slice(&v[..chunk.len()]);
        }
    }
}

// ---- speed_file ----

const SEQUENTIAL: u64 = MIB;
const RANDOM: u64 = 4 * KIB;
/// The most bytes of the random writes. Writes wear an SSD.
pub const RANDOM_WRITE_MOST: u64 = 256 * MIB;

/// The test file. It goes away when this value goes away, also after an error or a panic.
///
/// On Windows the system removes the file when its last handle closes, also when the process is killed. On Linux the file has no
/// name after the open.
struct TempFile {
    file: Option<File>,
    path: PathBuf,
    /// The file goes past the cache of the system. If not, each step must empty the cache.
    direct: bool,
}
impl Drop for TempFile {
    fn drop(&mut self) {
        self.remove();
    }
}
impl TempFile {
    fn create(folder: &Path) -> io::Result<TempFile> {
        let mut rng = Rng::new(1);
        let mut tries = 0;
        loop {
            let path = folder.join(format!("conqueror-speed-{:016x}.tmp", rng.next()));
            match open_new(&path) {
                Ok((file, direct)) => return Ok(TempFile { file: Some(file), path, direct }),
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists && tries < 8 => tries += 1,
                Err(e) => return Err(e),
            }
        }
    }
    fn file(&self) -> &File {
        self.file.as_ref().expect("the test file is open")
    }
    /// Closes the file. True when the file is really gone.
    fn remove(&mut self) -> bool {
        #[cfg(windows)]
        let was_open = self.file.take().is_some();
        #[cfg(not(windows))]
        let was_open = {
            self.file = None;
            false
        };
        // another program (a virus scanner) can hold the file for a short time
        for attempt in 0..50 {
            match fs::symlink_metadata(&self.path) {
                Err(e) if e.kind() == io::ErrorKind::NotFound => return true,
                Ok(_) if !was_open || attempt > 0 => {
                    let _ = fs::remove_file(&self.path);
                }
                _ => {}
            }
            std::thread::sleep(Duration::from_millis(20));
        }
        false
    }
}

#[cfg(windows)]
fn open_new(path: &Path) -> io::Result<(File, bool)> {
    use std::os::windows::fs::OpenOptionsExt;
    use windows_sys::Win32::Storage::FileSystem::{FILE_FLAG_DELETE_ON_CLOSE, FILE_FLAG_NO_BUFFERING, FILE_FLAG_WRITE_THROUGH, FILE_SHARE_DELETE};
    let file = OpenOptions::new()
        .read(true)
        .write(true)
        .create_new(true)
        .share_mode(FILE_SHARE_DELETE)
        .custom_flags(FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_DELETE_ON_CLOSE)
        .open(path)?;
    Ok((file, true))
}

#[cfg(unix)]
fn open_new(path: &Path) -> io::Result<(File, bool)> {
    use std::os::unix::fs::OpenOptionsExt;
    let mut o = OpenOptions::new();
    o.read(true).write(true).create_new(true).mode(0o600);
    let (file, direct) = match o.clone().custom_flags(libc::O_DIRECT).open(path) {
        Ok(f) => (f, true),
        Err(e) if e.raw_os_error() == Some(libc::EINVAL) => {
            // some file systems create the file and then refuse O_DIRECT
            let _ = fs::remove_file(path);
            (o.open(path)?, false)
        }
        Err(e) => return Err(e),
    };
    fs::remove_file(path)?;
    Ok((file, direct))
}

/// The free bytes of the drive of a folder for this user, and the size of the drive.
#[cfg(windows)]
fn space(folder: &Path) -> io::Result<(u64, u64)> {
    use std::os::windows::ffi::OsStrExt;
    use windows_sys::Win32::Storage::FileSystem::GetDiskFreeSpaceExW;
    let mut w: Vec<u16> = folder.as_os_str().encode_wide().collect();
    if !matches!(w.last(), Some(0x5c | 0x2f)) {
        w.push(0x5c);
    }
    w.push(0);
    let (mut free, mut total) = (0u64, 0u64);
    // SAFETY: the name ends with 0, and the call writes two u64.
    if unsafe { GetDiskFreeSpaceExW(w.as_ptr(), &mut free, &mut total, std::ptr::null_mut()) } == 0 {
        return Err(io::Error::last_os_error());
    }
    Ok((free, total))
}

#[cfg(unix)]
fn space(folder: &Path) -> io::Result<(u64, u64)> {
    use std::os::unix::ffi::OsStrExt;
    let name = std::ffi::CString::new(folder.as_os_str().as_bytes())?;
    // SAFETY: the structure is all numbers, so zeros are a valid value.
    let mut s: libc::statvfs = unsafe { std::mem::zeroed() };
    // SAFETY: the name ends with 0, and the call writes one structure.
    if unsafe { libc::statvfs(name.as_ptr(), &mut s) } != 0 {
        return Err(io::Error::last_os_error());
    }
    let unit = s.f_frsize as u64;
    Ok((unit.saturating_mul(s.f_bavail as u64), unit.saturating_mul(s.f_blocks as u64)))
}

/// Without O_DIRECT: asks the system to remove the data of the file from its cache.
fn drop_cache(file: &File, direct: bool) {
    #[cfg(target_os = "linux")]
    if !direct {
        use std::os::fd::AsRawFd;
        // SAFETY: the call only gives advice about an open file.
        unsafe { libc::posix_fadvise(file.as_raw_fd(), 0, 0, libc::POSIX_FADV_DONTNEED) };
    }
    let _ = (file, direct);
}

#[cfg(windows)]
fn write_all_at(f: &File, mut offset: u64, mut buf: &[u8]) -> io::Result<()> {
    use std::os::windows::fs::FileExt;
    while !buf.is_empty() {
        match f.seek_write(buf, offset)? {
            0 => return Err(io::ErrorKind::WriteZero.into()),
            n => {
                buf = &buf[n..];
                offset += n as u64;
            }
        }
    }
    Ok(())
}
#[cfg(unix)]
fn write_all_at(f: &File, offset: u64, buf: &[u8]) -> io::Result<()> {
    std::os::unix::fs::FileExt::write_all_at(f, buf, offset)
}

/// True when a drive with `free` of `total` bytes has room for a test file of `size` bytes.
/// After the file, 10 percent of the drive or 1 GiB must stay free, whichever is smaller.
pub fn room(size: u64, free: u64, total: u64) -> bool {
    free >= size.saturating_add((total / 10).min(GIB))
}

pub fn run_file(job: &Job) -> Result<Value, Fail> {
    job.only(&["folder", "size", "seconds"])?;
    let folder = Path::new(job.text("folder")?);
    let size = limited(job, "size", GIB, 64 * MIB, 8 * GIB)? / SEQUENTIAL * SEQUENTIAL;
    let time = Duration::from_secs(limited(job, "seconds", 5, 1, 60)?);
    if !folder.is_absolute() {
        return Err(Fail::protocol("The folder is not a full path."));
    }
    if !fs::metadata(folder)?.is_dir() {
        return Err(Fail::protocol("The folder is not a folder."));
    }
    let (free, total) = space(folder)?;
    if !room(size, free, total) {
        return Err(Fail::new("check", "The drive does not have enough free space for the test file."));
    }

    let mut temp = TempFile::create(folder)?;
    let mut rng = Rng::new(2);
    let mut buf = Aligned::new(SEQUENTIAL as usize);
    rng.fill(&mut buf);
    let mut written = 0;

    let blocks = size / SEQUENTIAL;
    let (file, direct) = (temp.file(), temp.direct);
    phase(job, "write", SEQUENTIAL, blocks, None, &mut |n| {
        // no two parts of the file are the same
        for (i, part) in buf.chunks_mut(RANDOM as usize).enumerate() {
            part[..8].copy_from_slice(&(n << 16 | i as u64).to_le_bytes());
        }
        write_all_at(file, n * SEQUENTIAL, &buf)?;
        written += SEQUENTIAL;
        if n + 1 == blocks {
            file.sync_data()?;
        }
        Ok(())
    })?;

    drop_cache(file, direct);
    phase(job, "read", SEQUENTIAL, blocks, Some(time), &mut |n| read_exact_at(file, n * SEQUENTIAL, &mut buf))?;

    let small = size / RANDOM;
    let mut small_buf = Aligned::new(RANDOM as usize);
    rng.fill(&mut small_buf);
    phase(job, "random_write", RANDOM, RANDOM_WRITE_MOST / RANDOM, Some(time), &mut |n| {
        small_buf[..8].copy_from_slice(&n.to_le_bytes());
        write_all_at(file, rng.below(small) * RANDOM, &small_buf)?;
        written += RANDOM;
        if !direct {
            file.sync_data()?;
        }
        Ok(())
    })?;

    file.sync_data()?;
    drop_cache(file, direct);
    phase(job, "random_read", RANDOM, u64::MAX, Some(time), &mut |_| {
        read_exact_at(file, rng.below(small) * RANDOM, &mut small_buf)?;
        drop_cache(file, direct);
        Ok(())
    })?;

    let removed = temp.remove();
    Ok(json!({"file_removed": removed, "written": written}))
}

/// One step of the file test: at most `most` operations of `block` bytes, and at most `time`. It gives one row.
fn phase(job: &Job, kind: &str, block: u64, most: u64, time: Option<Duration>, step: &mut dyn FnMut(u64) -> io::Result<()>) -> Result<(), Fail> {
    let began = Instant::now();
    let mut rate = Rate::new();
    let mut n = 0;
    while n < most && time.is_none_or(|t| n == 0 || began.elapsed() < t) {
        job.alive()?;
        step(n)?;
        n += 1;
        let (done, total) = match time {
            None => (n * block, most * block),
            Some(t) => (began.elapsed().min(t).as_millis() as u64, t.as_millis() as u64),
        };
        job.progress(kind, done, total, rate.add(n * block));
    }
    let span = began.elapsed().max(Duration::from_nanos(100));
    job.row(json!({
        "kind": kind,
        "rate": per_second(n * block, span),
        "iops": per_second(n, span),
        "us_avg": (span.as_secs_f64() * 1e7 / n.max(1) as f64).round() / 10.0,
    }));
    Ok(())
}
