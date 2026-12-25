//! JFFS2, in both byte orders, as a dump of a flash chip or of a partition of it (without the spare areas of NAND).
//!
//! JFFS2 has no superblock and no tables: it is a log of nodes. The reader looks at the whole device one time, at the first walk or
//! the first read, and keeps in memory where the nodes are. It does not need the erase size. The highest version of a node wins.
//! It checks each checksum. It reads content without compression, with zeros, rtime, zlib, LZO, and LZMA as OpenWrt uses it.
//! It does not read Rubin compression: Linux changed the meaning of the two Rubin numbers, so the content could be wrong.
//! It does not give extended attributes and the targets of symbolic links.
use std::collections::{BTreeMap, HashMap};
use std::io::Read;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;
use crate::image::packed::crc32;

const MAGIC: u16 = 0x1985;
const ACCURATE: u16 = 0x2000;
const DIRENT: u16 = 0xe001;
const INODE: u16 = 0xe002;
const XATTR: u16 = 0xe008;
const XREF: u16 = 0xe009;
const HEAD: usize = 12;
const DIRENT_HEAD: usize = 40;
const INODE_HEAD: usize = 68;
/// The places on the flash have 32 bits.
const MOST_SIZE: u64 = 1 << 32;
/// The content of a node is one page of memory at most (64 KiB), so a longer node is damage.
const MOST_NODE: usize = 1 << 20;
const MOST_NODES: usize = 1 << 22;
const WINDOW: usize = 1 << 20;
/// `looks_like` looks for a first node at this distance: all usual erase sizes divide it, or are a multiple of it.
const PROBE: u64 = 64 << 10;
const PROBES: u64 = 64;

/// A node with content: its range of the file and its place on the flash.
#[derive(Clone, Copy)]
struct Node {
    offset: u32,
    size: u32,
    version: u32,
    /// The place of the compressed content.
    at: u32,
    packed: u32,
    method: u8,
    /// The checksum of the content is wrong.
    bad: bool,
}

#[derive(Default)]
struct Inode {
    /// The version of the node that gave the values below, and that its content is right.
    latest: Option<(u32, bool)>,
    mode: u32,
    size: u32,
    accessed: u32,
    modified: u32,
    nodes: Vec<Node>,
    /// The content in rising order: (start, end, node).
    parts: Vec<(u32, u32, Node)>,
    broken: bool,
}

#[derive(Default)]
struct Index {
    inodes: HashMap<u32, Inode>,
    folders: HashMap<u32, Vec<(Vec<u8>, u32)>>,
    /// Some nodes are damaged, so files and versions can be missing.
    damage: bool,
}

struct Jffs2 {
    dev: Arc<dyn Dev>,
    big: bool,
    index: Mutex<Option<Arc<Index>>>,
    /// The content of the compressed node that was read last.
    unpacked: Mutex<Option<(u32, Arc<Vec<u8>>)>>,
    damage: AtomicBool,
    missed: AtomicBool,
}

fn n16(b: &[u8], at: usize, big: bool) -> u16 {
    if big { u16be(b, at) } else { u16le(b, at) }
}
fn n32(b: &[u8], at: usize, big: bool) -> u32 {
    if big { u32be(b, at) } else { u32le(b, at) }
}

/// The type (without the mark "accurate") and the length of a node with a right header, and if the node is in use.
fn header(h: &[u8], big: bool) -> Option<(u16, usize, bool)> {
    if h.len() < HEAD || n16(h, 0, big) != MAGIC {
        return None;
    }
    let kind = n16(h, 2, big);
    // the flash can clear the mark "accurate" of an old node. The checksum is from before that.
    let whole = kind | ACCURATE;
    let mut first = [0; 8];
    first.copy_from_slice(&h[..8]);
    first[2..4].copy_from_slice(&if big { whole.to_be_bytes() } else { whole.to_le_bytes() });
    let len = n32(h, 4, big) as usize;
    (crc32(0, &first) == n32(h, 8, big) && len >= HEAD).then_some((whole, len, kind & ACCURATE != 0))
}

/// The byte order of the first node. The blocks before it must be erased. None: no JFFS2.
fn probe(dev: &dyn Dev) -> Option<bool> {
    for i in 0..PROBES {
        let h = read_bytes(dev, i * PROBE, HEAD).ok()?;
        if h.iter().all(|b| *b == 0xff) {
            continue;
        }
        return [false, true].into_iter().find(|big| header(&h, *big).is_some());
    }
    None
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    probe(dev).is_some()
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    let big = probe(&*dev).ok_or_else(|| damaged("the first node of JFFS2 is wrong"))?;
    Ok(Box::new(Jffs2 { dev, big, index: Default::default(), unpacked: Default::default(), damage: AtomicBool::new(false), missed: AtomicBool::new(false) }))
}

