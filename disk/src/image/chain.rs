//! Chains of images: an incremental image has only the blocks that changed, and names its parent. This file finds a parent in the
//! folder, checks if a source fits to an earlier image, and joins images of a chain into a new one. It never changes an old file.
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use std::time::Instant;

use serde_json::{json, Value};

use super::cqimg::{self, files, CqImage, CqWriter, Head, Options, Origin, Parent, Start};
use super::make::{each_block, threads, Meter};
use super::out::{space, Outputs};
use super::{hex, Src};
use crate::dev::Dev;
use crate::job::{Fail, Job};
use crate::table::{self, Style};

/// The most images of one chain.
pub const MOST_CHAIN: usize = 200;
/// The most images that one folder can have for a search.
const MOST_FILES: usize = 5_000;

fn missing(name: &str) -> Fail {
    Fail::new("parent_gone", format!("The earlier image \"{name}\" is missing. Put it back into the folder of this image."))
}
pub(super) fn changed(name: &str) -> Fail {
    Fail::new("parent_changed", format!("The earlier image \"{name}\" isn't the one that this image needs."))
}

/// The ending of the images that a search in a folder looks at.
pub fn is_image(path: &Path) -> bool {
    path.extension().is_some_and(|e| e.eq_ignore_ascii_case("cqimg"))
}

/// The header and the trailer of an image, from all its files.
pub fn head(path: &Path) -> Result<Head, Fail> {
    Head::read(&Src::open_all(&files(path), false)?)
}

/// The images of a folder, sorted by their names. A link is not one of them.
pub fn images(folder: &Path) -> Result<Vec<PathBuf>, Fail> {
    let mut list = Vec::new();
    for e in fs::read_dir(folder)? {
        let e = e?;
        if is_image(&e.path()) && e.file_type()?.is_file() {
            list.push(e.path());
            if list.len() > MOST_FILES {
                return Err(Fail::new("too_large", "This folder has too many images."));
            }
        }
    }
    list.sort();
    Ok(list)
}

/// Finds parents in one folder. It reads the folder only when a file does not have its old name.
pub struct Finder {
    folder: PathBuf,
    /// A joined image comes before the one that it replaced.
    joined: bool,
    list: Option<Vec<(PathBuf, Head)>>,
}

impl Finder {
    pub fn new(folder: &Path, joined: bool) -> Finder {
        Finder { folder: folder.to_path_buf(), joined, list: None }
    }

    pub fn parent(&mut self, parent: &Parent) -> Result<PathBuf, Fail> {
        // the name comes from a file: it can't lead to another folder
        let plain = !parent.name.is_empty() && Path::new(&parent.name).file_name().is_some_and(|n| n.to_str() == Some(&parent.name)) && !parent.name.contains([':', '/', '\\']);
        let named = plain.then(|| self.folder.join(&parent.name)).filter(|p| p.symlink_metadata().is_ok_and(|m| m.is_file()));
        let mut fault = None;
        if let Some(path) = &named {
            match head(path) {
                Ok(h) if h.is(parent) && !self.joined => return Ok(path.clone()),
                Ok(_) => {}
                Err(e) => fault = Some(Fail::new(e.code, format!("The earlier image \"{}\": {}", parent.name, e.text))),
            }
        }
        if self.list.is_none() {
            // a file that is not an image, or that is damaged, is no parent
            self.list = Some(images(&self.folder)?.into_iter().filter_map(|p| head(&p).ok().map(|h| (p, h))).collect());
        }
        let list = self.list.as_deref().unwrap_or_default();
        let exact = list.iter().find(|(_, h)| (h.uuid, h.digest) == (parent.uuid, parent.digest));
        let mut joined = list.iter().filter(|(_, h)| h.stands_for(parent));
        // the newest join: no other image replaced it
        let newest = joined.clone().find(|(_, h)| !list.iter().any(|(_, o)| o.stands.contains(&(h.uuid, h.digest)))).or_else(|| joined.next());
        let found = if self.joined { newest.or(exact) } else { exact.or(newest) };
        if let Some((path, _)) = found {
            return Ok(path.clone());
        }
        // the same image with other content
        if let Some((path, _)) = list.iter().find(|(_, h)| h.uuid == parent.uuid) {
            return Err(changed(&path.file_name().unwrap_or_default().to_string_lossy()));
        }
        Err(fault.unwrap_or_else(|| missing(&parent.name)))
    }
}

fn file_name(path: &Path) -> Result<String, Fail> {
    path.file_name().and_then(|n| n.to_str()).map(str::to_string).ok_or_else(|| Fail::unsupported("The name of the earlier image isn't valid Unicode. Give it another name."))
}

