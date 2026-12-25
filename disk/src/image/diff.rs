//! `image_diff`: the files that are different between two images of one disk. NTFS files are compared by their reference, so a file
//! with a new name or a new folder is one row. In the other file systems a file is the same one when its path is the same.
use std::collections::BTreeMap;
use std::sync::Arc;

use serde_json::{json, Value};

use super::browse::{partitions, short};
use super::{cqimg, iso, Shared};
use crate::dev::{read_bytes, Dev, Window};
use crate::fs::{self, Entry, FileSystem};
use crate::job::{Fail, Job};

const MOST_ENTRIES: usize = 1 << 22;
const PIECE: usize = 1 << 20;

/// One file system of an image.
struct Side {
    image: Shared,
    dev: Arc<dyn Dev>,
    /// The start of the partition in the image.
    start: u64,
    fs: Option<Box<dyn FileSystem>>,
    name: &'static str,
}

impl Side {
    fn open(image: &Shared, start: u64, length: u64) -> Result<Side, Fail> {
        let whole: Arc<dyn Dev> = super::make::Source::image(image.clone()).dev_of();
        if image.info().format == "iso" {
            return Ok(Side { image: image.clone(), dev: whole, start: 0, fs: None, name: "iso9660" });
        }
        let dev: Arc<dyn Dev> = Arc::new(Window::new(whole, start, length));
        let f = fs::open(dev.clone())?;
        let name = f.kind().name();
        Ok(Side { image: image.clone(), dev, start, fs: Some(f), name })
    }

    fn entries(&self, job: &Job) -> Result<Vec<Entry>, Fail> {
        let Some(f) = &self.fs else { return Ok(iso::read(&*self.dev, &mut || job.alive())?.entries) };
        let mut list = Vec::new();
        let ntfs = self.name == "ntfs";
        f.walk_names(&mut |_, _| job.alive(), &mut |e| {
            // a named stream is a part of its file
            if ntfs && e.path.rsplit('/').next().is_some_and(|n| n.contains(':')) || e.path == "/" {
                return Ok(());
            }
            if list.len() >= MOST_ENTRIES {
                return Err(Fail::new("too_large", "This file system has too many files to compare."));
            }
            list.push(e);
            Ok(())
        })?;
        Ok(list)
    }

    fn read(&self, e: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        match &self.fs {
            Some(f) => f.read_file(e, offset, buf),
            None => fs::read_extents(&*self.dev, e, offset, buf),
        }
    }
}

/// True when both images have the same bytes in a range of the disk, without a read when their indexes prove it.
fn same_range(a: &Side, b: &Side, offset: u64, length: u64) -> Result<bool, Fail> {
    let block = u64::from(cqimg::BLOCK);
    let end = offset.saturating_add(length);
    let mut at = offset;
    while at < end {
        let n = (block - (a.start + at) % block).min(end - at);
        let i = (a.start + at) / block;
        let proof = match (a.image.chained(), b.image.chained()) {
            (Some(x), Some(y)) => a.start == b.start && x.proof(i).is_some_and(|h| y.proof(i) == Some(h)),
            _ => false,
        };
        if !proof && read_bytes(&*a.dev, at, n as usize)? != read_bytes(&*b.dev, at, n as usize)? {
            return Ok(false);
        }
        at += n;
    }
    Ok(true)
}

