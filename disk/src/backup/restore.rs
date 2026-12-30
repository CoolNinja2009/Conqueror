//! `backup_restore`: files of a version come back, to another folder or to their old place.
//!
//! The store is not trusted: a name of it can't leave its folder, nothing writes through a link, and the hash of each file decides if it
//! gets its name. A file goes to a part file first, so a stop, a crash or a full drive leaves the old file as it was.
use std::collections::HashSet;
use std::ffi::OsString;
use std::fs::{self, File};
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::Mutex;
use std::time::Instant;

use serde_json::{json, Value};

use super::add::hold;
use super::browse::reader;
use super::format::{damaged, name_bytes, name_of, shown};
use super::store::{Reader, Version};
use super::tree::{at_path, path_of, path_text, put_path, unhex, Item, Listing, What};
#[cfg(windows)]
use super::tree::Extra;
use super::Pace;
use crate::copy::meter::Meter;
use crate::copy::plan::{chain, id_of};
use crate::copy::util::*;
use crate::copy::{Copier, Ticket};
use crate::dev::Aligned;
use crate::image::{hex, random};
use crate::job::{Fail, Job};
use crate::sys::copy::{self as sys, Info, Kind, Volume};

const ROWS: u64 = 1000;
const BATCH: usize = 256;
const THREADS: usize = 4;
/// The same for a batch of small files: most of the time they wait for the drive.
const MANY: usize = 8;
/// Files below this size share one flush of the drive (`Restore::flush`).
const SMALL: u64 = 1 << 20;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Conflict {
    Skip,
    Replace,
    Newer,
    Different,
    KeepBoth,
}

/// One file or link of a batch.
struct Work {
    item: Item,
    /// The path in the version.
    from: Vec<u8>,
    folder: PathBuf,
    name: OsString,
    n: u64,
}

/// A part file that is complete and checked.
struct Ready {
    part: PathBuf,
    to: PathBuf,
    /// The size and the time of the file that it replaces.
    old: Option<(u64, i64)>,
    lost: Vec<&'static str>,
}

enum Done {
    Ready(Ready),
    /// The file is in its place. The name, when it is not the one of the version.
    Made(Option<PathBuf>, Vec<&'static str>),
    Same,
    Skipped,
}

struct Restore<'a> {
    r: &'a Reader,
    job: &'a Job,
    pace: Pace<'a>,
    conflict: Conflict,
    volume: Volume,
    /// The version comes from this kind of system, so links, attributes and extra data have a meaning here.
    native: bool,
    id: String,
    uncached: AtomicBool,
    record: Mutex<File>,
}

#[derive(Default)]
struct Counts {
    files: u64,
    links: u64,
    folders: u64,
    bytes: u64,
    same: u64,
    skipped: u64,
    renamed: u64,
    failed: u64,
    rows: u64,
}

fn drop_part(p: &Path) {
    sys::writable(p);
    let _ = sys::remove_link(p);
}

fn info_of(i: &Item) -> Info {
    Info { kind: Kind::File, size: i.size, mtime: i.mtime, atime: i.mtime, born: i.born, attrs: i.attrs, id: (0, 0), links: 1, sparse: false, uid: i.uid, gid: i.gid }
}

/// "name.ext" as "name (2).ext", for names that are not Unicode too.
fn other_name(name: &OsString, n: u32) -> OsString {
    let b = name_bytes(name);
    let dot = b.iter().rposition(|c| *c == b'.').filter(|d| *d > 0).unwrap_or(b.len());
    name_of(&[&b[..dot], format!(" ({n})").as_bytes(), &b[dot..]].concat()).unwrap_or_else(|| name.clone())
}

/// The path of the extra data `x` of the file `p`. None: the name is not one of a stream, or this system can't have it.
#[cfg(windows)]
fn extra_path(p: &Path, x: &Extra) -> Option<PathBuf> {
    let name = std::str::from_utf8(&x.name).ok()?;
    let inner = name.strip_prefix(':')?.strip_suffix(":$DATA")?;
    // a stream name with a separator would be the path of another file
    let bad = |c: char| matches!(c, ':' | '/' | '\\' | '\0');
    (!inner.is_empty() && !inner.contains(bad)).then(|| sys::stream_path(p, std::ffi::OsStr::new(name)))
}

