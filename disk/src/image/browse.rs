//! The partitions of an image, the folders of their file systems, and the copy of files out of them. A name from an image
//! never leads out of the target folder.
use std::collections::HashMap;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

use serde_json::{json, Value};

use super::out::{rename_new, space};
use super::{is_zero, udf, Shared, Spec};
use crate::dev::{Dev, Window};
use crate::fs::{self as filesystem, Entry, FileSystem};
use crate::job::{Fail, Job};
use crate::table;

/// The partitions of a disk: (number, start, length, type, name). A disk without a table is the partition 0.
pub fn partitions(dev: &dyn Dev) -> Vec<(u32, u64, u64, String, String)> {
    let t = table::read(dev);
    if t.style == table::Style::None {
        return vec![(0, 0, dev.size(), String::new(), String::new())];
    }
    t.partitions(dev)
        .into_iter()
        .map(|p| {
            let kind = match (p.type_guid, p.mbr_type) {
                (Some(g), _) => table::guid_name(&g).to_string(),
                (None, Some(t)) => table::mbr_type_name(t).to_string(),
                _ => String::new(),
            };
            (p.n, p.start, p.length, kind, p.name)
        })
        .collect()
}

/// The rows of `image_info`, and of the facts in a new image.
pub fn describe(job: &Job, dev: &Arc<dyn Dev>) -> Result<Vec<Value>, Fail> {
    let mut list = Vec::new();
    for (n, start, length, kind, name) in partitions(&**dev).into_iter().take(1024) {
        job.alive()?;
        let (mut fs_name, mut label, mut used) = (Value::Null, name, Value::Null);
        if let Ok(f) = filesystem::open(Arc::new(Window::new(dev.clone(), start, length))) {
            fs_name = json!(f.kind().name());
            let own = f.label();
            if !own.is_empty() {
                label = own;
            }
            let mut clusters = 0u64;
            let count = f.used(&mut |_, n| {
                clusters = clusters.saturating_add(n);
                job.alive()
            });
            if count.is_ok() {
                used = json!(clusters.saturating_mul(f.layout().cluster_size).saturating_add(f.layout().first).min(length));
            }
        } else if n == 0 {
            // a disk without a table and without a file system has no partition
            continue;
        }
        list.push(json!({"number": n, "start": start, "length": length, "fs": fs_name, "label": label, "used": used, "type": kind}));
    }
    Ok(list)
}

enum Reader {
    Fs(Box<dyn FileSystem>),
    Disc(Arc<dyn Dev>),
}

impl Reader {
    fn read(&self, e: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        match self {
            Reader::Fs(f) => f.read_file(e, offset, buf),
            Reader::Disc(d) => crate::fs::read_extents(&**d, e, offset, buf),
        }
    }
}

/// The folders of one file system.
pub struct Tree {
    entries: Vec<Entry>,
    /// The entries of each folder, sorted: folders first, then by name.
    folders: HashMap<String, Vec<usize>>,
    /// What the list can miss, also for the next page of it.
    note: Option<&'static str>,
}

fn name_of(path: &str) -> &str {
    path.rsplit('/').next().unwrap_or(path)
}
fn parent_of(path: &str) -> &str {
    path.rsplit_once('/').map_or("/", |(p, _)| if p.is_empty() { "/" } else { p })
}

impl Tree {
    fn new(mut entries: Vec<Entry>) -> Tree {
        let mut folders: HashMap<String, Vec<usize>> = HashMap::new();
        folders.insert("/".into(), Vec::new());
        for e in &entries {
            if e.folder {
                folders.entry(e.path.clone()).or_default();
            }
        }
        // a folder that the file system did not give, for example the one of lost files of NTFS
        let mut missing = Vec::new();
        for e in &entries {
            let mut p = parent_of(&e.path);
            while !folders.contains_key(p) {
                folders.insert(p.to_string(), Vec::new());
                missing.push(Entry { path: p.to_string(), folder: true, ..Default::default() });
                p = parent_of(p);
            }
        }
        entries.extend(missing);
        for (i, e) in entries.iter().enumerate().filter(|(_, e)| e.path != "/") {
            if let Some(list) = folders.get_mut(parent_of(&e.path)) {
                list.push(i);
            }
        }
        for list in folders.values_mut() {
            list.sort_by_cached_key(|i| {
                let n = name_of(&entries[*i].path);
                (!entries[*i].folder, n.to_lowercase(), n.to_string())
            });
        }
        Tree { entries, folders, note: None }
    }

