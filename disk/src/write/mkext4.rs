//! A new ext4 file system for the changes of a live Linux: a root folder, `lost+found`, a journal and at most one small file. This file only
//! makes bytes. The form follows the ext4 documents of the Linux kernel.
//!
//! Blocks of 4096 bytes and groups of 32768 blocks. The inode tables of all groups but the first one stay as they are: the descriptors say
//! that they are not in use (`uninit_bg`), and Linux clears them later.
use super::change::{no, Put, Stop, MIB};
use crate::fs::u16le;

const BLOCK: u64 = 4096;
const GROUP: u64 = 32768;
/// The inodes of one block of an inode table (256 bytes each).
const PER_BLOCK: u64 = 16;
/// The smallest file system. A smaller one has no use for a live system.
pub const LEAST: u64 = 64 * MIB;
/// The number of blocks of `lost+found`.
const LOST: u64 = 4;
const EXTENTS: u32 = 0x8_0000;

/// One file in the root folder.
pub struct Small<'a> {
    pub name: &'a str,
    pub text: &'a [u8],
}

pub struct Wanted<'a> {
    pub label: &'a str,
    pub uuid: [u8; 16],
    pub hash_seed: [u8; 16],
    /// Unix seconds.
    pub now: u32,
    pub file: Option<Small<'a>>,
}

fn put(b: &mut [u8], at: usize, v: &[u8]) {
    b[at..at + v.len()].copy_from_slice(v);
}
fn p16(b: &mut [u8], at: usize, v: u64) {
    put(b, at, &(v as u16).to_le_bytes());
}
fn p32(b: &mut [u8], at: usize, v: u64) {
    put(b, at, &(v as u32).to_le_bytes());
}

/// CRC-16 of the group descriptors (the polynomial 0x8005 with the low bit first).
fn crc16(start: u16, data: &[u8]) -> u16 {
    data.iter().fold(start, |c, b| (0..8).fold(c ^ u16::from(*b), |c, _| if c & 1 != 0 { c >> 1 ^ 0xA001 } else { c >> 1 }))
}

/// The groups with a copy of the superblock: 0, 1 and the powers of 3, 5 and 7.
fn has_super(group: u64) -> bool {
    let power = |base: u64| {
        let mut n = base;
        while n < group {
            n *= base;
        }
        n == group
    };
    group <= 1 || power(3) || power(5) || power(7)
}

struct Shape {
    blocks: u64,
    groups: u64,
    /// Inodes of a group.
    inodes: u64,
    /// Blocks of the list of descriptors.
    list: u64,
    journal: u64,
}
impl Shape {
    fn new(length: u64) -> Result<Shape, Stop> {
        let mut blocks = length / BLOCK;
        if length < LEAST || blocks >= 1 << 32 {
            return no("persist", format!("The space for changes needs from {} MiB to 16 TiB.", LEAST / MIB), "Choose another size.");
        }
        loop {
            let groups = blocks.div_ceil(GROUP);
            // one inode for each 16 KiB, as mke2fs does it
            let inodes = (blocks / 4).div_ceil(groups).next_multiple_of(PER_BLOCK).clamp(1024, GROUP / 4);
            let journal = match blocks {
                n if n < 32768 => 1024,
                n if n < 262_144 => 4096,
                n if n < 524_288 => 8192,
                _ => 16384,
            };
            let s = Shape { blocks, groups, inodes, list: (groups * 32).div_ceil(BLOCK), journal };
            let last = blocks - (groups - 1) * GROUP;
            // a last group without space for its own tables goes away
            if groups > 1 && last < s.overhead(groups - 1) + 64 {
                blocks = (groups - 1) * GROUP;
                continue;
            }
            return Ok(s);
        }
    }
    /// The blocks of a group with its superblock, descriptors, bitmaps and inodes.
    fn overhead(&self, group: u64) -> u64 {
        let head = if has_super(group) { 1 + self.list } else { 0 };
        head + 2 + self.inodes / PER_BLOCK
    }
    fn size(&self, group: u64) -> u64 {
        GROUP.min(self.blocks - group * GROUP)
    }
}