impl Restore<'_> {
    fn part(&self, w: &Work) -> PathBuf {
        w.folder.join(format!(".cq-r{}-{}.part", self.id, w.n))
    }

    /// Writes the bytes of the item to its part file, and compares them on the drive.
    fn write(&self, w: &Work, part: &Path) -> Result<(), Fail> {
        let write = |e: io::Error| fail_of(&e, "write");
        let hooks = &self.r.store.hooks;
        let ids = self.r.ids(&w.item.data)?;
        for last in [false, true] {
            let _ = sys::remove_link(part);
            let file = sys::open_part(part, true).map_err(write)?;
            #[cfg(windows)]
            let sparse = self.native && w.item.attrs & sys::SPARSE != 0 && self.volume.sparse && sys::set_sparse(&file).is_ok();
            #[cfg(unix)]
            let sparse = false;
            let mut out = &file;
            let (mut hash, mut at) = (blake3::Hasher::new(), 0u64);
            for id in &ids {
                let data = self.r.get(id)?;
                if let Some(e) = hooks.write.as_ref().and_then(|h| h(part, at)) {
                    return Err(write(e));
                }
                hash.update(&data);
                if sparse {
                    for piece in data.chunks(64 << 10) {
                        if piece.iter().any(|b| *b != 0) {
                            out.write_all(piece).map_err(write)?;
                        } else {
                            io::Seek::seek_relative(&mut out, piece.len() as i64).map_err(write)?;
                        }
                    }
                } else {
                    out.write_all(&data).map_err(write)?;
                }
                at += data.len() as u64;
                self.pace.tick(if last { 0 } else { data.len() as u64 }, "write")?;
            }
            if at != w.item.size || *hash.finalize().as_bytes() != w.item.hash {
                return Err(damaged("the bytes of this file are not those of the version"));
            }
            file.set_len(at).map_err(write)?;
            // the read past the cache brings the bytes to the drive, and one flush for all small files of the batch comes before the renames
            let later = cfg!(windows) && w.item.size < SMALL && self.uncached.load(Ordering::Relaxed);
            if !later {
                file.sync_all().map_err(write)?;
            }
            drop(file);
            if let Some(h) = &hooks.written {
                h(part);
            }
            let hash = self.on_disk(part)?;
            if later && !self.uncached.load(Ordering::Relaxed) {
                File::options().write(true).open(part).and_then(|f| f.sync_all()).map_err(write)?;
            }
            if hash == w.item.hash {
                return Ok(());
            }
            if last {
                return Err(fail("different"));
            }
        }
        Err(fail("io"))
    }
    /// The hash of a file from the drive, not from the cache.
    fn on_disk(&self, p: &Path) -> Result<[u8; 32], Fail> {
        let read = |e: io::Error| fail_of(&e, "read");
        let (mut f, uncached) = sys::open_uncached(p).map_err(read)?;
        self.uncached.fetch_and(uncached, Ordering::Relaxed);
        let mut buf = Aligned::new(1 << 20);
        let mut hash = blake3::Hasher::new();
        loop {
            match f.read(&mut buf) {
                Ok(0) => return Ok(*hash.finalize().as_bytes()),
                Ok(n) => {
                    hash.update(&buf[..n]);
                    self.pace.tick(0, "check")?;
                }
                Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
                Err(e) => return Err(read(e)),
            }
        }
    }

    /// Gives a new file or folder its extra data, times and attributes. The warnings.
    fn dress(&self, i: &Item, p: &Path) -> Result<Vec<&'static str>, Fail> {
        let mut lost = Vec::new();
        const EXTRA: &str = "The target can't keep all the extra data of this item.";
        for x in &i.extras {
            if !self.native || !self.volume.streams {
                lost.push(EXTRA);
                break;
            }
            let write = |e: io::Error| fail_of(&e, "write");
            #[cfg(windows)]
            {
                let Some(to) = extra_path(p, x) else {
                    lost.push(EXTRA);
                    continue;
                };
                let mut f = File::create(&to).map_err(write)?;
                let mut hash = blake3::Hasher::new();
                for id in self.r.ids(&x.data)? {
                    let b = self.r.get(&id)?;
                    hash.update(&b);
                    f.write_all(&b).map_err(write)?;
                }
                f.sync_all().map_err(write)?;
                drop(f);
                if self.on_disk(&to)? != *hash.finalize().as_bytes() {
                    return Err(fail("different"));
                }
            }
            #[cfg(unix)]
            {
                let name = std::ffi::OsStr::from_bytes(&x.name);
                let ok = x.name.starts_with(b"user.") && x.size <= 64 << 10;
                match if ok { sys::write_extra(p, name, &self.r.bytes(&x.data)?) } else { Err(io::Error::from_raw_os_error(libc::ENOTSUP)) } {
                    Ok(()) => {}
                    Err(e) if matches!(e.raw_os_error(), Some(libc::ENOTSUP | libc::EPERM)) => lost.push(EXTRA),
                    Err(e) => return Err(write(e)),
                }
            }
        }
        #[cfg(unix)]
        if i.what != What::Link {
            let mode = if self.native { i.attrs } else if i.what == What::Folder { 0o755 } else { 0o644 };
            if sys::set_mode(p, mode, false).is_err() {
                lost.push("The mode of this item stayed as it is.");
            }
        }
        if sys::set_times(p, &info_of(i)).is_err() {
            lost.push("The times of this item stayed as they are.");
        }
        #[cfg(windows)]
        if self.native && i.what != What::Link && sys::set_attrs(p, i.attrs).is_err() {
            lost.push("The attributes of this item stayed as they are.");
        }
        Ok(lost)
    }

    fn same_file(&self, i: &Item, t: &Info) -> bool {
        t.kind == Kind::File && i.what == What::File && t.size == i.size && t.mtime.abs_diff(i.mtime) < self.volume.step.max(1) as u64
    }
    fn same_link(&self, i: &Item, p: &Path) -> bool {
        i.what == What::Link && self.native && sys::read_link(p).is_ok_and(|d| d == i.link)
    }

    /// The first name that nothing has. None: a file with this size and time has one of the names, from an earlier restore.
    fn free_name(&self, w: &Work) -> Result<Option<PathBuf>, Fail> {
        for k in 2..10_000 {
            let p = w.folder.join(other_name(&w.name, k));
            match sys::stat(&p) {
                Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(Some(p)),
                Err(e) => return Err(fail_of(&e, "write")),
                Ok(t) if self.same_file(&w.item, &t) || self.same_link(&w.item, &p) => return Ok(None),
                Ok(_) => {}
            }
        }
        Err(fail("taken"))
    }

    /// Finds the place of the item and writes its part file.
    fn put(&self, w: &Work) -> Result<Done, Fail> {
        let i = &w.item;
        let mut to = w.folder.join(&w.name);
        let mut old: Option<(u64, i64)> = None;
        match sys::stat(&to) {
            Err(e) if e.kind() == io::ErrorKind::NotFound => {}
            Err(e) => return Err(fail_of(&e, "write")),
            Ok(t) => {
                // the short name of another file: this file is not in the way, but its name is
                let alias = !sys::named(&to);
                let same = !alias && (self.same_file(i, &t) || self.same_link(i, &to));
                if same && self.conflict != Conflict::Replace {
                    return Ok(Done::Same);
                }
                let replaces = match self.conflict {
                    _ if alias => false,
                    Conflict::KeepBoth => false,
                    Conflict::Skip => return Ok(Done::Skipped),
                    // only a file gives way to a file
                    _ if t.kind != Kind::File || i.what != What::File => {
                        return if same { Ok(Done::Same) } else { Err(fail("taken")) };
                    }
                    Conflict::Newer if i.mtime.saturating_sub(t.mtime) < self.volume.step.max(1) => return Ok(Done::Skipped),
                    _ => true,
                };
                if replaces {
                    old = Some((t.size, t.mtime));
                } else {
                    match self.free_name(w)? {
                        Some(p) => to = p,
                        None => return Ok(Done::Same),
                    }
                }
            }
        }
        if i.what == What::File && i.size > self.volume.most {
            return Err(fail("too_large"));
        }
        let part = self.part(w);
        let made = if i.what == What::Link { self.link(i, &part) } else { self.write(w, &part) };
        match made.and_then(|()| self.dress(i, &part)) {
            Ok(lost) => Ok(Done::Ready(Ready { part, to, old, lost })),
            Err(f) => {
                drop_part(&part);
                Err(f)
            }
        }
    }

    /// Gives the part file its name.
    fn end(&self, w: &Work, r: Ready) -> Result<Done, Fail> {
        let Ready { part, mut to, old, lost } = r;
        let mut go = || -> Result<bool, Fail> {
            let mut attrs = None;
            if let Some(old) = old {
                match sys::stat(&to) {
                    Ok(t) if t.kind == Kind::File && (t.size, t.mtime) == old => attrs = sys::writable(&to),
                    Err(e) if e.kind() == io::ErrorKind::NotFound => {}
                    Ok(_) => return Err(fail("changed")),
                    Err(e) => return Err(fail_of(&e, "write")),
                }
            }
            let mut renamed = sys::rename_soon(&part, &to, old.is_some());
            // another item of this restore, or another program, took the name
            for _ in 0..100 {
                if old.is_some() || self.conflict != Conflict::KeepBoth || !renamed.as_ref().is_err_and(|_| sys::stat(&to).is_ok()) {
                    break;
                }
                match self.free_name(w)? {
                    Some(p) => to = p,
                    None => {
                        drop_part(&part);
                        return Ok(false);
                    }
                }
                renamed = sys::rename_soon(&part, &to, false);
            }
            #[cfg(windows)]
            if let (Err(_), Some(a)) = (&renamed, attrs) {
                let _ = sys::set_attrs(&to, a);
            }
            let _ = attrs;
            renamed.map_err(|e| fail_of(&e, "write"))?;
            Ok(true)
        };
        match go() {
            Ok(false) => Ok(Done::Same),
            Ok(true) => Ok(Done::Made(Some(to).filter(|t| t.file_name() != Some(&w.name)), lost)),
            Err(f) => {
                drop_part(&part);
                Err(f)
            }
        }
    }

    /// The drive writes all that it has in its own memory. NTFS and the drive do this for the whole volume, so one file is enough.
    fn sync_drive(&self, folder: &Path) -> io::Result<()> {
        let p = folder.join(format!(".cq-r{}-sync.part", self.id));
        let r = File::create(&p).and_then(|mut f| {
            f.write_all(b"1")?;
            f.sync_all()
        });
        let _ = fs::remove_file(&p);
        r
    }

    fn link(&self, i: &Item, part: &Path) -> Result<(), Fail> {
        if !self.native {
            return Err(Fail::unsupported("A link of another system can't work here."));
        }
        // only the two kinds of links that a backup reads: other data could be an order for a driver
        #[cfg(windows)]
        if !matches!(i.link.get(1..5), Some([0x0C | 0x03, 0, 0, 0xA0])) {
            return Err(damaged("this is not the data of a link"));
        }
        let _ = sys::remove_link(part);
        sys::make_link(part, &i.link).map_err(|e| fail_of(&e, "write"))
    }

    // ---- folders

    /// Notes a folder that gets part files, so the next start can remove what a crash left.
    fn note(&self, folder: &Path) -> Result<(), Fail> {
        writeln!(hold(&self.record), "{}", hex(&name_bytes(folder.as_os_str()))).map_err(|e| fail_of(&e, "write"))
    }

    /// The folder for the content of a folder of the version. True: it is new.
    fn folder(&self, up: &Path, name: &OsString) -> Result<(PathBuf, bool), Fail> {
        let mut to = up.join(name);
        for k in 2..10_000 {
            match sys::stat(&to) {
                Ok(t) if t.kind == Kind::Folder && sys::named(&to) => return Ok((to, false)),
                Err(e) if e.kind() == io::ErrorKind::NotFound => match fs::create_dir(&to) {
                    Ok(()) => return Ok((to, true)),
                    Err(e) => return Err(fail_of(&e, "write")),
                },
                Err(e) => return Err(fail_of(&e, "write")),
                // a file, a link, or the short name of another folder
                Ok(t) if self.conflict == Conflict::KeepBoth || t.kind == Kind::Folder => to = up.join(other_name(name, k)),
                Ok(_) => return Err(fail("taken")),
            }
        }
        Err(fail("taken"))
    }

    fn report(&self, c: &mut Counts, level: &str, from: &[u8], to: Option<&Path>, code: &str, text: &str) {
        c.rows += 1;
        if c.rows > ROWS {
            return;
        }
        let mut row = json!({"level": level, "code": code, "text": text, "to": to.map(sys::show)});
        put_path(&mut row, "path", from);
        self.job.row(clip(row));
    }

    /// Does the work of a batch with some threads.
    fn flush(&self, batch: &mut Vec<Work>, ends: &mut Vec<(PathBuf, Item, Vec<u8>)>, c: &mut Counts) -> Result<(), Fail> {
        let next = AtomicUsize::new(0);
        let results: Vec<Mutex<Option<Result<Done, Fail>>>> = batch.iter().map(|_| Mutex::new(None)).collect();
        let small = batch.iter().map(|w| w.item.size).sum::<u64>() < (BATCH as u64) << 20;
        std::thread::scope(|s| {
            for _ in 0..if small { MANY } else { THREADS }.min(batch.len()) {
                s.spawn(|| {
                    loop {
                        let k = next.fetch_add(1, Ordering::Relaxed);
                        let (Some(w), Some(result)) = (batch.get(k), results.get(k)) else { return };
                        if self.pace.tick(0, "write").is_err() {
                            return;
                        }
                        hold(&self.pace.meter).file = shown(&w.from);
                        let done = self.put(w);
                        *hold(result) = Some(done);
                    }
                });
            }
        });
        let results: Vec<_> = results.into_iter().map(|r| r.into_inner().unwrap_or_else(|e| e.into_inner()).unwrap_or_else(|| Err(fail("io")))).collect();
        let ready = |r: &Result<Done, Fail>| matches!(r, Ok(Done::Ready(_)));
        if let Err(f) = self.job.alive() {
            results.iter().for_each(|r| if let Ok(Done::Ready(r)) = r { drop_part(&r.part) });
            return Err(f);
        }
        let folder = results.iter().position(ready).filter(|_| cfg!(windows)).map(|k| batch[k].folder.clone());
        let sync = || folder.as_ref().map_or(Ok(()), |f| self.sync_drive(f)).map_err(|e| fail_of(&e, "write"));
        let synced = sync();
        for (w, r) in batch.iter().zip(results) {
            let done = match (r, &synced) {
                (Ok(Done::Ready(r)), Ok(())) => self.end(w, r),
                (Ok(Done::Ready(r)), Err(f)) => {
                    drop_part(&r.part);
                    Err(f.clone())
                }
                (r, _) => r,
            };
            hold(&self.pace.meter).files += 1;
            match done {
                Ok(Done::Same) => {
                    self.pace.pass(w.item.size);
                    c.same += 1;
                }
                Ok(Done::Skipped) => {
                    self.pace.pass(w.item.size);
                    c.skipped += 1;
                }
                Ok(Done::Ready(_)) => {}
                Ok(Done::Made(to, lost)) => {
                    if w.item.what == What::Link {
                        c.links += 1;
                    } else {
                        c.files += 1;
                        c.bytes += w.item.size;
                    }
                    if let Some(to) = &to {
                        c.renamed += 1;
                        self.report(c, "info", &w.from, Some(to), "renamed", "Another file has this name, so this file got a new one.");
                    }
                    for text in lost {
                        self.report(c, "warning", &w.from, to.as_deref(), "extra", text);
                    }
                }
                Err(f) => {
                    c.failed += 1;
                    self.report(c, "error", &w.from, None, f.code, &f.text);
                }
            }
        }
        batch.clear();
        // now the names are safe on the drive too
        if synced.is_ok() {
            sync()?;
        }
        // all files of these folders are there now, so the times of the folders can come
        for (path, item, from) in ends.drain(..) {
            match self.dress(&item, &path) {
                Ok(lost) => lost.into_iter().for_each(|t| self.report(c, "warning", &from, Some(&path), "extra", t)),
                Err(f) if f.code == "stopped" => return Err(f),
                Err(f) => self.report(c, "warning", &from, Some(&path), f.code, &f.text),
            }
            sys::sync_folder(&path);
        }
        Ok(())
    }
}