/// Compares the content of two files with the same size.
fn same_content(job: &Job, a: &Side, x: &Entry, b: &Side, y: &Entry) -> Result<bool, Fail> {
    let direct = |e: &Entry| !e.resident && !e.compressed && !e.encrypted;
    // only NTFS has all of a compressed file in its extents. In the other file systems, the form of the pieces is in another place
    let stored = |e: &Entry| !e.resident && (e.encrypted || e.compressed && a.name == "ntfs" && b.name == "ntfs");
    // a file without extents can have its content in another place too (a shared block of file ends)
    let known = !x.extents.is_empty() || x.size == 0;
    if known && x.extents == y.extents && x.valid == y.valid && (direct(x) && direct(y) || stored(x) && stored(y) && x.unit == y.unit) {
        for e in x.extents.iter().filter(|e| !e.unwritten) {
            job.alive()?;
            if let Some(o) = e.offset {
                // the bytes after the end of the file do not count
                let n = if direct(x) { e.length.min(x.size.saturating_sub(e.file_offset)) } else { e.length };
                if !same_range(a, b, o, n)? {
                    return Ok(false);
                }
            }
        }
        return Ok(true);
    }
    // the file is at another place, or inside its record: only its bytes tell
    let (mut p, mut q) = (vec![0; PIECE], vec![0; PIECE]);
    let mut at = 0;
    while at < x.size {
        job.alive()?;
        let (n, m) = (a.read(x, at, &mut p)?, b.read(y, at, &mut q)?);
        if n != m || p[..n] != q[..n] {
            return Ok(false);
        }
        if n == 0 {
            break;
        }
        at += n as u64;
    }
    Ok(true)
}

#[derive(Default)]
struct Totals {
    new: u64,
    gone: u64,
    changed: u64,
    renamed: u64,
    unknown: u64,
}

struct Diff<'a> {
    job: &'a Job,
    most: u64,
    told: u64,
    totals: Totals,
}

fn kind(e: &Entry) -> &'static str {
    if e.folder { "folder" } else if e.link { "link" } else if e.other { "other" } else { "file" }
}
fn ms(e: &Entry) -> Option<i64> {
    e.modified.map(|t| t.saturating_mul(1000))
}

impl Diff<'_> {
    fn row(&mut self, part: u32, change: &str, path: &str, old: Option<&Entry>, new: Option<&Entry>, what: &[&str]) {
        *match change {
            "new" => &mut self.totals.new,
            "gone" => &mut self.totals.gone,
            "renamed" => &mut self.totals.renamed,
            _ => &mut self.totals.changed,
        } += 1;
        if self.told >= self.most {
            return;
        }
        self.told += 1;
        let e = new.or(old);
        let old_path = old.filter(|o| new.is_some() && o.path != path).map(|o| short(&o.path));
        self.job.row(json!({
            "part": part, "change": change, "path": short(path), "old_path": old_path, "kind": e.map(kind), "what": what,
            "size": new.map(|e| e.size), "time": new.and_then(ms), "old_size": old.map(|e| e.size), "old_time": old.and_then(ms),
        }));
    }

    /// What is different in the content of a file.
    fn what(&mut self, a: &Side, x: &Entry, b: &Side, y: &Entry) -> Result<Vec<&'static str>, Fail> {
        if x.folder || y.folder {
            return Ok(Vec::new());
        }
        let mut what = Vec::new();
        if x.size != y.size {
            what.push("size");
        }
        if x.modified != y.modified {
            what.push("time");
        }
        if what.is_empty() {
            match same_content(self.job, a, x, b, y) {
                Ok(true) => {}
                Ok(false) => what.push("data"),
                Err(e) if e.code == "stopped" => return Err(e),
                // an encrypted file that moved, or a part that can't be read
                Err(_) => {
                    self.totals.unknown += 1;
                    what.push("unknown");
                }
            }
        }
        Ok(what)
    }

    fn volume(&mut self, part: u32, a: &Side, b: &Side) -> Result<(), Fail> {
        let (old, new) = (a.entries(self.job)?, b.entries(self.job)?);
        let by_number = a.name == "ntfs" && b.name == "ntfs";
        if !by_number {
            let sorted = |list: Vec<Entry>| -> BTreeMap<String, Entry> { list.into_iter().map(|e| (e.path.clone(), e)).collect() };
            let (mut old, new) = (sorted(old), sorted(new));
            for (path, y) in &new {
                self.job.alive()?;
                match old.remove(path) {
                    Some(x) if kind(&x) == kind(y) => {
                        let what = self.what(a, &x, b, y)?;
                        if !what.is_empty() {
                            self.row(part, "changed", path, Some(&x), Some(y), &what);
                        }
                    }
                    Some(x) => {
                        self.row(part, "gone", path, Some(&x), None, &[]);
                        self.row(part, "new", path, None, Some(y), &[]);
                    }
                    None => self.row(part, "new", path, None, Some(y), &[]),
                }
            }
            for (path, x) in &old {
                self.row(part, "gone", path, Some(x), None, &[]);
            }
            return Ok(());
        }
        // all names of each file
        type Files = BTreeMap<(u64, u16), BTreeMap<String, Entry>>;
        let group = |list: Vec<Entry>| -> Files {
            let mut m = Files::new();
            for e in list {
                m.entry((e.id, e.seq)).or_default().insert(e.path.clone(), e);
            }
            m
        };
        let (mut old, new) = (group(old), group(new));
        for (id, names) in new {
            self.job.alive()?;
            let before = old.remove(&id).unwrap_or_default();
            let mut gone: Vec<&Entry> = before.iter().filter(|(p, _)| !names.contains_key(*p)).map(|(_, e)| e).collect();
            let mut fresh: Vec<&Entry> = names.iter().filter(|(p, _)| !before.contains_key(*p)).map(|(_, e)| e).collect();
            let (first_old, first_new) = (before.values().next(), names.values().next());
            let what = match (first_old, first_new) {
                (Some(x), Some(y)) => self.what(a, x, b, y)?,
                _ => Vec::new(),
            };
            // a name that went and a name that came are a rename or a move
            while let (Some(x), Some(y)) = (gone.first().copied(), fresh.first().copied()) {
                gone.remove(0);
                fresh.remove(0);
                self.row(part, "renamed", &y.path, Some(x), Some(y), &what);
            }
            if !what.is_empty() {
                for (p, y) in names.iter().filter(|(p, _)| before.contains_key(*p)) {
                    self.row(part, "changed", p, before.get(p), Some(y), &what);
                }
            }
            for y in fresh {
                self.row(part, "new", &y.path, None, Some(y), &[]);
            }
            for x in gone {
                self.row(part, "gone", &x.path, Some(x), None, &[]);
            }
        }
        for x in old.values().flat_map(|m| m.values()) {
            self.row(part, "gone", &x.path, Some(x), None, &[]);
        }
        Ok(())
    }
}