fn extent(b: &mut [u8], at: u64, count: u64) {
    p16(b, 0, 0xF30A);
    p16(b, 2, 1);
    p16(b, 4, 4);
    p16(b, 16, count);
    p16(b, 18, at >> 32);
    p32(b, 20, at);
}

struct Inode {
    mode: u64,
    size: u64,
    links: u64,
    at: u64,
    blocks: u64,
}
impl Inode {
    fn bytes(&self, now: u32) -> [u8; 256] {
        let mut b = [0; 256];
        p16(&mut b, 0, self.mode);
        p32(&mut b, 4, self.size);
        for at in [8, 12, 16, 144] {
            put(&mut b, at, &now.to_le_bytes());
        }
        p16(&mut b, 26, self.links);
        p32(&mut b, 28, self.blocks * (BLOCK / 512));
        put(&mut b, 32, &EXTENTS.to_le_bytes());
        extent(&mut b[40..100], self.at, self.blocks);
        p32(&mut b, 108, self.size >> 32);
        p16(&mut b, 128, 32);
        b
    }
}

/// The entries of a folder in one block: (inode, name, kind).
fn folder(list: &[(u32, &str, u8)]) -> Vec<u8> {
    let mut b = vec![0; BLOCK as usize];
    let mut at = 0;
    for (i, (inode, name, kind)) in list.iter().enumerate() {
        let own = (8 + name.len()).next_multiple_of(4);
        let len = if i + 1 == list.len() { BLOCK as usize - at } else { own };
        put(&mut b, at, &inode.to_le_bytes());
        p16(&mut b, at + 4, len as u64);
        b[at + 6] = name.len() as u8;
        b[at + 7] = *kind;
        put(&mut b, at + 8, name.as_bytes());
        at += len;
    }
    b
}

/// Sets the bits from `from` to `to`.
fn set(map: &mut [u8], from: u64, to: u64) {
    (from..to).for_each(|i| map[(i / 8) as usize] |= 1 << (i % 8));
}

