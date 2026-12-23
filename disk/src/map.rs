//! `map`, `who` and `file`: which clusters are in use, and by which file.
use serde_json::{json, Value};
use std::sync::Arc;

use crate::dev::{Dev, Window};
use crate::fs::{self, FileSystem, Walk};
use crate::job::{Fail, Job};
use crate::table;

const MOST_CELLS: u64 = 8192;
const CELLS_IN_ROW: usize = 2000;
/// A list of ranges of bytes.
type Ranges = Vec<(u64, u64)>;
const MOST_RANGES: usize = 256;
const MOST_ROWS: usize = 20_000;
const WORST: usize = 20;
const PATH_SHOWN: usize = 1000;

/// A path for one line of the answer: not too long, and without control characters, which JSON writes with six bytes.
pub(crate) fn shown(path: &str) -> String {
    let mut out = String::new();
    for c in path.chars() {
        if out.len() + c.len_utf8() > PATH_SHOWN {
            break;
        }
        out.push(if c.is_control() { '\u{fffd}' } else { c });
    }
    out
}

/// Bytes of each cell that some ranges cover. A range costs the same time at each length.
struct Cells {
    total: u64,
    count: u64,
    /// Changes of the number of ranges that cover a full cell.
    full: Vec<i64>,
    part: Vec<u64>,
}
impl Cells {
    fn new(total: u64, count: u64) -> Cells {
        Cells { total, count, full: vec![0; count as usize + 1], part: vec![0; count as usize] }
    }
    fn start(&self, cell: u64) -> u64 {
        (u128::from(cell) * u128::from(self.total) / u128::from(self.count)) as u64
    }
    fn of(&self, at: u64) -> u64 {
        // the last cell that starts at or before `at`
        (((u128::from(at) + 1) * u128::from(self.count) - 1) / u128::from(self.total)) as u64
    }
    fn add(&mut self, at: u64, len: u64) {
        let end = at.saturating_add(len).min(self.total);
        if at >= end {
            return;
        }
        let (a, b) = (self.of(at), self.of(end - 1));
        if a == b {
            self.part[a as usize] += end - at;
            return;
        }
        self.part[a as usize] += self.start(a + 1) - at;
        self.part[b as usize] += end - self.start(b);
        self.full[a as usize + 1] += 1;
        self.full[b as usize] -= 1;
    }
    /// 0 to 100 for each cell. A cell with one used byte is not 0.
    fn percent(&self) -> Vec<u8> {
        let mut over = 0i64;
        (0..self.count)
            .map(|i| {
                over += self.full[i as usize];
                let size = (self.start(i + 1) - self.start(i)).max(1);
                let used = if over > 0 { size } else { self.part[i as usize].min(size) };
                (u128::from(used) * 100).div_ceil(u128::from(size)) as u8
            })
            .collect()
    }
}

pub fn run_map(job: &Job) -> Result<Value, Fail> {
    job.only(&["cells"])?;
    let asked = job.num("cells", 1024)?;
    if asked == 0 || asked > MOST_CELLS {
        return Err(Fail::protocol("The number of cells is not valid."));
    }
    let (dev, _) = job.open_part()?;
    let system = fs::open(dev)?;
    let layout = system.layout();
    let total = layout.end();
    if total == 0 {
        return Err(Fail::new("damaged", "The file system has no clusters."));
    }
    let count = asked.min(total.div_ceil(layout.cluster_size));
    let (mut used, mut own, mut broken) = (Cells::new(total, count), Cells::new(total, count), Cells::new(total, count));
    used.add(0, layout.first);
    own.add(0, layout.first);
    let (mut used_clusters, mut largest_free, mut next) = (0u64, 0u64, 0u64);
    system.used(&mut |at, n| {
        job.alive()?;
        used.add(layout.first + at * layout.cluster_size, n * layout.cluster_size);
        used_clusters += n;
        largest_free = largest_free.max(at.saturating_sub(next));
        next = at + n;
        Ok(())
    })?;
    largest_free = largest_free.max(layout.clusters.saturating_sub(next));

    let (mut files, mut fragmented, mut pieces) = (0u64, 0u64, 0u64);
    let mut worst: Vec<(u64, String)> = Vec::new();
    system.walk(
        Walk { deleted: false, system: true },
        &mut |done, all| {
            job.progress("files", done, all, 0);
            job.alive()
        },
        &mut |e| {
            job.alive()?;
            if e.system {
                for x in &e.extents {
                    if let Some(o) = x.offset {
                        own.add(o, x.length);
                    }
                }
                return Ok(());
            }
            let n = e.pieces();
            if !e.folder {
                files += 1;
            }
            pieces += n;
            if n < 2 {
                return Ok(());
            }
            for x in &e.extents {
                if let Some(o) = x.offset {
                    broken.add(o, x.length);
                }
            }
            if !e.folder {
                fragmented += 1;
                let at = worst.partition_point(|w| w.0 >= n);
                if at < WORST {
                    worst.insert(at, (n, shown(&e.path)));
                    worst.truncate(WORST);
                }
            }
            Ok(())
        },
    )?;
    let (used, own, broken) = (used.percent(), own.percent(), broken.percent());
    for (i, ((u, s), b)) in used.chunks(CELLS_IN_ROW).zip(own.chunks(CELLS_IN_ROW)).zip(broken.chunks(CELLS_IN_ROW)).enumerate() {
        job.row(json!({"at": i * CELLS_IN_ROW, "used": u, "system": s, "broken": b}));
    }
    let worst: Vec<Value> = worst.into_iter().map(|(n, p)| json!({"path": p, "pieces": n})).collect();
    Ok(json!({"fs": system.kind().name(), "cluster": layout.cluster_size, "clusters": layout.clusters, "used": used_clusters,
        "files": files, "fragmented": fragmented, "pieces": pieces, "largest_free": largest_free, "worst": worst}))
}

