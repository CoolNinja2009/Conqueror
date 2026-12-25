//! A small UFS volume from the format description: UFS1 or UFS2, in both byte orders, with the variants of the systems.
use super::common::*;

pub const MAGIC1: u32 = 0x01_1954;
pub const MAGIC2: u32 = 0x1954_0119;

#[derive(Clone, Copy)]
pub struct Options {
    pub magic: u32,
    pub big: bool,
    pub bs: usize,
    pub fs: usize,
    /// Where the superblock is.
    pub place: usize,
    /// Folders without a type byte.
    pub old: bool,
    /// The marks of Solaris, with this value of the clean flag.
    pub sun: Option<u8>,
    /// Bytes of a folder block: 512, or 1024 on NeXT and Mac OS X.
    pub folder: usize,
    pub clean: u8,
}
pub const FREEBSD: Options = Options { magic: MAGIC2, big: false, bs: 32768, fs: 4096, place: 65536, old: false, sun: None, folder: 512, clean: 1 };

pub struct Built {
    pub image: Image,
    /// A sparse file that reaches the third tree of blocks: its size and its pieces.
    pub huge: u64,
    pub pieces: Vec<(u64, Vec<u8>)>,
    /// The byte of the inode of "/small.txt".
    pub small: usize,
}

struct Volume {
    data: Vec<u8>,
    meta: Vec<(u64, u64)>,
    o: Options,
    two: bool,
    /// The next free fragment.
    next: usize,
    per_group: usize,
    first_inode: usize,
}

const INODES: usize = 256;
const GROUPS: usize = 3;
const OFFSET: usize = 8;
/// The mask of 4 groups on a side: the groups 1 and 2 start later than a multiple of the group size.
const MASK: u32 = 0xffff_fffc;

impl Volume {
    fn n16(&self, b: &mut [u8], at: usize, v: u16) {
        put(b, at, &if self.o.big { v.to_be_bytes() } else { v.to_le_bytes() });
    }
    fn n32(&self, b: &mut [u8], at: usize, v: u32) {
        put(b, at, &if self.o.big { v.to_be_bytes() } else { v.to_le_bytes() });
    }
    fn n64(&self, b: &mut [u8], at: usize, v: u64) {
        put(b, at, &if self.o.big { v.to_be_bytes() } else { v.to_le_bytes() });
    }
    fn wide(&self) -> usize {
        if self.two { 8 } else { 4 }
    }
    fn pointer(&self, b: &mut [u8], at: usize, v: i64) {
        if self.two { self.n64(b, at, v as u64) } else { self.n32(b, at, v as i32 as u32) }
    }
    /// Takes fragments. A gap follows, so that two blocks are not one extent.
    fn take(&mut self, count: usize) -> usize {
        let at = self.next;
        self.next += (count + 1).next_multiple_of(self.o.bs / self.o.fs);
        assert!(self.next * self.o.fs <= self.data.len());
        at
    }
    fn structure(&mut self, at: usize, b: &[u8]) {
        put(&mut self.data, at, b);
        self.meta.push((at as u64, b.len() as u64));
    }
    fn inode_place(&self, ino: usize) -> usize {
        let group = ino / INODES;
        let turn = if self.two { 0 } else { OFFSET * (group & !(MASK as usize) & 3) };
        (group * self.per_group + turn + self.first_inode) * self.o.fs + ino % INODES * if self.two { 256 } else { 128 }
    }
    fn inode(&mut self, ino: usize, mode: u16, size: u64, flags: u32, pointers: &[i64]) {
        let mut i = vec![0; if self.two { 256 } else { 128 }];
        self.n16(&mut i, 0, mode);
        self.n16(&mut i, 2, 1);
        if self.two {
            self.n64(&mut i, 16, size);
            self.n64(&mut i, 32, 1_600_000_000);
            self.n64(&mut i, 40, 1_700_000_000);
            self.n64(&mut i, 56, 1_500_000_000);
            self.n32(&mut i, 88, flags);
        } else {
            self.n64(&mut i, 8, size);
            self.n32(&mut i, 16, 1_600_000_000);
            self.n32(&mut i, 24, 1_700_000_000);
            self.n32(&mut i, 100, flags);
        }
        for (n, p) in pointers.iter().enumerate() {
            self.pointer(&mut i, if self.two { 112 } else { 40 } + n * self.wide(), *p);
        }
        self.structure(self.inode_place(ino), &i);
    }
    /// Writes a block of pointers, with (index, pointer).
    fn block(&mut self, list: &[(usize, i64)]) -> i64 {
        let at = self.take(self.o.bs / self.o.fs);
        let mut b = vec![0; self.o.bs];
        for (n, p) in list {
            self.pointer(&mut b, n * self.wide(), *p);
        }
        self.structure(at * self.o.fs, &b);
        at as i64
    }
    /// A file from (block of the file, its content). It makes the trees of pointers that it needs.
    fn file(&mut self, ino: usize, size: u64, flags: u32, blocks: &[(u64, Vec<u8>)]) {
        let per = (self.o.bs / self.wide()) as u64;
        let mut top = vec![0i64; 15];
        let mut trees: [Vec<(u64, i64)>; 3] = Default::default();
        for (n, data) in blocks {
            let at = self.take(data.len().div_ceil(self.o.fs));
            put(&mut self.data, at * self.o.fs, data);
            match *n {
                n if n < 12 => top[n as usize] = at as i64,
                n if n < 12 + per => trees[0].push((n - 12, at as i64)),
                n if n < 12 + per + per * per => trees[1].push((n - 12 - per, at as i64)),
                n => trees[2].push((n - 12 - per - per * per, at as i64)),
            }
        }
        for (depth, mut list) in trees.into_iter().enumerate() {
            for _ in 0..=depth {
                let mut above: Vec<(u64, i64)> = Vec::new();
                for part in list.chunk_by(|a, b| a.0 / per == b.0 / per) {
                    let p = self.block(&part.iter().map(|x| ((x.0 % per) as usize, x.1)).collect::<Vec<_>>());
                    above.push((part[0].0 / per, p));
                }
                list = above;
            }
            top[12 + depth] = list.first().map_or(0, |x| x.1);
        }
        self.inode(ino, 0o100_644, size, flags, &top);
    }
    fn plain(&mut self, ino: usize, seed: u64, size: usize, skip: &[usize]) -> Vec<u8> {
        let mut want = content(seed, size);
        let mut blocks = Vec::new();
        for (n, part) in want.chunks_mut(self.o.bs).enumerate() {
            if skip.contains(&n) {
                part.fill(0);
            } else {
                blocks.push((n as u64, part.to_vec()));
            }
        }
        self.file(ino, size as u64, 0, &blocks);
        want
    }

