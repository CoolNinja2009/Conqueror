//! YAFFS2 and YAFFS1, as a dump of NAND flash with the spare area after each page, and the images of mkyaffs2image.
//!
//! YAFFS has no superblock and no magic number: each page has tags in its spare area. The place of the tags is different for each
//! driver, so the reader finds the size of the page and this place from the object headers, whose values must agree with their tags.
//! It accepts a dump only when several pages prove one layout. It reads all tags one time, at the first walk or the first read.
//! It does not read a dump without spare areas, or tags inside the page: nothing would prove them. It does not correct bit errors
//! of the content with the ECC of the flash, because each controller has its own form. It skips extended attributes and the targets of links.
use std::collections::{BTreeMap, HashMap};
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use super::tree::{self, Folders, Id};
use super::*;

const FILE: u32 = 1;
const SYMLINK: u32 = 2;
const FOLDER: u32 = 3;
const HARDLINK: u32 = 4;
const SPECIAL: u32 = 5;
const ROOT: u32 = 1;
const LOST: u32 = 2;
/// The folders of removed files.
const UNLINKED: u32 = 3;
const DELETED: u32 = 4;
/// The tags of a summary of a block.
const SUMMARY: u32 = 0x10;
const MOST_OBJECT: u32 = 0x3ffff;
const MOST_CHUNK: u32 = 1 << 28;
/// The numbers of the blocks in the order of their writes. Others are for a checkpoint or a bad block.
const SEQUENCES: std::ops::Range<u32> = 0x1000..0xefff_ff00;
/// The mark of tags that also have values of the object header.
const EXTRA: u32 = 1 << 31;
const HEADER: usize = 512;
const MOST_PAGES: u64 = 1 << 22;
/// (page, spare area)
const SIZES: &[(usize, usize)] = &[(2048, 64), (2048, 128), (4096, 128), (4096, 224), (4096, 256), (8192, 256), (8192, 448), (8192, 512), (1024, 32)];

/// Where the tags of YAFFS1 are in the spare area of 16 bytes: the layout of YAFFS itself, and the one of Linux.
const OLD: [[usize; 8]; 2] = [[0, 1, 2, 3, 6, 7, 11, 12], [8, 9, 10, 11, 12, 13, 14, 15]];

#[derive(Clone, Copy, PartialEq, Debug)]
enum Form {
    /// YAFFS1, with the layout number of `OLD`.
    One(usize),
    /// YAFFS2: the place of the tags in the spare area, and if they have a checksum.
    Two(usize, bool),
}

#[derive(Clone, Copy, Debug)]
struct Shape {
    page: usize,
    spare: usize,
    form: Form,
    big: bool,
}
impl Shape {
    fn n32(&self, b: &[u8], at: usize) -> u32 {
        if self.big { u32be(b, at) } else { u32le(b, at) }
    }
    fn step(&self) -> usize {
        self.page + self.spare
    }
}

#[derive(Clone, Copy, PartialEq, Debug)]
struct Tags {
    /// YAFFS2: the number of the block. YAFFS1: the 2-bit number of the version.
    sequence: u32,
    object: u32,
    /// 0: an object header.
    chunk: u32,
    bytes: u32,
    /// The type and the parent from tags with values of the header.
    extra: Option<(u32, u32)>,
}

enum Page {
    Empty,
    Used(Tags),
    /// Tags of YAFFS1 after the correction of a bit. This checksum cannot tell one wrong bit from more, so they can still be wrong.
    Fixed(Tags),
    /// Not a page of a file: deleted, or a checkpoint or a summary.
    Skip,
    Damaged,
}

/// The values of an object header.
struct Header {
    kind: u32,
    parent: u32,
    name: Vec<u8>,
    mode: u32,
    accessed: u32,
    modified: u32,
    size: u64,
    target: u32,
    shadows: u32,
    shrink: bool,
}

