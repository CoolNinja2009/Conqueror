//! `backup_run`: a new version of some files and folders.
//!
//! One thread goes through the folders and gives the work in its order. Some threads examine and read the files. This thread puts the
//! results together: it takes them in the order of the first thread, so the lists of the folders are always the same for the same files.
use std::ffi::OsString;
use std::fs::File;
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::Ordering;
use std::sync::mpsc::{channel, sync_channel, Receiver, Sender, SyncSender};
use std::sync::{Arc, Mutex};
use std::time::{Instant, SystemTime};

use serde_json::{json, Map, Value};

use super::add::{hold, Adder};
use super::cdc::{self, DATA, TREE};
use super::format::{kind, name_bytes, shown, Id};
use super::store::{Index, Place, Reader, Store, Version, INDEX_FILES};
use super::tree::{path_text, put_path, Extra, Item, Listing, Refs, What, FRESH};
use super::Pace;
use crate::copy::meter::Meter;
use crate::copy::plan::{chain, id_of};
use crate::copy::request::Request;
use crate::copy::util::*;
use crate::copy::{Copier, Ticket};
use crate::image::{hex, random};
use crate::job::{Fail, Job};
use crate::sys::copy::{self as sys, Info, Kind};

/// The rows of failures in the answer. `backup_problems` has all of them.
const ROWS: u64 = 1000;
/// A file that is larger than this has more than one thread for its blocks.
const LARGE: u64 = 8 << 20;
/// A file with a time that is this near to its read can change again without a new time.
const NEAR: i64 = 3_000_000_000;

pub(super) const SEP: u8 = std::path::MAIN_SEPARATOR as u8;

struct Source {
    /// The path of the request: the name in the version.
    name: Vec<u8>,
    path: PathBuf,
    /// Where the bytes come from: a shadow copy, or the same path.
    read: PathBuf,
}

/// The place of an item.
struct At {
    path: PathBuf,
    /// The path in the version, for the text of a problem.
    shown: Vec<u8>,
    /// The path below the source, for the filters.
    rel: String,
    name: Vec<u8>,
}

/// The work for the threads that read.
struct Task {
    at: At,
    before: Option<Item>,
    stable: bool,
    back: SyncSender<Got>,
}

enum Got {
    Item(Box<Item>, bool),
    /// The filters leave it out.
    Skip,
    Problem(Problem),
}

struct Problem {
    path: Vec<u8>,
    code: &'static str,
    text: String,
    /// The version is complete without it.
    warning: bool,
}
impl Problem {
    fn new(path: &[u8], code: &'static str, text: impl Into<String>) -> Problem {
        Problem { path: path.to_vec(), code, text: text.into(), warning: false }
    }
    fn of(path: &[u8], f: Fail) -> Problem {
        Problem::new(path, f.code, f.text)
    }
}

enum Event {
    Enter(Box<Item>),
    Leave,
    File(Receiver<Got>),
    Problem(Problem),
    /// The walk came to its end. Without it, a thread died.
    End,
}

/// One block of a large file.
struct Piece {
    n: usize,
    data: Vec<u8>,
    back: Sender<(usize, Result<Id, Fail>)>,
}

/// Why the work on a file ends.
enum Halt {
    /// A stop, or the store failed: the run ends.
    All,
    /// This file only.
    File(Fail),
}

struct Shared<'a> {
    job: &'a Job,
    add: &'a Adder,
    reader: &'a Reader,
    index: &'a Index,
    filters: Request,
    full: bool,
    pace: Pace<'a>,
    /// The store in the sources: its path where the bytes come from, and its ID.
    store: (Vec<PathBuf>, Option<(u64, u64)>),
}

impl Shared<'_> {
    /// Counts `n` bytes. An error: a stop, or the store failed.
    fn tick(&self, n: u64) -> Result<(), Halt> {
        if self.add.dead.load(Ordering::Relaxed) {
            return Err(Halt::All);
        }
        self.pace.tick(n, "read").map_err(|_| Halt::All)
    }
}

fn now_ns() -> i64 {
    SystemTime::now().duration_since(SystemTime::UNIX_EPOCH).map_or(0, |d| d.as_nanos() as i64)
}

fn item_of(what: What, name: Vec<u8>, i: &Info, stable: bool) -> Item {
    let mut x = Item::new(what, name);
    (x.mtime, x.born, x.attrs, x.uid, x.gid) = (i.mtime, i.born, i.attrs, i.uid, i.gid);
    if stable && what == What::File && sys::known_id(i.id) {
        x.number = i.id.1;
    }
    x
}

// ---- the threads that read files

