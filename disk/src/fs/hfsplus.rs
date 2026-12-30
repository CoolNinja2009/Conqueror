//! HFS+ and HFSX. All numbers of the volume are big-endian. The catalog, the extents file and the attributes are
//! B-trees; the reader takes all their leaf records at one time, so it needs no order of names.
//!
//! The reader does not apply the journal. When the journal has changes, `note` says it.
use std::collections::HashMap;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, OnceLock};

use super::decmpfs::{self, Packed};
use super::tree::{self, Folders, Id};
use super::*;

const ROOT: u32 = 2;
const EXTENTS_FILE: u32 = 3;
const CATALOG_FILE: u32 = 4;
const ALLOCATION_FILE: u32 = 6;
const ATTRIBUTES_FILE: u32 = 8;
const PRIVATE_FILES: &str = "\0\0\0\0HFS+ Private Data";
const PRIVATE_FOLDERS: &str = ".HFS+ Private Directory Data\r";
/// Seconds from 1904 to 1970.
const EPOCH: i64 = 2_082_844_800;
const MOST_RECORDS: usize = 1 << 22;
const UF_COMPRESSED: u8 = 0x20;

/// The content of a fork: its size and its first extents as (first block, count).
#[derive(Clone, Default)]
struct Fork {
    size: u64,
    blocks: u32,
    first: Vec<(u32, u32)>,
}

struct Node {
    folder: bool,
    times: [u32; 3],
    owner_flags: u8,
    mode: u16,
    /// The type and creator of the Finder, and the number of a hard link.
    finder: [u8; 8],
    special: u32,
    data: Fork,
    resource: Fork,
}

#[derive(Default)]
struct Catalog {
    nodes: HashMap<u32, Node>,
    children: HashMap<u32, Vec<(String, u32)>>,
    /// The number of a hard link to the file that has the content.
    links: HashMap<u32, u32>,
    packed: HashMap<u32, Packed>,
    broken: bool,
}

pub struct HfsPlus {
    dev: Arc<dyn Dev>,
    layout: Layout,
    bs: u64,
    blocks: u64,
    files: u64,
    allocation: Fork,
    extents_file: Fork,
    catalog_file: Fork,
    attributes_file: Fork,
    overflow: OnceLock<HashMap<(u32, u8), Vec<(u32, Vec<(u32, u32)>)>>>,
    catalog: OnceLock<Catalog>,
    journal_open: bool,
    missed: AtomicBool,
}

fn fork(b: &[u8], at: usize) -> Fork {
    let first = (0..8).map(|n| (u32be(b, at + 16 + n * 8), u32be(b, at + 20 + n * 8))).take_while(|e| e.1 != 0).collect();
    Fork { size: u64be(b, at).min(1 << 62), blocks: u32be(b, at + 12), first }
}

fn time(t: u32) -> Option<i64> {
    (t != 0).then(|| i64::from(t) - EPOCH)
}

impl HfsPlus {
    pub fn open(dev: Arc<dyn Dev>) -> Result<HfsPlus, Fail> {
        let s = read_bytes(&*dev, 1024, 512)?;
        let bs = u64::from(u32be(&s, 40));
        let blocks = u64::from(u32be(&s, 44));
        if !matches!(s.get(..4), Some(b"H+\x00\x04" | b"HX\x00\x05")) || !bs.is_power_of_two() || !(512..=1 << 20).contains(&bs) || blocks == 0 || blocks * bs > dev.size() {
            return Err(damaged("the volume header of HFS+ is wrong"));
        }
        let attributes = u32be(&s, 4);
        let mut fs = HfsPlus {
            layout: Layout { cluster_size: bs, clusters: blocks, first: 0 },
            bs,
            blocks,
            files: u64::from(u32be(&s, 32)) + u64::from(u32be(&s, 36)),
            allocation: fork(&s, 112),
            extents_file: fork(&s, 192),
            catalog_file: fork(&s, 272),
            attributes_file: fork(&s, 352),
            overflow: OnceLock::new(),
            catalog: OnceLock::new(),
            journal_open: false,
            missed: AtomicBool::new(false),
            dev,
        };
        // the bit 13 says that there is a journal, the bit 8 that the volume was closed
        if attributes & 0x2000 != 0 {
            fs.journal_open = fs.journal(u64::from(u32be(&s, 12))).unwrap_or(attributes & 0x100 == 0);
        }
        if fs.catalog_file.size == 0 {
            return Err(damaged("the catalog of HFS+ is not there"));
        }
        Ok(fs)
    }