/// A part of the device in memory, for the scan.
struct Window<'a> {
    dev: &'a dyn Dev,
    end: u64,
    start: u64,
    data: Vec<u8>,
}
impl Window<'_> {
    /// The bytes from `at` to the end of the window: `len` at least.
    fn get(&mut self, at: u64, len: usize) -> Result<&[u8], Fail> {
        if at < self.start || at + len as u64 > self.start + self.data.len() as u64 {
            self.start = at;
            self.data = read_bytes(self.dev, at, (self.end - at).min(WINDOW.max(len) as u64) as usize)?;
        }
        Ok(&self.data[(at - self.start) as usize..])
    }
}

impl Jffs2 {
    /// The index of all nodes. The first call reads the whole device.
    fn index(&self, tick: &mut Tick) -> Result<Arc<Index>, Fail> {
        let mut have = self.index.lock().unwrap_or_else(|p| p.into_inner());
        if let Some(i) = have.as_ref() {
            return Ok(i.clone());
        }
        let i = Arc::new(self.scan(tick)?);
        self.damage.store(i.damage, Relaxed);
        *have = Some(i.clone());
        Ok(i)
    }

    fn scan(&self, tick: &mut Tick) -> Result<Index, Fail> {
        let end = self.dev.size().min(MOST_SIZE);
        let big = self.big;
        let mut index = Index::default();
        let mut names: HashMap<u32, HashMap<Vec<u8>, (u32, u32)>> = HashMap::new();
        let mut w = Window { dev: &*self.dev, end, start: 0, data: Vec::new() };
        let (mut at, mut told, mut count) = (0u64, 0u64, 0usize);
        tick(0, end)?;
        while at + HEAD as u64 <= end {
            if at - told >= WINDOW as u64 {
                told = at;
                tick(at, end)?;
            }
            let b = w.get(at, HEAD)?;
            // erased flash
            let erased = b.iter().position(|b| *b != 0xff).unwrap_or(b.len()) / 4 * 4;
            if erased > 0 {
                at += erased as u64;
                continue;
            }
            let Some((kind, len, used)) = header(b, big).filter(|h| at + h.1 as u64 <= end) else {
                // zeros fill a page that is not full. All other bytes are the rest of a damaged node.
                index.damage |= b[..4] != [0; 4];
                at += 4;
                continue;
            };
            let next = at + (len as u64).next_multiple_of(4);
            if !used || !matches!(kind, DIRENT | INODE) {
                if used && kind & 0xc000 == 0xc000 && !matches!(kind, XATTR | XREF) {
                    return Err(Fail::unsupported("This JFFS2 volume uses a feature that Conqueror does not know."));
                }
                at = next;
                continue;
            }
            count += 1;
            if count > MOST_NODES {
                return Err(Fail::new("too_large", "This file system has too many files to read."));
            }
            let good = len <= MOST_NODE && {
                let node = &w.get(at, len)?[..len];
                if kind == DIRENT { dirent(node, big, &mut names) } else { inode(node, at as u32, big, &mut index.inodes) }
            };
            index.damage |= !good;
            at = next;
        }
        for i in index.inodes.values_mut() {
            i.build(index.damage);
        }
        index.folders = names
            .into_iter()
            .map(|(folder, names)| {
                // a name without an inode number is a removed name
                let mut list: Vec<(Vec<u8>, u32)> = names.into_iter().filter(|(_, (_, ino))| *ino != 0).map(|(name, (_, ino))| (name, ino)).collect();
                list.sort_unstable();
                (folder, list)
            })
            .collect();
        Ok(index)
    }

    /// The whole content of a compressed node.
    fn unpack(&self, n: &Node) -> Result<Arc<Vec<u8>>, Fail> {
        if let Some((_, d)) = self.unpacked.lock().unwrap_or_else(|p| p.into_inner()).as_ref().filter(|u| u.0 == n.at) {
            return Ok(d.clone());
        }
        let size = n.size as usize;
        if size > MOST_NODE {
            return Err(damaged("a node is too long"));
        }
        let data = read_bytes(&*self.dev, u64::from(n.at), n.packed as usize)?;
        let out = match n.method {
            2 => rtime(&data, size),
            3 | 5 => return Err(Fail::unsupported("Conqueror cannot read the old Rubin compression of JFFS2.")),
            6 => miniz_oxide::inflate::decompress_to_vec_zlib_with_limit(&data, size).ok(),
            7 => lzo::decompress(&data, size),
            8 => lzma(&data, size),
            _ => return Err(Fail::unsupported("Conqueror does not know the compression of this file.")),
        };
        let out = Arc::new(out.filter(|o| o.len() == size).ok_or_else(|| damaged("compressed content is wrong"))?);
        *self.unpacked.lock().unwrap_or_else(|p| p.into_inner()) = Some((n.at, out.clone()));
        Ok(out)
    }
}

