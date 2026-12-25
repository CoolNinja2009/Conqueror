//! A small JFS volume from the format description, with blocks of `bs` bytes.
use super::common::*;

const SIZE: usize = 4 << 20;
const TABLE: usize = 0xb000;
const TABLE2: usize = 0x2_0000;
const LEAF: u8 = 2;
const INTERNAL: u8 = 4;

#[derive(Clone, Copy)]
pub struct Options {
    pub bs: usize,
    /// Version 1 is the one of OS/2: no index in the folder entries, and the short name of the volume.
    pub os2: bool,
    pub state: u32,
}

struct Volume {
    data: Vec<u8>,
    meta: Vec<(u64, u64)>,
    bs: usize,
    os2: bool,
    next: usize,
    /// The place of the inode extents: the number of the first inode, and the byte.
    inodes: Vec<(u32, usize)>,
}

/// An extent of a file in bytes: (place in the file, place in the volume, length, not written).
type Piece = (usize, usize, usize, bool);

fn pxd(len: usize, block: usize) -> [u8; 8] {
    let mut b = [0; 8];
    p32(&mut b, 0, len as u32 | (((block as u64) >> 32) as u32) << 24);
    p32(&mut b, 4, block as u32);
    b
}

impl Volume {
    fn take(&mut self, len: usize) -> usize {
        // a gap after each piece, so that no extent continues the one before it
        let at = self.next;
        self.next += len.next_multiple_of(self.bs) + self.bs;
        at
    }
    fn page(&mut self, at: usize, b: &[u8]) {
        put(&mut self.data, at, b);
        self.meta.push((at as u64, b.len() as u64));
    }
    fn xad(&self, p: &Piece) -> [u8; 16] {
        let mut x = [0; 16];
        x[0] = if p.3 { 8 } else { 0 };
        let at = p.0 / self.bs;
        x[3] = (at as u64 >> 32) as u8;
        p32(&mut x, 4, at as u32);
        put(&mut x, 8, &pxd(p.2 / self.bs, p.1 / self.bs));
        x
    }
    /// The header and the records of a page of the tree of extents.
    fn xpage(&self, b: &mut [u8], flag: u8, list: &[Piece], at: usize) {
        b[16] = flag;
        p16(b, 18, list.len() as u16 + 2);
        p16(b, 20, (b.len() / 16) as u16);
        put(b, 24, &pxd(if at == 0 { 0 } else { 4096 / self.bs }, at / self.bs));
        for (n, p) in list.iter().enumerate() {
            let x = self.xad(p);
            put(b, 32 + n * 16, &x);
        }
    }
    fn child(&mut self, flag: u8, list: &[Piece]) -> Piece {
        let at = self.take(4096);
        let mut b = vec![0; 4096];
        self.xpage(&mut b, flag, list, at);
        self.page(at, &b);
        (list[0].0, at, 4096, false)
    }

    fn inode(&mut self, ino: u32, mode: u32, size: u64, root: &[u8]) {
        let (first, at) = *self.inodes.iter().find(|x| ino / 32 == x.0 / 32).unwrap();
        self.inode_at(at + (ino - first) as usize * 512, 16, ino, mode, size, root);
    }
    fn inode_at(&mut self, at: usize, fileset: u32, ino: u32, mode: u32, size: u64, root: &[u8]) {
        let mut i = vec![0; 512];
        p32(&mut i, 4, fileset);
        p32(&mut i, 8, ino);
        p64(&mut i, 24, size);
        p32(&mut i, 40, 1);
        p32(&mut i, 52, 0x1_0000 | mode);
        p32(&mut i, 56, 1_600_000_000);
        p32(&mut i, 72, 1_700_000_000);
        p32(&mut i, 80, 1_500_000_000);
        put(&mut i, 224, root);
        self.page(at, &i);
    }
    fn root(&self, flag: u8, list: &[Piece]) -> Vec<u8> {
        let mut b = vec![0; 288];
        self.xpage(&mut b, 0x81 | flag, list, 0);
        b
    }
    fn file(&mut self, ino: u32, size: usize, list: &[Piece]) {
        let root = self.root(LEAF, list);
        self.inode(ino, 0o100_644, size as u64, &root);
    }

