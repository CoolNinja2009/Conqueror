//! The folder of a store: its files, its lock, the index in memory and the reads of blocks.
use std::borrow::Cow;
use std::collections::{HashMap, HashSet, VecDeque};
use std::fs::{self, File};
use std::io::{self, Read, Seek, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{channel, RecvTimeoutError, Sender};
use std::sync::{Arc, Mutex, RwLock};
use std::time::{Duration, Instant};

use serde_json::{json, Value};
use zeroize::Zeroizing;

use super::format::{self, damaged, entries_size, magic, open_whole, read_entries, read_tail, scan_pack, whole, Entry, Head, Id, Keys, Uid, HEAD, MOST_PACK};
use super::tree::{unhex, Refs};
use crate::copy::util::{fail, fail_of, now_ms};
use crate::copy::Hooks;
use crate::dev::Aligned;
use crate::image::hex;
use crate::job::{Fail, Job};
use crate::sys::copy::{self as sys, Kind};

const STORE: &str = "conqueror-backup.cqs";
const MARKS: &str = "damaged.cqm";
const LOCK: &str = "lock";
/// One index file has at most this many packs or blocks, so a run needs no memory for the ones before.
const INDEX_PACKS: usize = 256;
const INDEX_BLOCKS: usize = 1 << 20;
/// More index files than this come together in fewer files.
pub const INDEX_FILES: usize = 24;
/// The largest small file of a store.
const MOST_FILE: u64 = 256 << 20;
const BEAT: Duration = Duration::from_secs(5);

/// The bytes of a file at `at`.
pub fn read_at(f: &File, at: u64, len: usize) -> io::Result<Vec<u8>> {
    let mut b = vec![0; len];
    let mut n = 0;
    while n < len {
        #[cfg(windows)]
        let r = std::os::windows::fs::FileExt::seek_read(f, &mut b[n..], at + n as u64);
        #[cfg(unix)]
        let r = std::os::unix::fs::FileExt::read_at(f, &mut b[n..], at + n as u64);
        match r {
            Ok(0) => return Err(io::ErrorKind::UnexpectedEof.into()),
            Ok(k) => n += k,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
            Err(e) => return Err(e),
        }
    }
    Ok(b)
}

/// The first `size` bytes of a file. The parts that the drive can't read are zeros, and the second value is their first error.
fn read_holes(size: usize, read: impl Fn(u64, usize) -> io::Result<Vec<u8>>) -> io::Result<(Vec<u8>, Option<io::Error>)> {
    let mut out = Vec::with_capacity(size);
    let mut lost = None;
    // large pieces, and small ones around an error
    let mut small_to = 0;
    while out.len() < size {
        let at = out.len();
        let n = (if at < small_to { 4096 } else { 1 << 20 }).min(size - at);
        match read(at as u64, n) {
            Ok(b) => out.extend(b),
            Err(e) if crate::copy::util::code_of(&e) != "damaged" => return Err(e),
            Err(_) if at >= small_to && n > 4096 => small_to = at + n,
            Err(e) => {
                out.resize(at + n, 0);
                lost.get_or_insert(e);
            }
        }
    }
    Ok((out, lost))
}

/// All bytes of a file, from the disk and not from the cache. The second value is false when the system can't do that.
pub fn read_disk(path: &Path, alive: &dyn Fn() -> Result<(), Fail>) -> Result<(Vec<u8>, bool), Fail> {
    let read = |e: io::Error| fail_of(&e, "read");
    let size = own_file(path).map_err(read)?;
    let (mut f, uncached) = sys::open_uncached(path).map_err(read)?;
    let mut out = Vec::with_capacity(size.min(MOST_PACK) as usize);
    let mut buf = Aligned::new(1 << 20);
    loop {
        alive()?;
        match f.read(&mut buf) {
            Ok(0) => return Ok((out, uncached)),
            Ok(n) => out.extend_from_slice(&buf[..n]),
            Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
            Err(e) => return Err(read(e)),
        }
        if out.len() as u64 > MOST_PACK.max(MOST_FILE) {
            return Err(damaged("a file is too large"));
        }
    }
}

/// The size of a file of the store. A link in a store is never followed.
fn own_file(path: &Path) -> io::Result<u64> {
    let i = sys::stat(path)?;
    if i.kind == Kind::File { Ok(i.size) } else { Err(io::Error::new(io::ErrorKind::InvalidData, "a link or a folder is where a file of the backup must be")) }
}

fn read_small(path: &Path) -> Result<Vec<u8>, Fail> {
    let read = |e: io::Error| fail_of(&e, "read");
    if own_file(path).map_err(read)? > MOST_FILE {
        return Err(damaged("a file is too large"));
    }
    fs::read(path).map_err(read)
}

/// A folder of the store: a real folder, or a new one. Only `store` itself comes with the folders above it.
fn own_folder(p: &Path) -> Result<(), Fail> {
    match fs::create_dir(p) {
        Ok(()) => return Ok(()),
        Err(e) if e.kind() == io::ErrorKind::AlreadyExists => {}
        Err(e) => return Err(fail_of(&e, "write")),
    }
    match sys::stat(p) {
        Ok(i) if i.kind == Kind::Folder => Ok(()),
        Ok(_) => Err(damaged("a link or a file is where a folder of the backup must be")),
        Err(e) => Err(fail_of(&e, "read")),
    }
}

/// The files of a folder of the store with this end of their names.
fn files_in(dir: &Path, end: &str) -> Result<Vec<(String, u64)>, Fail> {
    let read = |e: io::Error| fail_of(&e, "read");
    let mut out = Vec::new();
    let all = match fs::read_dir(dir) {
        Ok(a) => a,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(out),
        Err(e) => return Err(read(e)),
    };
    for e in all {
        let e = e.map_err(read)?;
        let name = e.file_name();
        if let Some(stem) = name.to_str().and_then(|n| n.strip_suffix(end)) {
            if e.file_type().map_err(read)?.is_file() {
                out.push((stem.to_string(), e.metadata().map_err(read)?.len()));
            }
        }
    }
    out.sort();
    Ok(out)
}

pub fn remove(p: &Path) -> io::Result<()> {
    sys::writable(p);
    match fs::remove_file(p) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
        r => r,
    }
}