/// An object header. None: the page cannot be one.
fn header(b: &[u8], s: &Shape) -> Option<Header> {
    if b.len() < HEADER {
        return None;
    }
    let v = |at| s.n32(b, at);
    let kind = v(0);
    let name = &b[10..266];
    let name = &name[..name.iter().position(|c| *c == 0)?];
    let (parent, high) = (v(4), v(496));
    if !(FILE..=SPECIAL).contains(&kind) || !(1..=MOST_OBJECT).contains(&parent) || name.iter().any(|c| *c < 0x20 || *c == b'/' || *c == 0x7f) {
        return None;
    }
    // old versions do not know the high part of the size
    let size = u64::from(v(292)) | if high == u32::MAX { 0 } else { u64::from(high) << 32 };
    let shadows = v(504);
    Some(Header { kind, parent, name: name.to_vec(), mode: v(268), accessed: v(280), modified: v(284), size, target: v(296), shadows: if shadows <= MOST_OBJECT { shadows } else { 0 }, shrink: v(508) != 0 })
}

/// The parity of the tags of YAFFS2: (columns, lines, inverted lines).
fn parity(b: &[u8]) -> (u8, u32, u32) {
    let (mut columns, mut lines, mut inverted) = (0u8, 0u32, 0u32);
    for (i, b) in b.iter().enumerate() {
        // two bits for each of the three bits of a column number
        for (at, half) in [(0, 0x55u8), (2, 0x33), (4, 0x0f)] {
            columns ^= (((b & half).count_ones() & 1) | ((b & !half).count_ones() & 1) << 1) as u8 * (1 << at);
        }
        if b.count_ones() & 1 != 0 {
            lines ^= i as u32;
            inverted ^= !(i as u32);
        }
    }
    (columns, lines, inverted)
}

/// Checks the 16 bytes of tags with the 12 bytes after them, and corrects one wrong bit. False: more is wrong.
fn repair(t: &mut [u8]) -> bool {
    let (columns, lines, inverted) = parity(&t[..16]);
    // a tool on another computer writes the numbers of the checksum in its own byte order
    [u32le(t, 20), u32be(t, 20)].into_iter().zip([u32le(t, 24), u32be(t, 24)]).any(|(l, i)| {
        let (dc, dl, di) = ((t[16] ^ columns) & 0x3f, l ^ lines, i ^ inverted);
        if dc == 0 && dl == 0 && di == 0 || dc.count_ones() + dl.count_ones() + di.count_ones() == 1 {
            return true;
        }
        if dl != !di || dl >= 16 || (dc ^ dc >> 1) & 0x15 != 0x15 {
            return false;
        }
        t[dl as usize] ^= 1 << ((dc >> 5 & 1) << 2 | (dc >> 3 & 1) << 1 | (dc >> 1 & 1));
        true
    })
}

/// The tags of YAFFS1 with their checksum, and if a bit was wrong. Some(None): the page is deleted. None: the tags are damaged.
fn old_tags(spare: &[u8], layout: usize, big: bool) -> Option<Option<(Tags, bool)>> {
    let mut t = OLD[layout].map(|i| u8at(spare, i));
    let deleted = if layout == 0 { u8at(spare, 4).count_ones() < 7 } else { t[7] & if big { 2 } else { 0x40 } == 0 };
    if deleted {
        return Some(None);
    }
    for fixed in [false, true] {
        let (a, b) = if big { (u32be(&t, 0), u32be(&t, 4)) } else { (u32le(&t, 0), u32le(&t, 4)) };
        let (chunk, sequence, bytes, object, sum) = if big { (a >> 12, a >> 10 & 3, a & 0x3ff, b >> 14, b >> 2 & 0xfff) } else { (a & 0xfffff, a >> 20 & 3, a >> 22, b & 0x3ffff, b >> 18 & 0xfff) };
        let mut plain = t;
        let clear = if big { b & !(0xfff << 2) } else { b & !(0xfff << 18) };
        plain[4..].copy_from_slice(&if big { clear.to_be_bytes() } else { clear.to_le_bytes() });
        let wrong = sum ^ (0..64u32).filter(|i| plain[(i / 8) as usize] >> (i % 8) & 1 != 0).fold(0, |e, i| e ^ (i + 1));
        if wrong == 0 {
            return Some(Some((Tags { sequence, object, chunk, bytes, extra: None }, fixed)));
        }
        if wrong > 64 {
            return None;
        }
        t[((wrong - 1) / 8) as usize] ^= 1 << ((wrong - 1) % 8);
    }
    None
}