    /// True when the journal has changes. None: it can't be read.
    fn journal(&self, info_block: u64) -> Option<bool> {
        let info = read_bytes(&*self.dev, info_block.checked_mul(self.bs)?, 52).ok()?;
        // the journal is on the volume
        if u32be(&info, 0) & 1 == 0 {
            return None;
        }
        let header = read_bytes(&*self.dev, u64be(&info, 36), 24).ok()?;
        // the numbers of the journal are in the order of the computer that wrote it
        if u32le(&header, 0) == 0x4a4e4c78 {
            Some(u64le(&header, 8) != u64le(&header, 16))
        } else if u32be(&header, 0) == 0x4a4e4c78 {
            Some(u64be(&header, 8) != u64be(&header, 16))
        } else {
            None
        }
    }

    /// The extents of a fork as a stream. False in the second value: a part is missing.
    fn stream(&self, f: &Fork, file: u32, kind: u8) -> (Vec<Extent>, bool) {
        let mut out = Vec::new();
        let mut blocks = 0u64;
        let mut list = f.first.as_slice();
        // the extents file has no extents outside the volume header
        let more = (file != EXTENTS_FILE).then(|| self.overflow()).and_then(|o| o.get(&(file, kind)));
        let mut next = 0;
        loop {
            for &(start, count) in list {
                if u64::from(start) + u64::from(count) > self.blocks {
                    return (out, false);
                }
                push(&mut out, blocks * self.bs, Some(u64::from(start) * self.bs), u64::from(count) * self.bs, false);
                blocks += u64::from(count);
            }
            if blocks >= u64::from(f.blocks) || blocks >= self.blocks {
                break;
            }
            // the next record starts where this one ends
            let Some(found) = more.and_then(|m| m.get(next)).filter(|m| u64::from(m.0) == blocks && !m.1.is_empty()) else { break };
            next += 1;
            list = &found.1;
        }
        (out, blocks * self.bs >= f.size)
    }

    fn overflow(&self) -> &HashMap<(u32, u8), Vec<(u32, Vec<(u32, u32)>)>> {
        self.overflow.get_or_init(|| {
            let mut out: HashMap<(u32, u8), Vec<(u32, Vec<(u32, u32)>)>> = HashMap::new();
            let (stream, _) = self.stream(&self.extents_file, EXTENTS_FILE, 0);
            self.records(&stream, &mut |key, data| {
                if key.len() >= 10 && data.len() >= 64 {
                    let list = (0..8).map(|n| (u32be(data, n * 8), u32be(data, n * 8 + 4))).take_while(|e| e.1 != 0).collect();
                    out.entry((u32be(key, 2), u8at(key, 0))).or_default().push((u32be(key, 6), list));
                }
            });
            for v in out.values_mut() {
                v.sort_by_key(|r| r.0);
            }
            out
        })
    }

    /// Gives the key and the data of each leaf record of a B-tree. False: a part of the tree is damaged.
    fn records(&self, stream: &[Extent], f: &mut dyn FnMut(&[u8], &[u8])) -> bool {
        let length = stream.last().map_or(0, |x| x.file_offset + x.length);
        let Ok(head) = read_stream(&*self.dev, stream, 0, 512) else { return false };
        let size = usize::from(u16be(&head, 32));
        if !size.is_power_of_two() || !(512..=32768).contains(&size) {
            return false;
        }
        let nodes = length / size as u64;
        let mut seen = Bits::new(nodes);
        let mut at = u64::from(u32be(&head, 24));
        let mut count = 0usize;
        while at != 0 {
            // a node that comes again is a loop
            if !seen.take(at) || at >= nodes {
                return false;
            }
            let Ok(node) = read_stream(&*self.dev, stream, at * size as u64, size) else { return false };
            let records = usize::from(u16be(&node, 10));
            if node[8] != 0xff || records > (size - 14) / 4 {
                return false;
            }
            let top = size - 2 * (records + 1);
            for i in 0..records {
                let start = usize::from(u16be(&node, size - 2 * (i + 1)));
                let end = usize::from(u16be(&node, size - 2 * (i + 2)));
                if start < 14 || end <= start || end > top {
                    return false;
                }
                let record = &node[start..end];
                let key = usize::from(u16be(record, 0));
                let data = (2 + key).next_multiple_of(2);
                let (Some(k), Some(d)) = (record.get(2..2 + key), record.get(data..)) else { return false };
                f(k, d);
                count += 1;
                if count > MOST_RECORDS {
                    return false;
                }
            }
            at = u64::from(u32be(&node, 0));
        }
        true
    }