/// Adds a name. False: the node is damaged.
fn dirent(n: &[u8], big: bool, names: &mut HashMap<u32, HashMap<Vec<u8>, (u32, u32)>>) -> bool {
    let Some(name) = n.get(DIRENT_HEAD..DIRENT_HEAD + usize::from(u8at(n, 28))) else { return false };
    if crc32(0, &n[..32]) != n32(n, 32, big) || crc32(0, name) != n32(n, 36, big) || name.is_empty() {
        return false;
    }
    let (version, ino) = (n32(n, 16, big), n32(n, 20, big));
    let old = names.entry(n32(n, 12, big)).or_default().entry(name.to_vec()).or_insert((version, ino));
    if version >= old.0 {
        *old = (version, ino);
    }
    true
}

/// Adds a node of an inode. False: the node is damaged.
fn inode(n: &[u8], at: u32, big: bool, inodes: &mut HashMap<u32, Inode>) -> bool {
    if n.len() < INODE_HEAD || crc32(0, &n[..60]) != n32(n, 64, big) {
        return false;
    }
    let v = |at| n32(n, at, big);
    let (version, isize, offset, mut packed, mut size, method) = (v(16), v(28), v(44), v(48), v(52), n[56]);
    // an old error of Linux: the two lengths of a hole changed places
    if method == 1 && size == 0 {
        (size, packed) = (packed, 0);
    }
    let Some(data) = n.get(INODE_HEAD..INODE_HEAD.saturating_add(packed as usize)) else { return false };
    if offset > isize || offset.checked_add(size).is_none() || method == 0 && packed < size {
        return false;
    }
    let bad = crc32(0, data) != v(60);
    let i = inodes.entry(v(12)).or_default();
    // a move to a clean block can leave two copies of one version: the one with right content wins
    if i.latest.is_none_or(|l| (version, !bad) >= l) {
        i.latest = Some((version, !bad));
        (i.mode, i.size, i.accessed, i.modified) = (v(20), isize, v(32), v(36));
    }
    if size > 0 {
        i.nodes.push(Node { offset, size, version, at: at + INODE_HEAD as u32, packed, method, bad });
    }
    !bad
}

impl Inode {
    /// Puts the nodes over each other in the order of their versions. `damage`: some nodes are lost, so a gap is not a hole.
    fn build(&mut self, damage: bool) {
        let mut nodes = std::mem::take(&mut self.nodes);
        if self.mode & 0xf000 != 0x8000 {
            return;
        }
        nodes.sort_by_key(|n| (n.version, !n.bad));
        let mut map: BTreeMap<u32, (u32, u32)> = BTreeMap::new();
        for (i, n) in nodes.iter().enumerate() {
            let (from, to) = (n.offset, n.offset + n.size);
            if let Some((&s, &(e, old))) = map.range(..from).next_back() {
                if e > from {
                    map.insert(s, (from, old));
                    if e > to {
                        map.insert(to, (e, old));
                    }
                }
            }
            while let Some((&s, &(e, old))) = map.range(from..to).next() {
                map.remove(&s);
                if e > to {
                    map.insert(to, (e, old));
                }
            }
            map.insert(from, (to, i as u32));
        }
        let mut covered = 0;
        for (s, (e, i)) in map {
            if s >= self.size {
                break;
            }
            let (e, n) = (e.min(self.size), nodes[i as usize]);
            self.broken |= n.bad || damage && s > covered;
            covered = e;
            self.parts.push((s, e, n));
        }
        // Linux writes a node for each hole, so the end of a file is never without a node
        self.broken |= covered < self.size;
        self.parts.shrink_to_fit();
    }
}

/// rtime: each byte comes with the length of a copy from the place after the last such byte.
fn rtime(data: &[u8], size: usize) -> Option<Vec<u8>> {
    let mut last = [0usize; 256];
    let mut out = Vec::with_capacity(size);
    let mut pairs = data.chunks_exact(2);
    while out.len() < size {
        let p = pairs.next()?;
        out.push(p[0]);
        let from = std::mem::replace(&mut last[usize::from(p[0])], out.len());
        if out.len() + usize::from(p[1]) > size {
            return None;
        }
        for i in from..from + usize::from(p[1]) {
            out.push(out[i]);
        }
    }
    Some(out)
}

