//! A small dump of YAFFS2 or YAFFS1 from the description of its pages, with the spare area after each page.
use crate::common::{content, Image, Patched};

pub const TIME: u32 = 1_700_000_000;
const PAGES: usize = 64;
const UNLINKED: u32 = 3;
const DELETED: u32 = 4;

/// How the dump keeps its tags.
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Kept {
    /// YAFFS2 at this place of the spare area, with a checksum.
    Sum(usize),
    /// YAFFS2 without a checksum.
    Bare(usize),
    /// YAFFS2 with a checksum, and header tags that also have values of the header.
    Extra(usize),
    /// YAFFS1 as YAFFS writes it, and as Linux writes it.
    One,
    OneLinux,
}

#[derive(Clone, Copy, Debug)]
pub struct Shape {
    pub page: usize,
    pub spare: usize,
    pub kept: Kept,
    pub big: bool,
}

pub struct Header<'a> {
    pub kind: u32,
    pub parent: u32,
    pub name: &'a str,
    pub mode: u32,
    pub size: u64,
    pub target: u32,
    pub shadows: u32,
    pub shrink: bool,
}

/// The checksum of the 16 bytes of tags, from its description: two parities for each bit of a column number, and two for the lines.
fn parity(b: &[u8]) -> (u8, u32, u32) {
    let (mut columns, mut lines, mut inverted) = (0u8, 0u32, 0u32);
    for (i, b) in b.iter().enumerate() {
        for bit in (0..8).filter(|bit| b >> bit & 1 != 0) {
            for n in 0..3 {
                columns ^= 1 << (2 * n + (bit >> n & 1));
            }
            lines ^= i as u32;
            inverted ^= !(i as u32);
        }
    }
    (columns, lines, inverted)
}

pub struct Flash {
    pub s: Shape,
    pub data: Vec<u8>,
    pub meta: Vec<(u64, u64)>,
    /// The number of the next block. mkyaffs2image writes the same number in all blocks.
    pub sequence: u32,
    pub fixed: bool,
}
impl Flash {
    pub fn new(s: Shape) -> Flash {
        Flash { s, data: Vec::new(), meta: Vec::new(), sequence: 0x1000, fixed: false }
    }
    fn b32(&self, v: u32) -> [u8; 4] {
        if self.s.big { v.to_be_bytes() } else { v.to_le_bytes() }
    }
    pub fn step(&self) -> usize {
        self.s.page + self.s.spare
    }
    pub fn pages(&self) -> usize {
        self.data.len() / self.step()
    }
    fn old_tags(&self, object: u32, chunk: u32, bytes: u32, version: u32) -> [u8; 8] {
        let bytes = if chunk == 0 { 512 } else { bytes };
        let make = |sum: u32| {
            let (a, b) = if self.s.big { (chunk << 12 | version << 10 | bytes, object << 14 | sum << 2 | 3) } else { (chunk | version << 20 | bytes << 22, object | sum << 18 | 3 << 30) };
            let mut t = [0; 8];
            t[..4].copy_from_slice(&self.b32(a));
            t[4..].copy_from_slice(&self.b32(b));
            t
        };
        let plain = make(0);
        make((0..64).filter(|i| plain[i / 8] >> (i % 8) & 1 != 0).fold(0, |e, i| e ^ (i as u32 + 1)))
    }
    /// Adds a page. `version` is only in YAFFS1.
    pub fn page(&mut self, object: u32, chunk: u32, bytes: u32, version: u32, data: &[u8], extra: Option<(u32, u32, u32)>) -> usize {
        let at = self.data.len();
        self.data.extend(data);
        self.data.resize(at + self.s.page, 0xff);
        let mut spare = vec![0xff; self.s.spare];
        let place = match self.s.kept {
            Kept::One => {
                let t = self.old_tags(object, chunk, bytes, version);
                for (i, p) in [0, 1, 2, 3, 6, 7, 11, 12].into_iter().enumerate() {
                    spare[p] = t[i];
                }
                0
            }
            Kept::OneLinux => {
                spare[8..].copy_from_slice(&self.old_tags(object, chunk, bytes, version));
                8
            }
            Kept::Sum(p) | Kept::Bare(p) | Kept::Extra(p) => {
                let mut v = [self.sequence, object, chunk, bytes];
                if let (Kept::Extra(_), Some((kind, parent, size))) = (self.s.kept, extra) {
                    v = [self.sequence, kind << 28 | object, 1 << 31 | parent, size];
                }
                let mut t: Vec<u8> = v.iter().flat_map(|v| self.b32(*v)).collect();
                if !matches!(self.s.kept, Kept::Bare(_)) {
                    let (c, l, i) = parity(&t);
                    t.extend([c, 0, 0, 0]);
                    t.extend(self.b32(l));
                    t.extend(self.b32(i));
                }
                spare[p..p + t.len()].copy_from_slice(&t);
                p
            }
        };
        self.data.extend(&spare);
        self.meta.push(((at + self.s.page + place) as u64, 16.min(self.s.spare - place) as u64));
        if chunk == 0 {
            self.meta.push((at as u64, 512));
        }
        if self.pages() % PAGES == 0 && !self.fixed {
            self.sequence += 1;
        }
        at
    }
    pub fn header(&mut self, object: u32, version: u32, h: &Header) -> usize {
        let mut b = vec![0xff; 512];
        let mut put = |at: usize, v: u32| {
            let v = if self.s.big { v.to_be_bytes() } else { v.to_le_bytes() };
            b[at..at + 4].copy_from_slice(&v);
        };
        put(0, h.kind);
        put(4, h.parent);
        for (at, v) in [(268, h.mode), (272, 1000), (276, 1000), (280, TIME), (284, TIME), (288, TIME), (292, h.size as u32), (296, h.target), (460, 0), (504, h.shadows), (508, u32::from(h.shrink))] {
            put(at, v);
        }
        // a large size has a second part. A small file keeps all bits there, as an old version does.
        if h.size >> 32 != 0 {
            put(496, (h.size >> 32) as u32);
        }
        b[10..266].fill(0);
        b[10..10 + h.name.len()].copy_from_slice(h.name.as_bytes());
        b[300..460].fill(0);
        if h.kind == 2 {
            b[300..309].copy_from_slice(b"small.txt");
        }
        self.page(object, 0, 0xffff, version, &b, Some((h.kind, h.parent, h.size as u32)))
    }
    pub fn item(&mut self, object: u32, kind: u32, parent: u32, name: &str, mode: u32, size: u64) {
        self.header(object, 0, &Header { kind, parent, name, mode, size, target: 0, shadows: 0, shrink: false });
    }
    pub fn content(&mut self, object: u32, version: u32, data: &[u8]) {
        let page = self.s.page;
        for (i, part) in data.chunks(page).enumerate() {
            self.page(object, i as u32 + 1, part.len() as u32, version, part, None);
        }
    }
    pub fn file(&mut self, object: u32, parent: u32, name: &str, data: &[u8]) {
        // the header of a new file comes first, and the last one tells the size
        self.item(object, 1, parent, name, 0o100_644, 0);
        self.content(object, 0, data);
        if self.old() {
            return;
        }
        self.item(object, 1, parent, name, 0o100_644, data.len() as u64);
    }
    pub fn old(&self) -> bool {
        matches!(self.s.kept, Kept::One | Kept::OneLinux)
    }
    /// Empty pages to the end of a block, and one empty block.
    pub fn image(mut self, files: Vec<(String, Vec<u8>)>, folders: Vec<String>) -> Image {
        let pages = self.pages().next_multiple_of(PAGES) + PAGES;
        self.data.resize(pages * self.step(), 0xff);
        Image { data: self.data, meta: self.meta, files, folders, deleted: Vec::new(), cluster: 4096 }
    }
}