    fn catalog(&self) -> &Catalog {
        self.catalog.get_or_init(|| {
            let mut c = Catalog::default();
            let (stream, whole) = self.stream(&self.catalog_file, CATALOG_FILE, 0);
            let good = self.records(&stream, &mut |key, d| {
                let kind = u16be(d, 0);
                if !(kind == 1 && d.len() >= 88 || kind == 2 && d.len() >= 248) || key.len() < 6 {
                    return;
                }
                let parent = u32be(key, 0);
                let units = usize::from(u16be(key, 4)).min(255);
                let Some(name) = key.get(6..6 + units * 2) else { return };
                let name = String::from_utf16_lossy(&name.as_chunks::<2>().0.iter().map(|p| u16::from_be_bytes(*p)).collect::<Vec<_>>());
                let id = u32be(d, 8);
                let node = Node {
                    folder: kind == 1,
                    times: [u32be(d, 12), u32be(d, 16), u32be(d, 24)],
                    owner_flags: u8at(d, 41),
                    mode: u16be(d, 42),
                    special: u32be(d, 44),
                    finder: if kind == 2 { d[48..56].try_into().unwrap_or_default() } else { [0; 8] },
                    data: if kind == 2 { fork(d, 88) } else { Fork::default() },
                    resource: if kind == 2 { fork(d, 168) } else { Fork::default() },
                };
                c.nodes.insert(id, node);
                c.children.entry(parent).or_default().push((name, id));
            });
            c.broken = !good || !whole;
            // the files of hard links are in a hidden folder of the top folder
            let private = c.children.get(&ROOT).and_then(|l| l.iter().find(|x| x.0 == PRIVATE_FILES)).map(|x| x.1);
            for (name, id) in private.and_then(|p| c.children.get(&p)).into_iter().flatten() {
                if let Some(n) = name.strip_prefix("iNode").and_then(|n| n.parse().ok()) {
                    c.links.insert(n, *id);
                }
            }
            if self.attributes_file.size > 0 {
                let (stream, _) = self.stream(&self.attributes_file, ATTRIBUTES_FILE, 0);
                let want: Vec<u8> = "com.apple.decmpfs".encode_utf16().flat_map(u16::to_be_bytes).collect();
                self.records(&stream, &mut |key, d| {
                    let named = key.len() >= 12 && u32be(key, 6) == 0 && key.get(12..12 + want.len()) == Some(&want[..]) && usize::from(u16be(key, 10)) * 2 == want.len();
                    // a value inside the tree
                    if named && u32be(d, 0) == 0x10 {
                        let size = u32be(d, 12) as usize;
                        if let Some(p) = d.get(16..16usize.saturating_add(size)).and_then(decmpfs::parse) {
                            c.packed.insert(u32be(key, 2), p);
                        }
                    }
                });
            }
            c
        })
    }

    /// The number of the file that has the content of `id`.
    fn target(c: &Catalog, id: u32) -> u32 {
        c.nodes.get(&id).filter(|n| &n.finder == b"hlnkhfs+").and_then(|n| c.links.get(&n.special)).copied().unwrap_or(id)
    }

    fn system_files(&self, visit: &mut Visit) -> Result<(), Fail> {
        let files = [
            ("/$AllocationFile", &self.allocation, ALLOCATION_FILE),
            ("/$Extents", &self.extents_file, EXTENTS_FILE),
            ("/$Catalog", &self.catalog_file, CATALOG_FILE),
            ("/$Attributes", &self.attributes_file, ATTRIBUTES_FILE),
        ];
        for (path, f, id) in files {
            if f.size == 0 {
                continue;
            }
            let (extents, whole) = self.stream(f, id, 0);
            visit(Entry { path: path.into(), id: id.into(), size: f.size, valid: f.size, system: true, broken: !whole, extents, ..Default::default() })?;
        }
        Ok(())
    }
}

