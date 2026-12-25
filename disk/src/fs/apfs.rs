//! APFS: one container. All numbers are little-endian. Each volume that is not encrypted is read from the newest
//! checkpoint; with more than one volume, each one is a folder. Snapshots are not shown.
//!
//! The reader takes all records of a volume at one time, so it needs no order of names. Each object that it reads
//! must have the correct checksum.
use std::collections::{HashMap, HashSet};
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, OnceLock};

use super::decmpfs::{self, Packed};
use super::tree::{self, Folders, Id};
use super::*;

const ROOT: u64 = 2;
/// The folder that has the volumes.
const VOLUMES: u64 = u64::MAX;
const UNENCRYPTED: u64 = 0x1;
const CASE_INSENSITIVE: u64 = 0x1;
const NORMALIZATION_INSENSITIVE: u64 = 0x8;
const SEALED: u64 = 0x20;
const FUSION: u64 = 0x100;
const UF_COMPRESSED: u32 = 0x20;
const LEAF: u16 = 0x2;
const FIXED: u16 = 0x4;
const MOST_RECORDS: usize = 1 << 22;
const DECMPFS: &[u8] = b"com.apple.decmpfs\0";
const RESOURCE: &[u8] = b"com.apple.ResourceFork\0";

#[derive(Default)]
struct Inode {
    private: u64,
    times: [u64; 3],
    bsd_flags: u32,
    mode: u16,
    size: u64,
}

/// The resource fork: in the record, or in the extents of an object.
enum Stream {
    Inside(Vec<u8>),
    Object(u64, u64),
}

#[derive(Default)]
struct Records {
    inodes: HashMap<u64, Inode>,
    children: HashMap<u64, Vec<(String, u64)>>,
    /// (place in the file, length, place in the partition or None for a hole).
    extents: HashMap<u64, Vec<(u64, u64, Option<u64>)>>,
    packed: HashMap<u64, Packed>,
    resource: HashMap<u64, Stream>,
    broken: bool,
}

struct Volume {
    name: String,
    omap: u64,
    root: u64,
    hashed: bool,
    files: u64,
    xid: u64,
    records: OnceLock<Records>,
}

pub struct Apfs {
    dev: Arc<dyn Dev>,
    layout: Layout,
    bs: u64,
    volumes: Vec<Volume>,
    /// The container has one volume only, so its folders are the top folders.
    single: bool,
    note: Option<&'static str>,
    cache: Cache,
    missed: AtomicBool,
}

/// The checksum of an object: Fletcher 64 over the object without its first 8 bytes.
fn checksum(b: &[u8]) -> u64 {
    const M: u64 = 0xffff_ffff;
    let (mut a, mut c) = (0u64, 0u64);
    for w in b.get(8..).unwrap_or(&[]).as_chunks::<4>().0 {
        a = (a + u64::from(u32::from_le_bytes(*w))) % M;
        c = (c + a) % M;
    }
    let low = M - (a + c) % M;
    let high = M - (a + low) % M;
    high << 32 | low
}

