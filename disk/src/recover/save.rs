//! `peek` and `recover_files`: the content of files that a search found. The files go to a folder on another disk, never to the source.
use std::collections::{HashMap, HashSet};
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, OnceLock};
use std::time::{Duration, Instant};

use serde_json::{json, Value};
use sha2::{Digest, Sha256};

use super::files::{How, Item, Volume};
use super::{base64, carve, flag, formats, texts, Filter, Source};
use crate::dev::{read_bytes, Dev};
use crate::image::browse::safe_name;
use crate::image::out::{rename_new, space};
use crate::image::{hex, is_zero};
use crate::job::{Fail, Job};

/// The most bytes of one `peek`: the line of the answer has them as base64.
const PEEK: u64 = 40 << 10;
const PIECE: usize = 1 << 20;
const MOST: usize = 2_000_000;
const HASHES: &str = "Recovered files.sha256";

/// Where the content of the items is.
struct Reader {
    dev: Arc<dyn Dev>,
    volume: Option<Volume>,
}

impl Reader {
    fn plain(&self, i: &Item, offset: u64, buf: &mut [u8]) -> Result<(), Fail> {
        match &self.volume {
            Some(v) => {
                let mut at = 0;
                while at < buf.len() {
                    match v.fs.read_file(&i.entry, offset + at as u64, &mut buf[at..])? {
                        0 => return Err(Fail::new("damaged", "The file is shorter than its size.")),
                        n => at += n,
                    }
                }
                Ok(())
            }
            None => {
                let place = i.entry.extents.first().and_then(|x| x.offset).unwrap_or(0);
                buf.copy_from_slice(&read_bytes(&*self.dev, place + offset, buf.len())?);
                Ok(())
            }
        }
    }

    /// Reads a range of a file. What the disk can't read is zeros. The result is the number of bytes that are not from the file.
    fn read(&self, i: &Item, offset: u64, buf: &mut [u8], alive: &dyn Fn() -> Result<(), Fail>) -> Result<u64, Fail> {
        let end = offset + buf.len() as u64;
        let mut bad = self.volume.as_ref().map_or(0, |v| v.lost_bytes(&i.entry, offset, end));
        let Err(e) = self.plain(i, offset, buf) else { return Ok(bad) };
        if !matches!(e.code, "io" | "damaged") {
            return Err(e);
        }
        // one bad sector costs only its own bytes
        for small in [64usize << 10, 512] {
            if buf.len() <= small {
                continue;
            }
            for (n, piece) in buf.chunks_mut(small).enumerate() {
                alive()?;
                let at = offset + (n * small) as u64;
                if self.plain(i, at, piece).is_err() {
                    if small == 512 {
                        piece.fill(0);
                        bad += piece.len() as u64;
                    } else {
                        for (m, one) in piece.chunks_mut(512).enumerate() {
                            if self.plain(i, at + (m * 512) as u64, one).is_err() {
                                one.fill(0);
                                bad += one.len() as u64;
                            }
                        }
                    }
                }
            }
            return Ok(bad.min(buf.len() as u64));
        }
        buf.fill(0);
        Ok(buf.len() as u64)
    }
}

pub fn peek(job: &Job) -> Result<Value, Fail> {
    job.only(&["part", "image", "id", "offset"])?;
    let id = job.text("id")?;
    let offset = job.num("offset", 0)?;
    let source = Source::open(job)?;
    let (dev, ..) = source.part(job)?;
    let gone = || Fail::new("gone", "The file isn't there any more. Search again.");
    let (item, reader) = if id.starts_with('c') {
        (carve::by_id(&dev, id).ok_or_else(gone)?, Reader { dev, volume: None })
    } else {
        let mut v = Volume::open(dev.clone(), false, &mut |_, _, _| job.alive())?;
        (v.by_id(id).ok_or_else(gone)?, Reader { dev, volume: Some(v) })
    };
    let size = item.entry.size;
    let mut buf = vec![0; size.saturating_sub(offset).min(PEEK) as usize];
    let bad = if buf.is_empty() { 0 } else { reader.read(&item, offset, &mut buf, &|| job.alive())? };
    Ok(json!({"size": size, "offset": offset, "bad_bytes": bad, "data": base64(&buf)}))
}

/// The files that this process wrote: the source and the target folder -> the id of a file -> its path.
type Written = Mutex<HashMap<String, HashMap<String, PathBuf>>>;
fn written() -> &'static Written {
    static LIST: OnceLock<Written> = OnceLock::new();
    LIST.get_or_init(Default::default)
}