/// Ranges of bytes as (start, end), sorted and without overlap.
pub(crate) fn merge(mut list: Vec<(u64, u64)>) -> Vec<(u64, u64)> {
    list.retain(|r| r.0 < r.1);
    list.sort_unstable();
    let mut out: Vec<(u64, u64)> = Vec::new();
    for (a, b) in list {
        match out.last_mut() {
            Some(l) if a <= l.1 => l.1 = l.1.max(b),
            _ => out.push((a, b)),
        }
    }
    out
}
/// The parts of `from` that `without` does not cover. Both are merged.
pub(crate) fn minus(from: &[(u64, u64)], without: &[(u64, u64)]) -> Vec<(u64, u64)> {
    let mut out = Vec::new();
    for &(mut a, b) in from {
        let start = without.partition_point(|w| w.1 <= a);
        for &(x, y) in without[start..].iter().take_while(|w| w.0 < b) {
            if a < x {
                out.push((a, x));
            }
            a = a.max(y);
        }
        if a < b {
            out.push((a, b));
        }
    }
    out
}
/// The parts of `list` (merged) inside `a..b`.
fn inside(list: &[(u64, u64)], a: u64, b: u64) -> Vec<(u64, u64)> {
    let start = list.partition_point(|r| r.1 <= a);
    list[start..].iter().take_while(|r| r.0 < b).map(|r| (r.0.max(a), r.1.min(b))).collect()
}

struct Rows<'a> {
    job: &'a Job,
    count: usize,
}
impl Rows<'_> {
    fn add(&mut self, at: u64, end: u64, what: &str, path: Option<&str>, size: Option<u64>) {
        if self.count < MOST_ROWS && at < end {
            self.count += 1;
            self.job.row(json!({"offset": at, "length": end - at, "what": what, "path": path.map(shown), "size": size}));
        }
    }
}

/// The answers for the ranges inside one partition that starts at `base`. The ranges are bytes of the disk.
fn who_in(job: &Job, system: &dyn FileSystem, base: u64, ranges: &[(u64, u64)], rows: &mut Rows) -> Result<(), Fail> {
    // the same ranges as bytes of the partition
    let ranges: Vec<(u64, u64)> = ranges.iter().map(|r| (r.0 - base, r.1 - base)).collect();
    let low = ranges.iter().map(|r| r.0).min().unwrap_or(0);
    let high = ranges.iter().map(|r| r.1).max().unwrap_or(0);
    let layout = system.layout();
    let wanted = merge(ranges.clone());
    let mut used = vec![(0, layout.first)];
    let read = system.used(&mut |at, n| {
        job.alive()?;
        let a = layout.first + at * layout.cluster_size;
        used.extend(inside(&wanted, a, a + n * layout.cluster_size));
        Ok(())
    });
    match read {
        // no map of free space: what is not of a file belongs to the file system
        Err(e) if e.code == "unsupported" => used.extend(wanted.iter().copied()),
        other => other?,
    }
    let used = merge(used);
    let mut covered: Vec<(u64, u64)> = Vec::new();
    let mut hits = 0usize;
    system.walk(
        Walk { deleted: false, system: true },
        &mut |done, all| {
            job.progress("files", done, all, 0);
            job.alive()
        },
        &mut |e| {
            job.alive()?;
            for x in &e.extents {
                let Some(o) = x.offset else { continue };
                let end = o.saturating_add(x.length);
                if end <= low || o >= high {
                    continue;
                }
                for r in &ranges {
                    let (a, b) = (o.max(r.0), end.min(r.1));
                    // a damaged file system can have any number of files at one place
                    if a < b && hits < MOST_ROWS {
                        hits += 1;
                        covered.push((a, b));
                        let what = if e.system { "system" } else { "file" };
                        rows.add(base + a, base + b, what, Some(&e.path), Some(e.size));
                    }
                }
            }
            Ok(())
        },
    )?;
    let covered = merge(covered);
    for r in &ranges {
        let here = inside(&used, r.0, r.1);
        // used but not of a file: the file system itself
        for (a, b) in minus(&here, &covered) {
            rows.add(base + a, base + b, "system", None, None);
        }
        for (a, b) in minus(&[*r], &merge([here, covered.clone(), vec![(layout.end(), u64::MAX)]].concat())) {
            rows.add(base + a, base + b, "free", None, None);
        }
        // after the last cluster: the file system does not use it, but the partition has it
        for (a, b) in minus(&inside(&[(layout.end(), u64::MAX)], r.0, r.1), &covered) {
            rows.add(base + a, base + b, "system", None, None);
        }
    }
    Ok(())
}