pub struct Store {
    pub dir: PathBuf,
    pub head: Head,
    pub keys: Keys,
    pub hooks: Hooks,
    /// The head came from a pack, because the first file of the store is damaged or away.
    pub headless: bool,
}

/// The store and the password of a request.
pub struct Place {
    pub dir: PathBuf,
    pub password: Option<Zeroizing<String>>,
    /// The ID of the store that must be there. A drive letter can belong to another drive now.
    pub id: Option<String>,
}
impl Place {
    pub fn of(job: &Job) -> Result<Place, Fail> {
        let dir = sys::long(job.text("store")?).ok_or_else(|| Fail::protocol("The path of the backup is not valid."))?;
        let password = match job.args.get("password") {
            None | Some(Value::Null) => None,
            Some(Value::String(s)) => Some(Zeroizing::new(s.clone())).filter(|p| !p.is_empty()),
            _ => return Err(Fail::protocol("password is not valid.")),
        };
        let id = job.args.get("store_id").filter(|v| !v.is_null()).map(|_| job.text("store_id").map(str::to_string)).transpose()?;
        Ok(Place { dir, password, id })
    }
    fn word(&self) -> Option<&str> {
        self.password.as_ref().map(|p| p.as_str())
    }
}

impl Store {
    /// Opens a store that exists.
    pub fn open(place: &Place, hooks: &Hooks) -> Result<Store, Fail> {
        // the store itself can be behind a link that the user made; nothing in it can
        let dir = fs::canonicalize(&place.dir).map_err(|e| fail_of(&e, "read"))?;
        let first = read_small(&dir.join(STORE)).and_then(|b| Head::read(&b, magic::STORE));
        let (head, headless) = match first {
            Ok(h) => (h, false),
            Err(e) if ["gone", "damaged"].contains(&e.code) => (head_of_packs(&dir)?.ok_or_else(|| if e.code == "gone" { not_store() } else { e })?, true),
            Err(e) => return Err(e),
        };
        if place.id.as_ref().is_some_and(|i| *i != hex(&head.store)) {
            return Err(Fail::new("other_store", "Another backup is at this place. Connect the drive with the correct one."));
        }
        let keys = Keys::new(&head, place.word(), false)?;
        Ok(Store { dir, head, keys, hooks: hooks.clone(), headless })
    }

    /// Opens a store and takes its lock. `create`: makes a store in a folder that is new or empty.
    pub fn open_to_change(place: &Place, hooks: &Hooks, create: bool, alive: &dyn Fn() -> Result<(), Fail>) -> Result<(Store, Lock), Fail> {
        let write = |e: io::Error| fail_of(&e, "write");
        match Store::open(place, hooks) {
            Ok(s) => {
                let lock = Lock::take(&s.dir, hooks, alive)?;
                if s.headless {
                    s.write_head()?;
                }
                return Ok((s, lock));
            }
            Err(e) if create && place.id.is_none() && (e.code == "gone" || e.code == "not_store") => {}
            Err(e) => return Err(e),
        }
        fs::create_dir_all(&place.dir).map_err(write)?;
        let dir = fs::canonicalize(&place.dir).map_err(write)?;
        // files of the user and a backup do not mix
        for e in fs::read_dir(&dir).map_err(write)? {
            let name = e.map_err(write)?.file_name();
            let own = ["packs", "index", "versions"].iter().any(|n| name == *n && fs::read_dir(dir.join(n)).is_ok_and(|mut d| d.next().is_none()));
            if !own && name != LOCK && name != format!("{STORE}.part").as_str() {
                return Err(Fail::new("not_store", "This folder has other files. A new backup needs an empty folder."));
            }
        }
        let lock = Lock::take(&dir, hooks, alive)?;
        // another process can have made the store a moment ago
        match Store::open(place, hooks) {
            Err(e) if e.code == "gone" || e.code == "not_store" => {}
            r => return r.map(|s| (s, lock)),
        }
        for n in ["packs", "index", "versions"] {
            own_folder(&dir.join(n))?;
        }
        let (head, keys) = Head::new(place.word(), now_ms() as i64)?;
        let store = Store { dir, head, keys, hooks: hooks.clone(), headless: false };
        store.write_head()?;
        Ok((store, lock))
    }