/// Reads all bytes of an open file or stream. `size`: more bytes than this mean that the file changed.
fn read_data(sh: &Shared, pool: &SyncSender<Piece>, file: &File, path: &Path, size: Option<u64>, buf: &mut Vec<u8>) -> Result<(u64, Id, Vec<Id>), Halt> {
    let changed = || Halt::File(Fail::new("changed", "The file changed while Conqueror read it."));
    let hooks = &sh.reader.store.hooks;
    let block = hooks.block.clamp(4096, 4 << 20);
    let (back, answers) = channel();
    let mut ids: Vec<Id> = Vec::new();
    let (mut total, mut end, mut n) = (0u64, false, 0usize);
    let mut hash = blake3::Hasher::new();
    buf.clear();
    let own = |f: Fail| {
        sh.add.fail(f);
        Halt::All
    };
    while !end {
        while !end && buf.len() < DATA.most {
            let from = buf.len();
            buf.resize(from + block, 0);
            let mut last = None;
            let mut got = 0;
            // a drive with a weak place can give the bytes at the next try
            for _ in 0..3 {
                let r = match hooks.read.as_ref().and_then(|h| h(path, total, block)) {
                    Some(e) => Err(e),
                    None => read_some(file, total, &mut buf[from..]),
                };
                match r {
                    Ok(k) => {
                        (got, last) = (k, None);
                        break;
                    }
                    Err(e) if code_of(&e) == "damaged" => last = Some(e),
                    Err(e) => return Err(Halt::File(fail_of(&e, "read"))),
                }
            }
            if let Some(e) = last {
                return Err(Halt::File(fail_of(&e, "read")));
            }
            buf.truncate(from + got);
            end = got == 0;
            total += got as u64;
            if size.is_some_and(|s| total > s) {
                return Err(changed());
            }
            hash.update(&buf[from..]);
            sh.tick(got as u64)?;
        }
        if size.is_some_and(|s| s > LARGE) {
            let mut at = 0;
            while buf.len() - at >= DATA.most || (end && at < buf.len()) {
                let len = cdc::cut(sh.add.gear(), &DATA, &buf[at..]);
                pool.send(Piece { n, data: buf[at..at + len].to_vec(), back: back.clone() }).map_err(|_| Halt::All)?;
                (n, at) = (n + 1, at + len);
            }
            buf.drain(..at);
        } else {
            sh.add.cut(kind::DATA, &DATA, buf, end, &mut ids).map_err(own)?;
        }
    }
    if n > 0 {
        ids = vec![[0; 32]; n];
        for _ in 0..n {
            let (k, id) = answers.recv().map_err(|_| Halt::All)?;
            ids[k] = id.map_err(own)?;
        }
    }
    if size.is_some_and(|s| total != s) {
        return Err(changed());
    }
    Ok((total, *hash.finalize().as_bytes(), ids))
}

fn read_some(f: &File, at: u64, b: &mut [u8]) -> io::Result<usize> {
    loop {
        #[cfg(windows)]
        let r = std::os::windows::fs::FileExt::seek_read(f, b, at);
        #[cfg(unix)]
        let r = std::os::unix::fs::FileExt::read_at(f, b, at);
        match r {
            Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
            r => return r,
        }
    }
}

/// The alternate data streams or the extended attributes of a file or folder.
fn read_extras(sh: &Shared, pool: &SyncSender<Piece>, path: &Path, buf: &mut Vec<u8>) -> Result<Vec<Extra>, Halt> {
    let read = |e: io::Error| Halt::File(Fail::new(code_of(&e), format!("The extra data of the file: {}", text_of(code_of(&e), "read", &e))));
    let mut out = Vec::new();
    for x in sys::extras(path, false).map_err(read)? {
        #[cfg(windows)]
        let (size, ids) = {
            let p = sys::stream_path(path, &x.name);
            let f = sys::open_read(&p).map_err(read)?;
            let (size, _, ids) = read_data(sh, pool, &f, &p, None, buf)?;
            (size, ids)
        };
        #[cfg(unix)]
        let (size, ids) = {
            let _ = (&pool, &buf);
            let mut b = sys::read_extra(path, &x.name).map_err(read)?;
            let (size, mut ids) = (b.len() as u64, Vec::new());
            let own = |f: Fail| {
                sh.add.fail(f);
                Halt::All
            };
            sh.add.cut(kind::DATA, &DATA, &mut b, true, &mut ids).map_err(own)?;
            (size, ids)
        };
        out.push(Extra { name: name_bytes(&x.name), size, data: refs(sh, ids)? });
    }
    out.sort_by(|a, b| a.name.cmp(&b.name));
    Ok(out)
}

fn refs(sh: &Shared, ids: Vec<Id>) -> Result<Refs, Halt> {
    sh.add.refs(ids).map_err(|f| {
        sh.add.fail(f);
        Halt::All
    })
}