pub fn run_who(job: &Job) -> Result<Value, Fail> {
    job.only(&["ranges"])?;
    let bad = || Fail::protocol("The ranges are not valid.");
    let list = job.args.get("ranges").and_then(Value::as_array).filter(|l| !l.is_empty() && l.len() <= MOST_RANGES).ok_or_else(bad)?;
    let dev: Arc<dyn Dev> = job.open()?;
    let size = dev.size();
    let mut ranges = Vec::new();
    for r in list {
        let n = |k: &str| r.get(k).and_then(Value::as_u64);
        let (Some(a), Some(len)) = (n("offset"), n("length")) else { return Err(bad()) };
        let end = a.checked_add(len).filter(|e| *e <= size && len > 0).ok_or_else(bad)?;
        ranges.push((a, end));
    }
    let (parts, areas): (Ranges, Ranges) = match job.part {
        Some(p) => {
            job.open_part()?;
            (vec![(p.start, p.length)], Vec::new())
        }
        None => {
            let t = table::read(&*dev);
            let areas = merge(t.areas(&*dev).into_iter().map(|(a, n)| (a, a.saturating_add(n).min(size))).collect());
            let mut parts: Vec<(u64, u64)> = t.partitions(&*dev).into_iter().map(|p| (p.start, p.length)).collect();
            if t.style == table::Style::None {
                parts = vec![(0, size)];
            }
            (parts, areas)
        }
    };
    let mut rows = Rows { job, count: 0 };
    let mut rest = merge(ranges.clone());
    for r in &ranges {
        for (a, b) in inside(&areas, r.0, r.1) {
            rows.add(a, b, "table", None, None);
        }
    }
    rest = minus(&rest, &areas);
    for (start, length) in parts {
        job.alive()?;
        let end = start.saturating_add(length);
        let here = merge(ranges.iter().flat_map(|r| inside(&rest, r.0.max(start), r.1.min(end))).collect());
        if here.is_empty() {
            continue;
        }
        rest = minus(&rest, &[(start, end)]);
        match fs::open(Arc::new(Window::new(dev.clone(), start, length))) {
            Ok(system) => who_in(job, &*system, start, &here, &mut rows)?,
            // no reader for it: all of the partition belongs to what is on it
            Err(e) if e.code == "unsupported" && job.part.is_none() => {
                for (a, b) in here {
                    rows.add(a, b, "system", None, None);
                }
            }
            Err(e) => return Err(e),
        }
    }
    for r in &ranges {
        for (a, b) in inside(&rest, r.0, r.1) {
            rows.add(a, b, "unallocated", None, None);
        }
    }
    Ok(json!({"count": rows.count}))
}

/// The pieces of a file on the disk: (offset in the file, offset on the disk, length).
struct Pieces {
    size: u64,
    list: Vec<(u64, u64, u64)>,
}

#[cfg(windows)]
mod system {
    use std::os::windows::ffi::OsStrExt;
    use std::path::Path;
    use std::ptr::null_mut;

