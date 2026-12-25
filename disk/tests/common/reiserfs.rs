//! A small ReiserFS volume from the format description: format 3.5 or 3.6, with changes that are only in the journal.
use crate::common::*;

/// The journal of an image.
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Log {
    /// All changes are in their places.
    Empty,
    /// The newest blocks of the tree and of one file are only in the journal, and the journal starts again at its first block.
    Open,
    /// As `Open`, and the block after the journal does not tell where it starts.
    Lost,
    /// A transaction writes to the journal itself.
    Wrong,
}

#[derive(Clone, Copy, Debug)]
pub struct Form {
    pub new: bool,
    pub bs: usize,
    pub log: Log,
    /// The superblock is at 8 KiB.
    pub early: bool,
    /// The journal has its own place or size.
    pub own_log: bool,
}
pub const NEW: Form = Form { new: true, bs: 4096, log: Log::Empty, early: false, own_log: false };
pub const OLD: Form = Form { new: false, ..NEW };

const STAT: u8 = 0;
const INDIRECT: u8 = 1;
const DIRECT: u8 = 2;
const NAMES: u8 = 3;
type Key = (u32, u32, u64, u8);

struct Item {
    key: Key,
    count: u16,
    data: Vec<u8>,
}

struct Volume {
    f: Form,
    data: Vec<u8>,
    meta: Vec<(u64, u64)>,
    next: usize,
    items: Vec<Item>,
    /// Blocks that change after the last flush.
    tree: Vec<usize>,
}

fn key(new: bool, k: Key) -> [u8; 16] {
    let mut b = [0; 16];
    p32(&mut b, 0, k.0);
    p32(&mut b, 4, k.1);
    if new && matches!(k.3, INDIRECT | DIRECT) {
        p64(&mut b, 8, k.2 | u64::from(k.3) << 60);
    } else {
        p32(&mut b, 8, k.2 as u32);
        p32(&mut b, 12, [0, 0xffff_fffe, 0xffff_ffff, 500][usize::from(k.3)]);
    }
    b
}

impl Volume {
    fn block(&mut self, data: &[u8]) -> usize {
        let n = self.next;
        self.next += 1;
        put(&mut self.data, n * self.f.bs, data);
        n
    }

    fn stat(&mut self, id: (u32, u32), mode: u16, size: u64) {
        let mut d = vec![0; if self.f.new { 44 } else { 32 }];
        p16(&mut d, 0, mode);
        if self.f.new {
            p32(&mut d, 4, 1);
            p64(&mut d, 8, size);
            p32(&mut d, 24, 1_600_000_000);
            p32(&mut d, 28, 1_700_000_000);
        } else {
            p16(&mut d, 2, 1);
            p32(&mut d, 8, size as u32);
            p32(&mut d, 12, 1_600_000_000);
            p32(&mut d, 16, 1_700_000_000);
        }
        self.items.push(Item { key: (id.0, id.1, 0, STAT), count: 0, data: d });
    }

    /// The names of a folder in items of at most `most` names. A name with a "-" before it is not visible.
    fn folder(&mut self, id: (u32, u32), parent: (u32, u32), names: &[(String, (u32, u32))], most: usize) {
        self.stat(id, 0o040_755, 48);
        let mut all = vec![(".".to_string(), id), ("..".to_string(), parent)];
        all.extend(names.iter().cloned());
        for (n, part) in all.chunks(most).enumerate() {
            let heads = part.len() * 16;
            let mut tail: Vec<Vec<u8>> = Vec::new();
            for (name, _) in part {
                let mut b = name.strip_prefix('-').unwrap_or(name).as_bytes().to_vec();
                if self.f.new {
                    b.resize(b.len().next_multiple_of(8), 0);
                }
                tail.push(b);
            }
            let total = heads + tail.iter().map(Vec::len).sum::<usize>();
            let mut d = vec![0; total];
            let mut end = total;
            for (i, (name, child)) in part.iter().enumerate() {
                end -= tail[i].len();
                put(&mut d, end, &tail[i]);
                let hash = [1, 2].get(n * most + i).copied().unwrap_or(((n * most + i) as u32) << 7);
                p32(&mut d, i * 16, hash);
                p32(&mut d, i * 16 + 4, child.0);
                p32(&mut d, i * 16 + 8, child.1);
                p16(&mut d, i * 16 + 12, end as u16);
                p16(&mut d, i * 16 + 14, if name.starts_with('-') { 0 } else { 4 });
            }
            let first = u64::from(u32::from_le_bytes(d[..4].try_into().unwrap()));
            self.items.push(Item { key: (id.0, id.1, first, NAMES), count: part.len() as u16, data: d });
        }
    }