    fn folder(&mut self, ino: usize, parent: usize, names: &[(Vec<u8>, usize, u8)]) {
        let mut all = vec![(b".".to_vec(), ino, 4), (b"..".to_vec(), parent, 4)];
        all.extend_from_slice(names);
        let mut out = vec![0; self.o.folder];
        let (mut at, mut last) = (0, 0);
        for (name, child, kind) in &all {
            let len = (8 + name.len() + 1).next_multiple_of(4);
            let end = out.len();
            if at + len > end {
                let v = (end - last) as u16;
                self.n16(&mut out, last + 4, v);
                out.resize(end + self.o.folder, 0);
                at = end;
            }
            self.n32(&mut out, at, *child as u32);
            self.n16(&mut out, at + 4, len as u16);
            if self.o.old {
                self.n16(&mut out, at + 6, name.len() as u16);
            } else {
                out[at + 6] = *kind;
                out[at + 7] = name.len() as u8;
            }
            put(&mut out, at + 8, name);
            last = at;
            at += len;
        }
        let v = (out.len() - last) as u16;
        self.n16(&mut out, last + 4, v);
        let blocks: Vec<(u64, Vec<u8>)> = out.chunks(self.o.bs).enumerate().map(|(n, b)| (n as u64, b.to_vec())).collect();
        let first = self.next;
        self.file(ino, out.len() as u64, 0, &blocks);
        // the content of the folder is a structure too
        for n in 0..blocks.len() {
            let step = (self.o.bs / self.o.fs + 1).next_multiple_of(self.o.bs / self.o.fs);
            self.meta.push((((first + n * step) * self.o.fs) as u64, blocks[n].1.len() as u64));
        }
        let place = self.inode_place(ino);
        let mode = if self.o.big { 0o040_755u16.to_be_bytes() } else { 0o040_755u16.to_le_bytes() };
        put(&mut self.data, place, &mode);
    }
}

