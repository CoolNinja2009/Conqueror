//! HFS, the file system of the Macintosh before HFS+. All numbers of the volume are big-endian. The reader takes all
//! leaf records of the catalog and of the extents file at one time, so it needs no order of names.
//!
//! It reads the data fork of each file. It does not read the resource fork: `note` says it when a file has one.
//! An HFS volume can also be a wrapper: a small volume for old computers with an HFS+ volume in it. The HFS+ reader
//! then reads the inner volume, and `Wrapped` moves its offsets to the start of the partition.
use std::collections::HashMap;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, OnceLock};

use super::hfsplus::HfsPlus;
use super::tree::{self, Folders, Id};
use super::*;
use crate::dev::Window;

const ROOT: u32 = 2;
const EXTENTS_FILE: u32 = 3;
const CATALOG_FILE: u32 = 4;
/// Seconds from 1904 to 1970.
const EPOCH: i64 = 2_082_844_800;
const MOST_RECORDS: usize = 1 << 21;
/// The volume attributes: the computer closed the volume, and the volume has errors.
const CLOSED: u16 = 0x100;
const WRONG: u16 = 0x800;
/// The flags of the Finder: the file is an alias, and the item is hidden.
const ALIAS: u16 = 0x8000;
const HIDDEN: u16 = 0x4000;
/// The characters 0x80 to 0xFF of the code page of the Macintosh.
const MAC_ROMAN: &str = "ÄÅÇÉÑÖÜáàâäãåçéèêëíìîïñóòôöõúùûü†°¢£§•¶ß®©™´¨≠ÆØ∞±≤≥¥µ∂∑∏π∫ªºΩæø¿¡¬√ƒ≈∆«»…\u{a0}ÀÃÕŒœ–—“”‘’÷◊ÿŸ⁄€‹›ﬁﬂ‡·‚„‰ÂÊÁËÈÍÎÏÌÓÔ\u{f8ff}ÒÚÛÙıˆ˜¯˘˙˚¸˝˛ˇ";

type Pieces = [(u16, u16); 3];

struct Node {
    folder: bool,
    created: u32,
    modified: u32,
    /// In the form of Windows: 1 locked, 2 hidden.
    attributes: u32,
    alias: bool,
    size: u32,
    first: Pieces,
}

#[derive(Default)]
struct Catalog {
    nodes: HashMap<u32, Node>,
    children: HashMap<u32, Vec<(String, u32)>>,
    broken: bool,
    /// A file has a resource fork.
    resources: bool,
}

/// The extents that did not fit into the record of a file: (first block in the file, extents), in order.
type Overflow = HashMap<u32, Vec<(u16, Pieces)>>;

pub struct Hfs {
    dev: Arc<dyn Dev>,
    layout: Layout,
    files: u64,
    /// The size in bytes and the first extents of the two B-trees.
    extents_file: (u32, Pieces),
    catalog_file: (u32, Pieces),
    overflow: OnceLock<Overflow>,
    catalog: OnceLock<Catalog>,
    closed: bool,
    label: String,
    missed: AtomicBool,
}

fn mac_roman(b: &[u8]) -> String {
    b.iter().map(|c| if *c < 0x80 { char::from(*c) } else { MAC_ROMAN.chars().nth(usize::from(*c) - 0x80).unwrap_or('\u{fffd}') }).collect()
}

fn pieces(b: &[u8], at: usize) -> Pieces {
    [0, 4, 8].map(|n| (u16be(b, at + n), u16be(b, at + n + 2)))
}

/// The Macintosh has local time. It comes as if it were UTC.
fn time(t: u32) -> Option<i64> {
    (t != 0).then(|| i64::from(t) - EPOCH)
}

/// The master directory block, when all its numbers agree.
fn master(dev: &dyn Dev) -> Option<(Vec<u8>, Layout)> {
    let m = read_bytes(dev, 1024, 512).ok()?;
    let size = u64::from(u32be(&m, 20));
    let layout = Layout { cluster_size: size, clusters: u64::from(u16be(&m, 18)), first: u64::from(u16be(&m, 28)) * 512 };
    // the bitmap is after this block and before the first allocation block, and the volume has a name of 1 to 27 letters
    let bitmap = u64::from(u16be(&m, 14)) * 512;
    let good = m.starts_with(b"BD")
        && size > 0
        && size.is_multiple_of(512)
        && layout.clusters > 0
        && bitmap >= 1536
        && bitmap < layout.first
        && layout.first - bitmap >= layout.clusters.div_ceil(8)
        && (1..=27).contains(&u8at(&m, 36));
    good.then_some((m, layout))
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    master(dev).is_some()
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    let (m, layout) = master(&*dev).ok_or_else(|| damaged("the first block of HFS is wrong"))?;
    if &m[124..126] == b"H+" {
        let start = layout.first + u64::from(u16be(&m, 126)) * layout.cluster_size;
        let length = u64::from(u16be(&m, 128)) * layout.cluster_size;
        if start + length > dev.size() {
            return Err(damaged("the HFS+ volume in the HFS volume is past the end of the partition"));
        }
        let inner = HfsPlus::open(Arc::new(Window::new(dev, start, length)))?;
        return Ok(Box::new(Wrapped { inner, start }));
    }
    if layout.end() > dev.size() {
        return Err(damaged("the HFS volume is larger than its partition"));
    }
    let attributes = u16be(&m, 10);
    let name = &m[37..37 + usize::from(m[36]).min(27)];
    let fs = Hfs {
        layout,
        files: u64::from(u32be(&m, 84)) + u64::from(u32be(&m, 88)),
        extents_file: (u32be(&m, 130), pieces(&m, 134)),
        catalog_file: (u32be(&m, 146), pieces(&m, 150)),
        overflow: OnceLock::new(),
        catalog: OnceLock::new(),
        closed: attributes & CLOSED != 0 && attributes & WRONG == 0,
        label: mac_roman(name),
        missed: AtomicBool::new(false),
        dev,
    };
    if fs.catalog_file.0 == 0 {
        return Err(damaged("the catalog of HFS is not there"));
    }
    Ok(Box::new(fs))
}