/// One file or link: the item for the list of its folder.
fn examine(sh: &Shared, pool: &SyncSender<Piece>, t: &Task, buf: &mut Vec<u8>) -> Result<Got, Halt> {
    let read = |e: io::Error| Halt::File(fail_of(&e, "read"));
    for last in [false, true] {
        let info = sys::stat(&t.at.path).map_err(read)?;
        if info.kind == Kind::Link {
            if !sh.filters.wanted(&t.at.rel, None, info.mtime) {
                return Ok(Got::Skip);
            }
            let mut i = item_of(What::Link, t.at.name.clone(), &info, false);
            i.link = sys::read_link(&t.at.path).map_err(read)?;
            return Ok(Got::Item(Box::new(i), false));
        }
        if info.kind == Kind::Folder {
            return Err(Halt::File(Fail::new("changed", "A folder came in the place of a file.")));
        }
        // a socket or a pipe has no bytes to keep, so the version is complete without it
        if info.kind != Kind::File {
            return Ok(Got::Problem(Problem { warning: true, ..Problem::new(&t.at.shown, "special", "This is a device, a socket or a pipe, not a file.") }));
        }
        if !sh.filters.wanted(&t.at.rel, Some(info.size), info.mtime) {
            return Ok(Got::Skip);
        }
        let mut i = item_of(What::File, t.at.name.clone(), &info, t.stable);
        i.size = info.size;
        // the same file as in the last version, and the store still has all of it
        let same = t.before.as_ref().filter(|b| {
            !sh.full
                && b.what == What::File
                && (b.size, b.mtime) == (i.size, i.mtime)
                && b.same_born(&i)
                && (b.number == i.number || b.number == 0 || i.number == 0)
                && b.flags & FRESH == 0
                && sh.reader.has(sh.index, &b.data)
                && b.extras.iter().all(|x| sh.reader.has(sh.index, &x.data))
        });
        if let Some(b) = same {
            (i.hash, i.data, i.extras) = (b.hash, b.data.clone(), b.extras.clone());
            // Linux: a new extended attribute does not change the time of the file
            #[cfg(unix)]
            {
                i.extras = read_extras(sh, pool, &t.at.path, buf)?;
            }
            sh.pace.pass(info.size);
            return Ok(Got::Item(Box::new(i), false));
        }
        if sys::away(&info) {
            let text = "This file is only online. Conqueror does not load it for a backup.";
            return Ok(Got::Problem(Problem { warning: true, ..Problem::new(&t.at.shown, "online", text) }));
        }
        let from = now_ns();
        let file = sys::open_read(&t.at.path).map_err(read)?;
        let open = sys::stat_file(&file).map_err(read)?;
        // something else came to this path after the look at it, for example a link
        if open.kind != Kind::File || open.id != info.id {
            if last {
                return Err(Halt::File(Fail::new("changed", "The file changed while Conqueror read it.")));
            }
            continue;
        }
        let done = read_data(sh, pool, &file, &t.at.path, Some(info.size), buf);
        drop(file);
        let extras = match done {
            Ok((_, hash, ids)) => {
                i.hash = hash;
                i.data = refs(sh, ids)?;
                read_extras(sh, pool, &t.at.path, buf)
            }
            Err(Halt::File(f)) if f.code == "changed" && !last => continue,
            Err(h) => return Err(h),
        };
        i.extras = extras?;
        let after = sys::stat(&t.at.path).map_err(read)?;
        if (after.size, after.mtime, after.id) != (info.size, info.mtime, info.id) {
            if last {
                return Err(Halt::File(Fail::new("changed", "The file changed while Conqueror read it.")));
            }
            continue;
        }
        if info.mtime > from - NEAR {
            i.flags |= FRESH;
        }
        return Ok(Got::Item(Box::new(i), true));
    }
    Err(Halt::File(fail("changed")))
}

fn worker(sh: &Shared, tasks: &Mutex<Receiver<Task>>, pool: SyncSender<Piece>) {
    let mut buf = Vec::new();
    loop {
        let task = hold(tasks).recv();
        let Ok(t) = task else { return };
        if sh.tick(0).is_err() {
            return;
        }
        hold(&sh.pace.meter).file = shown(&t.at.shown);
        let got = match examine(sh, &pool, &t, &mut buf) {
            Ok(g) => g,
            Err(Halt::File(f)) => Got::Problem(Problem::of(&t.at.shown, f)),
            Err(Halt::All) => return,
        };
        let _ = t.back.send(got);
    }
}

// ---- the walk