impl Folders for HfsPlus {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let c = self.catalog();
        let list = c.children.get(&(folder.1 as u32)).into_iter().flatten();
        let shown = list.filter(|(name, _)| !(folder.1 == u64::from(ROOT) && (name == PRIVATE_FILES || name == PRIVATE_FOLDERS)));
        Ok(shown.map(|(name, id)| (name.clone(), (0, u64::from(Self::target(c, *id))))).collect())
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let c = self.catalog();
        let number = id.1 as u32;
        let n = c.nodes.get(&number)?;
        let kind = n.mode & 0xf000;
        let mut e = Entry {
            id: id.1,
            created: time(n.times[0]),
            modified: time(n.times[1]),
            accessed: time(n.times[2]),
            attributes: u32::from(n.mode),
            folder: n.folder,
            link: kind == 0xa000 || matches!(&n.finder, b"slnkrhap" | b"fdrpMACS"),
            other: !matches!(kind, 0 | 0x4000 | 0x8000 | 0xa000),
            system: number < 16 && number != ROOT,
            ..Default::default()
        };
        // the files of the journal
        if c.children.get(&ROOT).is_some_and(|l| l.iter().any(|x| x.1 == number && matches!(x.0.as_str(), ".journal" | ".journal_info_block"))) {
            e.system = true;
        }
        if e.folder || e.link || e.other {
            return Some(e);
        }
        if n.owner_flags & UF_COMPRESSED != 0 {
            e.compressed = true;
            let Some(p) = c.packed.get(&number) else {
                e.broken = true;
                return Some(e);
            };
            e.size = p.size;
            e.valid = p.size;
            e.resident = !p.in_fork();
            if p.in_fork() {
                let (extents, whole) = self.stream(&n.resource, number, 0xff);
                e.broken = !whole;
                e.extents = extents;
            }
            return Some(e);
        }
        e.size = n.data.size;
        e.valid = e.size;
        let (extents, whole) = self.stream(&n.data, number, 0);
        e.broken = !whole;
        e.extents = extents;
        Some(e)
    }
}

impl FileSystem for HfsPlus {
    fn kind(&self) -> Kind {
        Kind::Hfsplus
    }
    fn layout(&self) -> Layout {
        self.layout
    }
    fn used(&self, f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        let (stream, _) = self.stream(&self.allocation, ALLOCATION_FILE, 0);
        let mut runs = Runs::default();
        let bytes = self.blocks.div_ceil(8);
        let mut at = 0;
        while at < bytes {
            let n = (bytes - at).min(1 << 16);
            let mut map = read_stream(&*self.dev, &stream, at, n as usize)?;
            // the first block is the highest bit of the first byte
            for b in &mut map {
                *b = b.reverse_bits();
            }
            runs.bits(&map, at * 8, self.blocks - at * 8, f)?;
            at += n;
        }
        runs.end(f)
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        if self.catalog().nodes.is_empty() {
            return Err(damaged("the catalog of HFS+ can't be read"));
        }
        if what.system {
            self.system_files(visit)?;
        }
        tree::walk(self, (0, u64::from(ROOT)), what, false, self.files, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        if self.catalog().nodes.is_empty() {
            return Err(damaged("the catalog of HFS+ can't be read"));
        }
        tree::walk(self, (0, u64::from(ROOT)), Walk::default(), true, self.files, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        // zeros in the place of a missing extent would look like the content
        if entry.broken {
            return Err(damaged("a part of the file is missing"));
        }
        if entry.compressed {
            let packed = self.catalog().packed.get(&(entry.id as u32)).ok_or_else(|| damaged("the compressed content is not there"))?;
            let size = entry.extents.last().map_or(0, |x| x.file_offset + x.length);
            let fork = |at: u64, len: usize| {
                if at.checked_add(len as u64).is_none_or(|e| e > size) {
                    return Err(damaged("compressed content is past its end"));
                }
                Ok(read_stream(&*self.dev, &entry.extents, at, len)?)
            };
            return packed.read(&fork, offset, buf);
        }
        read_extents(&*self.dev, entry, offset, buf)
    }
    fn clean(&self) -> bool {
        false
    }
    fn log_open(&self) -> bool {
        self.journal_open
    }
    fn note(&self) -> Option<&'static str> {
        if self.missed.load(Relaxed) {
            return Some(tree::MISSED);
        }
        if self.catalog().broken {
            Some("A part of the catalog is damaged. Some files are not in the list.")
        } else if self.journal_open {
            Some("The journal has changes that are not applied. Some files can be old or missing.")
        } else {
            None
        }
    }
}