pub fn build(s: Shape) -> Image {
    let mut f = Flash::new(s);
    let page = s.page;
    let old = f.old();
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    f.item(1, 3, 1, "", 0o040_755, 0);
    f.item(2, 3, 1, "lost+found", 0o040_700, 0);
    for (object, name, data) in [
        (300, "empty", Vec::new()),
        (301, "small.txt", b"hello flash".to_vec()),
        (302, "plain.bin", content(3, 20 * page + 77)),
        (303, "\u{fc}ml\u{e4}ut \u{65e5}\u{672c}.txt", content(4, 100)),
        (304, "whole pages", content(5, 3 * page)),
    ] {
        f.file(object, 1, name, &data);
        files.push((format!("/{name}"), data));
    }
    f.item(310, 3, 1, "Folder", 0o040_755, 0);
    f.item(311, 3, 310, "Nested", 0o040_755, 0);
    f.file(312, 311, "deep.txt", b"deep");
    files.push(("/Folder/Nested/deep.txt".into(), b"deep".to_vec()));
    f.item(313, 2, 1, "link", 0o120_777, 0);
    files.push(("/link".into(), Vec::new()));
    f.item(314, 5, 1, "pipe", 0o010_644, 0);
    files.push(("/pipe".into(), Vec::new()));

    // written again in the middle: two parts of the file change, between pages of another file
    let mut want = content(6, 6 * page);
    f.file(320, 1, "changed.bin", &want);
    for (n, chunk) in [2usize, 5].into_iter().enumerate() {
        let part = content(30 + n as u64, page);
        f.page(320, chunk as u32, page as u32, 1, &part, None);
        f.page(321, n as u32 + 1, page as u32, 0, &content(40 + n as u64, page), None);
        want[(chunk - 1) * page..chunk * page].copy_from_slice(&part);
    }
    f.item(321, 1, 1, "between.bin", 0o100_644, 2 * page as u64);
    files.push(("/changed.bin".into(), want));
    files.push(("/between.bin".into(), [content(40, page), content(41, page)].concat()));

    if !old {
        // a hole: no page for the parts 3 to 9
        let mut want = content(7, 2 * page);
        f.item(330, 1, 1, "sparse.bin", 0o100_644, 0);
        f.content(330, 0, &want);
        want.resize(9 * page, 0);
        f.page(330, 10, 33, 0, &content(8, 33), None);
        want.extend(content(8, 33));
        f.item(330, 1, 1, "sparse.bin", 0o100_644, want.len() as u64);
        files.push(("/sparse.bin".into(), want));
        // made shorter, then longer: the old pages behind the cut are not content now
        let mut want = content(9, 8 * page);
        f.file(331, 1, "cut.bin", &want);
        f.header(331, 1, &Header { kind: 1, parent: 1, name: "cut.bin", mode: 0o100_644, size: 2 * page as u64, target: 0, shadows: 0, shrink: true });
        want.truncate(2 * page);
        want.resize(7 * page, 0);
        f.page(331, 8, 50, 0, &content(10, 50), None);
        want.extend(content(10, 50));
        f.item(331, 1, 1, "cut.bin", 0o100_644, want.len() as u64);
        files.push(("/cut.bin".into(), want));
        // content after the last header, as after a power loss
        f.item(332, 1, 1, "late.bin", 0o100_644, 0);
        f.content(332, 0, &content(11, page + 9));
        files.push(("/late.bin".into(), content(11, page + 9)));
    }

    // a new name and folder
    f.file(340, 1, "before", b"moved");
    f.header(340, 1, &Header { kind: 1, parent: 310, name: "after", mode: 0o100_644, size: 5, target: 0, shadows: 0, shrink: false });
    files.push(("/Folder/after".into(), b"moved".to_vec()));
    // removed
    f.file(341, 1, "gone.txt", b"gone");
    f.header(341, 1, &Header { kind: 1, parent: UNLINKED, name: "unlinked", mode: 0o100_644, size: 4, target: 0, shadows: 0, shrink: false });
    f.header(341, 2, &Header { kind: 1, parent: DELETED, name: "deleted", mode: 0o100_644, size: 0, target: 0, shadows: 0, shrink: false });
    // one file took the name of another one
    f.file(342, 1, "same name", b"old");
    f.file(343, 1, "other name", b"new");
    f.header(343, 1, &Header { kind: 1, parent: 1, name: "same name", mode: 0o100_644, size: 3, target: 0, shadows: 342, shrink: false });
    files.push(("/same name".into(), b"new".to_vec()));

    f.item(350, 3, 1, "many", 0o040_755, 0);
    for i in 0..300u32 {
        let name = format!("file number {i:04}");
        let data = content(u64::from(i), i as usize);
        f.file(1000 + i, 350, &name, &data);
        files.push((format!("/many/{name}"), data));
    }
    let folders = ["/lost+found", "/Folder", "/Folder/Nested", "/many"].map(String::from).to_vec();
    f.image(files, folders)
}