/// A layer of an open chain as the parent of a new image.
fn as_parent(path: &Path, head: &Head) -> Result<Parent, Fail> {
    Ok(Parent { uuid: head.uuid, digest: head.digest, name: file_name(path)? })
}

/// The images of a chain for an answer. The names get shorter when the line would be too long.
pub fn describe(image: &CqImage) -> Value {
    let list = |most: usize| -> Value {
        let short = |p: &Path| p.file_name().unwrap_or_default().to_string_lossy().chars().take(most).collect::<String>();
        image.chain().map(|(p, h)| json!({"file": short(p), "uuid": hex(&h.uuid), "time": h.time, "size": h.file_size})).collect()
    };
    let full = list(255);
    if full.to_string().len() > 45_000 { list(20) } else { full }
}

/// The value that tells if two images are from the same disk. Zeros: the disk has no serial number.
pub fn source_id(disk: &Value) -> [u8; 16] {
    let text = |k: &str| disk[k].as_str().unwrap_or("").trim().to_string();
    let serial = text("serial");
    if serial.is_empty() {
        return [0; 16];
    }
    let all = json!(["cqimg source v1", text("model"), serial, disk["size"].as_u64()]).to_string();
    blake3::hash(all.as_bytes()).as_bytes()[..16].try_into().unwrap_or_default()
}

/// The earlier image of a new incremental image.
pub struct Base {
    pub image: CqImage,
    pub parent: Parent,
    pub path: PathBuf,
}

/// Opens the image `path`, or the full image at the end of its chain when `full` is true.
pub fn base(job: &Job, path: &Path, full: bool, target: &Path, password: Option<&str>) -> Result<Base, Fail> {
    if super::detect(path)? != "cqimg" {
        return Err(refuse(job, "format", "The earlier image isn't a Conqueror image."));
    }
    let same = match (path.parent().map(fs::canonicalize), target.parent().map(fs::canonicalize)) {
        (Some(Ok(a)), Some(Ok(b))) => a == b,
        _ => false,
    };
    if !same || path.is_symlink() {
        return Err(refuse(job, "folder", "An incremental image must be in the same folder as the earlier image."));
    }
    let mut image = CqImage::open(path, password, false)?;
    let mut path = path.to_path_buf();
    if full && image.chain().len() > 1 {
        path = image.chain().last().map(|l| l.0.to_path_buf()).unwrap_or(path);
        image = CqImage::open(&path, password, false)?;
    }
    if image.chain().len() >= MOST_CHAIN {
        return Err(refuse(job, "length", "The chain has 200 images. Join the images or make a new full image."));
    }
    if password.is_some() != image.head().encrypted {
        return Err(refuse(job, "password", "The earlier image has no password, so this one can't have one."));
    }
    let parent = as_parent(&path, image.head())?;
    Ok(Base { image, parent, path })
}

/// The refusal of an increment. The row has one word, so the caller can decide about a full image.
fn refuse(job: &Job, reason: &str, text: &str) -> Fail {
    job.row(json!({"reason": reason}));
    Fail::new("base", text)
}

/// The table of a disk as the check of an increment sees it: its own number, and the place of each partition.
fn table_of(dev: &dyn Dev) -> (Style, Vec<u8>, Vec<(u32, u64, u64)>) {
    let t = table::read(dev);
    let id = match t.style {
        Style::Gpt => t.gpt().map(|g| g.header.disk_guid.to_vec()),
        Style::Mbr => t.mbr.as_ref().map(|m| m.disk_signature.to_le_bytes().to_vec()),
        Style::None => None,
    };
    let mut parts: Vec<(u32, u64, u64)> = t.partitions(dev).iter().map(|p| (p.n, p.start, p.length)).collect();
    parts.sort_unstable();
    (t.style, id.unwrap_or_default(), parts)
}

impl Base {
    /// Refuses a source that is not the one of the earlier image. `disk`: the facts of the source.
    pub fn fits(&self, job: &Job, dev: &dyn Dev, disk: &Value) -> Result<(), Fail> {
        use super::Image;
        if dev.size() != self.image.size() {
            return Err(refuse(job, "size", "The disk has another size than in the earlier image."));
        }
        if self.image.info().block != cqimg::BLOCK {
            return Err(refuse(job, "format", "The earlier image has blocks of another size."));
        }
        if dev.sector() != self.image.sector() {
            return Err(refuse(job, "sector", "The disk has another sector size than in the earlier image."));
        }
        let info = self.image.info().meta;
        let text = |v: &Value, k: &str| v[k].as_str().unwrap_or("").trim().to_string();
        if ["model", "serial"].iter().any(|k| text(disk, k) != text(&info["disk"], k)) {
            return Err(refuse(job, "identity", "The earlier image is from another disk."));
        }
        let (now, then) = (table_of(dev), table_of(&self.image));
        if (now.0, &now.2) != (then.0, &then.2) {
            return Err(refuse(job, "layout", "The partitions of the disk changed since the earlier image."));
        }
        if now.1 != then.1 {
            return Err(refuse(job, "identity", "The earlier image is from another disk."));
        }
        Ok(())
    }