/// A folder in work.
struct Frame {
    list: Listing,
    to: PathBuf,
    from: Vec<Vec<u8>>,
    /// The names that this restore gave here. Two names of the version can be one name of the target.
    taken: HashSet<String>,
    /// The folder is new: it gets the times and attributes of the version.
    new: Option<Item>,
}

/// The name of an item in the target. A second item with the same name for the target gets a number.
fn claim(taken: &mut HashSet<String>, name: &[u8], v: &Volume) -> Result<OsString, Fail> {
    let os = name_of(name).filter(|n| name_ok(&n.to_string_lossy(), v)).ok_or_else(|| fail("name"))?;
    let key = |n: &OsString| folded_exact(&hex_or_text(n), v.folds);
    if taken.insert(key(&os)) {
        return Ok(os);
    }
    (2..10_000).map(|k| other_name(&os, k)).find(|n| taken.insert(key(n))).ok_or_else(|| fail("name"))
}
fn hex_or_text(n: &OsString) -> String {
    n.to_str().map_or_else(|| format!("\0{}", hex(&name_bytes(n))), str::to_string)
}

/// The last name of the path of a source, for its folder in another place.
fn source_name(path: &[u8], windows: bool) -> Vec<u8> {
    let sep = |c: &u8| *c == b'/' || (windows && *c == b'\\');
    let last = path.split(sep).rfind(|n| !n.is_empty()).unwrap_or_default();
    match last {
        [d, b':'] if windows => format!("Drive {}", char::from(*d).to_ascii_uppercase()).into_bytes(),
        [] => b"Drive".to_vec(),
        n => n.to_vec(),
    }
}