    /// Content without a tail at the end: `piece` pointers in each item. `None` is a hole of one block.
    fn blocks(&mut self, id: (u32, u32), blocks: &[Option<&[u8]>], piece: usize, apart: bool) {
        let mut pointers = Vec::new();
        for b in blocks {
            pointers.push(b.map_or(0, |b| self.block(b)));
            self.next += usize::from(apart);
        }
        for (n, part) in pointers.chunks(piece).enumerate() {
            let data = part.iter().flat_map(|p| (*p as u32).to_le_bytes()).collect();
            self.items.push(Item { key: (id.0, id.1, (n * piece * self.f.bs) as u64 + 1, INDIRECT), count: 0, data });
        }
    }
    fn tail(&mut self, id: (u32, u32), at: usize, data: &[u8]) {
        let mut data = data.to_vec();
        if self.f.new {
            data.resize(data.len().next_multiple_of(8), 0xEE);
        }
        self.items.push(Item { key: (id.0, id.1, at as u64 + 1, DIRECT), count: 0, data });
    }

    fn leaf(&mut self, items: &[Item]) -> usize {
        let bs = self.f.bs;
        let mut b = vec![0; bs];
        p16(&mut b, 0, 1);
        p16(&mut b, 2, items.len() as u16);
        let mut end = bs;
        for (i, item) in items.iter().enumerate() {
            let h = 24 + i * 24;
            end -= item.data.len();
            put(&mut b, end, &item.data);
            put(&mut b, h, &key(self.f.new, item.key));
            p16(&mut b, h + 16, item.count);
            p16(&mut b, h + 18, item.data.len() as u16);
            p16(&mut b, h + 20, end as u16);
            p16(&mut b, h + 22, u16::from(self.f.new && item.key.3 != NAMES));
        }
        p16(&mut b, 4, (end - 24 - items.len() * 24) as u16);
        let n = self.block(&b);
        self.tree.push(n);
        n
    }

    /// Writes the tree, with few items in a node, and gives its root and its height.
    fn write_tree(&mut self) -> (usize, u16) {
        let mut items = std::mem::take(&mut self.items);
        items.sort_by_key(|i| i.key);
        let mut row: Vec<(Key, usize)> = Vec::new();
        while !items.is_empty() {
            let mut room = self.f.bs - 24;
            let n = items.iter().take(9).take_while(|i| room.checked_sub(24 + i.data.len()).map(|r| room = r).is_some()).count();
            assert!(n > 0);
            let rest = items.split_off(n);
            let at = self.leaf(&items);
            row.push((items[0].key, at));
            items = rest;
        }
        let mut level = 1;
        while row.len() > 1 {
            level += 1;
            let mut up = Vec::new();
            for part in row.chunks(if row.len() % 7 == 1 { 8 } else { 7 }) {
                let mut b = vec![0; self.f.bs];
                p16(&mut b, 0, level);
                p16(&mut b, 2, part.len() as u16 - 1);
                for (i, (k, at)) in part.iter().enumerate() {
                    if i > 0 {
                        put(&mut b, 24 + (i - 1) * 16, &key(self.f.new, *k));
                    }
                    p32(&mut b, 24 + (part.len() - 1) * 16 + i * 8, *at as u32);
                }
                let n = self.block(&b);
                self.tree.push(n);
                up.push((part[0].0, n));
            }
            row = up;
        }
        (row[0].1, level + 1)
    }
}

const SIZE: usize = 6 << 20;