    /// True when the chain has this block already.
    pub fn has(&self, i: u64, hash: &[u8; 32]) -> bool {
        self.image.kind_of(i) == cqimg::DATA && self.image.hash_of(i) == *hash
    }

    /// The earlier image is still there and is still the same.
    pub fn still(&self) -> Result<(), Fail> {
        let folder = self.path.parent().unwrap_or(Path::new("."));
        for (path, h) in self.image.chain() {
            let name = file_name(path)?;
            if !Finder::new(folder, false).parent(&Parent { uuid: h.uuid, digest: h.digest, name: name.clone() }).is_ok_and(|p| p.is_file()) {
                return Err(missing(&name));
            }
        }
        Ok(())
    }

    pub fn origin(&self, source: [u8; 16]) -> Origin {
        Origin { parent: Some(self.parent.clone()), chain: Some(self.image.head().chain), source, time: None, stands: Vec::new() }
    }
}

/// A new image from the last `count` images of an open chain.
pub struct Join<'a> {
    pub image: &'a CqImage,
    pub count: usize,
    pub target: &'a Path,
    pub password: Option<&'a str>,
    pub part_size: u64,
}

pub struct Joined {
    pub uuid: [u8; 16],
    pub size: u64,
    pub file_size: u64,
    pub parts: u32,
    pub parent: Option<String>,
}