/// The folder of an item at its old place. The source itself can come from anywhere the user had it; below it, each folder must be real.
fn old_place(v: &Version, path: &[Vec<u8>]) -> Result<(PathBuf, Option<Vec<u8>>), Fail> {
    if v.windows() != cfg!(windows) {
        return Err(Fail::unsupported("The files come from another system. Select a folder for them."));
    }
    let (source, below) = path.split_first().ok_or_else(|| fail("name"))?;
    let source = std::str::from_utf8(source).ok().and_then(sys::long).ok_or_else(|| fail("name"))?;
    let make = |p: &Path| -> Result<(), Fail> {
        fs::create_dir_all(p).map_err(|e| fail_of(&e, "write"))?;
        if fs::metadata(p).is_ok_and(|m| m.is_dir()) { Ok(()) } else { Err(fail("taken")) }
    };
    let Some((name, between)) = below.split_last() else {
        return match (source.parent(), source.file_name()) {
            (Some(up), Some(n)) => {
                make(up)?;
                Ok((up.to_path_buf(), Some(name_bytes(n))))
            }
            // the root of a drive
            _ => Ok((source, None)),
        };
    };
    if sys::stat(&source).is_ok_and(|i| i.kind != Kind::Folder) {
        return Err(Fail::new("changed", "The source is a link or a file now. Select another folder."));
    }
    make(&source)?;
    let mut at = source;
    for n in between {
        let n = name_of(n).filter(|n| name_safe(&n.to_string_lossy())).ok_or_else(|| fail("name"))?;
        at.push(n);
        folder_at(&at, true)?;
    }
    Ok((at, Some(name.clone())))
}