/// A name from a damaged file system as a name that each target can take.
pub fn tidy(name: &str) -> String {
    let mut s: String = name.chars().map(|c| if c < ' ' || c == '\u{7f}' || "/\\:*?\"<>|".contains(c) { '_' } else { c }).collect();
    s.truncate(s.trim_end_matches(['.', ' ']).len());
    // a long name keeps its ending
    if s.len() > 200 {
        let end = s.rsplit_once('.').map(|(_, e)| format!(".{e}")).filter(|e| e.len() <= 20).unwrap_or_default();
        let mut n = 200 - end.len();
        while !s.is_char_boundary(n) {
            n -= 1;
        }
        s.truncate(n);
        s.truncate(s.trim_end_matches(['.', ' ']).len());
        s.push_str(&end);
    }
    if s.is_empty() {
        s = "_".into();
    }
    if safe_name(&s) { s } else { format!("_{s}") }
}

fn numbered(name: &str, n: u32) -> String {
    match name.rsplit_once('.') {
        _ if n == 1 => name.to_string(),
        Some((s, e)) if !s.is_empty() => format!("{s} ({n}).{e}"),
        _ => format!("{name} ({n})"),
    }
}

struct Temp(PathBuf);
impl Drop for Temp {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.0);
    }
}

struct Save<'a> {
    job: &'a Job,
    reader: Reader,
    to: PathBuf,
    key: String,
    keep: bool,
    fat32: bool,
    free: u64,
    hashes: Option<File>,
    /// The folders that this request made or proved, by their path in the source.
    folders: HashMap<String, PathBuf>,
    temp: u64,
    said: Instant,
    total: u64,
    done: u64,
    files: u64,
    bytes: u64,
    bad: u64,
}

fn short(s: &str) -> String {
    s.chars().take(1000).collect()
}

fn hash_of(path: &Path) -> io::Result<[u8; 32]> {
    let mut f = File::open(path)?;
    let mut h = Sha256::new();
    let mut buf = vec![0; PIECE];
    loop {
        match f.read(&mut buf)? {
            0 => return Ok(h.finalize().into()),
            n => h.update(&buf[..n]),
        }
    }
}