    pub fn write_head(&self) -> Result<(), Fail> {
        let h = Head { magic: magic::STORE, id: self.head.store, class: 0, body: 0, body_hash: [0; 32], ..self.head };
        self.write_file(&self.dir.join(STORE), &h.write(), true, &|| Ok(())).map(|_| ())
    }

    /// Writes a file with a check: a part file, a read from the disk, then the name. False: the check could not go past the cache.
    pub fn write_file(&self, path: &Path, bytes: &[u8], replace: bool, alive: &dyn Fn() -> Result<(), Fail>) -> Result<bool, Fail> {
        let write = |e: io::Error| fail_of(&e, "write");
        let mut part = path.as_os_str().to_owned();
        part.push(".part");
        let part = PathBuf::from(part);
        let go = || -> Result<bool, Fail> {
            for last in [false, true] {
                remove(&part).map_err(write)?;
                let mut f = sys::open_part(&part, true).map_err(write)?;
                for (i, piece) in bytes.chunks(1 << 20).enumerate() {
                    alive()?;
                    if let Some(e) = self.hooks.write.as_ref().and_then(|h| h(&part, (i as u64) << 20)) {
                        return Err(write(e));
                    }
                    f.write_all(piece).map_err(write)?;
                }
                f.sync_all().map_err(write)?;
                drop(f);
                if let Some(h) = &self.hooks.written {
                    h(&part);
                }
                let (back, uncached) = read_disk(&part, alive)?;
                if back == bytes {
                    // a file without the attribute is a good file too
                    let _ = sys::protect(&part);
                    if replace {
                        sys::writable(path);
                    }
                    sys::rename(&part, path, replace).map_err(write)?;
                    if let Some(up) = path.parent() {
                        sys::sync_folder(up);
                    }
                    return Ok(uncached);
                }
                if last {
                    return Err(Fail::new("different", "The drive of the backup gave back other bytes than Conqueror wrote. Check this drive."));
                }
            }
            Err(fail("io"))
        };
        let r = go();
        if r.is_err() {
            let _ = remove(&part);
        }
        r
    }

    pub fn pack_path(&self, id: &Uid) -> PathBuf {
        let name = hex(id);
        self.dir.join("packs").join(&name[..2]).join(format!("{name}.pack"))
    }
    /// The packs on the disk and their sizes. `clean`: also removes what a run left that did not end. Only the holder of the lock can do that.
    pub fn packs(&self, clean: bool) -> Result<HashMap<Uid, u64>, Fail> {
        let mut out = HashMap::new();
        let top = self.dir.join("packs");
        let read = |e: io::Error| fail_of(&e, "read");
        for e in fs::read_dir(&top).map_err(read)? {
            let e = e.map_err(read)?;
            if !e.file_type().map_err(read)?.is_dir() {
                continue;
            }
            for (name, size) in files_in(&e.path(), ".pack")? {
                if let Some(id) = unhex(&name).and_then(|b| Uid::try_from(b).ok()).filter(|_| e.file_name().to_str() == name.get(..2)) {
                    out.insert(id, size);
                }
            }
            if clean {
                self.sweep(&e.path())?;
            }
        }
        if clean {
            for n in ["", "index", "versions"] {
                self.sweep(&self.dir.join(n))?;
            }
        }
        Ok(out)
    }
    /// Removes the damaged packs that a repair replaced.
    pub fn remove_replaced(&self) -> Result<(), Fail> {
        for e in fs::read_dir(self.dir.join("packs")).into_iter().flatten().flatten().filter(|e| e.file_type().is_ok_and(|t| t.is_dir())) {
            for (name, _) in files_in(&e.path(), ".bad")? {
                remove(&e.path().join(format!("{name}.bad"))).map_err(|e| fail_of(&e, "write"))?;
            }
        }
        Ok(())
    }
    fn sweep(&self, dir: &Path) -> Result<(), Fail> {
        for (name, _) in files_in(dir, ".part")? {
            let _ = remove(&dir.join(format!("{name}.part")));
        }
        Ok(())
    }

    pub fn write_pack(&self, id: &Uid, bytes: &[u8], alive: &dyn Fn() -> Result<(), Fail>) -> Result<bool, Fail> {
        let path = self.pack_path(id);
        own_folder(path.parent().unwrap_or(&path))?;
        self.write_file(&path, bytes, false, alive)
    }