    /// Writes the content at each piece and gives what a reader must read.
    fn content(&mut self, seed: u64, size: usize, list: &[Piece]) -> Vec<u8> {
        let source = content(seed, size.next_multiple_of(4096) + 4096);
        let mut want = vec![0; size];
        for &(at, place, len, unwritten) in list {
            put(&mut self.data, place, &source[at..at + len]);
            let end = (at + len).min(size);
            if !unwritten && at < end {
                want[at..end].copy_from_slice(&source[at..end]);
            }
        }
        want
    }

    /// Adds one name to the slots of a folder page. The slots of a long name are in falling order.
    fn leaf(&self, b: &mut [u8], used: &mut usize, name: &[u16], ino: u32) -> Option<u8> {
        let first = name.len().min(if self.os2 { 13 } else { 11 });
        let more = (name.len() - first).div_ceil(15);
        if (*used + 1 + more) * 32 > b.len() {
            return None;
        }
        let head = *used;
        *used += 1 + more;
        let slot = |n: usize| (if n > more { -1i8 } else { (head + more + 1 - n) as i8 }) as u8;
        let e = head * 32;
        p32(b, e, ino);
        b[e + 4] = slot(1);
        b[e + 5] = name.len() as u8;
        let units = |n: &[u16]| n.iter().flat_map(|u| u.to_le_bytes()).collect::<Vec<u8>>();
        put(b, e + 6, &units(&name[..first]));
        if !self.os2 {
            p32(b, e + 28, 0x7777);
        }
        for (n, part) in name[first..].chunks(15).enumerate() {
            let e = usize::from(slot(n + 1)) * 32;
            b[e] = slot(n + 2);
            b[e + 1] = part.len() as u8;
            put(b, e + 2, &units(part));
        }
        Some(head as u8)
    }

    /// A folder with all names in its inode.
    fn short(&mut self, ino: u32, parent: u32, names: &[(&[u16], u32)]) {
        let mut b = vec![0; 288];
        b[16] = 0x81 | LEAF;
        b[17] = names.len() as u8;
        p32(&mut b, 20, parent);
        let mut used = 1;
        for (n, (name, child)) in names.iter().enumerate() {
            b[24 + n] = self.leaf(&mut b, &mut used, name, *child).expect("no room in the inode");
        }
        self.inode(ino, 0o040_755, 256, &b);
    }

    fn folder_page(&mut self, size: usize, flag: u8, used: usize, mut b: Vec<u8>, order: &[u8]) -> (usize, usize) {
        let at = self.take(size);
        b[16] = flag;
        b[17] = order.len() as u8;
        b[20] = (size / 32) as u8;
        b[21] = 1;
        put(&mut b, 24, &pxd(size / self.bs, at / self.bs));
        put(&mut b, 32, order);
        assert!(used * 32 <= size);
        self.page(at, &b);
        (at, size)
    }
    /// A leaf page, or an internal page over other pages. The list of the entries starts at slot 1.
    fn internal(&mut self, below: &[(usize, usize)], size: usize) -> (usize, usize) {
        let table = (size / 32usize).div_ceil(32);
        let mut b = vec![0; size];
        let mut order = Vec::new();
        for (n, (at, len)) in below.iter().enumerate() {
            let e = (1 + table + n) * 32;
            put(&mut b, e, &pxd(len / self.bs, at / self.bs));
            b[e + 8] = 0xff;
            b[e + 9] = 1;
            order.push((1 + table + n) as u8);
        }
        self.folder_page(size, INTERNAL, 1 + table + below.len(), b, &order)
    }
    /// A folder with three levels of pages.
    fn large(&mut self, ino: u32, names: &[(Vec<u16>, u32)], size: usize) {
        let table = (size / 32usize).div_ceil(32);
        let mut leaves = Vec::new();
        let mut left = names;
        while !left.is_empty() {
            let mut b = vec![0; size];
            let (mut used, mut order) = (1 + table, Vec::new());
            while let Some((name, child)) = left.first() {
                let Some(slot) = self.leaf(&mut b, &mut used, name, *child) else { break };
                order.push(slot);
                left = &left[1..];
            }
            leaves.push(self.folder_page(size, LEAF, used, b, &order));
        }
        let most = size / 32 - 1 - table;
        let middle: Vec<_> = leaves.chunks(most).map(|c| self.internal(c, size)).collect();
        let mut b = vec![0; 288];
        assert!(leaves.len() > 1 && middle.len() <= 8);
        b[16] = 0x81 | INTERNAL;
        b[17] = middle.len() as u8;
        p32(&mut b, 20, 2);
        for (n, (at, len)) in middle.iter().enumerate() {
            put(&mut b, (n + 1) * 32, &pxd(len / self.bs, at / self.bs));
            b[(n + 1) * 32 + 8] = 0xff;
            b[24 + n] = n as u8 + 1;
        }
        self.inode(ino, 0o040_755, 8192, &b);
    }
}