pub fn run(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["store", "store_id", "password", "version", "paths", "to", "conflict", "limit"])?;
    let started = Instant::now();
    let conflict = match job.args.get("conflict").filter(|v| !v.is_null()).map_or(Ok("keep_both"), |_| job.text("conflict"))? {
        "skip" => Conflict::Skip,
        "replace" => Conflict::Replace,
        "newer" => Conflict::Newer,
        "different" => Conflict::Different,
        "keep_both" => Conflict::KeepBoth,
        _ => return Err(Fail::protocol("conflict is not valid.")),
    };
    let to = match job.args.get("to") {
        None | Some(Value::Null) => None,
        Some(_) => Some(sys::long(job.text("to")?).ok_or_else(|| Fail::protocol("The target is not valid."))?),
    };
    let r = reader(copier, job)?;
    let v = r.store.version(job.text("version")?)?;

    // what the user wants
    let mut wanted: Vec<(Item, Vec<Vec<u8>>)> = Vec::new();
    let mut missing = Vec::new();
    match job.args.get("paths") {
        None | Some(Value::Null) => {
            let mut list = Listing::open(&r, &v.root)?;
            while let Some(i) = list.next(&r)? {
                let path = vec![i.name.clone()];
                wanted.push((i, path));
            }
        }
        Some(Value::Array(a)) if !a.is_empty() => {
            for p in a {
                job.alive()?;
                let p = path_of(p)?;
                match at_path(&r, &v.root, v.windows(), &p) {
                    Ok(Some(x)) => wanted.push(x),
                    Ok(None) => missing.push((p, Fail::new("gone", "This is not in the version."))),
                    Err(f) if f.code == "damaged" => missing.push((p, f)),
                    Err(f) => return Err(f),
                }
            }
        }
        _ => return Err(Fail::protocol("paths is not valid.")),
    }
    wanted.sort_by(|a, b| a.1.cmp(&b.1));
    wanted.dedup_by(|b, a| b.1.starts_with(&a.1));

    let base = match &to {
        Some(t) => t.clone(),
        None => {
            // the drive of one source can be away: the others still come back, and `all` tells what fails
            let mut places = wanted.iter().map(|w| old_place(&v, &w.1[..1]));
            match places.next() {
                Some(Err(f)) => places.find_map(Result::ok).ok_or(f)?.0,
                Some(Ok(p)) => p.0,
                None => r.store.dir.clone(),
            }
        }
    };
    let store_id = id_of(&r.store.dir);
    let in_store = |p: &Path| store_id.is_some_and(|id| sys::known_id(id) && chain(p).contains(&id));
    let inside = || Fail::new("inside", "The target is inside the folder of the backup.");
    if to.is_some() {
        if in_store(&base) {
            return Err(inside());
        }
        fs::create_dir_all(&base).map_err(|e| fail_of(&e, "write"))?;
    }
    let mut volume = match (&to, wanted.is_empty()) {
        (None, true) => Volume::default(),
        _ => sys::volume(&base).map_err(|e| fail_of(&e, "read"))?,
    };
    if let Some(h) = &copier.hooks.volume {
        h(&base, &mut volume);
    }
    let place = Ticket::new(copier, &format!("restore {}", job.id))?;
    let mut meter = Meter::new(job, job.num("limit", 0)?);
    meter.phase = "waiting";
    meter.total = wanted.iter().map(|w| w.0.size).sum();
    let mut disks = vec![volume.disk.clone(), sys::volume(&r.store.dir).map(|v| v.disk).unwrap_or_default()];
    disks.dedup();
    if !place.wait(disks, job, &mut meter) {
        return Err(Fail::stopped());
    }

    let mut id = [0; 6];
    random(&mut id)?;
    let id = hex(&id);
    let record_path = copier.dir.join(format!("restore-{id}.txt"));
    let record = File::create_new(&record_path).map_err(|e| fail_of(&e, "write"))?;
    let mut x = Restore { r: &r, job, pace: Pace { meter: Mutex::new(meter) }, conflict, volume, native: v.windows() == cfg!(windows), id, uncached: AtomicBool::new(true), record: Mutex::new(record) };
    let mut c = Counts::default();
    for (p, f) in missing {
        c.failed += 1;
        x.report(&mut c, "error", &p, None, f.code, &f.text);
    }
    let result = all(&mut x, &v, wanted, to.as_deref(), &in_store, &mut c);
    let _ = fs::remove_file(&record_path);
    result?;
    if c.rows > ROWS {
        job.row(json!({"level": "warning", "code": "more", "path": "", "to": null, "text": format!("{} more items have a message.", c.rows - ROWS), "count": c.rows - ROWS}));
    }
    Ok(json!({"files": c.files, "folders": c.folders, "links": c.links, "bytes": c.bytes, "same": c.same, "skipped": c.skipped, "renamed": c.renamed, "failed": c.failed,
        "checked": x.uncached.load(Ordering::Relaxed), "complete": v.complete(), "seconds": started.elapsed().as_secs_f64()}))
}