    fn find(&self, path: &str) -> Option<usize> {
        if path == "/" {
            return self.entries.iter().position(|e| e.path == "/");
        }
        self.folders.get(parent_of(path))?.iter().copied().find(|i| self.entries[*i].path == path)
    }
}

fn absolute(path: &str) -> String {
    let p = path.trim_matches('/');
    format!("/{p}")
}

type Key = (PathBuf, u64, Option<std::time::SystemTime>, u64);
/// The last trees, the newest first, so the next page or folder does not read the file system again. More than one, because two tabs can show
/// two drives.
static LAST: Mutex<Vec<(Key, Arc<Tree>)>> = Mutex::new(Vec::new());
const TREES: usize = 3;

/// An open partition of an image with its tree.
pub struct Volume {
    reader: Reader,
    pub tree: Arc<Tree>,
    pub fs: &'static str,
}

/// Reads all names of a file system.
fn entries(job: &Job, reader: &Reader, name: &str) -> Result<Vec<Entry>, Fail> {
    Ok(match reader {
        Reader::Disc(d) => udf::read_any(&**d, &mut || job.alive())?.0.entries,
        Reader::Fs(f) => {
            let mut list = Vec::new();
            let ntfs = name == "ntfs";
            f.walk_names(&mut |_, _| job.alive(), &mut |e| {
                // a named stream of NTFS is not a file of its own
                if ntfs && name_of(&e.path).contains(':') {
                    return Ok(());
                }
                if list.len() >= 1 << 22 {
                    return Err(Fail::new("too_large", "This file system has too many files to show."));
                }
                list.push(e);
                Ok(())
            })?;
            list
        }
    })
}

/// The reader and the tree of the last request, or a new read when `fresh` or the key is different.
fn volume(job: &Job, reader: Reader, name: &'static str, key: Key, fresh: bool) -> Result<Volume, Fail> {
    let cached = {
        let mut last = LAST.lock().unwrap_or_else(|p| p.into_inner());
        let at = last.iter().position(|c| c.0 == key);
        if let Some(i) = at {
            last[..=i].rotate_right(1);
        }
        at.filter(|_| !fresh).map(|_| last[0].1.clone())
    };
    let tree = match cached {
        Some(t) => t,
        None => {
            let mut t = Tree::new(entries(job, &reader, name)?);
            t.note = match &reader {
                Reader::Fs(f) => f.note(),
                Reader::Disc(_) => None,
            };
            let t = Arc::new(t);
            let mut last = LAST.lock().unwrap_or_else(|p| p.into_inner());
            last.retain(|c| c.0 != key);
            last.insert(0, (key, t.clone()));
            last.truncate(TREES);
            t
        }
    };
    Ok(Volume { reader, tree, fs: name })
}

/// The file system of a partition of a disk. `disk` names the disk and the place of the partition.
pub fn open_part(job: &Job, dev: Arc<dyn Dev>, disk: String, start: u64, fresh: bool) -> Result<Volume, Fail> {
    let length = dev.size();
    let f = filesystem::open(dev)?;
    let name = f.kind().name();
    volume(job, Reader::Fs(f), name, (PathBuf::from(disk), length, None, start), fresh)
}