    pub fn index_files(&self) -> Result<Vec<(String, u64)>, Fail> {
        files_in(&self.dir.join("index"), ".cqi")
    }
    pub fn index_path(&self, name: &str) -> PathBuf {
        self.dir.join("index").join(format!("{name}.cqi"))
    }
    /// Writes the lists of some packs as index files. The names of the files.
    pub fn write_index<'a>(&self, packs: impl Iterator<Item = (&'a PackInfo, Cow<'a, [Entry]>)>) -> Result<Vec<String>, Fail> {
        let mut names = Vec::new();
        let (mut body, mut count, mut blocks) = (Vec::new(), 0, 0);
        let mut packs = packs.peekable();
        while let Some((p, entries)) = packs.next() {
            body.extend_from_slice(&p.id);
            body.push(p.class);
            body.extend_from_slice(&p.size.to_le_bytes());
            body.extend_from_slice(&(entries.len() as u32).to_le_bytes());
            entries.iter().for_each(|e| e.write(&mut body));
            count += 1;
            blocks += entries.len();
            if count >= INDEX_PACKS || blocks >= INDEX_BLOCKS || packs.peek().is_none() {
                let head = self.head.other(magic::INDEX, 0)?;
                let name = hex(&head.id);
                self.write_file(&self.index_path(&name), &whole(&head, &self.keys, &body)?, false, &|| Ok(()))?;
                names.push(name);
                body.clear();
                (count, blocks) = (0, 0);
            }
        }
        Ok(names)
    }

    // ---- versions

    pub fn version_path(&self, id: &str) -> PathBuf {
        self.dir.join("versions").join(format!("{id}.cqv"))
    }
    /// All versions, the oldest one first.
    pub fn versions(&self) -> Result<Vec<Version>, Fail> {
        let mut out = Vec::new();
        for (id, _) in files_in(&self.dir.join("versions"), ".cqv")? {
            let Some(n) = version_number(&id) else { continue };
            let bytes = match read_small(&self.version_path(&id)) {
                // a prune removed it a moment ago
                Err(e) if e.code == "gone" => continue,
                Err(e) if e.code == "damaged" => Vec::new(),
                r => r?,
            };
            let opened = open_whole(&bytes, magic::VERSION, &self.head, &self.keys);
            let record = opened.ok().and_then(|(_, b)| Version::of(&b)).filter(|v| v.id == id);
            out.push(record.unwrap_or(Version { id, n, meta: json!({}), root: Refs::default(), problems: Refs::default(), bad: true }));
        }
        out.sort_by(|a, b| a.n.cmp(&b.n).then(a.id.cmp(&b.id)));
        Ok(out)
    }
    /// The version of a request.
    pub fn version(&self, id: &str) -> Result<Version, Fail> {
        if version_number(id).is_none() {
            return Err(Fail::protocol("The version is not valid."));
        }
        let bytes = read_small(&self.version_path(id)).map_err(|e| if e.code == "gone" { Fail::new("gone", "This version is not in the backup.") } else { e })?;
        let (_, b) = open_whole(&bytes, magic::VERSION, &self.head, &self.keys)?;
        Version::of(&b).filter(|v| v.id == id).ok_or_else(|| damaged("the record of the version is wrong"))
    }
    pub fn write_version(&self, id: &str, record: &[u8]) -> Result<(), Fail> {
        let head = self.head.other(magic::VERSION, 0)?;
        self.write_file(&self.version_path(id), &whole(&head, &self.keys, record)?, false, &|| Ok(())).map(|_| ())
    }

    // ---- blocks that a check found damaged

    /// The blocks that a check found damaged. The place 0 is the start or the list of a pack: its blocks are good.
    pub fn marks(&self) -> HashSet<(Uid, u32)> {
        let body = read_small(&self.dir.join(MARKS)).and_then(|b| open_whole(&b, magic::MARKS, &self.head, &self.keys)).map(|x| x.1).unwrap_or_default();
        body.as_chunks::<20>().0.iter().map(|m| (m[..16].try_into().unwrap_or_default(), u32::from_le_bytes([m[16], m[17], m[18], m[19]]))).collect()
    }
    pub fn write_marks(&self, marks: &HashSet<(Uid, u32)>) -> Result<(), Fail> {
        let path = self.dir.join(MARKS);
        if marks.is_empty() {
            return remove(&path).map_err(|e| fail_of(&e, "write"));
        }
        let mut all: Vec<_> = marks.iter().collect();
        all.sort();
        let body: Vec<u8> = all.iter().flat_map(|(p, at)| p.iter().copied().chain(at.to_le_bytes())).collect();
        let head = self.head.other(magic::MARKS, 0)?;
        self.write_file(&path, &whole(&head, &self.keys, &body)?, true, &|| Ok(())).map(|_| ())
    }

    /// The list of the blocks of one pack, from its end or from a look at each block.
    pub fn entries_of(&self, id: &Uid, size: u64, number: u32) -> Result<(u8, Vec<Entry>, bool), Fail> {
        let path = self.pack_path(id);
        let read = |e: io::Error| fail_of(&e, "read");
        own_file(&path).map_err(read)?;
        let f = sys::open_read(&path).map_err(read)?;
        // a bad sector is damage as a wrong byte is: the look at each block finds what is still good
        let weak = |e: &io::Error| crate::copy::util::code_of(e) == "damaged";
        let start = match read_at(&f, 0, (HEAD as u64).min(size) as usize) {
            Err(e) if weak(&e) => Vec::new(),
            r => r.map_err(read)?,
        };
        let head = if start.len() == HEAD { Head::read(&start, magic::PACK) } else { Err(damaged("a pack is too short")) };
        let head = head.ok().filter(|h| h.same_store(&self.head) && h.id == *id);
        // the start of a pack is damaged: its values are those of the store and of its name
        let (head, good) = match head {
            Some(h) => (h, true),
            None => (Head { magic: magic::PACK, id: *id, class: 2, ..self.head }, false),
        };
        if good {
            match read_tail(&head, &self.keys, size, number, |at, n| read_at(&f, at, n)) {
                Ok(Some(list)) => return Ok((head.class, list, true)),
                Ok(None) => {}
                Err(e) if weak(&e) => {}
                Err(e) => return Err(read(e)),
            }
        }
        if size > MOST_PACK {
            return Ok((head.class, Vec::new(), false));
        }
        let (bytes, lost) = read_holes(size as usize, |at, n| read_at(&f, at, n)).map_err(read)?;
        let list = scan_pack(&head, &self.keys, &bytes, number);
        if let Some(e) = lost.filter(|_| list.is_empty()) {
            return Err(read(e));
        }
        let class = if good { head.class } else { u8::from(list.first().is_some_and(|e| e.kind != format::kind::DATA)) };
        Ok((class, list, false))
    }
}