impl Hfs {
    /// The extents of a data fork as a stream. False in the second value: a part is missing.
    fn stream(&self, size: u32, first: &Pieces, file: u32) -> (Vec<Extent>, bool) {
        let bs = self.layout.cluster_size;
        let need = u64::from(size).div_ceil(bs);
        let mut out = Vec::new();
        let mut blocks = 0u64;
        // the extents file has no extents outside the first block of the volume
        let more = if file == EXTENTS_FILE { None } else { self.overflow().get(&file) };
        let mut next = 0;
        let mut list = first;
        while blocks < need {
            for &(start, count) in list.iter().take_while(|e| e.1 != 0) {
                if u64::from(start) + u64::from(count) > self.layout.clusters {
                    return (out, false);
                }
                push(&mut out, blocks * bs, Some(self.layout.first + u64::from(start) * bs), u64::from(count) * bs, false);
                blocks += u64::from(count);
            }
            if blocks >= need {
                break;
            }
            // the next record starts where this one ends
            let Some(found) = more.and_then(|m| m.get(next)).filter(|m| u64::from(m.0) == blocks && m.1[0].1 != 0) else { return (out, false) };
            next += 1;
            list = &found.1;
        }
        (out, true)
    }

    fn overflow(&self) -> &Overflow {
        self.overflow.get_or_init(|| {
            let mut out = Overflow::new();
            let (stream, _) = self.stream(self.extents_file.0, &self.extents_file.1, EXTENTS_FILE);
            // a damaged tree makes the files that need it broken
            self.records(&stream, &mut |key, data| {
                // the kind 0 is the data fork
                if key.len() >= 7 && key[0] == 0 && data.len() >= 12 {
                    out.entry(u32be(key, 1)).or_default().push((u16be(key, 5), pieces(data, 0)));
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
        if head[8] != 1 || !size.is_power_of_two() || !(512..=32768).contains(&size) {
            return false;
        }
        let nodes = length / size as u64;
        let mut seen = Bits::new(nodes);
        let mut at = u64::from(u32be(&head, 24));
        let (want, mut count) = (u32be(&head, 20) as usize, 0usize);
        while at != 0 {
            // a node that comes again is a loop
            if at >= nodes || !seen.take(at) {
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
                let key = usize::from(record[0]);
                count += 1;
                // a deleted record has no key
                if key > 0 {
                    let (Some(k), Some(d)) = (record.get(1..1 + key), record.get((1 + key).next_multiple_of(2)..)) else { return false };
                    f(k, d);
                }
                if count > MOST_RECORDS {
                    return false;
                }
            }
            at = u64::from(u32be(&node, 0));
        }
        count >= want
    }

    fn catalog(&self) -> &Catalog {
        self.catalog.get_or_init(|| {
            let mut c = Catalog::default();
            let (stream, whole) = self.stream(self.catalog_file.0, &self.catalog_file.1, CATALOG_FILE);
            let mut odd = false;
            let good = self.records(&stream, &mut |key, d| {
                let kind = d.first().copied().unwrap_or(0);
                // the kinds 3 and 4 only tell the folder of an item
                if matches!(kind, 3 | 4) {
                    return;
                }
                let name = key.get(6..6 + usize::from(u8at(key, 5)));
                let (Some(name), true) = (name, kind == 1 && d.len() >= 70 || kind == 2 && d.len() >= 102) else {
                    odd = true;
                    return;
                };
                let (id, node) = if kind == 1 {
                    let hidden = u16be(d, 30) & HIDDEN != 0;
                    let node = Node { folder: true, created: u32be(d, 10), modified: u32be(d, 14), attributes: u32::from(hidden) * 2, alias: false, size: 0, first: Default::default() };
                    (u32be(d, 6), node)
                } else {
                    let finder = u16be(d, 12);
                    c.resources |= u32be(d, 36) != 0;
                    let node = Node {
                        folder: false,
                        created: u32be(d, 44),
                        modified: u32be(d, 48),
                        attributes: u32::from(d[2] & 1) | u32::from(finder & HIDDEN != 0) * 2,
                        alias: finder & ALIAS != 0,
                        size: u32be(d, 26),
                        first: pieces(d, 74),
                    };
                    (u32be(d, 20), node)
                };
                c.children.entry(u32be(key, 1)).or_default().push((mac_roman(name), id));
                // two items with one number: the second one would hide the first one
                odd |= c.nodes.insert(id, node).is_some();
            });
            c.broken = !good || !whole || odd;
            c
        })
    }

    fn system_files(&self, visit: &mut Visit) -> Result<(), Fail> {
        for (path, f, id) in [("/$Extents", &self.extents_file, EXTENTS_FILE), ("/$Catalog", &self.catalog_file, CATALOG_FILE)] {
            let (extents, whole) = self.stream(f.0, &f.1, id);
            visit(Entry { path: path.into(), id: id.into(), size: f.0.into(), valid: f.0.into(), system: true, broken: !whole, extents, ..Default::default() })?;
        }
        Ok(())
    }
}

impl Folders for Hfs {
    fn missed(&self) -> &AtomicBool {
        &self.missed
    }

    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let list = self.catalog().children.get(&(folder.1 as u32)).into_iter().flatten();
        Ok(list.map(|(name, id)| (name.clone(), (0, u64::from(*id)))).collect())
    }

    fn item(&self, id: Id) -> Option<Entry> {
        let number = id.1 as u32;
        let n = self.catalog().nodes.get(&number)?;
        let mut e = Entry {
            id: id.1,
            created: time(n.created),
            modified: time(n.modified),
            attributes: n.attributes,
            folder: n.folder,
            // the target of an alias is in the resource fork
            link: n.alias && n.size == 0,
            ..Default::default()
        };
        if e.folder || e.link {
            return Some(e);
        }
        e.size = n.size.into();
        e.valid = e.size;
        let (extents, whole) = self.stream(n.size, &n.first, number);
        e.broken = !whole;
        e.extents = extents;
        Some(e)
    }
}

impl FileSystem for Hfs {
    fn kind(&self) -> Kind {
        Kind::Hfs
    }
    fn layout(&self) -> Layout {
        self.layout
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of HFS."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        if self.catalog().nodes.is_empty() {
            return Err(damaged("the catalog of HFS can't be read"));
        }
        if what.system {
            self.system_files(visit)?;
        }
        tree::walk(self, (0, ROOT.into()), what, false, self.files, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        // zeros in the place of a missing extent would look like the content
        if entry.broken {
            return Err(damaged("a part of the file is missing"));
        }
        read_extents(&*self.dev, entry, offset, buf)
    }
    fn clean(&self) -> bool {
        false
    }
    fn note(&self) -> Option<&'static str> {
        let c = self.catalog();
        if self.missed.load(Relaxed) {
            Some(tree::MISSED)
        } else if c.broken {
            Some("A part of the catalog is damaged. Some files are not in the list.")
        } else if !self.closed {
            Some("The computer did not close this volume correctly. Some files can be old or missing.")
        } else if c.resources {
            Some("Some files have a resource fork, which only a Mac uses. Conqueror does not copy the resource forks.")
        } else {
            None
        }
    }
    fn label(&self) -> String {
        self.label.clone()
    }
}

/// An HFS+ volume in an HFS volume. The inner reader counts from the start of the inner volume, all callers from the
/// start of the partition.
struct Wrapped {
    inner: HfsPlus,
    start: u64,
}

impl Wrapped {
    fn outside(&self, mut e: Entry) -> Entry {
        for x in &mut e.extents {
            x.offset = x.offset.map(|o| o.saturating_add(self.start));
        }
        e
    }
}

impl FileSystem for Wrapped {
    fn kind(&self) -> Kind {
        self.inner.kind()
    }
    fn layout(&self) -> Layout {
        let l = self.inner.layout();
        Layout { first: l.first + self.start, ..l }
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        // the map of the inner volume does not cover the HFS volume around it
        Err(Fail::unsupported("Conqueror does not read the map of free space of an HFS+ volume in an HFS volume."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.inner.walk(what, tick, &mut |e| visit(self.outside(e)))
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.inner.walk_names(tick, &mut |e| visit(self.outside(e)))
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        let mut e = entry.clone();
        for x in &mut e.extents {
            if let Some(o) = &mut x.offset {
                *o = o.checked_sub(self.start).ok_or_else(|| damaged("an extent is before the start of the HFS+ volume"))?;
            }
        }
        self.inner.read_file(&e, offset, buf)
    }
    fn clean(&self) -> bool {
        false
    }
    fn log_open(&self) -> bool {
        self.inner.log_open()
    }
    fn note(&self) -> Option<&'static str> {
        self.inner.note()
    }
    fn label(&self) -> String {
        self.inner.label()
    }
}