/// The items of a folder of an earlier version, in the order of the names.
struct Before {
    list: Option<Listing>,
    head: Option<Item>,
}
impl Before {
    fn open(r: &Reader, folder: Option<&Item>) -> Before {
        let list = folder.filter(|f| f.what == What::Folder).and_then(|f| Listing::open(r, &f.data).ok());
        Before { list, head: None }
    }
    /// The item with this name. The names must come in their order. An earlier version that can't be read only makes the run slower.
    fn take(&mut self, r: &Reader, name: &[u8]) -> Option<Item> {
        loop {
            if self.head.is_none() {
                self.head = self.list.as_mut().and_then(|l| l.next(r).ok().flatten());
                if self.head.is_none() {
                    self.list = None;
                }
            }
            match self.head.as_ref()?.name.as_slice().cmp(name) {
                std::cmp::Ordering::Less => self.head = None,
                std::cmp::Ordering::Equal => return self.head.take(),
                std::cmp::Ordering::Greater => return None,
            }
        }
    }
}

struct Frame {
    path: PathBuf,
    shown: Vec<u8>,
    rel: String,
    names: std::vec::IntoIter<(Vec<u8>, OsString, bool)>,
    before: Before,
    id: (u64, u64),
}

/// The names of a folder in the order of their bytes, and which of them look like folders.
fn names_of(path: &Path) -> io::Result<Vec<(Vec<u8>, OsString, bool)>> {
    let mut out = Vec::new();
    for e in std::fs::read_dir(path)? {
        let e = e?;
        out.push((name_bytes(&e.file_name()), e.file_name(), e.file_type()?.is_dir()));
    }
    out.sort_unstable_by(|a, b| a.0.cmp(&b.0));
    Ok(out)
}

struct Walker<'a, 'b> {
    sh: &'a Shared<'b>,
    events: SyncSender<Event>,
    tasks: SyncSender<Task>,
    pool: SyncSender<Piece>,
    buf: Vec<u8>,
}
impl Walker<'_, '_> {
    fn say(&self, e: Event) -> Result<(), Halt> {
        self.events.send(e).map_err(|_| Halt::All)
    }
    fn problem(&self, path: &[u8], code: &'static str, text: impl Into<String>) -> Result<(), Halt> {
        self.say(Event::Problem(Problem::new(path, code, text)))
    }
    fn file(&self, at: At, before: Option<Item>, stable: bool) -> Result<(), Halt> {
        let (back, got) = sync_channel(1);
        self.tasks.send(Task { at, before, stable, back }).map_err(|_| Halt::All)?;
        self.say(Event::File(got))
    }

    /// Opens a folder. None: it can't be read, or it is not a part of the backup.
    fn enter(&mut self, at: At, before: Option<Item>, stable: bool, above: &[Frame]) -> Result<Option<Frame>, Halt> {
        let sh = self.sh;
        let At { path, shown, rel, name } = at;
        let info = match sys::stat(&path) {
            Ok(i) => i,
            Err(e) => {
                let f = fail_of(&e, "read");
                self.problem(&shown, f.code, f.text)?;
                return Ok(None);
            }
        };
        if info.kind != Kind::Folder {
            // a source that is a file, or a junction
            self.file(At { path, shown, rel, name }, before, stable)?;
            return Ok(None);
        }
        let folded = |p: &Path| folded(&p.to_string_lossy(), cfg!(windows));
        if sh.store.1.is_some_and(|s| sys::same_id(s, info.id)) || sh.store.0.iter().any(|s| folded(s) == folded(&path)) {
            self.say(Event::Problem(Problem { warning: true, ..Problem::new(&shown, "store", "This folder is the backup itself. It stays out of the version.") }))?;
            return Ok(None);
        }
        if above.iter().any(|f| sys::same_id(f.id, info.id)) {
            self.problem(&shown, "loop", "This folder contains itself.")?;
            return Ok(None);
        }
        let names = match names_of(&path) {
            Ok(n) => n,
            Err(e) => {
                let code = code_of(&e);
                self.problem(&shown, code, "The system can't read this folder.")?;
                return Ok(None);
            }
        };
        let mut item = item_of(What::Folder, name, &info, false);
        match read_extras(sh, &self.pool, &path, &mut self.buf) {
            Ok(x) => item.extras = x,
            Err(Halt::File(f)) => self.problem(&shown, f.code, f.text)?,
            Err(h) => return Err(h),
        }
        self.say(Event::Enter(Box::new(item)))?;
        let before = Before::open(sh.reader, before.as_ref());
        Ok(Some(Frame { path, shown, rel, names: names.into_iter(), before, id: info.id }))
    }