/// The tags in the spare area of a page.
fn tags(spare: &[u8], s: &Shape) -> Page {
    match s.form {
        Form::One(layout) => {
            if OLD[layout].iter().all(|i| u8at(spare, *i) == 0xff) {
                return Page::Empty;
            }
            match old_tags(spare, layout, s.big) {
                // the number of bytes of a header has no meaning
                Some(Some((t, fixed))) if t.object > 0 && (t.chunk == 0 || t.bytes <= 512) => if fixed { Page::Fixed(t) } else { Page::Used(t) },
                Some(None) => Page::Skip,
                _ => Page::Damaged,
            }
        }
        Form::Two(at, sum) => {
            let Some(t) = spare.get(at..at + if sum { 28 } else { 16 }) else { return Page::Damaged };
            if t[..16].iter().all(|b| *b == 0xff) {
                return Page::Empty;
            }
            let mut t = t.to_vec();
            if sum && !repair(&mut t) {
                return Page::Damaged;
            }
            let v = |i: usize| s.n32(&t, i * 4);
            let (sequence, mut object, mut chunk, mut bytes, mut extra) = (v(0), v(1), v(2), v(3), None);
            if !SEQUENCES.contains(&sequence) {
                return Page::Skip;
            }
            if chunk & EXTRA != 0 {
                extra = Some((object >> 28, chunk & 0x0fff_ffff));
                (object, chunk, bytes) = (object & 0x0fff_ffff, 0, 0);
            }
            if object == SUMMARY {
                return Page::Skip;
            }
            if object == 0 || object > MOST_OBJECT || chunk >= MOST_CHUNK || chunk > 0 && bytes as usize > s.page {
                return Page::Damaged;
            }
            Page::Used(Tags { sequence, object, chunk, bytes, extra })
        }
    }
}

/// True when the tags are the ones of this header.
fn agree(t: &Tags, h: &Header) -> bool {
    t.chunk == 0 && t.extra.is_none_or(|e| e == (h.kind, h.parent))
}

/// The layout of a dump, or None when its pages do not prove one.
fn detect(dev: &dyn Dev) -> Option<Shape> {
    let old = (dev.size() % 528 == 0).then_some((512, 16));
    for (page, spare) in SIZES.iter().copied().filter(|(p, s)| dev.size() % (p + s) as u64 == 0).chain(old) {
        let step = (page + spare) as u64;
        let count = dev.size() / step;
        // the first pages, and the start of the blocks: the first blocks of a dump can be empty
        let places = (0..count.min(32)).chain((1..64).flat_map(|b| (0..4).map(move |i| b * 64 + i)).filter(|p| *p < count));
        let mut pages: Vec<Vec<u8>> = Vec::new();
        for p in places {
            let b = read_bytes(dev, p * step, step as usize).ok()?;
            if b.iter().any(|b| *b != 0xff) {
                pages.push(b);
            }
        }
        if pages.len() < 3 {
            continue;
        }
        for big in [false, true] {
            let forms: Vec<Form> = if page == 512 { vec![Form::One(0), Form::One(1)] } else { (0..=spare - 28).map(|at| Form::Two(at, true)).chain((0..=spare - 16).map(|at| Form::Two(at, false))).collect() };
            let mut s = Shape { page, spare, form: forms[0], big };
            let headers: Vec<Option<Header>> = pages.iter().map(|b| header(b, &s)).collect();
            if headers.iter().flatten().count() < 2 {
                continue;
            }
            for form in forms {
                s.form = form;
                let (mut proof, mut good, mut wrong) = (0, 0, 0);
                let mut objects = std::collections::HashSet::new();
                for (b, h) in pages.iter().zip(&headers) {
                    match (tags(&b[page..], &s), h) {
                        (Page::Used(t) | Page::Fixed(t), Some(h)) if agree(&t, h) => {
                            proof += 1;
                            objects.insert(t.object);
                        }
                        (Page::Used(t) | Page::Fixed(t), _) if t.chunk > 0 => good += 1,
                        (Page::Skip, _) => {}
                        _ => wrong += 1,
                    }
                }
                // two different headers, three pages, and almost no page against it
                if objects.len() >= 2 && proof + good >= 3 && wrong * 16 <= proof + good {
                    return Some(s);
                }
            }
        }
    }
    None
}