impl Apfs {
    pub fn open(dev: Arc<dyn Dev>) -> Result<Apfs, Fail> {
        let first = read_bytes(&*dev, 0, 4096)?;
        let bs = u64::from(u32le(&first, 36));
        let bad = || damaged("the superblock of APFS is wrong");
        if first.get(32..36) != Some(b"NXSB") || !bs.is_power_of_two() || !(4096..=65536).contains(&bs) {
            return Err(bad());
        }
        if u64le(&first, 64) & FUSION != 0 {
            return Err(Fail::unsupported("This APFS container is on a Fusion Drive. Conqueror cannot read it."));
        }
        let mut fs = Apfs { layout: Layout { cluster_size: bs, clusters: 0, first: 0 }, bs, volumes: Vec::new(), single: false, note: None, cache: Cache::new(), missed: AtomicBool::new(false), dev };
        // block 0 can be old: the newest checkpoint has the state of the container
        let area = u32le(&first, 104);
        let base = u64le(&first, 112);
        if area & 0x8000_0000 != 0 {
            return Err(Fail::unsupported("The checkpoints of this APFS container are in a form that Conqueror cannot read."));
        }
        let mut best = fs.object(0).filter(|b| b.get(32..36) == Some(b"NXSB"));
        for n in 0..u64::from(area).min(4096) {
            let Some(b) = base.checked_add(n).and_then(|at| fs.object(at)) else { continue };
            if b.get(32..36) == Some(b"NXSB") && u64::from(u32le(&b, 36)) == bs && best.as_ref().is_none_or(|x| u64le(&b, 16) > u64le(x, 16)) {
                best = Some(b);
            }
        }
        let nx = best.ok_or_else(bad)?;
        let blocks = u64le(&nx, 40);
        if blocks == 0 || blocks.checked_mul(bs).is_none_or(|n| n > fs.dev.size()) || u64le(&nx, 64) & FUSION != 0 {
            return Err(bad());
        }
        fs.layout.clusters = blocks;
        fs.volumes(&nx)?;
        Ok(fs)
    }

    /// The block at this number, when its checksum is correct.
    fn object(&self, block: u64) -> Option<Arc<Vec<u8>>> {
        let at = block.checked_mul(self.bs)?;
        let b = self.cache.get(&*self.dev, at, self.bs as usize).ok()?;
        (u64le(&b, 0) == checksum(&b)).then_some(b)
    }

    /// Gives each leaf record of a B-tree. `child` gives the block of a node from the value in its parent.
    /// False: a part of the tree is damaged.
    fn tree(&self, root: u64, fixed: (usize, usize), child: &dyn Fn(u64) -> Option<u64>, f: &mut dyn FnMut(&[u8], &[u8])) -> bool {
        let mut seen = HashSet::new();
        let mut stack = vec![(root, None::<u16>)];
        let mut good = true;
        let mut count = 0usize;
        while let Some((block, level)) = stack.pop() {
            // each node one time, so the tree has no loop
            let node = seen.insert(block).then(|| self.object(block)).flatten();
            let Some(b) = node else {
                good = false;
                continue;
            };
            let (flags, own, keys) = (u16le(&b, 32), u16le(&b, 34), u32le(&b, 36) as usize);
            let table = 56 + usize::from(u16le(&b, 40));
            let area = table + usize::from(u16le(&b, 42));
            let end = b.len() - if flags & 1 != 0 { 40 } else { 0 };
            let size = if flags & FIXED != 0 { 4 } else { 8 };
            if level.is_some_and(|l| l != own) || own > 16 || (flags & LEAF != 0) != (own == 0) || area > end || keys > (area - table) / size {
                good = false;
                continue;
            }
            for i in 0..keys {
                let at = table + i * size;
                let (k, klen, v, vlen) = if flags & FIXED != 0 {
                    (usize::from(u16le(&b, at)), fixed.0, usize::from(u16le(&b, at + 2)), if own == 0 { fixed.1 } else { 8 })
                } else {
                    (usize::from(u16le(&b, at)), usize::from(u16le(&b, at + 2)), usize::from(u16le(&b, at + 4)), usize::from(u16le(&b, at + 6)))
                };
                let key = b.get(area + k..area + k + klen).filter(|_| area + k + klen <= end);
                let value = end.checked_sub(v).filter(|s| *s >= area).and_then(|s| b.get(s..s + vlen).filter(|_| s + vlen <= end));
                let (Some(key), Some(value)) = (key, value) else {
                    good = false;
                    continue;
                };
                if own == 0 {
                    count += 1;
                    if count > MOST_RECORDS {
                        return false;
                    }
                    f(key, value);
                } else {
                    match child(u64le(value, 0)).filter(|_| value.len() >= 8 && stack.len() < 1 << 16) {
                        Some(c) => stack.push((c, Some(own - 1))),
                        None => good = false,
                    }
                }
            }
        }
        good
    }

