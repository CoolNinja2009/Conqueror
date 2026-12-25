//! A small XFS volume from the format description: version 5, or version 4 without the file type in folders.
use super::*;

pub const BS: usize = 4096;
const AG: u64 = 64;
const INODE: usize = 512;

struct Volume {
    data: Vec<u8>,
    meta: Vec<(u64, u64)>,
    v5: bool,
    /// Blocks of one folder block.
    folder: u64,
}

fn p16b(b: &mut [u8], at: usize, v: u16) {
    put(b, at, &v.to_be_bytes());
}
fn p32b(b: &mut [u8], at: usize, v: u32) {
    put(b, at, &v.to_be_bytes());
}
fn p64b(b: &mut [u8], at: usize, v: u64) {
    put(b, at, &v.to_be_bytes());
}

/// The number that XFS uses for a block: group and block in the group.
fn fsb(block: u64) -> u64 {
    block / AG << 6 | block % AG
}
/// The number of the inode `n` of the block.
pub fn ino(block: u64, n: u64) -> u64 {
    fsb(block) << 3 | n
}

/// (block of the file, block of the volume, count, not written)
fn records(list: &[(u64, u64, u64, bool)]) -> Vec<u8> {
    let mut out = Vec::new();
    for &(at, block, count, unwritten) in list {
        let start = fsb(block);
        out.extend(((u64::from(unwritten) << 63) | at << 9 | start >> 43).to_be_bytes());
        out.extend((start << 21 | count).to_be_bytes());
    }
    out
}

impl Volume {
    fn block(&mut self, n: u64, data: &[u8]) {
        put(&mut self.data, n as usize * BS, data);
    }
    fn structure(&mut self, n: u64, data: &[u8]) {
        self.block(n, data);
        self.meta.push((n * BS as u64, data.len() as u64));
    }

    fn inode(&mut self, number: u64, mode: u16, format: u8, size: u64, extents: u32, fork: &[u8]) {
        let block = (number >> 3 >> 6) * AG + (number >> 3 & 63);
        let at = block as usize * BS + (number & 7) as usize * INODE;
        let v5 = self.v5;
        let i = &mut self.data[at..at + INODE];
        put(i, 0, b"IN");
        p16b(i, 2, mode);
        i[4] = if v5 { 3 } else { 2 };
        i[5] = format;
        p32b(i, 40, 1_700_000_000);
        p64b(i, 56, size);
        p32b(i, 76, extents);
        if v5 {
            p64b(i, 152, number);
        }
        let core = if v5 { 176 } else { 100 };
        put(i, core, fork);
        self.meta.push((at as u64, (core + fork.len().max(32)) as u64));
    }

    /// A folder inside its inode.
    fn short(&mut self, number: u64, parent: u64, names: &[(&str, u64)]) {
        let mut f = vec![names.len() as u8, 0];
        f.extend((parent as u32).to_be_bytes());
        for (name, child) in names {
            f.push(name.len() as u8);
            f.extend([0, 0]);
            f.extend(name.as_bytes());
            if self.v5 {
                f.push(1);
            }
            f.extend((*child as u32).to_be_bytes());
        }
        self.inode(number, 0o040_755, 1, f.len() as u64, 0, &f);
    }

    /// One block of a folder with names. `single`: the block also has the leaf entries.
    fn names(&self, names: &[(&str, u64)], single: bool) -> Vec<u8> {
        let size = self.folder as usize * BS;
        let mut b = vec![0; size];
        let magic: &[u8] = match (self.v5, single) {
            (true, true) => b"XDB3",
            (true, false) => b"XDD3",
            (false, true) => b"XD2B",
            (false, false) => b"XD2D",
        };
        put(&mut b, 0, magic);
        let mut at = if self.v5 { 64 } else { 16 };
        // a free space before the first name
        p16b(&mut b, at, 0xffff);
        p16b(&mut b, at + 2, 24);
        at += 24;
        for (name, child) in names {
            let len = (8 + 1 + name.len() + usize::from(self.v5) + 2).next_multiple_of(8);
            p64b(&mut b, at, *child);
            b[at + 8] = name.len() as u8;
            put(&mut b, at + 9, name.as_bytes());
            at += len;
        }
        let end = if single {
            p32b(&mut b, size - 8, names.len() as u32);
            size - 8 - names.len() * 8
        } else {
            size
        };
        p16b(&mut b, at, 0xffff);
        p16b(&mut b, at + 2, (end - at) as u16);
        b
    }

    fn file(&mut self, number: u64, size: u64, list: &[(u64, u64, u64, bool)]) {
        self.inode(number, 0o100_644, 2, size, list.len() as u32, &records(list));
    }

    /// Writes the content of a file to the blocks of its extents and gives what a reader must read.
    fn content(&mut self, seed: u64, size: usize, list: &[(u64, u64, u64, bool)]) -> Vec<u8> {
        let mut want = vec![0; size];
        let source = content(seed, size.next_multiple_of(BS) + 64 * BS);
        for &(at, block, count, unwritten) in list {
            for n in 0..count {
                let from = (at + n) as usize * BS;
                let part = &source[from..from + BS];
                self.block(block + n, part);
                if !unwritten && from < size {
                    let end = (from + BS).min(size);
                    want[from..end].copy_from_slice(&part[..end - from]);
                }
            }
        }
        want
    }

    fn tree_block(&mut self, block: u64, level: u16, count: usize, body: impl FnOnce(&mut [u8], usize)) {
        let mut b = vec![0; BS];
        put(&mut b, 0, if self.v5 { b"BMA3" } else { b"BMAP" });
        p16b(&mut b, 4, level);
        p16b(&mut b, 6, count as u16);
        let head = if self.v5 { 72 } else { 24 };
        body(&mut b, head);
        self.structure(block, &b);
    }
}