pub fn build(f: Form) -> Image {
    let bs = f.bs;
    let super_at = if f.early { 8 << 10 } else { 64 << 10 };
    let log_size = if bs < 4096 { 700 } else { 120 };
    let log = super_at / bs + 2;
    let mut v = Volume { f, data: vec![0; SIZE], meta: Vec::new(), next: log + log_size + 1, items: Vec::new(), tree: Vec::new() };
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let top = (1, 2);
    let mut names: Vec<(String, (u32, u32))> = Vec::new();
    let mut add = |name: &str, id: u32| {
        names.push((name.into(), (2, id)));
        (2, id)
    };

    let id = add("empty.txt", 10);
    v.stat(id, 0o100_644, 0);
    files.push(("/empty.txt".into(), Vec::new()));

    let small = content(1, 101);
    let id = add("small.txt", 11);
    v.stat(id, 0o100_600, 101);
    v.tail(id, 0, &small);
    files.push(("/small.txt".into(), small));

    // two blocks and a tail, which is in two items
    let data = content(2, 2 * bs + 300);
    let id = add("Grüße 文.bin", 12);
    v.stat(id, 0o100_644, data.len() as u64);
    v.blocks(id, &[Some(&data[..bs]), Some(&data[bs..2 * bs])], 100, false);
    v.tail(id, 2 * bs, &data[2 * bs..2 * bs + 160]);
    v.tail(id, 2 * bs + 160, &data[2 * bs + 160..]);
    files.push(("/Grüße 文.bin".into(), data));

    // many blocks that are apart, in more than one item
    let data = content(3, 60 * bs - 17);
    let mut whole = data.clone();
    whole.resize(60 * bs, 0xDD);
    let id = add("pieces.bin", 13);
    v.stat(id, 0o100_644, data.len() as u64);
    v.blocks(id, &whole.chunks(bs).map(Some).collect::<Vec<_>>(), 23, true);
    files.push(("/pieces.bin".into(), data));

    // holes in an item, no item for a range in the middle, and no item at the end
    let (a, b) = (content(4, bs), content(5, bs));
    let id = add("sparse.bin", 14);
    let size = 12 * bs + 5;
    v.stat(id, 0o100_644, size as u64);
    v.blocks(id, &[None, Some(&a), None, None], 4, false);
    let at = v.block(&b) as u32;
    v.items.push(Item { key: (id.0, id.1, 7 * bs as u64 + 1, INDIRECT), count: 0, data: at.to_le_bytes().to_vec() });
    let mut data = vec![0; size];
    put(&mut data, bs, &a);
    put(&mut data, 7 * bs, &b);
    files.push(("/sparse.bin".into(), data));

    let id = add("link", 15);
    v.stat(id, 0o120_777, 9);
    v.tail(id, 0, b"small.txt");
    files.push(("/link".into(), Vec::new()));
    let id = add("pipe", 16);
    v.stat(id, 0o010_644, 0);
    files.push(("/pipe".into(), Vec::new()));
    let id = add("-removed.txt", 17);
    v.stat(id, 0o100_644, 0);

    names.push(("Folder".into(), (2, 20)));
    names.push(("many".into(), (2, 21)));
    names.push((".reiserfs_priv".into(), (2, 22)));
    let deep = content(6, 70);
    v.folder((2, 20), top, &[("Sub".into(), (20, 30)), ("second name.txt".into(), (2, 11))], 10);
    v.folder((20, 30), (2, 20), &[("deep.txt".into(), (30, 31)), ("nothing".into(), (30, 32))], 10);
    v.stat((30, 31), 0o100_644, 70);
    v.tail((30, 31), 0, &deep);
    files.push(("/Folder/Sub/deep.txt".into(), deep));
    v.folder((30, 32), (20, 30), &[], 10);
    let many: Vec<_> = (0..300).map(|i| (format!("file number {i}"), (21, 1000 + i))).collect();
    v.folder((2, 21), top, &many, if bs < 4096 { 9 } else { 40 });
    for (i, (name, id)) in many.iter().enumerate() {
        let data = content(100 + i as u64, i % 50);
        v.stat(*id, 0o100_644, data.len() as u64);
        if !data.is_empty() {
            v.tail(*id, 0, &data);
        }
        files.push((format!("/many/{name}"), data));
    }
    v.folder((2, 22), top, &[("xattrs".into(), (22, 40))], 10);
    v.folder((22, 40), (2, 22), &[], 10);
    v.folder(top, (0, 1), &names, 5);

    let (root, height) = v.write_tree();
    assert!(v.next < SIZE / bs);
    let sb = super_at / bs;
    let at = super_at;
    p32(&mut v.data, at, (SIZE / bs) as u32);
    p32(&mut v.data, at + 4, 100);
    p32(&mut v.data, at + 8, root as u32);
    p32(&mut v.data, at + 12, log as u32);
    p32(&mut v.data, at + 20, log_size as u32);
    p32(&mut v.data, at + 24, 1024);
    p16(&mut v.data, at + 44, bs as u16);
    p16(&mut v.data, at + 50, if f.log == Log::Empty { 1 } else { 2 });
    put(&mut v.data, at + 52, if f.own_log { b"ReIsEr3Fs" } else if f.new { b"ReIsEr2Fs" } else { b"ReIsErFs\0" });
    p32(&mut v.data, at + 64, 3);
    p16(&mut v.data, at + 68, height);
    p16(&mut v.data, at + 72, if f.new { 2 } else { 0 });
    if f.new {
        put(&mut v.data, at + 100, b"reiser data");
    }
    v.meta.push((at as u64, 80));
    let tree = v.tree.clone();
    for n in &tree {
        v.meta.push(((n * bs) as u64, bs as u64));
    }
    let end = (log + log_size) * bs;
    p32(&mut v.data, end, 77);
    p32(&mut v.data, end + 4, 5);
    p32(&mut v.data, end + 8, 9);
    v.meta.push((end as u64, 12));
    if f.log != Log::Empty {
        journal(&mut v, log, log_size, sb);
    }
    let data = v.data;
    let folders = ["/Folder", "/Folder/Sub", "/Folder/Sub/nothing", "/many"].map(String::from).to_vec();
    Image { data, meta: v.meta, files, folders, deleted: Vec::new(), cluster: bs as u64 }
}