/// LZMA of OpenWrt: a stream without a header, with lc, lp and pb of 0 and a dictionary of 8 KiB.
fn lzma(data: &[u8], size: usize) -> Option<Vec<u8>> {
    let mut out = Vec::with_capacity(size);
    let r = lzma_rust2::LzmaReader::new(data, size as u64, 0, 0, 0, 0x2000.max(size as u32), None).ok()?;
    r.take(size as u64 + 1).read_to_end(&mut out).ok()?;
    Some(out)
}

/// The index with the marks of the reader, for the walk.
struct Tree<'a> {
    fs: &'a Jffs2,
    index: Arc<Index>,
}
impl Folders for Tree<'_> {
    fn missed(&self) -> &AtomicBool {
        &self.fs.missed
    }
    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let list = self.index.folders.get(&(folder.1 as u32));
        Ok(list.into_iter().flatten().map(|(name, ino)| (String::from_utf8_lossy(name).into_owned(), (0, u64::from(*ino)))).collect())
    }
    fn item(&self, id: Id) -> Option<Entry> {
        let ino = id.1 as u32;
        let Some(i) = self.index.inodes.get(&ino).filter(|i| i.latest.is_some()) else {
            // a folder without its own node keeps its names
            let folder = self.index.folders.get(&ino).is_some_and(|f| !f.is_empty());
            return folder.then(|| Entry { id: id.1, attributes: 0o40755, folder: true, ..Default::default() });
        };
        let kind = i.mode & 0xf000;
        let file = kind == 0x8000;
        let size = if file { u64::from(i.size) } else { 0 };
        Some(Entry {
            id: id.1,
            size,
            valid: size,
            modified: Some(i64::from(i.modified)),
            accessed: Some(i64::from(i.accessed)),
            attributes: i.mode,
            folder: kind == 0x4000,
            link: kind == 0xa000,
            other: !matches!(kind, 0x4000 | 0x8000 | 0xa000),
            // the content is in the nodes. No extent tells its place.
            resident: file,
            compressed: i.parts.iter().any(|p| p.2.method > 1),
            broken: i.broken,
            ..Default::default()
        })
    }
}

impl FileSystem for Jffs2 {
    fn kind(&self) -> Kind {
        Kind::Jffs2
    }
    fn layout(&self) -> Layout {
        Layout { cluster_size: 4096, clusters: self.dev.size() / 4096, first: 0 }
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of JFFS2."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        let t = Tree { index: self.index(tick)?, fs: self };
        tree::walk(&t, (0, 1), what, false, t.index.inodes.len() as u64, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        let t = Tree { index: self.index(tick)?, fs: self };
        tree::walk(&t, (0, 1), Walk::default(), true, t.index.inodes.len() as u64, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        if entry.broken {
            return Err(damaged("a part of the file is missing"));
        }
        if offset >= entry.size || buf.is_empty() {
            return Ok(0);
        }
        let index = self.index(&mut |_, _| Ok(()))?;
        let i = index.inodes.get(&(entry.id as u32)).filter(|i| u64::from(i.size) == entry.size && !i.broken).ok_or_else(|| damaged("the file is not there"))?;
        let n = (entry.size - offset).min(buf.len() as u64) as usize;
        let end = offset + n as u64;
        buf[..n].fill(0);
        for (s, e, node) in &i.parts[i.parts.partition_point(|p| u64::from(p.1) <= offset)..] {
            let (from, to) = (offset.max(u64::from(*s)), end.min(u64::from(*e)));
            if from >= to {
                break;
            }
            let skip = (from - u64::from(node.offset)) as usize;
            let len = (to - from) as usize;
            let target = &mut buf[(from - offset) as usize..(to - offset) as usize];
            match node.method {
                0 => target.copy_from_slice(&read_bytes(&*self.dev, u64::from(node.at) + skip as u64, len)?),
                1 => {}
                _ => target.copy_from_slice(self.unpack(node)?.get(skip..skip + len).ok_or_else(|| damaged("compressed content is wrong"))?),
            }
        }
        Ok(n)
    }
    fn clean(&self) -> bool {
        false
    }
    fn note(&self) -> Option<&'static str> {
        (self.missed.load(Relaxed) || self.damage.load(Relaxed)).then_some(tree::MISSED)
    }
}