impl Save<'_> {
    fn path_of(i: &Item) -> String {
        match (i.lost, i.folder.is_empty()) {
            (true, true) => "Lost".to_string(),
            (true, false) => format!("Lost/{}", i.folder),
            _ => i.folder.clone(),
        }
    }

    fn say(&mut self, i: &Item) {
        if self.said.elapsed() >= Duration::from_millis(100) {
            self.said = Instant::now();
            self.job.event("progress", json!({"phase": "copy", "done": self.done, "total": self.total, "files": self.files, "file": short(&i.name)}));
        }
    }

    fn problem(&mut self, i: &Item, bad: u64, e: Option<&Fail>) {
        self.bad += 1;
        let folder = Self::path_of(i);
        let path = if folder.is_empty() { i.name.clone() } else { format!("{folder}/{}", i.name) };
        let mut v = json!({"file": i.id, "path": short(&path), "ok": e.is_none(), "bad_bytes": bad});
        if let Some(e) = e {
            v["code"] = json!(e.code);
            v["text"] = json!(short(&e.text));
        }
        self.job.row(v);
    }

    /// The target folder of a file. A link in the target is never followed.
    fn folder(&mut self, i: &Item) -> Result<PathBuf, Fail> {
        if !self.keep {
            return Ok(self.to.clone());
        }
        let path = Self::path_of(i);
        if let Some(p) = self.folders.get(&path) {
            return Ok(p.clone());
        }
        let mut at = self.to.clone();
        // a very deep path is damage, and no program could open it
        for name in path.split('/').filter(|p| !p.is_empty() && *p != ".").take(100) {
            let name = tidy(name);
            let mut made = None;
            for n in 1..1000 {
                let p = at.join(numbered(&name, n));
                match fs::create_dir(&p) {
                    Ok(()) => made = Some(p),
                    Err(e) if e.kind() == io::ErrorKind::AlreadyExists => {
                        if p.symlink_metadata().is_ok_and(|m| m.is_dir() && !m.is_symlink()) {
                            made = Some(p);
                        }
                    }
                    Err(e) => return Err(e.into()),
                }
                if made.is_some() {
                    break;
                }
            }
            at = made.ok_or_else(|| Fail::new("exists", "Too many files have this name."))?;
        }
        if self.folders.len() < 1 << 20 {
            self.folders.insert(path, at.clone());
        }
        Ok(at)
    }

    fn one(&mut self, i: &Item) -> Result<u64, Fail> {
        // a request for a file that is there already, from a list in more than one request
        let old = written().lock().unwrap().get(&self.key).and_then(|m| m.get(&i.id).cloned());
        if old.is_some_and(|p| p.symlink_metadata().is_ok_and(|m| m.is_file() && m.len() == i.entry.size)) {
            self.done += i.entry.size;
            return Ok(0);
        }
        if self.fat32 && i.entry.size > u64::from(u32::MAX) {
            return Err(Fail::new("too_large", "The target is FAT32, which can't hold a file of 4 GB or more."));
        }
        if i.entry.size > self.free {
            return Err(Fail::new("no_room", "The file is larger than the free space."));
        }
        let folder = self.folder(i)?;
        let (mut out, temp) = loop {
            self.temp += 1;
            let p = folder.join(format!(".cq-recover-{}-{}.part", std::process::id(), self.temp));
            match OpenOptions::new().write(true).create_new(true).open(&p) {
                Ok(f) => break (f, Temp(p)),
                Err(x) if x.kind() == io::ErrorKind::AlreadyExists && self.temp < 1 << 40 => {}
                Err(x) => return Err(x.into()),
            }
        };
        let mut hash = Sha256::new();
        let mut buf = vec![0; PIECE.min(i.entry.size.max(1) as usize)];
        let (mut at, mut bad, mut holes) = (0u64, 0u64, false);
        let before = self.done;
        while at < i.entry.size {
            self.job.alive()?;
            let n = (i.entry.size - at).min(buf.len() as u64) as usize;
            let job = self.job;
            bad += match self.reader.read(i, at, &mut buf[..n], &|| job.alive()) {
                Ok(b) => b,
                Err(e) => {
                    self.done = before + i.entry.size;
                    return Err(e);
                }
            };
            hash.update(&buf[..n]);
            // zeros become a hole where the file system permits it
            if is_zero(&buf[..n]) {
                out.seek(SeekFrom::Current(n as i64))?;
                holes = true;
            } else {
                out.write_all(&buf[..n])?;
            }
            at += n as u64;
            self.done += n as u64;
            self.say(i);
        }
        if holes {
            out.set_len(i.entry.size)?;
        }
        if let Some(t) = i.entry.modified {
            let d = Duration::from_secs(t.unsigned_abs());
            let t = if t < 0 { std::time::UNIX_EPOCH.checked_sub(d) } else { std::time::UNIX_EPOCH.checked_add(d) };
            let _ = t.map(|t| out.set_modified(t));
        }
        drop(out);
        let hash: [u8; 32] = hash.finalize().into();
        let name = tidy(&i.name);
        for n in 1..100_000 {
            let to = folder.join(numbered(&name, n));
            match rename_new(&temp.0, &to) {
                Ok(()) => {
                    self.keep_name(i, &to);
                    self.bytes += i.entry.size;
                    if let Some(f) = &mut self.hashes {
                        let rest = to.strip_prefix(&self.to).unwrap_or(&to).to_string_lossy().replace('\\', "/");
                        f.write_all(format!("{} *{rest}\n", hex(&hash)).as_bytes())?;
                    }
                    return Ok(bad);
                }
                Err(x) if x.kind() == io::ErrorKind::AlreadyExists => {
                    // the same file from an earlier session. A different file of this session keeps its own copy.
                    let other = written().lock().unwrap().get(&self.key).is_some_and(|m| m.values().any(|p| *p == to));
                    let same = !other && to.symlink_metadata().is_ok_and(|m| m.is_file() && m.len() == i.entry.size) && hash_of(&to).is_ok_and(|h| h == hash);
                    if same {
                        self.keep_name(i, &to);
                        return Ok(bad);
                    }
                }
                Err(x) => return Err(x.into()),
            }
        }
        Err(Fail::new("exists", "Too many files have this name."))
    }

    fn keep_name(&self, i: &Item, to: &Path) {
        written().lock().unwrap().entry(self.key.clone()).or_default().insert(i.id.clone(), to.to_path_buf());
    }
}

/// The target folder: it exists, it is not on the source disk, and its path has no links.
fn target(job: &Job, source: &Source) -> Result<PathBuf, Fail> {
    let text = job.text("to")?;
    let p = Path::new(text);
    if !p.is_absolute() || text.starts_with(r"\\.\") || text.starts_with("//./") || text.starts_with(r"\\?\GLOBALROOT") {
        return Err(Fail::protocol("The path of the target folder is not valid."));
    }
    let real = fs::canonicalize(p)?;
    if !real.is_dir() {
        return Err(Fail::protocol("The target is not a folder."));
    }
    if let Some(d) = &source.disk {
        crate::rescue::target::refuse_same_disk(&real, d).map_err(|e| {
            if e.text.starts_with("The image") {
                Fail::new(e.code, "The files would be on the disk that Conqueror recovers them from. Choose a folder on another disk.")
            } else {
                e
            }
        })?;
    }
    Ok(real)
}