fn not_store() -> Fail {
    Fail::new("not_store", "This folder has no backup of Conqueror.")
}

/// The head of the first pack that has a good one.
fn head_of_packs(dir: &Path) -> Result<Option<Head>, Fail> {
    for e in fs::read_dir(dir.join("packs")).into_iter().flatten().flatten() {
        for (name, _) in files_in(&e.path(), ".pack")? {
            let path = e.path().join(format!("{name}.pack"));
            let head = own_file(&path).and_then(|_| sys::open_read(&path)).and_then(|f| read_at(&f, 0, HEAD));
            if let Some(h) = head.ok().and_then(|b| Head::read(&b, magic::PACK).ok()) {
                return Ok(Some(Head { magic: magic::STORE, id: h.store, class: 0, ..h }));
            }
        }
    }
    Ok(None)
}

/// `00000012-1a2b3c4d`: the number of the version, and digits that nothing else has.
pub fn version_number(id: &str) -> Option<u32> {
    let (n, rest) = id.split_once('-')?;
    let ok = n.len() == 8 && n.bytes().all(|c| c.is_ascii_digit()) && rest.len() == 8 && rest.bytes().all(|c| c.is_ascii_hexdigit() && !c.is_ascii_uppercase());
    ok.then(|| n.parse().ok())?
}

#[derive(Clone)]
pub struct Version {
    pub id: String,
    pub n: u32,
    pub meta: Value,
    pub root: Refs,
    pub problems: Refs,
    /// The file of the version is damaged.
    pub bad: bool,
}
impl Version {
    /// A version from the bytes of its record.
    pub fn of(b: &[u8]) -> Option<Version> {
        let mut meta: Value = serde_json::from_slice(b).ok()?;
        let id = meta["id"].as_str()?.to_string();
        let v = Version { n: version_number(&id)?, id, root: Refs::from_json(&meta["root"])?, problems: Refs::from_json(&meta["problems"])?, meta: Value::Null, bad: false };
        let m = meta.as_object_mut()?;
        m.remove("root");
        m.remove("problems");
        Some(Version { meta, ..v })
    }
    pub fn windows(&self) -> bool {
        self.meta["system"] == "windows"
    }
    pub fn sep(&self) -> u8 {
        if self.windows() { b'\\' } else { b'/' }
    }
    pub fn name(&self) -> &str {
        self.meta["name"].as_str().unwrap_or("")
    }
    /// The PC that made the version.
    pub fn machine(&self) -> &str {
        self.meta["machine"].as_str().unwrap_or("")
    }
    pub fn made(&self) -> i64 {
        self.meta["made"].as_i64().unwrap_or(0)
    }
    pub fn complete(&self) -> bool {
        !self.bad && self.meta["complete"] == true
    }
}

// ---- the index

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PackInfo {
    pub id: Uid,
    pub class: u8,
    pub size: u64,
}