pub fn looks_like(dev: &dyn Dev) -> bool {
    detect(dev).is_some()
}

pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    let shape = detect(&*dev).ok_or_else(|| damaged("the pages of YAFFS have no common layout"))?;
    if dev.size() / shape.step() as u64 > MOST_PAGES {
        return Err(Fail::new("too_large", "This YAFFS dump has too many pages to read."));
    }
    Ok(Box::new(Yaffs { dev, shape, index: Default::default(), missed: AtomicBool::new(false), damage: AtomicBool::new(false) }))
}

/// A file, a folder or a link in work: the newest header, and the pages of the content.
#[derive(Default)]
struct Object {
    /// The page of the newest header, and its version number (YAFFS1).
    header: Option<(u32, u32)>,
    kind: u32,
    parent: u32,
    name: Vec<u8>,
    target: u32,
    mode: u32,
    accessed: u32,
    modified: u32,
    size: u64,
    /// The end of the content that the pages show.
    seen: u64,
    /// Older pages from this offset are not in the file now: it was shorter for some time.
    limit: u64,
    /// The pages of the content: number in the file -> (page of the dump, bytes, version number of YAFFS1).
    pages: BTreeMap<u32, (u32, u32, u32)>,
    broken: bool,
}

#[derive(Default)]
struct Index {
    objects: HashMap<u32, Object>,
    folders: HashMap<u32, Vec<(Vec<u8>, u32)>>,
    /// Objects of YAFFS1 whose name another object took.
    shadowed: Vec<u32>,
    damage: bool,
    /// Some tags of YAFFS1 are a correction.
    fixed: bool,
}

struct Yaffs {
    dev: Arc<dyn Dev>,
    shape: Shape,
    index: Mutex<Option<Arc<Index>>>,
    missed: AtomicBool,
    damage: AtomicBool,
}

impl Yaffs {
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

    fn header(&self, page: u32) -> Option<Header> {
        header(&read_bytes(&*self.dev, u64::from(page) * self.shape.step() as u64, HEADER).ok()?, &self.shape)
    }

    fn scan(&self, tick: &mut Tick) -> Result<Index, Fail> {
        let step = self.shape.step();
        let count = self.dev.size() / step as u64;
        let mut index = Index::default();
        let mut pages: Vec<(u32, Tags)> = Vec::new();
        let some = (1usize << 20) / step;
        let mut at = 0;
        while at < count {
            tick(at * step as u64, self.dev.size())?;
            let n = (count - at).min(some as u64);
            let data = read_bytes(&*self.dev, at * step as u64, n as usize * step)?;
            for (i, b) in data.chunks_exact(step).enumerate() {
                match tags(&b[self.shape.page..], &self.shape) {
                    Page::Used(t) => pages.push(((at + i as u64) as u32, t)),
                    Page::Fixed(t) => {
                        index.fixed = true;
                        pages.push(((at + i as u64) as u32, t));
                    }
                    Page::Damaged => index.damage = true,
                    Page::Empty | Page::Skip => {}
                }
            }
            at += n;
        }
        let new = !matches!(self.shape.form, Form::One(_));
        if new {
            // from the newest page to the oldest one
            pages.sort_unstable_by_key(|(page, t)| std::cmp::Reverse((t.sequence, *page)));
        }
        for (i, (page, t)) in pages.iter().enumerate() {
            if i % 4096 == 0 {
                tick(self.dev.size(), self.dev.size())?;
            }
            if new { self.newest_first(&mut index, *page, t) } else { self.oldest_first(&mut index, *page, t) }
        }
        index.link(self.shape.page as u64, new);
        Ok(index)
    }