impl Join<'_> {
    /// The bytes that the new image needs for its blocks.
    fn need(&self) -> u64 {
        let i = self.image;
        (0..i.blocks()).filter(|n| i.layer_of(*n) < self.count).map(|n| i.stored(n) + 48).sum::<u64>() + 65536
    }

    /// Writes the new image, reads it again and gives it its name. The old files stay as they are.
    pub fn run(&self, job: &Job, paused: &(dyn Fn() -> bool + Sync)) -> Result<Joined, Fail> {
        let image = self.image;
        let head = image.head();
        let layers: Vec<(&Path, &Head)> = image.chain().collect();
        if self.count < 2 || self.count > layers.len() {
            return Err(Fail::protocol("A join needs two or more images of one chain."));
        }
        let folder = self.target.parent().filter(|p| !p.as_os_str().is_empty()).ok_or_else(|| Fail::protocol("The target has no folder."))?;
        let parent = layers.get(self.count).map(|(p, h)| as_parent(p, h)).transpose()?;
        if parent.is_some() && layers[0].0.parent().and_then(|p| fs::canonicalize(p).ok()) != fs::canonicalize(folder).ok() {
            return Err(Fail::protocol("An image that needs an earlier one must stay in its folder."));
        }
        let (free, fat32) = space(folder)?;
        let need = self.need();
        if need > free {
            return Err(Fail::new("no_space", "There isn't enough free space for the joined image."));
        }
        if fat32 && self.part_size == 0 && need > u64::from(u32::MAX) {
            return Err(Fail::new("too_large", "The target is FAT32, which can't hold a file of 4 GB or more."));
        }
        if self.part_size > 0 && need / self.part_size >= u64::from(cqimg::MOST_PARTS) {
            return Err(Fail::new("too_large", "The image needs too many parts."));
        }
        // the images after this one name the last image or one that it replaced
        let mut stands = vec![(head.uuid, head.digest)];
        stands.extend(head.stands.iter().copied());
        let mut meta = super::Image::info(image).meta;
        if let Some(m) = meta.as_object_mut() {
            m.remove("base");
            m.insert("joined".into(), json!(self.count));
        }
        let origin = Origin { parent, chain: Some(head.chain), source: head.source, time: Some(head.time), stands };
        let name = origin.parent.as_ref().map(|p| p.name.clone());
        let o = Options { size: image.size(), sector: image.sector(), level: 0, part_size: self.part_size, password: self.password.filter(|_| head.encrypted), meta: &meta, origin };
        let mut out = Outputs::default();
        let mut w = CqWriter::new(&mut out, self.target, &o)?;
        let (uuid, codec) = (w.uuid(), w.codec());
        let count = image.blocks();
        let mut meter = Meter::new(job, "write", image.size());
        // a group of blocks at a time: the threads pack them, and this one writes them in order
        let group = threads() as u64 * 2;
        let mut at = 0;
        while at < count {
            while paused() && job.alive().is_ok() {
                std::thread::sleep(std::time::Duration::from_millis(50));
            }
            job.alive()?;
            let end = (at + group).min(count);
            let done: Mutex<Vec<(u64, Result<cqimg::Packed, Fail>)>> = Mutex::default();
            let next = std::sync::atomic::AtomicU64::new(at);
            std::thread::scope(|s| {
                for _ in 0..threads() {
                    s.spawn(|| loop {
                        let i = next.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                        if i >= end {
                            break;
                        }
                        let p = if image.layer_of(i) < self.count { codec.repack(image, i) } else { codec.pack(i, cqimg::PARENT, None, image.hash_of(i)) };
                        done.lock().unwrap_or_else(|p| p.into_inner()).push((i, p));
                    });
                }
            });
            let mut list = done.into_inner().unwrap_or_else(|p| p.into_inner());
            list.sort_by_key(|p| p.0);
            if list.len() as u64 != end - at {
                return Err(Fail::new("engine", "The joined image is not complete."));
            }
            for (_, p) in list {
                w.block(&mut out, p?)?;
            }
            at = end;
            meter.at((at * u64::from(cqimg::BLOCK)).min(image.size()));
        }
        let parts = w.finish(&mut out)?;
        self.check(job, &out)?;
        let file_size = out.bytes();
        job.alive()?;
        out.commit()?;
        // the last proof: the new image opens under its name with the images that it needs
        if let Err(e) = CqImage::open(self.target, self.password, false).and_then(|n| self.same(&n)) {
            for p in files(self.target).iter().take(parts as usize) {
                let _ = fs::remove_file(p);
            }
            return Err(e);
        }
        Ok(Joined { uuid, size: image.size(), file_size, parts, parent: name })
    }

    /// The new files, read past the cache of the system: each block has the same kind and the same hash as in the chain.
    fn check(&self, job: &Job, out: &Outputs) -> Result<(), Fail> {
        let new = CqImage::open_paths(&out.parts(), self.password, true)?;
        let mut meter = Meter::new(job, "check", new.size());
        if new.blocks() != self.image.blocks() {
            return Err(wrong(0));
        }
        each_block(job, &mut meter, new.blocks(), |i| {
            let own = self.image.layer_of(i) < self.count;
            let kind = if own { self.image.kind_of(i) } else { cqimg::PARENT };
            if new.kind_of(i) != kind || new.hash_of(i) != self.image.hash_of(i) {
                return Err(wrong(i));
            }
            if kind == cqimg::DATA {
                new.load(i)?;
            }
            Ok(new.block_len(i) as u64)
        })
    }

    fn same(&self, new: &CqImage) -> Result<(), Fail> {
        match (0..new.blocks()).find(|i| new.kind_of(*i) != self.image.kind_of(*i) || new.hash_of(*i) != self.image.hash_of(*i)) {
            Some(i) => Err(wrong(i)),
            None => Ok(()),
        }
    }
}

fn wrong(i: u64) -> Fail {
    Fail::new("damaged", format!("The check failed: block {i} of the joined image is different."))
}

/// `image_join`: the images from `from` to `path` in one new image. Without `from`, the result is a full image.
pub fn join(job: &Job, path: &Path, from: Option<&Path>, target: &Path, password: Option<&str>, part_size: u64, paused: &(dyn Fn() -> bool + Sync)) -> Result<Value, Fail> {
    let start = Instant::now();
    if super::detect(path)? != "cqimg" {
        return Err(Fail::unsupported("Only Conqueror images can be joined."));
    }
    let image = CqImage::open(path, password, false)?;
    let count = match from {
        None => image.chain().len(),
        Some(f) => {
            let first = head(f)?;
            let n = image.chain().position(|(_, h)| (h.uuid, h.digest) == (first.uuid, first.digest));
            n.ok_or_else(|| Fail::protocol("The first image isn't in the chain of the last one."))? + 1
        }
    };
    let j = Join { image: &image, count, target, password, part_size }.run(job, paused)?;
    let replaced: Vec<Value> = image.chain().take(count).map(|(_, h)| json!(hex(&h.uuid))).collect();
    Ok(json!({
        "written": true, "checked": true, "uuid": hex(&j.uuid), "size": j.size, "file_size": j.file_size, "parts": j.parts, "parent": j.parent, "joined": replaced,
        "seconds": start.elapsed().as_secs_f64(),
    }))
}

/// The parent that a file names, also when the file itself is not complete.
pub fn start(path: &Path) -> Option<Start> {
    Start::read(&Src::open(path, false).ok()?).ok()
}