/// All blocks of a store, in the order of their IDs.
#[derive(Default)]
pub struct Index {
    pub packs: Vec<PackInfo>,
    pub entries: Vec<Entry>,
    /// Packs that have a problem, and the text for a person.
    pub notes: Vec<(Uid, &'static str)>,
    /// The packs that no index file had.
    pub fresh: usize,
    /// The index files that this comes from.
    pub files: Vec<(String, u64)>,
}

impl Index {
    /// Reads the index files. A pack that is in none of them gives its own list, so the index files are only a faster way.
    pub fn load(store: &Store, clean: bool, rebuild: bool, alive: &dyn Fn() -> Result<(), Fail>) -> Result<Index, Fail> {
        Index::without(store, &store.marks(), clean, rebuild, alive)
    }
    /// The same without some blocks: their pack and their place in it.
    pub fn without(store: &Store, marks: &HashSet<(Uid, u32)>, clean: bool, rebuild: bool, alive: &dyn Fn() -> Result<(), Fail>) -> Result<Index, Fail> {
        let disk = store.packs(clean)?;
        let mut ix = Index { files: store.index_files()?, ..Default::default() };
        let mut known: HashSet<Uid> = HashSet::with_capacity(disk.len());
        if !rebuild {
            for (name, _) in ix.files.clone() {
                alive()?;
                let bytes = match read_small(&store.index_path(&name)) {
                    Err(e) if e.code == "gone" || e.code == "damaged" => continue,
                    r => r?,
                };
                if let Ok((_, body)) = open_whole(&bytes, magic::INDEX, &store.head, &store.keys) {
                    ix.take(&body, &disk, &mut known);
                }
            }
        }
        for (id, size) in &disk {
            if known.contains(id) {
                continue;
            }
            alive()?;
            let n = ix.packs.len() as u32;
            match store.entries_of(id, *size, n) {
                Ok((class, entries, good)) => {
                    if !good {
                        ix.notes.push((*id, "This pack is damaged. Conqueror uses the blocks that are still good."));
                    }
                    ix.packs.push(PackInfo { id: *id, class, size: *size });
                    ix.entries.extend(entries);
                    // a list that a look at each block made does not go into an index file: a check has to see the damage again
                    ix.fresh += usize::from(good);
                }
                Err(e) if e.code == "damaged" => ix.notes.push((*id, "The drive can't read this pack.")),
                Err(e) => return Err(e),
            }
        }
        if !marks.is_empty() {
            let packs = &ix.packs;
            ix.entries.retain(|e| !marks.contains(&(packs[e.pack as usize].id, e.at)));
        }
        ix.sort();
        Ok(ix)
    }

    /// The packs of one index file. A pack that is away, or that has another size, does not count.
    fn take(&mut self, mut b: &[u8], disk: &HashMap<Uid, u64>, known: &mut HashSet<Uid>) {
        while let Some((h, rest)) = b.split_first_chunk::<29>() {
            let id: Uid = h[..16].try_into().unwrap_or_default();
            let size = u64::from_le_bytes(h[17..25].try_into().unwrap_or_default());
            let count = u32::from_le_bytes([h[25], h[26], h[27], h[28]]) as usize;
            let Some((list, rest)) = rest.split_at_checked(entries_size(count)) else { return };
            b = rest;
            if disk.get(&id) != Some(&size) || known.contains(&id) {
                continue;
            }
            let Some(entries) = read_entries(list, self.packs.len() as u32, size) else { return };
            known.insert(id);
            self.packs.push(PackInfo { id, class: h[16], size });
            self.entries.extend(entries);
        }
    }

    fn sort(&mut self) {
        self.entries.sort_unstable_by(|a, b| a.id.cmp(&b.id).then(a.pack.cmp(&b.pack)));
        self.entries.dedup_by(|a, b| a.id == b.id);
        self.entries.shrink_to_fit();
    }

    pub fn at(&self, id: &Id) -> Option<usize> {
        self.entries.binary_search_by(|e| e.id.cmp(id)).ok()
    }
    pub fn find(&self, id: &Id) -> Option<&Entry> {
        self.at(id).map(|i| &self.entries[i])
    }
    pub fn has(&self, id: &Id) -> bool {
        self.at(id).is_some()
    }
}

// ---- reads of blocks

type Opened = (Uid, Arc<(File, Head)>);

pub struct Reader {
    pub store: Arc<Store>,
    index: RwLock<Arc<Index>>,
    files: Mutex<VecDeque<Opened>>,
    blocks: Mutex<VecDeque<(Id, Arc<Vec<u8>>)>>,
    again: AtomicBool,
}
impl Reader {
    pub fn new(store: Arc<Store>, index: Arc<Index>) -> Reader {
        Reader { store, index: RwLock::new(index), files: Mutex::default(), blocks: Mutex::default(), again: AtomicBool::new(false) }
    }
    pub fn index(&self) -> Arc<Index> {
        self.index.read().unwrap_or_else(|e| e.into_inner()).clone()
    }

    fn pack(&self, id: &Uid) -> Result<Arc<(File, Head)>, Fail> {
        let mut files = self.files.lock().unwrap_or_else(|e| e.into_inner());
        if let Some(f) = files.iter().find(|f| f.0 == *id) {
            return Ok(f.1.clone());
        }
        let path = self.store.pack_path(id);
        let read = |e: io::Error| fail_of(&e, "read");
        own_file(&path).map_err(read)?;
        let f = sys::open_read(&path).map_err(read)?;
        let head = Head::read(&read_at(&f, 0, HEAD).map_err(read)?, magic::PACK).ok().filter(|h| h.same_store(&self.store.head) && h.id == *id);
        let head = head.unwrap_or(Head { magic: magic::PACK, id: *id, ..self.store.head });
        let opened = Arc::new((f, head));
        files.push_front((*id, opened.clone()));
        files.truncate(16);
        Ok(opened)
    }

    /// The bytes of the block, checked by their hash.
    pub fn read(&self, index: &Index, e: &Entry) -> Result<Vec<u8>, Fail> {
        let id = index.packs[e.pack as usize].id;
        let p = self.pack(&id)?;
        let stored = read_at(&p.0, u64::from(e.at), e.len as usize).map_err(|e| if e.kind() == io::ErrorKind::UnexpectedEof { damaged("a pack is too short") } else { fail_of(&e, "read") })?;
        format::decode(&p.1, &self.store.keys, e, stored).map_err(damaged)
    }