fn all(x: &mut Restore, v: &Version, wanted: Vec<(Item, Vec<Vec<u8>>)>, to: Option<&Path>, in_store: &dyn Fn(&Path) -> bool, c: &mut Counts) -> Result<(), Fail> {
    let mut batch: Vec<Work> = Vec::new();
    let mut ends: Vec<(PathBuf, Item, Vec<u8>)> = Vec::new();
    let mut n = 0u64;
    let mut top = HashSet::new();
    let text = |path: &[Vec<u8>]| path_text(path, v.sep());
    for (item, path) in wanted {
        let mut stack: Vec<Frame> = Vec::new();
        let mut taken = HashSet::new();
        // the place of the item itself
        let mut place = || -> Result<(PathBuf, Option<OsString>), Fail> {
            let Some(to) = to else {
                let (folder, name) = old_place(v, &path)?;
                if in_store(&folder) {
                    return Err(Fail::new("inside", "The old place is inside the folder of the backup."));
                }
                // another source can be on another drive, with other rules
                let volume = sys::volume(&folder).map_err(|e| fail_of(&e, "read"))?;
                if volume.mount != x.volume.mount {
                    x.flush(&mut batch, &mut ends, c)?;
                    x.volume = volume;
                }
                let name = name.map(|n| claim(&mut taken, &n, &x.volume)).transpose()?;
                return Ok((folder, name));
            };
            let name = if path.len() == 1 { source_name(&item.name, v.windows()) } else { item.name.clone() };
            Ok((to.to_path_buf(), Some(claim(&mut top, &name, &x.volume)?)))
        };
        let mut next = match place() {
            Ok((folder, name)) => Some((item, path, folder, name)),
            Err(f) if f.code == "stopped" => return Err(f),
            Err(f) => {
                c.failed += item.count.max(1);
                x.report(c, "error", &text(&path), None, f.code, &f.text);
                continue;
            }
        };
        loop {
            // one item to do
            if let Some((item, path, folder, name)) = next.take() {
                x.job.alive()?;
                if item.what == What::Folder {
                    let opened = Listing::open(x.r, &item.data).and_then(|list| {
                        let (to, new) = match &name {
                            Some(name) => x.folder(&folder, name)?,
                            None => (folder.clone(), false),
                        };
                        x.note(&to)?;
                        Ok(Frame { list, to, from: path.clone(), taken: HashSet::new(), new: new.then_some(item.clone()) })
                    });
                    match opened {
                        Ok(f) => {
                            c.folders += u64::from(f.new.is_some());
                            stack.push(f);
                        }
                        Err(f) => {
                            c.failed += item.count.max(1);
                            x.report(c, "error", &text(&path), None, f.code, &f.text);
                        }
                    }
                } else if let Some(name) = name {
                    if stack.is_empty() {
                        x.note(&folder)?;
                    }
                    batch.push(Work { item, from: text(&path), folder, name, n });
                    n += 1;
                    if batch.len() >= BATCH {
                        x.flush(&mut batch, &mut ends, c)?;
                    }
                }
            }
            let Some(f) = stack.last_mut() else { break };
            match f.list.next(x.r) {
                Ok(Some(i)) => {
                    let mut path = f.from.clone();
                    path.push(i.name.clone());
                    match claim(&mut f.taken, &i.name, &x.volume) {
                        Ok(name) => next = Some((i, path, f.to.clone(), Some(name))),
                        Err(e) => {
                            c.failed += i.count.max(1);
                            x.report(c, "error", &text(&path), None, e.code, "This system or drive can't have this name.");
                        }
                    }
                    continue;
                }
                Ok(None) => {}
                Err(e) if e.code == "damaged" => {
                    c.failed += 1;
                    let from = text(&f.from);
                    x.report(c, "error", &from, None, "damaged", "A part of the list of this folder is damaged, so some of its files are missing here.");
                }
                Err(e) => return Err(e),
            }
            let f = stack.pop();
            if let Some((f, new)) = f.and_then(|mut f| f.new.take().map(|n| (f, n))) {
                ends.push((f.to, new, text(&f.from)));
            }
        }
    }
    x.flush(&mut batch, &mut ends, c)
}