    fn source(&mut self, s: &Source, before: Option<Item>) -> Result<(), Halt> {
        // the numbers of the files are those of the drive, also in its shadow copy
        let stable = sys::volume(s.path.parent().filter(|_| !s.path.is_dir()).unwrap_or(&s.path)).is_ok_and(|v| v.stable_ids);
        let mut stack: Vec<Frame> = Vec::new();
        // a source that is one file has its name for the filters
        let rel = if s.read.is_file() { s.path.file_name().unwrap_or_default().to_string_lossy().into_owned() } else { String::new() };
        match self.enter(At { path: s.read.clone(), shown: s.name.clone(), rel, name: s.name.clone() }, before, stable, &stack)? {
            Some(f) => stack.push(f),
            None => return Ok(()),
        }
        while let Some(f) = stack.last_mut() {
            let Some((name, os, folder)) = f.names.next() else {
                stack.pop();
                self.say(Event::Leave)?;
                continue;
            };
            self.sh.tick(0)?;
            let rel = join_rel(&f.rel, &os.to_string_lossy());
            if self.sh.filters.excluded(&rel, folder) {
                continue;
            }
            let before = f.before.take(self.sh.reader, &name);
            let path = f.path.join(&os);
            let shown = path_text(&[f.shown.clone(), name.clone()], SEP);
            if folder {
                if let Some(next) = self.enter(At { path, shown, rel, name }, before, stable, &stack)? {
                    stack.push(next);
                }
            } else {
                self.file(At { path, shown, rel, name }, before, stable)?;
            }
        }
        Ok(())
    }
}

/// The bytes and files below the sources, for the progress. It opens no file.
fn count(sh: &Shared, sources: &[Source]) -> Result<(), Fail> {
    let mut stack: Vec<(PathBuf, String)> = sources.iter().map(|s| (s.read.clone(), String::new())).collect();
    let (mut bytes, mut files) = (0u64, 0u64);
    while let Some((path, rel)) = stack.pop() {
        sh.job.alive()?;
        let Ok(all) = std::fs::read_dir(&path) else {
            bytes += std::fs::symlink_metadata(&path).map_or(0, |m| m.len());
            continue;
        };
        for e in all.flatten() {
            let Ok(m) = e.metadata() else { continue };
            let below = join_rel(&rel, &e.file_name().to_string_lossy());
            if sh.filters.excluded(&below, m.is_dir()) {
                continue;
            }
            if m.is_dir() && !m.is_symlink() {
                if !sh.store.0.contains(&e.path()) {
                    stack.push((e.path(), below));
                }
            } else if m.is_file() {
                let time = m.modified().ok().and_then(|t| t.duration_since(SystemTime::UNIX_EPOCH).ok()).map_or(0, |d| d.as_nanos() as i64);
                if sh.filters.wanted(&below, Some(m.len()), time) {
                    bytes += m.len();
                    files += 1;
                }
            }
        }
        let mut meter = hold(&sh.pace.meter);
        meter.files = files;
        meter.say(false);
    }
    let mut meter = hold(&sh.pace.meter);
    (meter.total, meter.files) = (bytes, 0);
    Ok(())
}

// ---- the version

/// A folder whose list grows.
struct Build {
    item: Item,
    buf: Vec<u8>,
    ids: Vec<Id>,
    items: u64,
}
impl Build {
    fn new(item: Item) -> Build {
        Build { item, buf: Vec::new(), ids: Vec::new(), items: 0 }
    }
    fn add(&mut self, sh: &Shared, i: &Item) -> Result<(), Fail> {
        i.write(&mut self.buf);
        self.items += 1;
        self.item.size = self.item.size.saturating_add(i.size);
        self.item.count += if i.what == What::Folder { i.count } else { 1 };
        sh.add.cut(kind::TREE, &TREE, &mut self.buf, false, &mut self.ids)
    }
    fn end(mut self, sh: &Shared) -> Result<Item, Fail> {
        sh.add.cut(kind::TREE, &TREE, &mut self.buf, true, &mut self.ids)?;
        self.item.data = sh.add.refs(self.ids)?;
        Ok(self.item)
    }
}

#[derive(Default)]
struct Counts {
    files: u64,
    folders: u64,
    links: u64,
    bytes: u64,
    read_files: u64,
    read_bytes: u64,
    failed: u64,
    in_use: u64,
    online: u64,
}