    pub fn get(&self, id: &Id) -> Result<Arc<Vec<u8>>, Fail> {
        if let Some(b) = self.blocks.lock().unwrap_or_else(|e| e.into_inner()).iter().find(|b| b.0 == *id) {
            return Ok(b.1.clone());
        }
        loop {
            let index = self.index();
            let Some(e) = index.find(id) else { return Err(damaged("a block is missing")) };
            match self.read(&index, e) {
                Ok(b) => {
                    let b = Arc::new(b);
                    if b.len() <= 512 << 10 {
                        let mut blocks = self.blocks.lock().unwrap_or_else(|e| e.into_inner());
                        blocks.push_front((*id, b.clone()));
                        blocks.truncate(24);
                    }
                    return Ok(b);
                }
                // a prune on another PC wrote this block into a new pack: the index tells where
                Err(f) if f.code == "gone" && !self.again.swap(true, Ordering::Relaxed) => {
                    let new = Index::load(&self.store, false, false, &|| Ok(()))?;
                    *self.index.write().unwrap_or_else(|e| e.into_inner()) = Arc::new(new);
                }
                Err(f) => return Err(f),
            }
        }
    }

    /// The IDs of the blocks of some bytes.
    pub fn ids(&self, refs: &Refs) -> Result<Vec<Id>, Fail> {
        if !refs.deep {
            return Ok(refs.ids.clone());
        }
        let mut out = Vec::new();
        for id in &refs.ids {
            let b = self.get(id)?;
            let (ids, rest) = b.as_chunks::<32>();
            if !rest.is_empty() {
                return Err(damaged("the list of the blocks of a file is wrong"));
            }
            out.extend_from_slice(ids);
        }
        Ok(out)
    }
    /// All bytes of an extended attribute.
    #[cfg(unix)]
    pub fn bytes(&self, refs: &Refs) -> Result<Vec<u8>, Fail> {
        let mut out = Vec::new();
        for id in self.ids(refs)? {
            out.extend_from_slice(&self.get(&id)?);
        }
        Ok(out)
    }
    /// The store has each block of these bytes.
    pub fn has(&self, index: &Index, refs: &Refs) -> bool {
        refs.ids.iter().all(|i| index.has(i)) && (!refs.deep || self.ids(refs).is_ok_and(|ids| ids.iter().all(|i| index.has(i))))
    }
}

// ---- the lock

/// One process at a time changes a store. The system holds the lock of the file, so a crash releases it. For a drive of the network that
/// does not do this, the holder also writes a sign of life.
pub struct Lock {
    end: Option<Sender<()>>,
    thread: Option<std::thread::JoinHandle<()>>,
}
impl Lock {
    pub fn take(dir: &Path, hooks: &Hooks, alive: &dyn Fn() -> Result<(), Fail>) -> Result<Lock, Fail> {
        let path = dir.join(LOCK);
        let busy = |who: &str| {
            let who = if who.is_empty() || who == sys::machine() { "Another Conqueror".to_string() } else { format!("Conqueror on {who}") };
            Fail::new("busy", format!("{who} works with this backup."))
        };
        let look = |f: &mut File| -> Value {
            let mut b = Vec::new();
            let _ = f.rewind().and_then(|()| f.take(4096).read_to_end(&mut b));
            serde_json::from_slice(&b).unwrap_or_default()
        };
        if sys::stat(&path).is_ok_and(|i| i.kind != Kind::File) {
            return Err(damaged("a link or a folder is where the lock must be"));
        }
        let mut f = match sys::lock_shown(&path) {
            Ok(f) => f,
            Err(e) => {
                let f = fail_of(&e, "write");
                let held = f.code == "in_use" || e.kind() == io::ErrorKind::WouldBlock;
                return Err(if held { busy(File::open(&path).map(|mut f| look(&mut f)).unwrap_or_default()["machine"].as_str().unwrap_or("")) } else { f });
            }
        };
        // the holder did not say that it ended: it crashed, or this drive has no real locks
        let old = look(&mut f);
        let who = old["machine"].as_str().unwrap_or("").to_string();
        if !who.is_empty() && who != sys::machine() {
            let until = Instant::now() + hooks.lock_wait.unwrap_or(BEAT * 3);
            while Instant::now() < until {
                alive()?;
                std::thread::sleep(Duration::from_millis(50));
                if look(&mut f)["beat"] != old["beat"] {
                    return Err(busy(&who));
                }
            }
        }
        let (end, wait) = channel::<()>();
        let mut beat = 0u64;
        let mut say = move |f: &mut File, end: bool| -> io::Result<()> {
            beat += 1;
            let text = if end { String::new() } else { json!({"machine": sys::machine(), "pid": std::process::id(), "from": now_ms(), "beat": beat}).to_string() };
            f.rewind()?;
            f.write_all(text.as_bytes())?;
            f.set_len(text.len() as u64)?;
            f.sync_data()
        };
        say(&mut f, false).map_err(|e| fail_of(&e, "write"))?;
        let thread = std::thread::spawn(move || loop {
            match wait.recv_timeout(BEAT) {
                Err(RecvTimeoutError::Timeout) => {
                    let _ = say(&mut f, false);
                }
                _ => {
                    let _ = say(&mut f, true);
                    sys::unlock(&f);
                    return;
                }
            }
        });
        Ok(Lock { end: Some(end), thread: Some(thread) })
    }
}
impl Drop for Lock {
    fn drop(&mut self) {
        self.end = None;
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A bad sector costs its own bytes only. Another error of the drive stops the read.
    #[test]
    fn a_read_around_a_bad_sector() {
        let data: Vec<u8> = (0..3u32 << 20).map(|i| (i % 251) as u8 + 1).collect();
        let bad = (2 << 20) + 5000;
        let crc = if cfg!(windows) { 23 } else { 5 };
        let read = |code: i32| {
            read_holes(data.len(), |at, n| {
                let range = at as usize..at as usize + n;
                if range.contains(&bad) { Err(io::Error::from_raw_os_error(code)) } else { Ok(data[range].to_vec()) }
            })
        };
        let (got, lost) = read(crc).unwrap();
        assert!(lost.is_some() && got.len() == data.len());
        let hole = bad / 4096 * 4096..(bad / 4096 + 1) * 4096;
        assert!((0..data.len()).all(|i| got[i] == if hole.contains(&i) { 0 } else { data[i] }));
        assert!(read(if cfg!(windows) { 1167 } else { 19 }).is_err());
    }

    /// A program that starts at the end of a job has a copy of all open files for a moment. The lock must not stay in this copy.
    #[cfg(unix)]
    #[test]
    fn the_lock_ends_with_its_job() {
        let dir = std::env::temp_dir().join(format!("conqueror-lock-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let take = || Lock::take(&dir, &Hooks::default(), &|| Ok(()));
        let lock = take().unwrap();
        assert_eq!(take().err().unwrap().code, "busy");
        let at = fs::canonicalize(dir.join(LOCK)).unwrap();
        let fd = fs::read_dir("/proc/self/fd").unwrap().flatten().find(|e| fs::read_link(e.path()).is_ok_and(|l| l == at)).unwrap();
        // SAFETY: the calls only take numbers.
        let copy = unsafe { libc::dup(fd.file_name().to_str().unwrap().parse().unwrap()) };
        assert!(copy >= 0);
        drop(lock);
        let again = take();
        unsafe { libc::close(copy) };
        assert!(again.is_ok(), "{:?}", again.err().map(|e| e.code));
        drop(again);
        fs::remove_dir_all(&dir).unwrap();
    }

    /// `cargo test --release --lib three_million -- --ignored --nocapture`: the index of 2 TB or of some million files.
    #[test]
    #[ignore]
    fn three_million_blocks() {
        fn memory(what: &str, t: Instant) {
            #[cfg(windows)]
            let text = {
                let script = format!("$p = Get-Process -Id {}; '{{0:n0}} MiB, peak {{1:n0}} MiB' -f ($p.WorkingSet64 / 1MB), ($p.PeakWorkingSet64 / 1MB)", std::process::id());
                String::from_utf8(std::process::Command::new("powershell").args(["-NoProfile", "-Command", &script]).output().unwrap().stdout).unwrap()
            };
            #[cfg(unix)]
            let text = fs::read_to_string("/proc/self/status").unwrap().lines().filter(|l| l.starts_with("VmHWM") || l.starts_with("VmRSS")).collect::<String>();
            println!("{what}: {:.1} s, {}", t.elapsed().as_secs_f64(), text.trim());
        }
        let dir = std::env::temp_dir().join(format!("cq-copy-index-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let place = Place { dir: dir.clone(), password: None, id: None };
        let alive = || Ok(());
        let (store, lock) = Store::open_to_change(&place, &Hooks::default(), true, &alive).unwrap();
        let mut packs = Vec::new();
        for p in 0..10_000u32 {
            let id: Uid = blake3::hash(&p.to_le_bytes()).as_bytes()[..16].try_into().unwrap();
            let path = store.pack_path(&id);
            fs::create_dir_all(path.parent().unwrap()).unwrap();
            fs::write(&path, [0; 512]).unwrap();
            let list: Vec<Entry> = (0..300u32).map(|i| Entry { id: *blake3::hash(&[p.to_le_bytes(), i.to_le_bytes()].concat()).as_bytes(), pack: p, at: 400, len: 50, size: 50, kind: 1, flag: 0 }).collect();
            packs.push((PackInfo { id, class: 0, size: 512 }, list));
        }
        store.write_index(packs.iter().map(|(p, l)| (p, l.into()))).unwrap();
        drop(packs);
        memory("before", Instant::now());
        let t = Instant::now();
        let ix = Index::load(&store, true, false, &alive).unwrap();
        assert_eq!(ix.entries.len(), 3_000_000);
        memory("load", t);
        drop(ix);
        let t = Instant::now();
        super::super::care::join_index(&store).unwrap();
        memory("join", t);
        drop(lock);
        for e in fs::read_dir(dir.join("index")).unwrap().flatten() {
            remove(&e.path()).unwrap();
        }
        remove(&dir.join(STORE)).unwrap();
        fs::remove_dir_all(&dir).unwrap();
    }
}