/// Removes the part files that a crash of a restore left. A record stays while its drive is away.
pub fn clean_up(dir: &Path) {
    for e in fs::read_dir(dir).into_iter().flatten().flatten() {
        let name = e.file_name().to_string_lossy().into_owned();
        let Some(id) = name.strip_prefix("restore-").and_then(|n| n.strip_suffix(".txt")) else { continue };
        let start = format!(".cq-r{id}-");
        let text = fs::read_to_string(e.path()).unwrap_or_default();
        let mut away = false;
        for folder in text.lines().filter_map(unhex).filter_map(|b| name_of(&b)).map(PathBuf::from) {
            // the folder can be gone with its drive, or alone
            let root = folder.ancestors().last().is_some_and(|r| r.exists());
            away |= !root;
            for f in fs::read_dir(&folder).into_iter().flatten().flatten() {
                let n = f.file_name().to_string_lossy().into_owned();
                if n.starts_with(&start) && n.ends_with(".part") && sys::stat(&f.path()).is_ok_and(|i| i.kind != Kind::Folder) {
                    sys::writable(&f.path());
                    let _ = sys::remove_link(&f.path());
                }
            }
        }
        if !away {
            let _ = fs::remove_file(e.path());
        }
    }
}

#[cfg(unix)]
use std::os::unix::ffi::OsStrExt;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_of_the_store_are_not_trusted() {
        let v = Volume { folds: true, plain_names: true, ..Default::default() };
        for bad in ["", ".", "..", "a/b", "a\0b"] {
            assert_eq!(claim(&mut HashSet::new(), bad.as_bytes(), &v).err().unwrap().code, "name", "{bad:?}");
        }
        for bad in ["a\\b", "a:b", "x ", "x.", "a?"] {
            assert!(claim(&mut HashSet::new(), bad.as_bytes(), &v).is_err(), "{bad:?}");
        }
        let mut taken = HashSet::new();
        let names: Vec<_> = ["A.txt", "a.txt", "a (2).txt", "b"].iter().map(|n| claim(&mut taken, n.as_bytes(), &v).unwrap()).collect();
        assert_eq!(names, ["A.txt", "a (2).txt", "a (2) (2).txt", "b"]);
        assert_eq!(source_name(b"D:\\", true), b"Drive D");
        assert_eq!(source_name(b"D:\\Photos\\", true), b"Photos");
        assert_eq!(source_name(b"/", false), b"Drive");
        assert_eq!(source_name(b"\\\\server\\share", true), b"share");
    }

    #[cfg(windows)]
    #[test]
    fn streams_of_the_store_are_not_trusted() {
        let x = |n: &str| extra_path(Path::new("C:\\t\\a.part"), &Extra { name: n.as_bytes().to_vec(), size: 0, data: Default::default() });
        assert!(x(":note:$DATA").is_some());
        for bad in ["::$DATA", ":a\\..\\..\\b:$DATA", "\\b", ":a", ":a:b:$DATA", ":a/b:$DATA", ":a:$INDEX_ALLOCATION", "", "x:y:$DATA"] {
            assert!(x(bad).is_none(), "{bad}");
        }
    }
}