pub fn open(job: &Job, spec: &Spec, image: Shared, part: u64) -> Result<Volume, Fail> {
    let format = image.info().format;
    let dev: Arc<dyn Dev> = super::make::Source::image(image).dev_of();
    let no_part = || Fail::protocol("The image has no such partition.");
    let (reader, name) = if format == "iso" {
        (Reader::Disc(dev.clone()), "iso9660")
    } else {
        let (_, start, length, ..) = partitions(&*dev).into_iter().find(|p| u64::from(p.0) == part).ok_or_else(no_part)?;
        let f = filesystem::open(Arc::new(Window::new(dev.clone(), start, length)))?;
        let name = f.kind().name();
        (Reader::Fs(f), name)
    };
    let meta = fs::metadata(&spec.path)?;
    volume(job, reader, name, (spec.path.clone(), meta.len(), meta.modified().ok(), part), false)
}

/// A text of a row, short enough for one line of the protocol.
pub(crate) fn short(s: &str) -> String {
    if s.len() <= 4000 { s.to_string() } else { s.chars().take(1000).collect() }
}

pub fn list(job: &Job, v: &Volume, folder: &str, from: u64, count: u64) -> Result<Value, Fail> {
    let folder = absolute(folder);
    let list = v.tree.folders.get(&folder).ok_or_else(|| Fail::new("gone", "The image has no such folder."))?;
    for &i in list.iter().skip(from.min(list.len() as u64) as usize).take(count.min(1000) as usize) {
        job.alive()?;
        let e = &v.tree.entries[i];
        job.row(json!({"name": short(name_of(&e.path)), "kind": kind_of(e), "size": e.size, "time": e.modified.map(|t| t.saturating_mul(1000)), "attributes": e.attributes, "file": e.id}));
    }
    let mut done = json!({"total": list.len(), "fs": v.fs});
    if let Some(note) = v.tree.note {
        done["note"] = json!(note);
    }
    Ok(done)
}

/// The bytes of one row of `read`, so its line stays below 60,000 bytes as base64.
const PIECE: usize = 43_008;
/// The most bytes of one `read`. The client asks again for the next part.
const READ_MOST: u64 = 16 << 20;

fn kind_of(e: &Entry) -> &'static str {
    if e.folder { "folder" } else if e.link { "link" } else if e.other { "other" } else { "file" }
}

/// The content of a file from `offset`, as rows with base64, and the facts of the entry. `length` 0 gives only the facts, also of a folder.
pub fn read(job: &Job, v: &Volume, path: &str, offset: u64, length: u64) -> Result<Value, Fail> {
    if length > READ_MOST {
        return Err(Fail::protocol("length is too large."));
    }
    let path = absolute(path);
    let gone = || Fail::new("gone", "The drive has no such file.");
    let root = Entry { path: "/".into(), folder: true, ..Default::default() };
    let e = match v.tree.find(&path) {
        Some(i) => &v.tree.entries[i],
        None if path == "/" => &root,
        None => return Err(gone()),
    };
    if length > 0 && kind_of(e) != "file" {
        return Err(Fail::unsupported("Only a file has content."));
    }
    let end = offset.saturating_add(length).min(e.size);
    let mut buf = vec![0; PIECE];
    let mut at = offset;
    while at < end {
        job.alive()?;
        let want = (end - at).min(PIECE as u64) as usize;
        let mut n = 0;
        while n < want {
            match v.reader.read(e, at + n as u64, &mut buf[n..want])? {
                0 => return Err(Fail::new("damaged", "The file is shorter than its size.")),
                k => n += k,
            }
        }
        job.row(json!({"offset": at, "data": crate::recover::base64(&buf[..n])}));
        at += n as u64;
    }
    Ok(json!({"kind": kind_of(e), "size": e.size, "time": e.modified.map(|t| t.saturating_mul(1000)), "attributes": e.attributes}))
}

/// A name that the target folder can take: no `..`, no separator, no drive, no stream and no reserved name.
pub fn safe_name(name: &str) -> bool {
    if name.is_empty() || name == "." || name == ".." || name.len() > 255 || name.ends_with(['.', ' ']) {
        return false;
    }
    if name.chars().any(|c| c < ' ' || "/\\:*?\"<>|".contains(c)) {
        return false;
    }
    let stem = name.split('.').next().unwrap_or("").trim_end_matches(' ').to_ascii_uppercase();
    let numbered = |p: &str| stem.strip_prefix(p).is_some_and(|n| matches!(n, "0" | "1" | "2" | "3" | "4" | "5" | "6" | "7" | "8" | "9" | "¹" | "²" | "³"));
    !(matches!(stem.as_str(), "CON" | "PRN" | "AUX" | "NUL" | "CONIN$" | "CONOUT$" | "CLOCK$") || numbered("COM") || numbered("LPT"))
}