    /// Adds a page of YAFFS2. Newer pages came before it.
    fn newest_first(&self, index: &mut Index, page: u32, t: &Tags) {
        let o = index.objects.entry(t.object).or_insert_with(|| Object { limit: u64::MAX, ..Default::default() });
        if t.chunk > 0 {
            let start = u64::from(t.chunk - 1) * self.shape.page as u64;
            if (o.kind == 0 || o.kind == FILE) && start < o.limit {
                o.pages.entry(t.chunk).or_insert((page, t.bytes, 0));
                // content that is newer than the header can make the file longer
                if o.header.is_none() {
                    o.seen = o.seen.max(start + u64::from(t.bytes));
                }
            }
            return;
        }
        let Some(h) = self.header(page).filter(|h| agree(t, h)) else {
            index.damage = true;
            return;
        };
        let gone = matches!(h.parent, UNLINKED | DELETED);
        if o.header.is_some() {
            // an old header can tell that the file was shorter at that time
            if o.kind == FILE && h.kind == FILE && (gone || h.shrink) {
                o.limit = o.limit.min(if gone { 0 } else { h.size });
            }
            return;
        }
        if h.kind != FILE {
            o.pages.clear();
        }
        o.size = h.size.max(o.seen);
        o.limit = o.limit.min(if gone { 0 } else { h.size });
        let shadows = h.shadows;
        o.fill(page, 0, h);
        // this object took the name of another one, which is gone
        if shadows > 0 {
            index.objects.entry(shadows).or_insert_with(|| Object { header: Some((page, 0)), kind: FILE, parent: UNLINKED, ..Default::default() });
        }
    }

    /// Adds a page of YAFFS1, in the order of the dump. Of two pages with the same number, the next version wins.
    fn oldest_first(&self, index: &mut Index, page: u32, t: &Tags) {
        let o = index.objects.entry(t.object).or_insert_with(|| Object { limit: u64::MAX, ..Default::default() });
        let next = |old: u32| (old + 1) & 3 == t.sequence;
        if t.chunk > 0 {
            if o.pages.get(&t.chunk).is_none_or(|p| next(p.2)) {
                o.pages.insert(t.chunk, (page, t.bytes, t.sequence));
            }
            return;
        }
        if o.header.is_some_and(|h| !next(h.1)) {
            return;
        }
        match self.header(page) {
            Some(h) => {
                let shadows = h.shadows;
                o.fill(page, t.sequence, h);
                if shadows > 0 && shadows != t.object {
                    index.shadowed.push(shadows);
                }
            }
            None => index.damage = true,
        }
    }
}

impl Object {
    fn fill(&mut self, page: u32, version: u32, h: Header) {
        self.header = Some((page, version));
        (self.kind, self.parent, self.name, self.target) = (h.kind, h.parent, h.name, h.target);
        (self.mode, self.accessed, self.modified) = (h.mode, h.accessed, h.modified);
    }
}

impl Index {
    /// Puts the objects into their folders.
    fn link(&mut self, page: u64, new: bool) {
        for id in std::mem::take(&mut self.shadowed) {
            if let Some(o) = self.objects.get_mut(&id) {
                o.parent = UNLINKED;
            }
        }
        let mut folders: HashMap<u32, Vec<(Vec<u8>, u32)>> = HashMap::new();
        for (id, o) in &self.objects {
            if *id == ROOT || matches!(o.parent, UNLINKED | DELETED) || matches!(*id, UNLINKED | DELETED) {
                continue;
            }
            if o.header.is_none() {
                // content without a header has no name. The lost folder has no header in most dumps.
                self.damage |= *id != LOST;
                continue;
            }
            let parent = if *id == LOST { ROOT } else { o.parent };
            let known = matches!(parent, ROOT | LOST) || self.objects.get(&parent).is_some_and(|p| p.kind == FOLDER && p.header.is_some());
            let target = if o.kind == HARDLINK { o.target } else { *id };
            folders.entry(if known { parent } else { LOST }).or_default().push((o.name.clone(), target));
        }
        if folders.contains_key(&LOST) && !self.objects.get(&LOST).is_some_and(|o| o.header.is_some()) {
            folders.entry(ROOT).or_default().push((b"lost+found".to_vec(), LOST));
        }
        for list in folders.values_mut() {
            list.sort_unstable();
        }
        self.folders = folders;
        for o in self.objects.values_mut().filter(|o| o.kind == FILE) {
            if !new {
                // YAFFS1 has a page for each part of a file, so the last one tells the size
                o.size = o.pages.iter().next_back().map_or(0, |(chunk, p)| u64::from(chunk - 1) * page + u64::from(p.1));
            }
            // when some pages are damaged, a part without a page is not a hole
            let need = o.size.div_ceil(page);
            o.broken = need > u64::from(MOST_CHUNK) || (self.damage || self.fixed) && need > 0 && (o.pages.range(1..=need as u32).count() as u64) < need;
        }
    }
}