/// Moves the newest content of all blocks of the tree into the journal, and damages the blocks in their places.
fn journal(v: &mut Volume, log: usize, size: usize, sb: usize) {
    let bs = v.f.bs;
    let half = (bs - 24) / 4;
    let mut blocks = v.tree.clone();
    // the superblock and a block of a file too
    blocks.push(sb);
    blocks.push(log + size + 1);
    let newest: Vec<(usize, Vec<u8>)> = blocks.iter().map(|n| (*n, v.data[n * bs..(n + 1) * bs].to_vec())).collect();
    let old = vec![0xA5; bs];
    let write = |v: &mut Volume, at: usize, id: u32, mount: u32, list: &[(usize, Vec<u8>)], whole: bool| {
        let place = |n: usize| (log + (at + n) % size) * bs;
        let (mut head, mut tail) = (vec![0; bs], vec![0; bs]);
        for (b, n) in [(&mut head, id), (&mut tail, if whole { id } else { id - 1 })] {
            p32(b, 0, n);
            p32(b, 4, list.len() as u32);
        }
        p32(&mut head, 8, mount);
        put(&mut head, bs - 12, b"ReIsErLB");
        for (i, (to, data)) in list.iter().enumerate() {
            if i < half {
                p32(&mut head, 12 + i * 4, *to as u32);
            } else {
                p32(&mut tail, 8 + (i - half) * 4, *to as u32);
            }
            put(&mut v.data, place(i + 1), data);
        }
        put(&mut v.data, place(0), &head);
        put(&mut v.data, place(list.len() + 1), &tail);
        v.meta.push((place(0) as u64, 12 + 4 * list.len().min(half) as u64));
        v.meta.push((place(list.len() + 1) as u64, 8));
        (at + list.len() + 2) % size
    };
    // an old transaction of the mount before, which is in its place
    let start = size - 6;
    write(v, start - 5, 77, 8, &[(blocks[0], old.clone())], true);
    // then an old copy of some blocks, then the newest ones across the end of the journal, then one that is not complete
    let stale: Vec<_> = blocks.iter().take(2).map(|n| (*n, old.clone())).collect();
    let mut at = write(v, start, 78, 9, &stale, true);
    let first = at;
    at = write(v, at, 79, 9, &newest, true);
    assert!(at < first, "the journal starts again");
    if v.f.log == Log::Wrong {
        at = write(v, at, 80, 9, &[(log + 3, old.clone())], true);
    }
    write(v, at, 81, 9, &[(blocks[0], old.clone())], false);
    for n in &blocks {
        // the magic and the size of the superblock are always there
        let from = if *n == sb { 8 } else { 0 };
        let keep = v.data[n * bs..(n + 1) * bs].to_vec();
        put(&mut v.data, n * bs, &old);
        if *n == sb {
            let inside = if v.f.early { (8 << 10) % bs } else { 0 };
            put(&mut v.data, n * bs, &keep);
            p32(&mut v.data, n * bs + inside + from, 3);
        }
    }
    let end = (log + size) * bs;
    p32(&mut v.data, end, if v.f.log == Log::Lost { 0 } else { 77 });
    p32(&mut v.data, end + 4, start as u32);
}