pub fn build(o: Options) -> Image {
    let mut v = Volume { data: vec![0; SIZE], meta: Vec::new(), bs: o.bs, os2: o.os2, next: 0x3_0000, inodes: Vec::new() };
    let sectors = (SIZE - 0x1_0000) / 512;
    for at in [0x8000, 0xf000] {
        let mut s = vec![0; 184];
        put(&mut s, 0, b"JFS1");
        p32(&mut s, 4, if o.os2 { 1 } else { 2 });
        p64(&mut s, 8, sectors as u64);
        p32(&mut s, 16, o.bs as u32);
        p16(&mut s, 20, o.bs.trailing_zeros() as u16);
        p16(&mut s, 22, o.bs.trailing_zeros() as u16 - 9);
        p32(&mut s, 24, 512);
        p16(&mut s, 28, 9);
        p32(&mut s, 32, 8192);
        // the flag of OS/2 also means names without a difference between "A" and "a"
        p32(&mut s, 36, if o.os2 { 0x4000_0900 } else { 0x1020_0900 });
        p32(&mut s, 40, o.state);
        put(&mut s, 48, &pxd(16384 / o.bs, TABLE2 / o.bs));
        put(&mut s, 101, if o.os2 { b"os2 data   " } else { b"short\0\0\0\0\0\0" });
        put(&mut s, 152, b"linux jfs data");
        if at == 0x8000 {
            v.page(at, &s);
        } else {
            put(&mut v.data, at, &s);
        }
    }
    // the map of the inodes in two extents: the control page with the first page, and the second page
    let (map, map2) = (v.take(8192), v.take(4096));
    let list = [(0, map, 8192, false), (8192, map2, 4096, false)];
    let root = v.root(LEAF, &list);
    v.inode_at(TABLE + 16 * 512, 1, 16, 0o100_000, 12288, &root);
    let copy = v.data[TABLE + 16 * 512..TABLE + 17 * 512].to_vec();
    put(&mut v.data, TABLE2 + 16 * 512, &copy);
    for first in [0, 32, 4096 + 160] {
        let at = v.take(16384);
        v.inodes.push((first, at));
    }
    for (group, place) in [(0, map + 4096), (1, map2)] {
        let mut b = vec![0; 4096];
        p32(&mut b, 8, group);
        for (first, at) in v.inodes.iter().filter(|x| x.0 / 4096 == group) {
            put(&mut b, 3072 + (first % 4096 / 32) as usize * 8, &pxd(16384 / o.bs, at / o.bs));
        }
        v.page(place, &b);
    }

    let units = |s: &str| s.encode_utf16().collect::<Vec<u16>>();
    // Linux without `iocharset`: each byte of UTF-8 is one character
    let bytes = |s: &str| s.bytes().map(u16::from).collect::<Vec<u16>>();
    let (long, longer) = ("a long name ".repeat(5), "x".repeat(255));
    let far = 4096 + 161;
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let name = |s: &str| units(s);
    v.short(2, 2, &[(&name("small.txt"), 4), (&name("Folder"), 5), (&name("frag.bin"), 6), (&name("tree.bin"), 7), (&name("link"), 8), (&name("pipe"), 9), (&name("more"), 10)]);
    v.short(5, 2, &[(&units("\u{65e5}\u{672c}\u{8a9e} \u{1f600}"), 33), (&bytes("na\u{ef}ve"), 34), (&units("caf\u{e9}"), 35), (&name("far.txt"), far), (&name("second name"), 4), (&name("deeper"), 11), (&name("lost"), 60)]);
    v.short(11, 5, &[(&units(&long), 36), (&name("exactly 11.."), 37)]);

    let p = v.take(700);
    let list = [(0, p, 4096.max(o.bs), false)];
    files.push(("/small.txt".into(), v.content(1, 700, &list)));
    v.file(4, 700, &list);
    v.take(4096);
    let mut b = 4096;
    let list = [(0, v.take(2 * b), 2 * b, false), (2 * b, v.take(b), b, false), (5 * b, v.take(2 * b), 2 * b, false), (7 * b, v.take(b), b, true)];
    files.push(("/frag.bin".into(), v.content(2, 8 * b - 100, &list)));
    v.file(6, 8 * b - 100, &list);
    // more extents than one page of the tree has: two leaf pages, one page above them, and the root
    b = o.bs;
    let list: Vec<Piece> = (0..300).map(|n| (n * b, v.take(b), b, false)).collect();
    files.push(("/tree.bin".into(), v.content(3, 300 * b - 1, &list)));
    let below = [v.child(LEAF, &list[..254]), v.child(LEAF, &list[254..])];
    let above = v.child(INTERNAL, &below);
    let root = v.root(INTERNAL, &[above]);
    v.inode(7, 0o100_600, 300 * b as u64 - 1, &root);
    let mut root = vec![0; 288];
    put(&mut root, 32, b"small.txt");
    v.inode(8, 0o120_777, 9, &root);
    v.inode(9, 0o010_644, 0, &[0; 288]);
    files.push(("/link".into(), Vec::new()));
    files.push(("/pipe".into(), Vec::new()));
    let p = v.take(b);
    for (ino, path, seed) in [(33, "/Folder/\u{65e5}\u{672c}\u{8a9e} \u{1f600}".to_string(), 5), (34, "/Folder/na\u{ef}ve".into(), 6), (35, "/Folder/caf\u{e9}".into(), 7), (far, "/Folder/far.txt".into(), 8), (36, format!("/Folder/deeper/{long}"), 9), (37, "/Folder/deeper/exactly 11..".into(), 10), (40, format!("/more/{longer}"), 11)] {
        let place = if seed == 5 { p } else { v.take(b) };
        let list = [(0, place, b, false)];
        files.push((path, v.content(seed, 100 + seed as usize, &list)));
        v.file(ino, 100 + seed as usize, &list);
    }
    // each name of the large folder is a name of the same empty file, except the last
    let mut names: Vec<(Vec<u16>, u32)> = (0..600).map(|n| (units(&format!("{n:03} of the many files")), 38)).collect();
    names.push((units(&longer), 40));
    names.push((units("last"), 39));
    v.large(10, &names, 1024.max(o.bs));
    v.file(38, 0, &[]);
    v.file(39, 0, &[]);
    files.push(("/more/000 of the many files".into(), Vec::new()));
    files.push(("/more/last".into(), Vec::new()));

    let folders = ["/Folder", "/Folder/deeper", "/more"].map(String::from).to_vec();
    assert!(v.next < sectors * 512);
    Image { data: v.data, meta: v.meta, files, folders, deleted: Vec::new(), cluster: o.bs as u64 }
}