fn numbered(name: &str, n: u32) -> String {
    match name.rsplit_once('.') {
        Some((s, e)) if !s.is_empty() => format!("{s} ({n}).{e}"),
        _ => format!("{name} ({n})"),
    }
}

struct Extract<'a> {
    job: &'a Job,
    v: &'a Volume,
    keep_both: bool,
    fat32: bool,
    files: u64,
    folders: u64,
    bytes: u64,
    failed: u64,
    skipped: u64,
    total: u64,
    temp: u64,
}

/// A part file that goes away when it is not renamed.
struct Temp(PathBuf);
impl Drop for Temp {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.0);
    }
}

impl Extract<'_> {
    fn skip(&mut self, path: &str, code: &str, text: &str) {
        self.skipped += 1;
        self.job.row(json!({"path": short(path), "code": code, "text": text}));
    }
    fn fail(&mut self, path: &str, e: Fail) {
        self.failed += 1;
        self.job.row(json!({"path": short(path), "code": e.code, "text": e.text}));
    }

    /// Copies one entry into `folder`. `folder` is a real folder below the target.
    fn entry(&mut self, i: usize, folder: &Path, depth: usize) -> Result<(), Fail> {
        self.job.alive()?;
        let v = self.v;
        let e = &v.tree.entries[i];
        let name = name_of(&e.path);
        if !safe_name(name) {
            self.skip(&e.path, "name", "This name isn't permitted.");
            return Ok(());
        }
        if e.link || e.other {
            self.skip(&e.path, "link", "Links and special files aren't copied.");
            return Ok(());
        }
        if e.folder {
            if depth > 256 {
                self.skip(&e.path, "name", "The folders are too deep.");
                return Ok(());
            }
            let Some(made) = self.folder(&e.path, folder, name)? else { return Ok(()) };
            for &c in v.tree.folders.get(&e.path).into_iter().flatten() {
                self.entry(c, &made, depth + 1)?;
            }
            return Ok(());
        }
        if self.fat32 && e.size > u64::from(u32::MAX) {
            self.fail(&e.path, Fail::new("too_large", "The target is FAT32, which can't hold a file of 4 GB or more."));
            return Ok(());
        }
        match self.file(e, folder, name) {
            Ok(()) => Ok(()),
            Err(x) if x.code == "stopped" || x.code == "no_space" => Err(x),
            Err(x) => {
                self.fail(&e.path, x);
                Ok(())
            }
        }
    }

    /// The folder `name` in `parent`. A link with that name is never used.
    fn folder(&mut self, path: &str, parent: &Path, name: &str) -> Result<Option<PathBuf>, Fail> {
        for n in 1..1000 {
            let to = parent.join(if n == 1 { name.to_string() } else { numbered(name, n) });
            match fs::create_dir(&to) {
                Ok(()) => {
                    self.folders += 1;
                    return Ok(Some(to));
                }
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => {
                    if to.symlink_metadata().is_ok_and(|m| m.is_dir() && !m.is_symlink()) {
                        return Ok(Some(to));
                    }
                    if !self.keep_both {
                        self.skip(path, "exists", "A file or link with this name is there already.");
                        return Ok(None);
                    }
                }
                Err(e) => {
                    self.fail(path, e.into());
                    return Ok(None);
                }
            }
        }
        self.skip(path, "exists", "Too many files have this name.");
        Ok(None)
    }

    fn file(&mut self, e: &Entry, folder: &Path, name: &str) -> Result<(), Fail> {
        if !self.keep_both && folder.join(name).symlink_metadata().is_ok() {
            self.skip(&e.path, "exists", "A file with this name is there already.");
            return Ok(());
        }
        let (mut out, temp) = loop {
            self.temp += 1;
            let p = folder.join(format!(".cq-{}-{}.part", std::process::id(), self.temp));
            match OpenOptions::new().write(true).create_new(true).open(&p) {
                Ok(f) => break (f, Temp(p)),
                Err(x) if x.kind() == io::ErrorKind::AlreadyExists && self.temp < 1 << 20 => {}
                Err(x) => return Err(x.into()),
            }
        };
        self.content(e, &mut out)?;
        if let Some(t) = e.modified.and_then(|t| u64::try_from(t).ok()) {
            let _ = std::time::UNIX_EPOCH.checked_add(std::time::Duration::from_secs(t)).map(|t| out.set_modified(t));
        }
        drop(out);
        for n in 1..1000 {
            let to = folder.join(if n == 1 { name.to_string() } else { numbered(name, n) });
            match rename_new(&temp.0, &to) {
                Ok(()) => {
                    self.files += 1;
                    return Ok(());
                }
                Err(x) if x.kind() == io::ErrorKind::AlreadyExists && self.keep_both => {}
                Err(x) if x.kind() == io::ErrorKind::AlreadyExists => break,
                Err(x) => return Err(x.into()),
            }
        }
        self.skip(&e.path, "exists", "A file with this name is there already.");
        Ok(())
    }

    fn content(&mut self, e: &Entry, out: &mut File) -> Result<(), Fail> {
        let mut buf = vec![0; 1 << 20];
        let mut at = 0;
        let mut holes = false;
        while at < e.size {
            self.job.alive()?;
            let want = (e.size - at).min(buf.len() as u64) as usize;
            let n = self.v.reader.read(e, at, &mut buf[..want])?;
            if n == 0 {
                return Err(Fail::new("damaged", "The file is shorter than its size."));
            }
            // zeros become a hole where the file system permits it
            if is_zero(&buf[..n]) {
                out.seek(SeekFrom::Current(n as i64))?;
                holes = true;
            } else {
                out.write_all(&buf[..n])?;
            }
            at += n as u64;
            self.bytes += n as u64;
            self.job.progress("write", self.bytes, self.total, 0);
        }
        if holes {
            out.set_len(e.size)?;
        }
        Ok(())
    }
}