/// Takes the results in their order, and builds the lists. The root, and the blocks of the problems.
fn assemble(sh: &Shared, events: Receiver<Event>, c: &mut Counts) -> Result<(Refs, Refs), Fail> {
    let died = || sh.add.failed().or_else(|| sh.job.alive().err()).unwrap_or_else(|| Fail::new("engine", "The backup failed inside Conqueror."));
    let mut stack = vec![Build::new(Item::new(What::Folder, Vec::new()))];
    let (mut notes, mut note_ids, mut rows) = (Vec::new(), Vec::new(), 0u64);
    loop {
        let e = events.recv().map_err(|_| died())?;
        let problem = match e {
            Event::Enter(i) => {
                stack.push(Build::new(*i));
                continue;
            }
            Event::Leave => {
                let (Some(b), Some(up)) = (stack.pop(), stack.last_mut()) else { return Err(died()) };
                // only the filters for files are in use, and no file came: the folder stays away
                if b.items > 0 || !sh.filters.file_filters() {
                    c.folders += 1;
                    let item = b.end(sh)?;
                    up.add(sh, &item)?;
                }
                continue;
            }
            Event::File(back) => match back.recv().map_err(|_| died())? {
                Got::Skip => continue,
                Got::Item(i, read) => {
                    if i.what == What::Link {
                        c.links += 1;
                    } else {
                        c.files += 1;
                        c.bytes += i.size;
                        c.read_files += u64::from(read);
                        c.read_bytes += if read { i.size } else { 0 };
                    }
                    hold(&sh.pace.meter).files += 1;
                    stack.last_mut().ok_or_else(died)?.add(sh, &i)?;
                    continue;
                }
                Got::Problem(p) => p,
            },
            Event::Problem(p) => p,
            Event::End => break,
        };
        let p = problem;
        if p.warning {
            c.online += u64::from(p.code == "online");
        } else {
            c.failed += 1;
            c.in_use += u64::from(p.code == "in_use");
        }
        rows += 1;
        let mut row = json!({"code": p.code, "text": p.text, "level": if p.warning { "warning" } else { "error" }});
        put_path(&mut row, "path", &p.path);
        writeln!(notes, "{row}").map_err(Fail::from)?;
        if notes.len() >= 1 << 20 {
            note_ids.push(sh.add.add(kind::NOTE, &notes)?);
            notes.clear();
        }
        if rows <= ROWS {
            sh.job.row(row);
        }
    }
    if rows > ROWS {
        sh.job.row(json!({"code": "more", "path": "", "text": format!("{} more items have a problem.", rows - ROWS), "level": "warning", "count": rows - ROWS}));
    }
    if !notes.is_empty() {
        note_ids.push(sh.add.add(kind::NOTE, &notes)?);
    }
    let top = stack.pop().filter(|_| stack.is_empty()).ok_or_else(died)?;
    let root = top.end(sh)?;
    Ok((root.data, sh.add.refs(note_ids)?))
}

/// The filters of a request: the same members as in `copy_plan`.
fn filters(v: Option<&Value>) -> Result<(Request, Value), Fail> {
    let mut o = match v {
        None | Some(Value::Null) => Map::new(),
        Some(Value::Object(o)) => o.clone(),
        _ => return Err(Fail::protocol("filters is not valid.")),
    };
    if let Some(k) = o.keys().find(|k| !["include", "exclude", "min_size", "max_size", "after", "before"].contains(&k.as_str())) {
        return Err(Fail::protocol(format!("Unknown filter: {k}.")));
    }
    let own = Value::Object(o.clone());
    o.insert("sources".into(), json!(["-"]));
    o.insert("targets".into(), json!(["-"]));
    Ok((Request::parse(&o)?, own))
}

type Shadow = Vec<(String, String)>;

fn shadows(job: &Job) -> Result<Shadow, Fail> {
    let mut out = Vec::new();
    for s in job.args.get("shadow").and_then(Value::as_array).into_iter().flatten() {
        match (s["volume"].as_str(), s["path"].as_str()) {
            (Some(v), Some(p)) if !v.is_empty() && !p.is_empty() => out.push((v.to_string(), p.to_string())),
            _ => return Err(Fail::protocol("The shadow copy is not valid.")),
        }
    }
    Ok(out)
}
/// The path of an item in the shadow copy of its volume.
fn in_shadow(path: &str, shadow: &Shadow) -> Option<PathBuf> {
    for (volume, at) in shadow {
        if path.get(..volume.len()).is_some_and(|h| h.eq_ignore_ascii_case(volume)) {
            let rest = path[volume.len()..].trim_start_matches(['\\', '/']);
            let base = format!("{}{}", at.trim_end_matches(['\\', '/']), std::path::MAIN_SEPARATOR);
            // the root of a shadow copy needs the separator at its end
            return if rest.is_empty() { sys::long(&base).map(|p| p.join("")) } else { sys::long(&format!("{base}{rest}")) };
        }
    }
    None
}