    /// The object map: number of a virtual object -> its block, from the newest transaction up to `xid`.
    fn omap(&self, block: u64, xid: u64) -> (HashMap<u64, u64>, bool) {
        let mut out: HashMap<u64, (u64, u64, bool)> = HashMap::new();
        let Some(head) = self.object(block) else { return (HashMap::new(), false) };
        let good = self.tree(u64le(&head, 48), (16, 16), &|c| Some(c), &mut |k, v| {
            let (oid, x) = (u64le(k, 0), u64le(k, 8));
            if x <= xid && out.get(&oid).is_none_or(|o| o.0 <= x) {
                // the flag 1: the object is deleted
                out.insert(oid, (x, u64le(v, 8), u32le(v, 0) & 1 != 0));
            }
        });
        (out.into_iter().filter(|(_, o)| !o.2).map(|(oid, o)| (oid, o.1)).collect(), good)
    }

    fn volumes(&mut self, nx: &[u8]) -> Result<(), Fail> {
        let xid = u64le(nx, 16);
        let (map, _) = self.omap(u64le(nx, 160), xid);
        let numbers: Vec<u64> = (0..100).map(|n| u64le(nx, 184 + n * 8)).filter(|n| *n != 0).collect();
        let (mut encrypted, mut sealed) = (false, false);
        let mut names = HashSet::new();
        for number in &numbers {
            let Some(s) = map.get(number).and_then(|b| self.object(*b)).filter(|s| s.get(32..36) == Some(b"APSB")) else { continue };
            if u64le(&s, 264) & UNENCRYPTED == 0 {
                encrypted = true;
                continue;
            }
            let incompatible = u64le(&s, 56);
            if incompatible & SEALED != 0 {
                sealed = true;
                continue;
            }
            let raw = &s[704..960];
            let mut name = clean(String::from_utf8_lossy(&raw[..raw.iter().position(|c| *c == 0).unwrap_or(256)]).into_owned());
            if name.is_empty() || name == "." || name == ".." {
                name = "Volume".into();
            }
            let base = name.clone();
            let mut n = 1;
            while !names.insert(name.to_lowercase()) {
                n += 1;
                name = format!("{base} ({n})");
            }
            self.volumes.push(Volume {
                name,
                omap: u64le(&s, 128),
                root: u64le(&s, 136),
                hashed: incompatible & (CASE_INSENSITIVE | NORMALIZATION_INSENSITIVE) != 0,
                files: u64le(&s, 184).saturating_add(u64le(&s, 192)),
                xid,
                records: OnceLock::new(),
            });
        }
        if self.volumes.is_empty() {
            return Err(if encrypted {
                Fail::unsupported("The volumes of this APFS container are encrypted. Conqueror cannot read them.")
            } else if sealed {
                Fail::unsupported("This APFS container has a sealed system volume only. Conqueror cannot read it.")
            } else {
                damaged("no volume of APFS can be read")
            });
        }
        self.single = numbers.len() == 1;
        self.note = match (encrypted, sealed) {
            (true, _) => Some("Conqueror does not show the encrypted volumes of this container."),
            (_, true) => Some("Conqueror does not show the sealed system volume of this container."),
            _ => None,
        };
        Ok(())
    }