pub fn extract(job: &Job, v: &Volume, items: &[String], folder: &Path, keep_both: bool) -> Result<Value, Fail> {
    if !folder.symlink_metadata().is_ok_and(|m| m.is_dir() || m.is_symlink()) || !folder.is_dir() {
        return Err(Fail::protocol("The target folder isn't there."));
    }
    let mut roots = Vec::new();
    let mut missing = Vec::new();
    for item in items {
        let path = absolute(item);
        match v.tree.find(&path) {
            Some(i) if path != "/" => roots.push(i),
            _ if path == "/" => roots.extend(v.tree.folders.get("/").into_iter().flatten()),
            _ => missing.push(path),
        }
    }
    // the space comes first
    let mut total = 0u64;
    let mut queue = roots.clone();
    let mut steps = 0u64;
    while let Some(i) = queue.pop() {
        let e = &v.tree.entries[i];
        if e.folder {
            queue.extend(v.tree.folders.get(&e.path).into_iter().flatten());
        } else if !e.link && !e.other {
            total = total.saturating_add(e.size);
        }
        steps += 1;
        if steps > 1 << 24 {
            return Err(Fail::new("too_large", "The request has too many files."));
        }
    }
    let (free, fat32) = space(folder)?;
    if total > free {
        return Err(Fail::new("no_space", "There isn't enough free space for these files."));
    }
    let mut x = Extract { job, v, keep_both, fat32, files: 0, folders: 0, bytes: 0, failed: 0, skipped: 0, total, temp: 0 };
    for path in missing {
        x.fail(&path, Fail::new("gone", "The image has no such item."));
    }
    for i in roots {
        x.entry(i, folder, 0)?;
    }
    Ok(json!({"files": x.files, "folders": x.folders, "bytes": x.bytes, "failed": x.failed, "skipped": x.skipped}))
}