pub fn run(job: &Job) -> Result<Value, Fail> {
    job.only(&["part", "image", "items", "all_of", "how", "types", "to", "keep_folders", "hashes"])?;
    let items = texts(&job.args, "items")?;
    let all = job.args.get("all_of").filter(|v| !v.is_null());
    if items.is_some() == all.is_some() {
        return Err(Fail::protocol("The request needs either items or all_of."));
    }
    let (keep, hashes) = (flag(&job.args, "keep_folders")?, flag(&job.args, "hashes")?);
    let filter = Filter::read(all)?;
    let types = formats::choose(texts(&job.args, "types")?.as_deref())?;
    let how = if all.is_some() { Some(super::files::how(job)?) } else { None };
    let source = Source::open(job)?;
    let (dev, start, length) = source.part(job)?;
    let to = target(job, &source)?;
    let mut tick = |phase: &str, done: u64, total: u64| {
        job.progress(phase, done, total, 0);
        job.alive()
    };

    let mut list: Vec<Item> = Vec::new();
    let too_many = || Fail::new("too_large", "The request has too many files.");
    let mut missing: Vec<String> = Vec::new();
    let mut volume = None;
    if let Some(ids) = items {
        let mut left: HashSet<String> = HashSet::new();
        for id in ids {
            if !id.starts_with('c') {
                left.insert(id);
            } else if let Some(i) = carve::by_id(&dev, &id) {
                list.push(i);
            } else {
                missing.push(id);
            }
        }
        if !left.is_empty() && !list.is_empty() {
            return Err(Fail::protocol("The items are from two different searches."));
        }
        if !left.is_empty() {
            let mut v = Volume::open(dev.clone(), true, &mut tick)?;
            let result = v.items(None, false, &mut tick, &mut |_, i| {
                if left.remove(&i.id) {
                    list.push(i);
                }
                if left.is_empty() { Err(Fail::new("enough", "")) } else { Ok(()) }
            });
            result.or_else(|e| if e.code == "enough" { Ok(()) } else { Err(e) })?;
            volume = Some(v);
            missing.extend(left);
        }
    } else if how == Some(How::Types) {
        let mut full = false;
        carve::find(&dev, &types, &mut tick, &mut |i| {
            full |= list.len() >= MOST;
            if !full && filter.takes(&i) {
                list.push(i);
            }
        })?;
        if full {
            return Err(too_many());
        }
    } else {
        let mut v = Volume::open(dev.clone(), true, &mut tick)?;
        v.items(Some(how == Some(How::Deleted)), true, &mut tick, &mut |_, i| {
            if filter.takes(&i) {
                list.push(i);
            }
            if list.len() > MOST { Err(too_many()) } else { Ok(()) }
        })?;
        volume = Some(v);
    }
    // the order of the disk is the fastest one
    list.sort_by_key(|i| i.entry.extents.iter().find_map(|x| x.offset));

    let (free, fat32) = space(&to)?;
    let key = format!("{}|{start}|{length}|{}", source.key, to.display());
    let done_before: HashSet<String> = written().lock().unwrap().get(&key).map(|m| m.keys().cloned().collect()).unwrap_or_default();
    // a size from a damaged file system can be wrong: a file that can't fit is a problem of that file only
    let need: u64 = list.iter().filter(|i| i.entry.size <= free && !done_before.contains(&i.id)).fold(0, |n, i| n.saturating_add(i.entry.size));
    if need > free {
        return Err(Fail::new("no_space", "There isn't enough free space for these files."));
    }
    let hashes = if hashes {
        let p = to.join(HASHES);
        if p.symlink_metadata().is_ok_and(|m| !m.is_file()) {
            return Err(Fail::new("exists", "The name of the hash file is in use."));
        }
        Some(OpenOptions::new().append(true).create(true).open(p)?)
    } else {
        None
    };
    let total = list.iter().map(|i| i.entry.size).filter(|n| *n <= free).fold(0, u64::saturating_add);
    let long_ago = Instant::now().checked_sub(Duration::from_secs(1)).unwrap_or_else(Instant::now);
    let mut s = Save { job, reader: Reader { dev, volume }, to, key, keep, fat32, free, hashes, folders: HashMap::new(), temp: 0, said: long_ago, total, done: 0, files: 0, bytes: 0, bad: 0 };
    for id in missing {
        s.bad += 1;
        job.row(json!({"file": short(&id), "path": "", "ok": false, "bad_bytes": 0, "code": "gone", "text": "The file isn't there any more. Search again."}));
    }
    for i in &list {
        job.alive()?;
        match s.one(i) {
            Ok(bad) => {
                s.files += 1;
                if bad > 0 {
                    s.problem(i, bad, None);
                }
            }
            Err(e) if matches!(e.code, "stopped" | "no_space") => return Err(e),
            Err(e) => s.problem(i, i.entry.size, Some(&e)),
        }
    }
    Ok(json!({"files": s.files, "bytes": s.bytes, "bad": s.bad}))
}