    fn records<'a>(&'a self, v: &'a Volume) -> &'a Records {
        v.records.get_or_init(|| {
            let mut r = Records::default();
            let (map, good) = self.omap(v.omap, v.xid);
            let total = self.layout.clusters * self.bs;
            let Some(root) = map.get(&v.root) else {
                r.broken = true;
                return r;
            };
            let all = self.tree(*root, (0, 0), &|oid| map.get(&oid).copied(), &mut |k, d| {
                if k.len() < 8 {
                    return;
                }
                let head = u64le(k, 0);
                let (id, kind) = (head & 0x0fff_ffff_ffff_ffff, head >> 60);
                match kind {
                    3 if d.len() >= 92 => {
                        let mut i = Inode { private: u64le(d, 8), times: [u64le(d, 16), u64le(d, 24), u64le(d, 40)], bsd_flags: u32le(d, 68), mode: u16le(d, 80), size: 0 };
                        // the extra fields: their heads, then their values, each one at a multiple of 8
                        let count = usize::from(u16le(d, 92)).min(64);
                        let mut at = 96 + count * 4;
                        for n in 0..count {
                            let size = usize::from(u16le(d, 96 + n * 4 + 2));
                            if u8at(d, 96 + n * 4) == 8 {
                                i.size = u64le(d, at).min(1 << 62);
                            }
                            at += size.next_multiple_of(8);
                        }
                        r.inodes.insert(id, i);
                    }
                    4 if k.len() >= 10 && d.len() >= 4 => {
                        let len = usize::from(u16le(k, 8));
                        let Some(name) = k.get(10..10 + len) else { return };
                        let flags = u16le(d, 0);
                        let value = d.get(4..4 + usize::from(u16le(d, 2))).unwrap_or(&[]);
                        if name == DECMPFS && flags & 2 != 0 {
                            if let Some(p) = decmpfs::parse(value) {
                                r.packed.insert(id, p);
                            }
                        } else if name == RESOURCE {
                            if flags & 1 != 0 && value.len() >= 16 {
                                r.resource.insert(id, Stream::Object(u64le(value, 0), u64le(value, 8).min(1 << 62)));
                            } else if flags & 2 != 0 {
                                r.resource.insert(id, Stream::Inside(value.to_vec()));
                            }
                        }
                    }
                    8 if k.len() >= 16 && d.len() >= 16 => {
                        let length = u64le(d, 0) & 0x00ff_ffff_ffff_ffff;
                        let at = u64le(k, 8);
                        let block = u64le(d, 8);
                        let place = (block != 0).then(|| block.checked_mul(self.bs)).flatten();
                        let inside = place.is_none_or(|p| p.checked_add(length).is_some_and(|e| e <= total));
                        if length > 0 && at.checked_add(length).is_some() && (block == 0 || place.is_some()) && inside {
                            r.extents.entry(id).or_default().push((at, length, place));
                        } else {
                            r.broken = true;
                        }
                    }
                    9 if d.len() >= 18 => {
                        // a volume without case or normalization has a hash before the name
                        let (from, len) = if v.hashed { (12, (u32le(k, 8) & 0x3ff) as usize) } else { (10, usize::from(u16le(k, 8))) };
                        let Some(name) = k.get(from..from + len) else { return };
                        let name = name.split(|c| *c == 0).next().unwrap_or(&[]);
                        r.children.entry(id).or_default().push((String::from_utf8_lossy(name).into_owned(), u64le(d, 0)));
                    }
                    _ => {}
                }
            });
            for list in r.extents.values_mut() {
                list.sort_by_key(|e| e.0);
            }
            r.broken |= !good || !all;
            r
        })
    }

    fn volume(&self, n: u64) -> Option<&Volume> {
        usize::try_from(n).ok().and_then(|n| self.volumes.get(n))
    }

    /// The extents of an object. False in the second value: they overlap.
    fn extents(r: &Records, object: u64) -> (Vec<Extent>, bool) {
        let mut out = Vec::new();
        let mut next = 0;
        for &(at, length, place) in r.extents.get(&object).into_iter().flatten() {
            if at < next {
                return (out, false);
            }
            push(&mut out, at, place, length, false);
            next = at + length;
        }
        (out, true)
    }

    fn root_id(&self) -> Id {
        if self.single { (0, ROOT) } else { (VOLUMES, 0) }
    }
}