/// An image as mkyaffs2image writes it: one block number for all pages, each header before its content, and no empty page.
pub fn tool(big: bool) -> Image {
    let mut f = Flash::new(Shape { page: 2048, spare: 64, kept: Kept::Sum(0), big });
    f.fixed = true;
    f.item(1, 3, 1, "", 0o040_755, 0);
    let mut files = Vec::new();
    f.item(257, 3, 1, "etc", 0o040_755, 0);
    for (object, parent, name, size) in [(258, 257, "config", 5000), (259, 1, "tiny", 3), (260, 1, "empty", 0)] {
        let data = content(u64::from(object), size);
        f.item(object, 1, parent, name, 0o100_644, size as u64);
        f.content(object, 0, &data);
        files.push((if parent == 1 { format!("/{name}") } else { format!("/etc/{name}") }, data));
    }
    // the tool leaves any bytes after the tags
    let step = f.step();
    for p in 0..f.pages() {
        let at = p * step + 2048 + 28;
        f.data[at..at + 36].copy_from_slice(&content(p as u64, 36));
    }
    Image { data: f.data, meta: f.meta, files, folders: vec!["/etc".into()], deleted: Vec::new(), cluster: 4096 }
}

/// Right checksums of the tags again after a damage. Only for `Kept::Sum(0)` with pages of 2048 bytes.
pub fn sums(dev: &mut Patched) {
    let places: std::collections::BTreeSet<u64> = dev.patches.keys().filter(|a| *a % 2112 >= 2048).map(|a| a / 2112 * 2112 + 2048).collect();
    for at in places {
        let mut t = dev.base[at as usize..at as usize + 16].to_vec();
        for (a, b) in dev.patches.range(at..at + 16) {
            t[(a - at) as usize] = *b;
        }
        let (c, l, i) = parity(&t);
        let sum = [&[c, 0, 0, 0][..], &l.to_le_bytes(), &i.to_le_bytes()].concat();
        dev.patches.extend(sum.iter().enumerate().map(|(i, b)| (at + 16 + i as u64, *b)));
    }
}