/// `part`: only this partition of the new image. `most`: the most rows.
pub fn diff(job: &Job, old: Shared, new: Shared, part: Option<u64>, most: u64) -> Result<Value, Fail> {
    let list = |i: &Shared| -> Vec<(u32, u64, u64)> {
        let dev = super::make::Source::image(i.clone()).dev_of();
        partitions(&*dev).iter().map(|p| (p.0, p.1, p.2)).collect()
    };
    let (before, mut after) = (list(&old), list(&new));
    if let Some(n) = part {
        after.retain(|p| u64::from(p.0) == n);
        if after.is_empty() {
            return Err(Fail::protocol("The new image has no such partition."));
        }
    }
    let mut d = Diff { job, most: most.min(1_000_000), told: 0, totals: Totals::default() };
    let mut parts = Vec::new();
    for (n, start, length) in &after {
        job.alive()?;
        let Some((_, _, old_length)) = before.iter().find(|p| p.1 == *start) else {
            parts.push(json!({"number": n, "start": start, "state": "new"}));
            continue;
        };
        let (a, b) = match (Side::open(&old, *start, *old_length), Side::open(&new, *start, *length)) {
            (Ok(a), Ok(b)) if (a.name == "ntfs") == (b.name == "ntfs") => (a, b),
            (Ok(_), Ok(_)) => {
                parts.push(json!({"number": n, "start": start, "state": "formatted"}));
                continue;
            }
            _ => {
                parts.push(json!({"number": n, "start": start, "state": "unreadable"}));
                continue;
            }
        };
        d.volume(*n, &a, &b)?;
        parts.push(json!({"number": n, "start": start, "state": "compared", "fs": b.name}));
    }
    if part.is_none() {
        for (n, start, _) in before.iter().filter(|p| !after.iter().any(|q| q.1 == p.1)) {
            parts.push(json!({"number": n, "start": start, "state": "gone"}));
        }
    }
    let t = &d.totals;
    Ok(json!({"new": t.new, "gone": t.gone, "changed": t.changed, "renamed": t.renamed, "unknown": t.unknown, "rows": d.told, "partitions": parts}))
}