/// All writes of a file system in a partition of `length` bytes.
pub fn make(length: u64, w: &Wanted) -> Result<Vec<Put>, Stop> {
    let s = Shape::new(length)?;
    let ok = !w.label.is_empty() && w.label.len() <= 16 && w.label.is_ascii() && w.file.as_ref().is_none_or(|f| f.text.len() as u64 <= BLOCK && f.name.len() < 64);
    if !ok {
        return no("persist", "The name of the space for changes is not valid.", "");
    }
    let mut puts = Vec::new();
    // group 0: its tables, the root folder, lost+found, the file, the journal
    let root = s.overhead(0);
    let lost = root + 1;
    let file = lost + LOST;
    let journal = file + 1;
    let used0 = journal + s.journal;
    let own = 11 + u64::from(w.file.is_some());

    let mut list = vec![0; (s.list * BLOCK) as usize];
    let mut free = 0;
    for g in 0..s.groups {
        let base = g * GROUP;
        let map = base + if has_super(g) { 1 + s.list } else { 0 };
        let used = if g == 0 { used0 } else { s.overhead(g) };
        // without a file, its block is free
        let hole = u64::from(g == 0 && w.file.is_none());
        let left = s.size(g) - used + hole;
        free += left;
        let last = g == s.groups - 1;
        // 1: the inodes, and 2: the block bitmap are not made. 4: the inode table is clear
        let flags = match g {
            0 => 4,
            _ if last => 1,
            _ => 3,
        };
        let d = &mut list[(g * 32) as usize..(g as usize + 1) * 32];
        p32(d, 0, map);
        p32(d, 4, map + 1);
        p32(d, 8, map + 2);
        p16(d, 12, left);
        p16(d, 14, if g == 0 { s.inodes - own } else { s.inodes });
        p16(d, 16, if g == 0 { 2 } else { 0 });
        p16(d, 18, flags);
        p16(d, 28, if g == 0 { s.inodes - own } else { s.inodes });
        let crc = crc16(crc16(crc16(!0, &w.uuid), &(g as u32).to_le_bytes()), &d[..30]);
        p16(d, 30, u64::from(crc));
        if g == 0 || last {
            let mut bits = vec![0; BLOCK as usize];
            set(&mut bits, 0, used);
            if hole > 0 {
                bits[(file / 8) as usize] &= !(1 << (file % 8));
            }
            set(&mut bits, s.size(g), GROUP);
            puts.push(Put::new(map * BLOCK, bits));
        }
        if g == 0 {
            let mut bits = vec![0; BLOCK as usize];
            set(&mut bits, 0, own);
            set(&mut bits, s.inodes, BLOCK * 8);
            puts.push(Put::new((map + 1) * BLOCK, bits));
            let mut table = vec![0; (s.inodes / PER_BLOCK * BLOCK) as usize];
            let mut inode = |n: usize, i: Inode| put(&mut table, (n - 1) * 256, &i.bytes(w.now));
            inode(2, Inode { mode: 0o40755, size: BLOCK, links: 3, at: root, blocks: 1 });
            inode(8, Inode { mode: 0o100_600, size: s.journal * BLOCK, links: 1, at: journal, blocks: s.journal });
            inode(11, Inode { mode: 0o40700, size: LOST * BLOCK, links: 2, at: lost, blocks: LOST });
            if let Some(f) = &w.file {
                inode(12, Inode { mode: 0o100_644, size: f.text.len() as u64, links: 1, at: file, blocks: 1 });
            }
            puts.push(Put::new((map + 2) * BLOCK, table));
        }
    }

    let mut entries = vec![(2, ".", 2), (2, "..", 2), (11, "lost+found", 2)];
    if let Some(f) = &w.file {
        entries.push((12, f.name, 1));
        let mut b = f.text.to_vec();
        b.resize(BLOCK as usize, 0);
        puts.push(Put::new(file * BLOCK, b));
    }
    puts.push(Put::new(root * BLOCK, folder(&entries)));
    puts.push(Put::new(lost * BLOCK, [vec![folder(&[(11, ".", 2), (2, "..", 2)])], vec![folder(&[(0, "", 0)]); LOST as usize - 1]].concat().concat()));

    // the journal has big-endian numbers
    let mut j = vec![0; BLOCK as usize];
    for (at, v) in [(0, 0xC03B_3998u32), (4, 4), (12, BLOCK as u32), (16, s.journal as u32), (20, 1), (24, 1), (64, 1)] {
        put(&mut j, at, &v.to_be_bytes());
    }
    puts.push(Put::new(journal * BLOCK, j));
    puts.push(Put::zeros(((journal + 1) * BLOCK, (s.journal - 1) * BLOCK)));

    let mut b = vec![0; 1024];
    p32(&mut b, 0, s.inodes * s.groups);
    p32(&mut b, 4, s.blocks);
    p32(&mut b, 12, free);
    p32(&mut b, 16, s.inodes * s.groups - own);
    p32(&mut b, 24, 2);
    p32(&mut b, 28, 2);
    p32(&mut b, 32, GROUP);
    p32(&mut b, 36, GROUP);
    p32(&mut b, 40, s.inodes);
    put(&mut b, 48, &w.now.to_le_bytes());
    p16(&mut b, 54, 0xFFFF);
    p16(&mut b, 56, 0xEF53);
    p16(&mut b, 58, 1);
    p16(&mut b, 60, 1);
    put(&mut b, 64, &w.now.to_le_bytes());
    p32(&mut b, 76, 1);
    p32(&mut b, 84, 11);
    p16(&mut b, 88, 256);
    // has_journal, ext_attr, dir_index
    p32(&mut b, 92, 0x4 | 0x8 | 0x20);
    // filetype, extents
    p32(&mut b, 96, 0x2 | 0x40);
    // sparse_super, large_file, huge_file, uninit_bg, dir_nlink, extra_isize
    p32(&mut b, 100, 0x1 | 0x2 | 0x8 | 0x10 | 0x20 | 0x40);
    put(&mut b, 104, &w.uuid);
    put(&mut b, 120, w.label.as_bytes());
    p32(&mut b, 224, 8);
    put(&mut b, 236, &w.hash_seed);
    b[252] = 1;
    // a copy of the place of the journal
    b[253] = 1;
    p32(&mut b, 256, 0xC);
    put(&mut b, 264, &w.now.to_le_bytes());
    extent(&mut b[268..328], journal, s.journal);
    p32(&mut b, 332, s.journal * BLOCK);
    p16(&mut b, 348, 32);
    p16(&mut b, 350, 32);
    p32(&mut b, 352, 1);
    debug_assert!(u16le(&b, 56) == 0xEF53);

    for g in (0..s.groups).filter(|g| has_super(*g)) {
        p16(&mut b, 90, g);
        let mut head = vec![0; BLOCK as usize];
        put(&mut head, if g == 0 { 1024 } else { 0 }, &b);
        head.extend_from_slice(&list);
        puts.push(Put::new(g * GROUP * BLOCK, head));
    }
    Ok(puts)
}