    use windows_sys::Win32::Foundation::{GetLastError, ERROR_HANDLE_EOF, ERROR_MORE_DATA};
    use windows_sys::Win32::Storage::FileSystem::{
        GetDiskFreeSpaceW, GetFileInformationByHandle, GetVolumeNameForVolumeMountPointW, GetVolumePathNameW, BY_HANDLE_FILE_INFORMATION,
        FILE_FLAG_BACKUP_SEMANTICS,
    };
    use windows_sys::Win32::System::IO::DeviceIoControl;

    use super::Pieces;
    use crate::fs::{u32le, u64le};
    use crate::job::Fail;
    use crate::sys::{ioctl, open, wide, Handle};

    const FSCTL_GET_RETRIEVAL_POINTERS: u32 = 0x0009_0073;
    const FSCTL_GET_RETRIEVAL_POINTER_BASE: u32 = 0x0009_0234;
    const IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS: u32 = 0x0056_0000;
    const MOST_PIECES: usize = 1 << 20;

    fn text(w: &[u16]) -> String {
        String::from_utf16_lossy(&w[..w.iter().position(|c| *c == 0).unwrap_or(w.len())])
    }

    /// The pieces of the volume on its disks, as (offset on the volume, offset on the disk, length).
    fn volume_map(volume: &Handle) -> Result<Vec<(u64, u64, u64)>, Fail> {
        let mut b = vec![0u8; 8 + 24 * 64];
        let n = ioctl(volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, &[], &mut b)?;
        let count = (u32le(&b, 0) as usize).min(n.saturating_sub(8) / 24);
        let mut list = Vec::new();
        let mut at = 0;
        for i in 0..count {
            let e = 8 + i * 24;
            let (start, length) = (u64le(&b, e + 8), u64le(&b, e + 16));
            list.push((at, start, length));
            at += length;
        }
        Ok(list)
    }

    pub fn pieces(path: &str) -> Result<Pieces, Fail> {
        let full = std::path::absolute(Path::new(path))?;
        let w: Vec<u16> = full.as_os_str().encode_wide().chain([0]).collect();
        let file = open(&full.to_string_lossy(), 0, FILE_FLAG_BACKUP_SEMANTICS)?;
        // SAFETY: the structure is numbers only, and the call fills it.
        let mut info: BY_HANDLE_FILE_INFORMATION = unsafe { std::mem::zeroed() };
        // SAFETY: the handle is open and `info` lives.
        if unsafe { GetFileInformationByHandle(file.0, &mut info) } == 0 {
            return Err(std::io::Error::last_os_error().into());
        }
        let size = u64::from(info.nFileSizeHigh) << 32 | u64::from(info.nFileSizeLow);
        let mut root = vec![0u16; 1024];
        let mut name = vec![0u16; 64];
        // SAFETY: all buffers end with 0 or have their length in the call.
        let ok = unsafe {
            GetVolumePathNameW(w.as_ptr(), root.as_mut_ptr(), root.len() as u32) != 0
                && GetVolumeNameForVolumeMountPointW(root.as_ptr(), name.as_mut_ptr(), name.len() as u32) != 0
        };
        if !ok {
            return Err(Fail::unsupported("The file is not on a volume of this computer."));
        }
        let (mut per, mut bytes, mut free, mut total) = (0u32, 0u32, 0u32, 0u32);
        // SAFETY: `root` ends with 0 and the four numbers live.
        if unsafe { GetDiskFreeSpaceW(wide(&text(&root)).as_ptr(), &mut per, &mut bytes, &mut free, &mut total) } == 0 {
            return Err(std::io::Error::last_os_error().into());
        }
        let cluster = u64::from(per) * u64::from(bytes);
        let volume = open(text(&name).trim_end_matches('\\'), 0, 0)?;
        // FAT and exFAT count clusters from their data area, NTFS from the start of the volume
        let mut base = [0u8; 8];
        let first = ioctl(&file, FSCTL_GET_RETRIEVAL_POINTER_BASE, &[], &mut base).ok().map_or(0, |_| u64::from_le_bytes(base) * u64::from(bytes));
        let map = volume_map(&volume)?;
        let mut list: Vec<(u64, u64, u64)> = Vec::new();
        let mut vcn = 0u64;
        let mut out = vec![0u8; 64 * 1024];
        loop {
            let mut got = 0u32;
            let input = vcn.to_le_bytes();
            // SAFETY: both buffers live until the end of the call.
            let ok = unsafe {
                DeviceIoControl(file.0, FSCTL_GET_RETRIEVAL_POINTERS, input.as_ptr().cast(), 8, out.as_mut_ptr().cast(), out.len() as u32, &mut got, null_mut())
            };
            // SAFETY: the call has no arguments.
            let error = if ok == 0 { unsafe { GetLastError() } } else { 0 };
            // ERROR_HANDLE_EOF: a resident or empty file has no clusters
            if error == ERROR_HANDLE_EOF {
                break;
            }
            if ok == 0 && error != ERROR_MORE_DATA {
                return Err(std::io::Error::from_raw_os_error(error as i32).into());
            }
            let count = (u32le(&out, 0) as usize).min((got as usize).saturating_sub(16) / 16);
            let mut from = u64le(&out, 8);
            for i in 0..count {
                let next = u64le(&out, 16 + i * 16);
                let lcn = u64le(&out, 24 + i * 16);
                let length = next.saturating_sub(from).saturating_mul(cluster);
                if lcn != u64::MAX {
                    // the place on the volume, then on the disk
                    let mut at = first + lcn * cluster;
                    let mut in_file = from * cluster;
                    let mut left = length;
                    for (v, d, n) in &map {
                        if left > 0 && at >= *v && at < v + n {
                            let take = left.min(v + n - at);
                            list.push((in_file, d + (at - v), take));
                            (at, in_file, left) = (at + take, in_file + take, left - take);
                        }
                    }
                }
                from = next;
            }
            if ok != 0 || count == 0 || from <= vcn || list.len() >= MOST_PIECES {
                break;
            }
            vcn = from;
        }
        Ok(Pieces { size, list })
    }
}