pub fn build(o: Options) -> Built {
    let two = o.magic != MAGIC1;
    let frag = o.bs / o.fs;
    let super_at = ((o.place + 8192).div_ceil(o.fs)).next_multiple_of(frag);
    let group_at = super_at + 8192usize.div_ceil(o.fs).next_multiple_of(frag);
    let first_inode = group_at + frag;
    let first_data = first_inode + (INODES * if two { 256 } else { 128 } / o.fs).next_multiple_of(frag);
    let per_group = first_data + (1 << 20) / o.fs;
    let per_group = per_group.next_multiple_of(frag);
    let size = per_group * GROUPS + (o.bs * 200).max(4 << 20) / o.fs;
    let groups = size.div_ceil(per_group);
    // the files go behind the groups with inodes. The last groups have none.
    let mut v = Volume { data: vec![0; size * o.fs], meta: Vec::new(), o, two, next: per_group * GROUPS, per_group, first_inode };
    let mut s = vec![0; 1376];
    for (at, n) in [(8, super_at), (12, group_at), (16, first_inode), (20, first_data), (36, size), (44, groups), (48, o.bs), (52, o.fs), (56, frag), (104, 2048), (184, INODES), (188, per_group)] {
        v.n32(&mut s, at, n as u32);
    }
    for (at, n) in [(80, o.bs), (84, o.fs), (96, frag)] {
        v.n32(&mut s, at, n.trailing_zeros());
    }
    v.n32(&mut s, 32, 1_700_000_000);
    v.n32(&mut s, 116, (o.bs / v.wide()) as u32);
    v.n32(&mut s, 120, (o.bs / if two { 256 } else { 128 }) as u32);
    s[209] = o.clean;
    if let Some(clean) = o.sun {
        s[209] = clean;
        v.n32(&mut s, if o.big { 1336 } else { 132 }, 0x7c26_9d38u32.wrapping_sub(1_700_000_000));
    }
    if two {
        s[211] = 0x80;
        put(&mut s, 680, b"bsd data");
        v.n64(&mut s, 1000, o.place as u64);
        v.n64(&mut s, 1080, size as u64);
        v.n32(&mut s, 36, 0);
    } else {
        v.n32(&mut s, 24, OFFSET as u32);
        v.n32(&mut s, 28, MASK);
    }
    v.n32(&mut s, 1372, o.magic);
    // the copy in the first group is there before the real one, so a tool that reads it finds the same values
    put(&mut v.data, super_at * o.fs, &s);
    v.structure(o.place, &s);

    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let n = |s: &str, ino: usize, kind: u8| (s.as_bytes().to_vec(), ino, kind);
    // inodes of the second and the third group too
    let (deep, big, huge) = (INODES + 7, 2 * INODES + 3, INODES + 8);
    v.folder(2, 2, &[n("small.txt", 4, 8), n("Folder", 5, 4), n("frag.bin", 6, 8), n("tree.bin", big, 8), n("link", 8, 10), n("pipe", 9, 1), n("many", 10, 4), n("empty", 11, 8), n("huge.bin", huge, 8), n("removed", 1, 14)]);
    // the second name is Latin-1, as old systems write it
    v.folder(5, 2, &[n("\u{65e5}\u{672c}\u{8a9e}", 12, 8), (b"caf\xe9".to_vec(), 13, 8), n("deep.txt", deep, 8), n("second name", 4, 8), n("lost", 200, 8)]);
    let mut many: Vec<_> = (0..if o.bs > 8192 { 1200 } else { 400 }).map(|i| n(&format!("{i:04} of the many files"), 14, 8)).collect();
    many.push((vec![b'n'; 255], 15, 8));
    v.folder(10, 2, &many);
    files.push(("/small.txt".into(), v.plain(4, 1, 700, &[])));
    // the end is a part of a block, and two blocks are holes
    files.push(("/frag.bin".into(), v.plain(6, 2, 7 * o.bs + o.fs + 5, &[2, 3])));
    files.push(("/tree.bin".into(), v.plain(big, 3, 20 * o.bs + 77, &[13])));
    files.push(("/empty".into(), v.plain(11, 0, 0, &[])));
    files.push(("/Folder/\u{65e5}\u{672c}\u{8a9e}".into(), v.plain(12, 4, 10, &[])));
    files.push(("/Folder/caf\u{e9}".into(), v.plain(13, 5, o.bs, &[])));
    files.push(("/Folder/deep.txt".into(), v.plain(deep, 6, 12 * o.bs, &[])));
    files.push(("/many/0000 of the many files".into(), v.plain(14, 7, 1, &[])));
    files.push((format!("/many/{}", "n".repeat(255)), v.plain(15, 8, 3000, &[])));
    let mut link = [0; 15];
    link[0] = 0x2f2f;
    v.inode(8, 0o120_777, 3, 0, &link);
    v.inode(9, 0o010_644, 0, 0, &[]);
    files.push(("/link".into(), Vec::new()));
    files.push(("/pipe".into(), Vec::new()));

    let per = (o.bs / v.wide()) as u64;
    let bs = o.bs as u64;
    let blocks: Vec<(u64, Vec<u8>)> = [1, 12 + 1, 12 + per - 1, 12 + per, 12 + per + per * 3 + 5, 12 + per + per * per, 12 + per + per * per + per * per + per * 2 + 9].iter().enumerate().map(|(n, b)| (*b, content(50 + n as u64, o.bs))).collect();
    let size = blocks.last().unwrap().0 * bs + 100;
    v.file(huge, size, 0, &blocks);
    let mut pieces: Vec<(u64, Vec<u8>)> = blocks.into_iter().map(|(n, b)| (n * bs, b)).collect();
    pieces.last_mut().unwrap().1.truncate(100);

    let folders = ["/Folder", "/many"].map(String::from).to_vec();
    let small = v.inode_place(4);
    Built { image: Image { data: v.data, meta: v.meta, files, folders, deleted: Vec::new(), cluster: o.fs as u64 }, huge: size, pieces, small }
}