struct Tree<'a> {
    fs: &'a Yaffs,
    index: Arc<Index>,
}
impl Folders for Tree<'_> {
    fn missed(&self) -> &AtomicBool {
        &self.fs.missed
    }
    fn children(&self, folder: Id) -> Result<Vec<(String, Id)>, Fail> {
        let list = self.index.folders.get(&(folder.1 as u32));
        Ok(list.into_iter().flatten().map(|(name, id)| (String::from_utf8_lossy(name).into_owned(), (0, u64::from(*id)))).collect())
    }
    fn item(&self, id: Id) -> Option<Entry> {
        let folder = Entry { id: id.1, attributes: 0o40755, folder: true, ..Default::default() };
        let Some(o) = self.index.objects.get(&(id.1 as u32)).filter(|o| o.header.is_some()) else {
            return (id.1 == u64::from(LOST)).then_some(folder);
        };
        // the target of a hard link is a link: damage
        if o.kind == HARDLINK {
            return None;
        }
        let size = if o.kind == FILE { o.size } else { 0 };
        Some(Entry {
            size,
            valid: size,
            modified: Some(i64::from(o.modified)),
            accessed: Some(i64::from(o.accessed)),
            attributes: o.mode,
            folder: o.kind == FOLDER,
            link: o.kind == SYMLINK,
            other: o.kind == SPECIAL,
            // the content is in the pages. No extent tells its place.
            resident: o.kind == FILE,
            broken: o.broken,
            ..folder
        })
    }
}

impl FileSystem for Yaffs {
    fn kind(&self) -> Kind {
        Kind::Yaffs2
    }
    fn layout(&self) -> Layout {
        let step = self.shape.step() as u64;
        Layout { cluster_size: step, clusters: self.dev.size() / step, first: 0 }
    }
    fn used(&self, _f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        Err(Fail::unsupported("Conqueror does not read the map of free space of YAFFS."))
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        let t = Tree { index: self.index(tick)?, fs: self };
        tree::walk(&t, (0, u64::from(ROOT)), what, false, t.index.objects.len() as u64, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        let t = Tree { index: self.index(tick)?, fs: self };
        tree::walk(&t, (0, u64::from(ROOT)), Walk::default(), true, t.index.objects.len() as u64, tick, visit)
    }
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        if entry.broken {
            return Err(damaged("a part of the file is missing"));
        }
        if offset >= entry.size || buf.is_empty() {
            return Ok(0);
        }
        let index = self.index(&mut |_, _| Ok(()))?;
        let o = index.objects.get(&(entry.id as u32)).filter(|o| o.kind == FILE).ok_or_else(|| damaged("the file is not there"))?;
        let n = (entry.size - offset).min(buf.len() as u64) as usize;
        let end = offset + n as u64;
        buf[..n].fill(0);
        let page = self.shape.page as u64;
        for (chunk, (place, bytes, _)) in o.pages.range((offset / page) as u32 + 1..=((end - 1) / page) as u32 + 1) {
            let start = u64::from(chunk - 1) * page;
            let (from, to) = (offset.max(start), end.min(start + u64::from(*bytes).min(page)));
            if from < to {
                let part = read_bytes(&*self.dev, u64::from(*place) * self.shape.step() as u64 + (from - start), (to - from) as usize)?;
                buf[(from - offset) as usize..(to - offset) as usize].copy_from_slice(&part);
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