fn sources(job: &Job, shadow: &Shadow) -> Result<Vec<Source>, Fail> {
    let list = job.args.get("sources").and_then(Value::as_array).filter(|l| !l.is_empty()).ok_or_else(|| Fail::protocol("A backup needs sources."))?;
    let mut out = Vec::new();
    for s in list {
        let path = s.as_str().filter(|s| !s.contains('\0')).and_then(sys::long).ok_or_else(|| Fail::protocol("A source is not valid."))?;
        let text = sys::show(&path);
        let read = in_shadow(&text, shadow).unwrap_or_else(|| path.clone());
        out.push(Source { name: text.into_bytes(), path, read });
    }
    out.sort_by(|a, b| a.name.cmp(&b.name));
    // no source two times, and none inside another one. The IDs decide, not the text
    let ids: Vec<_> = out.iter().map(|s| (sys::stat(&s.path).ok().map(|i| i.id), s.path.parent().map(chain).unwrap_or_default())).collect();
    for (i, a) in out.iter().enumerate() {
        for (j, b) in out.iter().enumerate().filter(|(j, _)| *j != i) {
            let text = |p: &Path| PathBuf::from(folded(&p.to_string_lossy(), cfg!(windows)));
            let inside = text(&a.path).starts_with(text(&b.path)) || ids[j].0.is_some_and(|id| sys::known_id(id) && ids[i].1.contains(&id));
            if inside {
                return Err(Fail::new("sources", format!("{} is in the list two times, or inside another source.", shown(&a.name))));
            }
        }
    }
    Ok(out)
}

/// The newest item of this source in an earlier version with the same name, or in any version.
fn earlier(r: &Reader, versions: &[Version], name: &str, source: &[u8]) -> Option<Item> {
    let own = versions.iter().rev().filter(|v| v.name() == name);
    let other = versions.iter().rev().filter(|v| v.name() != name);
    own.chain(other).filter(|v| !v.bad).take(50).find_map(|v| {
        let mut list = Listing::open(r, &v.root).ok()?;
        while let Ok(Some(i)) = list.next(r) {
            if i.name == source {
                return Some(i);
            }
        }
        None
    })
}