#[cfg(test)]
mod tests {
    use super::super::change::Data;
    use super::*;
    use crate::fs::{self, FileSystem, Walk};
    use std::io::{Seek, SeekFrom, Write};
    use std::sync::Arc;

    #[test]
    fn the_reader_finds_the_file() {
        for (mib, with) in [(64u64, true), (127, false), (129, true), (300, true), (1000, true)] {
            let w = Wanted { label: "persistence", uuid: [7; 16], hash_seed: [8; 16], now: 1_766_000_000, file: with.then_some(Small { name: "persistence.conf", text: b"/ union\n" }) };
            let mut d = vec![0xAAu8; (mib * MIB) as usize];
            let mut end = 0;
            for p in make(mib * MIB, &w).ok().unwrap() {
                let at = p.at as usize..(p.at + p.len()) as usize;
                assert!(at.start % 4096 == 0 && at.end % 4096 == 0);
                end = end.max(at.end);
                match p.data {
                    Data::Bytes(b) => d[at].copy_from_slice(&b),
                    Data::Zeros(_) => d[at].fill(0),
                }
            }
            assert!(end <= d.len());
            let f = fs::ext4::Ext::open(Arc::new(crate::dev::MemDev(d, 512))).unwrap();
            assert_eq!(f.label(), "persistence");
            assert!(f.clean());
            let mut names = Vec::new();
            f.walk(Walk::default(), &mut |_, _| Ok(()), &mut |e| {
                let mut b = vec![0; 100];
                let n = if e.folder { 0 } else { f.read_file(&e, 0, &mut b).unwrap() };
                names.push((e.path.clone(), b[..n].to_vec()));
                Ok(())
            })
            .unwrap();
            names.retain(|n| n.0 != "/");
            names.sort();
            assert_eq!(names.len(), 1 + usize::from(with), "{names:?}");
            assert!(!with || names[1] == ("/persistence.conf".into(), b"/ union\n".to_vec()));
        }
    }

    /// Files for `e2fsck -fn` in a Linux system. CONQUEROR_EXT4_OUT: the folder.
    #[test]
    fn files_for_e2fsck() {
        let Ok(folder) = std::env::var("CONQUEROR_EXT4_OUT") else { return };
        for mib in [64u64, 100, 127, 128, 129, 131, 300, 1024, 5000, 40_000, 200_001] {
            let w = Wanted { label: "writable", uuid: [mib as u8; 16], hash_seed: [8; 16], now: 1_766_000_000, file: (mib % 2 == 1).then_some(Small { name: "persistence.conf", text: b"/ union\n" }) };
            // only the writes, as (offset, length, bytes): a full file is too large to send
            let mut f = std::fs::File::create(format!("{folder}/ext4-{mib}.puts")).unwrap();
            f.write_all(&(mib * MIB).to_le_bytes()).unwrap();
            for p in make(mib * MIB, &w).ok().unwrap() {
                let Data::Bytes(b) = &p.data else { continue };
                f.write_all(&p.at.to_le_bytes()).unwrap();
                f.write_all(&(b.len() as u64).to_le_bytes()).unwrap();
                f.write_all(b).unwrap();
            }
            f.seek(SeekFrom::End(0)).unwrap();
        }
    }
}