impl Folders for Apfs {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        if folder.0 == VOLUMES {
            return Ok(self.volumes.iter().enumerate().map(|(n, v)| (v.name.clone(), (n as u64, ROOT))).collect());
        }
        let Some(v) = self.volume(folder.0) else { return Ok(Vec::new()) };
        let list = self.records(v).children.get(&folder.1).into_iter().flatten();
        Ok(list.map(|(name, id)| (name.clone(), (folder.0, *id))).collect())
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let v = self.volume(id.0)?;
        let r = self.records(v);
        let i = r.inodes.get(&id.1);
        // the top folder of a volume is a folder also when its record is damaged
        if i.is_none() && !self.single && id.1 == ROOT {
            return Some(Entry { id: id.1, mark: id.0, folder: true, ..Default::default() });
        }
        let i = i?;
        let kind = i.mode & 0xf000;
        let time = |t: u64| (t != 0).then(|| (t / 1_000_000_000) as i64);
        let mut e = Entry {
            id: id.1,
            mark: id.0,
            created: time(i.times[0]),
            modified: time(i.times[1]),
            accessed: time(i.times[2]),
            attributes: u32::from(i.mode),
            folder: kind == 0x4000,
            link: kind == 0xa000,
            other: !matches!(kind, 0x4000 | 0x8000 | 0xa000),
            ..Default::default()
        };
        if kind != 0x8000 {
            return Some(e);
        }
        if i.bsd_flags & UF_COMPRESSED != 0 {
            e.compressed = true;
            let Some(p) = r.packed.get(&id.1) else {
                e.broken = true;
                return Some(e);
            };
            e.size = p.size;
            e.valid = p.size;
            e.resident = !p.in_fork();
            if let Some(Stream::Object(object, _)) = r.resource.get(&id.1).filter(|_| p.in_fork()) {
                let (extents, good) = Self::extents(r, *object);
                e.extents = extents;
                e.broken = !good;
            }
            return Some(e);
        }
        e.size = i.size;
        e.valid = i.size;
        let (extents, good) = Self::extents(r, i.private);
        // when a part of the tree is damaged, a file whose extents do not cover it is not complete
        let covered = extents.iter().try_fold(0, |at, x| (x.file_offset == at).then_some(at + x.length));
        e.broken = !good || r.broken && covered.is_none_or(|c| c < e.size);
        e.extents = extents;
        Some(e)
    }
}

impl FileSystem for Apfs {
    fn kind(&self) -> Kind {
        Kind::Apfs
    }
    fn layout(&self) -> Layout {
        self.layout
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of APFS."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        tree::walk(self, self.root_id(), what, false, self.volumes.iter().fold(0, |n, v| n.saturating_add(v.files)), tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        tree::walk(self, self.root_id(), Walk::default(), true, self.volumes.iter().fold(0, |n, v| n.saturating_add(v.files)), tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        // zeros in the place of a missing extent would look like the content
        if entry.broken {
            return Err(damaged("a part of the file is missing"));
        }
        if !entry.compressed {
            return read_extents(&*self.dev, entry, offset, buf);
        }
        let gone = || damaged("the compressed content is not there");
        let r = self.records(self.volume(entry.mark).ok_or_else(gone)?);
        let packed = r.packed.get(&entry.id).ok_or_else(gone)?;
        let fork = |at: u64, len: usize| -> Result<Vec<u8>, Fail> {
            let past = || damaged("compressed content is past its end");
            match r.resource.get(&entry.id).ok_or_else(gone)? {
                Stream::Inside(d) => usize::try_from(at).ok().and_then(|a| d.get(a..a.checked_add(len)?)).map(<[u8]>::to_vec).ok_or_else(past),
                Stream::Object(_, size) => {
                    if at.checked_add(len as u64).is_none_or(|e| e > *size) {
                        return Err(past());
                    }
                    Ok(read_stream(&*self.dev, &entry.extents, at, len)?)
                }
            }
        };
        packed.read(&fork, offset, buf)
    }
    fn clean(&self) -> bool {
        false
    }
    fn note(&self) -> Option<&'static str> {
        if self.missed.load(Relaxed) || self.volumes.iter().any(|v| v.records.get().is_some_and(|r| r.broken)) {
            return Some(tree::MISSED);
        }
        self.note
    }
    fn label(&self) -> String {
        self.volumes.first().map(|v| v.name.clone()).unwrap_or_default()
    }
}