#[cfg(target_os = "linux")]
mod system {
    use std::os::fd::AsRawFd;
    use std::os::unix::fs::MetadataExt;

    use super::Pieces;
    use crate::fs::{u32le, u64le};
    use crate::job::Fail;

    const FS_IOC_FIEMAP: libc::c_ulong = 0xC020_660B;
    const EACH: usize = 512;
    const MOST_PIECES: usize = 1 << 20;
    /// The data is inside the metadata, or has no place yet.
    const NO_PLACE: u32 = 0x2 | 0x4 | 0x200;

    pub fn pieces(path: &str) -> Result<Pieces, Fail> {
        let file = std::fs::File::open(path)?;
        let meta = file.metadata()?;
        let size = meta.len();
        // the start of the partition on its disk, in bytes
        let dev = meta.dev();
        let sys = format!("/sys/dev/block/{}:{}/start", libc::major(dev), libc::minor(dev));
        let base = std::fs::read_to_string(sys).ok().and_then(|s| s.trim().parse::<u64>().ok()).unwrap_or(0) * 512;
        let mut list = Vec::new();
        let mut from = 0u64;
        loop {
            // struct fiemap: 32 bytes of head, then 56 bytes for each extent
            let mut b = vec![0u64; 4 + 7 * EACH];
            b[0] = from;
            b[1] = u64::MAX - from;
            // fm_flags = FIEMAP_FLAG_SYNC; fm_mapped_extents = 0
            b[2] = 1;
            b[3] = EACH as u64;
            // SAFETY: the buffer has room for the head and EACH extents.
            if unsafe { libc::ioctl(file.as_raw_fd(), FS_IOC_FIEMAP as _, b.as_mut_ptr()) } != 0 {
                return Err(std::io::Error::last_os_error().into());
            }
            let bytes: Vec<u8> = b.iter().flat_map(|v| v.to_le_bytes()).collect();
            let count = (u32le(&bytes, 20) as usize).min(EACH);
            let mut last = false;
            for e in bytes[32..].chunks_exact(56).take(count) {
                let (logical, physical, length, flags) = (u64le(e, 0), u64le(e, 8), u64le(e, 16), u32le(e, 40));
                if flags & NO_PLACE == 0 {
                    list.push((logical, base.saturating_add(physical), length));
                }
                from = logical.saturating_add(length);
                last = flags & 1 != 0;
            }
            if last || count == 0 || list.len() >= MOST_PIECES {
                break;
            }
        }
        Ok(Pieces { size, list })
    }
}

#[cfg(not(any(windows, target_os = "linux")))]
mod system {
    pub fn pieces(_path: &str) -> Result<super::Pieces, crate::job::Fail> {
        Err(crate::job::Fail::unsupported("This system does not tell the place of a file."))
    }
}

pub fn run_file(job: &Job) -> Result<Value, Fail> {
    job.only(&["path"])?;
    let found = system::pieces(job.text("path")?)?;
    let mut count = 0u64;
    let mut next = None;
    for (at, offset, length) in &found.list {
        job.alive()?;
        if next != Some(*offset) {
            count += 1;
        }
        next = Some(offset + length);
        job.row(json!({"at": at, "offset": offset, "length": length}));
    }
    Ok(json!({"size": found.size, "pieces": count}))
}