pub fn run(copier: &Copier, job: &Job) -> Result<Value, Fail> {
    job.only(&["store", "store_id", "sources", "filters", "password", "name", "full_read", "limit", "level", "shadow"])?;
    let started = Instant::now();
    let place = Place::of(job)?;
    let shadow = shadows(job)?;
    let list = sources(job, &shadow)?;
    let (request, own_filters) = filters(job.args.get("filters"))?;
    let name = job.args.get("name").filter(|v| !v.is_null()).map_or(Ok(""), |_| job.text("name"))?.to_string();
    let full = job.args.get("full_read").is_some_and(|v| v == true);
    let level = job.num("level", 3)? as i32;
    if name.len() > 400 || !(0..=19).contains(&level) {
        return Err(Fail::protocol("The name or the level is not valid."));
    }
    if !list.iter().any(|s| sys::stat(&s.read).is_ok()) {
        return Err(Fail::new("gone", "None of the sources is there."));
    }
    // a source in the store would put the backup into itself
    let store_id = id_of(&place.dir);
    for s in &list {
        let text = |p: &Path| PathBuf::from(folded(&sys::show(p), cfg!(windows)));
        if text(&s.path).starts_with(text(&place.dir)) || store_id.is_some_and(|id| sys::known_id(id) && chain(&s.path).contains(&id)) {
            return Err(Fail::new("inside", format!("{} is inside the folder of the backup.", shown(&s.name))));
        }
    }

    let hold_place = Ticket::new(copier, &format!("backup {}", folded(&sys::show(&place.dir), cfg!(windows))))?;
    let mut meter = Meter::new(job, job.num("limit", 0)?);
    meter.phase = "waiting";
    let mut disks: Vec<String> = list.iter().map(|s| s.path.as_path()).chain(place.dir.ancestors().find(|p| p.is_dir())).filter_map(|p| sys::volume(p.parent().filter(|_| !p.is_dir()).unwrap_or(p)).ok()).map(|v| v.disk).collect();
    disks.sort();
    disks.dedup();
    if !hold_place.wait(disks, job, &mut meter) {
        return Err(Fail::stopped());
    }
    meter.phase = "index";
    meter.say(true);
    let alive = || job.alive();
    let (store, _lock) = Store::open_to_change(&place, &copier.hooks, true, &alive)?;
    let store = Arc::new(store);
    let index = Arc::new(Index::load(&store, true, false, &alive)?);
    let versions = store.versions()?;
    let reader = Reader::new(store.clone(), index.clone());
    let made = now_ms();
    let (adder, packs) = Adder::new(store.clone(), index.clone(), level);
    let add: &Adder = &adder;
    let store_shown = sys::show(&store.dir);
    let store_paths = [Some(store.dir.clone()), sys::long(&store_shown), in_shadow(&store_shown, &shadow)].into_iter().flatten().collect();
    let sh = Shared { job, add, reader: &reader, index: &index, filters: request, full, pace: Pace { meter: Mutex::new(meter) }, store: (store_paths, id_of(&store.dir)) };

    hold(&sh.pace.meter).phase = "scan";
    count(&sh, &list)?;
    let cores = std::thread::available_parallelism().map_or(2, usize::from);
    let (readers, packers) = ((cores / 2).clamp(1, 4), (cores / 2).clamp(1, 6));
    let mut c = Counts::default();
    let done: Result<(Value, Vec<String>), Fail> = std::thread::scope(|scope| {
        let alive = &alive;
        let writer = scope.spawn(move || add.writer(packs, alive));
        let (events, results) = sync_channel(4096);
        let (tasks, work) = sync_channel(256);
        let (pool, pieces) = sync_channel::<Piece>(2);
        let (work, pieces) = (Arc::new(Mutex::new(work)), Arc::new(Mutex::new(pieces)));
        for _ in 0..packers {
            let pieces = pieces.clone();
            scope.spawn(move || loop {
                let piece = hold(&pieces).recv();
                let Ok(p) = piece else { return };
                let _ = p.back.send((p.n, add.add(kind::DATA, &p.data)));
            });
        }
        for _ in 0..readers {
            let (work, pool, sh) = (work.clone(), pool.clone(), &sh);
            scope.spawn(move || worker(sh, &work, pool));
        }
        // only the threads hold them: when all threads of one kind end, the others get an error and end too
        drop((work, pieces));
        {
            let (sh, list, versions, name, reader) = (&sh, &list, &versions, &name, &reader);
            scope.spawn(move || {
                let mut w = Walker { sh, events, tasks, pool, buf: Vec::new() };
                for s in list {
                    if w.source(s, earlier(reader, versions, name, &s.name)).is_err() {
                        return;
                    }
                }
                let _ = w.say(Event::End);
            });
        }
        let record = assemble(&sh, results, &mut c).and_then(|(root, problems)| {
            job.alive()?;
            let mut tail = [0; 4];
            random(&mut tail)?;
            let n = versions.last().map_or(1, |v| v.n + 1);
            let sources: Vec<String> = list.iter().map(|s| shown(&s.name)).collect();
            let record = json!({"v": 1, "id": format!("{n:08}-{}", hex(&tail)), "n": n, "name": name, "made": made, "ended": now_ms(), "machine": sys::machine(),
                "system": if cfg!(windows) { "windows" } else { "linux" }, "engine": env!("CARGO_PKG_VERSION"), "sources": sources, "filters": own_filters,
                "full_read": full, "shadow": !shadow.is_empty(), "files": c.files, "folders": c.folders, "links": c.links, "bytes": c.bytes, "read_files": c.read_files, "read_bytes": c.read_bytes,
                "failed": c.failed, "in_use": c.in_use, "online": c.online, "complete": c.failed == 0,
                "new_bytes": add.new_bytes.load(Ordering::Relaxed), "stored_bytes": add.stored.load(Ordering::Relaxed), "root": root.to_json(), "problems": problems.to_json()});
            // the packs alone are enough to make the file of the version again
            let bytes = record.to_string().into_bytes();
            let bytes = bytes.as_slice();
            for (i, part) in bytes.chunks(super::format::MOST_BLOCK).enumerate() {
                if i > 0 {
                    return Err(Fail::new("too_large", "The list of the sources is too long."));
                }
                add.put(kind::RECORD, store.keys.id(kind::RECORD, part), part)?;
            }
            hold(&sh.pace.meter).phase = "check";
            add.finish()?;
            Ok(record)
        });
        if let Err(f) = &record {
            // the other threads end at their next look
            add.fail(f.clone());
        }
        add.close();
        let files = writer.join().map_err(|_| Fail::new("engine", "The backup failed inside Conqueror."))?;
        Ok((record?, files))
    });
    let (record, new_files) = done?;
    if let Some(f) = add.failed() {
        return Err(f);
    }
    // no stop here: all packs are on the drive, also the record of this version. Without its file, a check would ask for a repair
    let id = record["id"].as_str().unwrap_or("").to_string();
    store.write_version(&id, record.to_string().as_bytes())?;

    let (fresh, files) = (index.fresh, index.files.len() + new_files.len());
    let checked = add.checked.load(Ordering::Relaxed);
    // the memory of the index goes before the next one comes
    drop(sh);
    drop((reader, index, adder));
    if fresh > 0 || files > INDEX_FILES {
        // the version is there: a failure of this only makes the next start slower
        let _ = super::care::join_index(&store);
    }
    let v = |k: &str| record[k].clone();
    Ok(json!({"store_id": hex(&store.head.store), "version": id, "files": c.files, "folders": c.folders, "links": c.links, "bytes": c.bytes, "read_files": c.read_files, "read_bytes": c.read_bytes,
        "same": c.files - c.read_files, "new_bytes": v("new_bytes"), "stored_bytes": v("stored_bytes"), "failed": c.failed, "in_use": c.in_use, "online": c.online,
        "complete": c.failed == 0, "checked": checked, "seconds": started.elapsed().as_secs_f64()}))
}