pub fn build(v5: bool) -> Image {
    let blocks = 2 * AG;
    let mut v = Volume { data: vec![0; blocks as usize * BS], meta: Vec::new(), v5, folder: if v5 { 2 } else { 1 } };
    let (root, sub, single, leaf) = (ino(4, 0), ino(4, 1), ino(4, 2), ino(4, 3));
    let (small, frag, tree, link, deep, pipe) = (ino(4, 4), ino(4, 5), ino(4, 6), ino(4, 7), ino(5, 0), ino(5, 1));
    // an inode of the second group
    let other = ino(AG + 2, 1);
    let mut s = vec![0; 512];
    put(&mut s, 0, b"XFSB");
    p32b(&mut s, 4, BS as u32);
    p64b(&mut s, 8, blocks);
    p64b(&mut s, 56, root);
    p32b(&mut s, 84, AG as u32);
    p32b(&mut s, 88, 2);
    p16b(&mut s, 100, if v5 { 5 } else { 4 });
    p16b(&mut s, 102, 512);
    p16b(&mut s, 104, INODE as u16);
    p16b(&mut s, 106, 8);
    put(&mut s, 108, b"unix data");
    for (at, value) in [(120, 12), (122, 9), (123, 3), (124, 6), (192, if v5 { 1 } else { 0 })] {
        s[at] = value;
    }
    p64b(&mut s, 128, 64);
    if v5 {
        p32b(&mut s, 216, 1);
    }
    v.structure(0, &s);

    let mut files = Vec::new();
    v.short(root, root, &[("small.txt", small), ("Folder", sub), ("one block", single), ("more blocks", leaf), ("frag.bin", frag), ("tree.bin", tree), ("link", link), ("pipe", pipe), ("far.txt", other), ("again.txt", small)]);
    v.short(sub, root, &[("deep file.txt", deep), ("loop", root)]);

    let list = [(0, 10, 1, false)];
    files.push(("/small.txt".to_string(), v.content(1, 700, &list)));
    v.file(small, 700, &list);

    // pieces, a hole and space that is not written
    let list = [(0, 12, 2, false), (2, 20, 1, false), (5, 16, 2, false), (7, 22, 1, true)];
    files.push(("/frag.bin".to_string(), v.content(2, 8 * BS - 100, &list)));
    v.file(frag, 8 * BS as u64 - 100, &list);

    // a tree of extents with two levels below the inode
    let list = [(0, 24, 1, false), (1, 26, 1, false), (2, 28, 1, false), (3, 30, 2, false)];
    files.push(("/tree.bin".to_string(), v.content(3, 5 * BS, &list)));
    v.tree_block(40, 0, 2, |b, head| put(b, head, &records(&list[..2])));
    v.tree_block(41, 0, 2, |b, head| put(b, head, &records(&list[2..])));
    v.tree_block(42, 1, 2, |b, head| {
        let pointers = head + (BS - head) / 16 * 8;
        p64b(b, pointers, fsb(40));
        p64b(b, pointers + 8, fsb(41));
        p64b(b, head + 8, 2);
    });
    let fork_size = INODE - if v5 { 176 } else { 100 };
    let mut fork = vec![0; fork_size];
    p16b(&mut fork, 0, 2);
    p16b(&mut fork, 2, 1);
    p64b(&mut fork, 4 + (fork_size - 4) / 16 * 8, fsb(42));
    v.inode(tree, 0o100_644, 3, 5 * BS as u64, 4, &fork);

    v.inode(link, 0o120_777, 1, 9, 0, b"small.txt");
    files.push(("/link".to_string(), Vec::new()));
    v.inode(pipe, 0o010_644, 0, 0, 0, &[]);
    files.push(("/pipe".to_string(), Vec::new()));
    let list = [(0, AG + 9, 1, false)];
    files.push(("/far.txt".to_string(), v.content(4, 100, &list)));
    v.file(other, 100, &list);
    files.push(("/Folder/deep file.txt".to_string(), Vec::new()));
    v.file(deep, 0, &[]);

    let n = v.folder;
    let dir = v.names(&[(".", single), ("..", root), ("alpha", deep + 1000), ("in one", ino(5, 2))], true);
    v.structure(44, &dir);
    v.inode(single, 0o040_755, 2, dir.len() as u64, 1, &records(&[(0, 44, n, false)]));
    v.file(ino(5, 2), 0, &[]);
    files.push(("/one block/in one".to_string(), Vec::new()));

    let first = v.names(&[(".", leaf), ("..", root), ("first", ino(5, 3))], false);
    let second = v.names(&[("second", ino(5, 4))], false);
    v.structure(46, &first);
    v.structure(48, &second);
    // the leaf blocks of a folder start at 32 GiB and have no names
    let list = records(&[(0, 46, n, false), (n, 48, n, false), ((1 << 35) / BS as u64, 50, n, false)]);
    v.inode(leaf, 0o040_755, 2, 2 * first.len() as u64, 3, &list);
    v.file(ino(5, 3), 0, &[]);
    v.file(ino(5, 4), 0, &[]);
    files.push(("/more blocks/first".to_string(), Vec::new()));
    files.push(("/more blocks/second".to_string(), Vec::new()));

    let folders = ["/Folder", "/one block", "/more blocks"].map(String::from).to_vec();
    Image { data: v.data, meta: v.meta, files, folders, deleted: Vec::new(), cluster: BS as u64 }
}
