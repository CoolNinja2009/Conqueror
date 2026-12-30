//! ext2, ext3 and ext4. The walk starts at the root folder, so it does not give inodes without a name.
use std::collections::HashMap;
use std::sync::{Arc, OnceLock};

use super::*;

mod lost;

const MOST_GROUPS: u64 = 1 << 22;
const ROOT: u64 = 2;
const JOURNAL: u64 = 8;

const HAS_JOURNAL: u32 = 0x4;
const SPARSE_SUPER2: u32 = 0x200;
const META_BG: u32 = 0x10;
const EXTENTS: u32 = 0x40;
const BIT64: u32 = 0x80;
const FLEX_BG: u32 = 0x200;
const INLINE_DATA: u32 = 0x8000;
const SPARSE_SUPER: u32 = 0x1;
const GDT_CSUM: u32 = 0x10;
const BIGALLOC: u32 = 0x200;
const METADATA_CSUM: u32 = 0x400;

const FL_ENCRYPT: u32 = 0x800;
const FL_COMPRESSED: u32 = 0x4;
const FL_EXTENTS: u32 = 0x8_0000;
const FL_INLINE: u32 = 0x1000_0000;

struct Group {
    block_bitmap: u64,
    inode_bitmap: u64,
    table: u64,
    uninit: bool,
    /// Inodes at the end of the table that were never in use.
    unused: u64,
}

pub struct Ext {
    dev: Arc<dyn Dev>,
    kind: Kind,
    layout: Layout,
    bs: u64,
    blocks: u64,
    first_block: u64,
    per_group: u64,
    /// Blocks in one bit of a block bitmap.
    ratio: u64,
    inodes: u64,
    inodes_per_group: u64,
    inode_size: u64,
    compat: u32,
    incompat: u32,
    ro: u32,
    reserved_gdt: u64,
    first_meta_bg: u64,
    per_desc_block: u64,
    backup: [u64; 2],
    groups: Vec<Group>,
    /// The copies of blocks in the journal: block of the file system -> places in the partition, the newest one first.
    old: OnceLock<HashMap<u64, Vec<u64>>>,
}

/// One piece of the inode table, so a walk does not read each inode with its own call.
#[derive(Default)]
struct Cache {
    at: u64,
    data: Vec<u8>,
}

impl Ext {
    pub fn open(dev: Arc<dyn Dev>) -> Result<Ext, Fail> {
        let s = read_bytes(&*dev, 1024, 1024)?;
        let log = u32le(&s, 24);
        if u16le(&s, 56) != 0xEF53 || log > 6 {
            return Err(damaged("the superblock is not ext"));
        }
        let bs = 1024u64 << log;
        let compat = u32le(&s, 92);
        let incompat = u32le(&s, 96);
        let ro = u32le(&s, 100);
        let wide = incompat & BIT64 != 0;
        let blocks = u64::from(u32le(&s, 4)) | if wide { u64::from(u32le(&s, 336)) << 32 } else { 0 };
        let first_block = u64::from(u32le(&s, 20));
        let per_group = u64::from(u32le(&s, 32));
        let ratio = if ro & BIGALLOC != 0 { 1u64 << u32le(&s, 28).checked_sub(log).filter(|n| *n <= 16).ok_or_else(|| damaged("the cluster size is wrong"))? } else { 1 };
        let inodes = u64::from(u32le(&s, 0));
        let inodes_per_group = u64::from(u32le(&s, 40));
        let inode_size = if u32le(&s, 76) == 0 { 128 } else { u64::from(u16le(&s, 88)) };
        let desc = if wide { u64::from(u16le(&s, 254)).max(32) } else { 32 };
        if first_block > 1
            || blocks <= first_block
            || blocks.checked_mul(bs).is_none_or(|n| n > dev.size())
            || per_group < 256
            || per_group > 8 * bs * ratio
            || per_group % ratio != 0
            || inodes_per_group == 0
            || inodes_per_group > 8 * bs
            || !inode_size.is_power_of_two()
            || !(128..=bs).contains(&inode_size)
            || !desc.is_power_of_two()
            || desc > bs.min(1024)
        {
            return Err(damaged("the values of the superblock are wrong"));
        }
        let count = (blocks - first_block).div_ceil(per_group);
        let tables = count.saturating_mul(inodes_per_group).saturating_mul(inode_size);
        if count > MOST_GROUPS || inodes > count * inodes_per_group || tables > dev.size() || count.saturating_mul(desc) > dev.size() {
            return Err(damaged("the number of groups is wrong"));
        }
        let kind = if incompat & (EXTENTS | BIT64 | FLEX_BG | INLINE_DATA) != 0 || ro & METADATA_CSUM != 0 {
            Kind::Ext4
        } else if compat & HAS_JOURNAL != 0 {
            Kind::Ext3
        } else {
            Kind::Ext2
        };
        let cluster = bs * ratio;
        let first = first_block * bs;
        let layout = Layout { cluster_size: cluster, clusters: (blocks - first_block).div_ceil(ratio), first };
        // the last cluster can be shorter than the others: it must stay on the device
        let layout = if layout.end() > dev.size() { Layout { clusters: (blocks - first_block) / ratio, ..layout } } else { layout };
        let mut fs = Ext {
            dev,
            kind,
            layout,
            bs,
            blocks,
            first_block,
            per_group,
            ratio,
            inodes,
            inodes_per_group,
            inode_size,
            compat,
            incompat,
            ro,
            reserved_gdt: u64::from(u16le(&s, 206)),
            first_meta_bg: u64::from(u32le(&s, 260)),
            per_desc_block: bs / desc,
            backup: [u64::from(u32le(&s, 588)), u64::from(u32le(&s, 592))],
            groups: Vec::new(),
            old: OnceLock::new(),
        };
        fs.read_groups(count, desc)?;
        Ok(fs)
    }

    /// True when the root folder is where the group descriptors say.
    // a folder with more than 65,000 folders has the link count 1
    pub fn entry_ok(&self) -> bool {
        self.inode(ROOT, &mut Cache::default()).is_some_and(|i| u16le(&i, 0) & 0xF000 == 0x4000 && u16le(&i, 26) > 0)
    }

    fn has_super(&self, g: u64) -> bool {
        if g == 0 {
            return true;
        }
        if self.compat & SPARSE_SUPER2 != 0 {
            return self.backup.contains(&g);
        }
        if self.ro & SPARSE_SUPER == 0 || g == 1 {
            return true;
        }
        [3u64, 5, 7].iter().any(|b| {
            let mut n = *b;
            while n < g {
                n = n.saturating_mul(*b);
            }
            n == g
        })
    }
    fn group_start(&self, g: u64) -> u64 {
        self.first_block + g * self.per_group
    }

    /// The place of the block `i` of the group descriptors.
    fn desc_block(&self, i: u64) -> u64 {
        if self.incompat & META_BG == 0 || i < self.first_meta_bg {
            return self.first_block + 1 + i;
        }
        let g = i * self.per_desc_block;
        self.group_start(g) + u64::from(self.has_super(g))
    }

    fn read_groups(&mut self, count: u64, desc: u64) -> Result<(), Fail> {
        self.groups.reserve(count as usize);
        for i in 0..count.div_ceil(self.per_desc_block) {
            let at = self.desc_block(i);
            if at >= self.blocks {
                return Err(damaged("a group descriptor is not on the volume"));
            }
            let data = read_bytes(&*self.dev, at * self.bs, self.bs as usize)?;
            for d in data.chunks_exact(desc as usize).take((count - self.groups.len() as u64) as usize) {
                let get = |lo: usize, hi: usize| u64::from(u32le(d, lo)) | if desc >= 64 { u64::from(u32le(d, hi)) << 32 } else { 0 };
                let uninit = self.ro & (GDT_CSUM | METADATA_CSUM) != 0 && u16le(d, 18) & 2 != 0;
                let unused = if self.ro & (GDT_CSUM | METADATA_CSUM) != 0 { u64::from(u16le(d, 28)) | if desc >= 64 { u64::from(u16le(d, 50)) << 16 } else { 0 } } else { 0 };
                self.groups.push(Group { block_bitmap: get(0, 32), inode_bitmap: get(4, 36), table: get(8, 40), uninit, unused });
            }
        }
        Ok(())
    }

    fn table_blocks(&self) -> u64 {
        (self.inodes_per_group * self.inode_size).div_ceil(self.bs)
    }

    /// The blocks of the superblock and the group descriptors at the start of a group, as (start, count).
    fn super_blocks(&self, g: u64) -> Option<(u64, u64)> {
        let has = self.has_super(g);
        let start = self.group_start(g);
        let total = (self.groups.len() as u64).div_ceil(self.per_desc_block);
        let mut n = u64::from(has);
        let meta = self.incompat & META_BG != 0;
        if !meta || g / self.per_desc_block < self.first_meta_bg {
            if has {
                n += if meta { self.first_meta_bg.min(total) } else { total } + self.reserved_gdt;
            }
        } else {
            let k = g % self.per_desc_block;
            if k == 0 || k == 1 || k == self.per_desc_block - 1 {
                n += 1;
            }
        }
        // group 0 also has the block of the first superblock when the block is 1024 bytes
        let n = n.min(self.blocks.saturating_sub(start));
        (n > 0).then_some((start, n))
    }

    /// All metadata blocks of the groups, sorted: (start, count, what: 0 super, 1 block bitmap, 2 inode bitmap, 3 inode table).
    fn metadata(&self) -> Vec<(u64, u64, u8)> {
        let mut list = Vec::new();
        let table = self.table_blocks();
        for (g, d) in self.groups.iter().enumerate() {
            let mut add = |start: u64, n: u64, what: u8| {
                if start < self.blocks {
                    list.push((start, n.min(self.blocks - start), what));
                }
            };
            if let Some((s, n)) = self.super_blocks(g as u64) {
                add(s, n, 0);
            }
            add(d.block_bitmap, 1, 1);
            add(d.inode_bitmap, 1, 2);
            add(d.table, table, 3);
        }
        list.sort_unstable();
        list
    }

    fn block_extent(&self, list: &mut Vec<Extent>, logical: u64, block: u64, count: u64, unwritten: bool) -> bool {
        if block == 0 || block.checked_add(count).is_none_or(|e| e > self.blocks) {
            return false;
        }
        let Some(at) = logical.checked_mul(self.bs) else { return false };
        push(list, at, Some(block * self.bs), count * self.bs, unwritten);
        true
    }

    /// A node of an extent tree. `seen` stops loops and shared nodes.
    fn tree(&self, node: &[u8], depth: u16, seen: &mut Bits, next: &mut u64, list: &mut Vec<Extent>, whole: &mut bool) {
        if u16le(node, 0) != 0xF30A || u16le(node, 6) != depth {
            *whole = false;
            return;
        }
        let count = usize::from(u16le(node, 2)).min((node.len() - 12) / 12);
        for e in node[12..].as_chunks::<12>().0.iter().take(count) {
            let logical = u64::from(u32le(e, 0));
            if depth > 0 {
                let block = u64::from(u32le(e, 4)) | u64::from(u16le(e, 8)) << 32;
                if block < self.blocks && seen.take(block) {
                    if let Some(child) = self.child(block, depth - 1) {
                        self.tree(&child, depth - 1, seen, next, list, whole);
                        continue;
                    }
                }
                *whole = false;
                continue;
            }
            let mut len = u64::from(u16le(e, 4));
            let unwritten = len > 32768;
            if unwritten {
                len -= 32768;
            }
            let block = u64::from(u32le(e, 8)) | u64::from(u16le(e, 6)) << 32;
            if len == 0 || logical < *next {
                continue;
            }
            if logical > *next {
                push(list, *next * self.bs, None, (logical - *next) * self.bs, false);
            }
            if self.block_extent(list, logical, block, len, unwritten) {
                *next = logical + len;
            } else {
                *next = logical;
                *whole = false;
            }
        }
    }

    /// A block of an extent tree. After `lost` read the journal, an older copy takes the place of a block that is empty or bad.
    fn child(&self, block: u64, depth: u16) -> Option<Vec<u8>> {
        let good = |b: &Vec<u8>| u16le(b, 0) == 0xF30A && u16le(b, 6) == depth && u16le(b, 2) > 0;
        let now = read_bytes(&*self.dev, block * self.bs, self.bs as usize).ok();
        if now.as_ref().is_some_and(good) {
            return now;
        }
        let copies = self.old.get().and_then(|o| o.get(&block)).into_iter().flatten();
        copies.filter_map(|at| read_bytes(&*self.dev, *at, self.bs as usize).ok()).find(good).or(now)
    }

    /// The old block map: direct and indirect blocks.
    fn indirect(&self, block: u64, level: u32, logical: &mut u64, end: u64, seen: &mut Bits, list: &mut Vec<Extent>) {
        let each = self.bs / 4;
        let span = each.pow(level);
        if *logical >= end {
            return;
        }
        let data = (block != 0 && block < self.blocks && seen.take(block)).then(|| read_bytes(&*self.dev, block * self.bs, self.bs as usize));
        let Some(Ok(data)) = data else {
            let n = span.min(end - *logical);
            push(list, *logical * self.bs, None, n * self.bs, false);
            *logical += n;
            return;
        };
        for p in data.as_chunks::<4>().0 {
            if *logical >= end {
                return;
            }
            let p = u64::from(u32le(p, 0));
            if level > 1 {
                self.indirect(p, level - 1, logical, end, seen, list);
                continue;
            }
            if !self.block_extent(list, *logical, p, 1, false) {
                push(list, *logical * self.bs, None, self.bs, false);
            }
            *logical += 1;
        }
    }

    /// The extents of an inode with blocks.
    fn extents(&self, inode: &[u8], size: u64, seen: &mut Bits, whole: &mut bool) -> Vec<Extent> {
        let mut list = Vec::new();
        let map = &inode[40..100];
        let end = size.div_ceil(self.bs);
        if u32le(inode, 32) & FL_EXTENTS != 0 {
            let depth = u16le(map, 6);
            let mut next = 0;
            if depth <= 5 {
                self.tree(map, depth, seen, &mut next, &mut list, whole);
            } else {
                *whole = false;
            }
            if end > next && end - next < u64::MAX / self.bs / 2 {
                push(&mut list, next * self.bs, None, (end - next) * self.bs, false);
            }
            return list;
        }
        let each = self.bs / 4;
        let most = end.min(12 + each + each * each + each.saturating_mul(each * each));
        let mut logical = 0;
        while logical < 12.min(most) {
            let p = u64::from(u32le(map, logical as usize * 4));
            if !self.block_extent(&mut list, logical, p, 1, false) {
                push(&mut list, logical * self.bs, None, self.bs, false);
            }
            logical += 1;
        }
        for level in 1..=3 {
            self.indirect(u64::from(u32le(map, 48 + (level as usize - 1) * 4)), level, &mut logical, most, seen, &mut list);
        }
        list
    }

    fn inode(&self, n: u64, cache: &mut Cache) -> Option<Vec<u8>> {
        if n == 0 || n > self.inodes {
            return None;
        }
        let g = self.groups.get(((n - 1) / self.inodes_per_group) as usize)?;
        let at = g.table.checked_mul(self.bs)?.checked_add((n - 1) % self.inodes_per_group * self.inode_size)?;
        let end = at.checked_add(self.inode_size)?;
        if end > self.dev.size() {
            return None;
        }
        if at < cache.at || end > cache.at + cache.data.len() as u64 {
            let start = at / 65536 * 65536;
            let len = (self.dev.size() - start).min(65536) as usize;
            cache.data = read_bytes(&*self.dev, start, len).ok()?;
            cache.at = start;
        }
        let from = (at - cache.at) as usize;
        cache.data.get(from..from + self.inode_size as usize).map(<[u8]>::to_vec)
    }

    /// The bytes of inline data: 60 bytes in the block map and the rest in the attribute "system.data".
    fn inline(&self, inode: &[u8]) -> (Vec<u8>, Vec<u8>) {
        let head = inode[40..100].to_vec();
        let mut rest = Vec::new();
        let extra = usize::from(u16le(inode, 128));
        let base = 128 + extra;
        if inode.len() > 128 && u32le(inode, base) == 0xEA02_0000 {
            let first = base + 4;
            let mut at = first;
            while at + 16 <= inode.len() && u32le(inode, at) != 0 {
                let name_len = usize::from(inode[at]);
                if inode[at + 1] == 7 && inode.get(at + 16..at + 16 + name_len) == Some(b"data") {
                    let from = first + usize::from(u16le(inode, at + 2));
                    let len = u32le(inode, at + 8) as usize;
                    if let Some(v) = from.checked_add(len).and_then(|e| inode.get(from..e)) {
                        rest = v.to_vec();
                    }
                    break;
                }
                at += 16 + name_len.next_multiple_of(4);
            }
        }
        (head, rest)
    }

    fn entry_of(&self, n: u64, path: String, inode: &[u8], seen: &mut Bits) -> Entry {
        let mode = u16le(inode, 0) & 0xF000;
        let flags = u32le(inode, 32);
        let folder = mode == 0x4000;
        let size = u64::from(u32le(inode, 4)) | if mode == 0x8000 || folder { u64::from(u32le(inode, 108)) << 32 } else { 0 };
        // a large inode has two more bits of the seconds in the field at `more`, for the time after 2038
        let when = |at: usize, more: usize| {
            let has = inode.len() >= more + 4 && 128 + usize::from(u16le(inode, 128)) >= more + 4;
            let high = if has { i64::from(u32le(inode, more) & 3) << 32 } else { 0 };
            Some(i64::from(u32le(inode, at) as i32) + high).filter(|t| *t != 0)
        };
        let mut e = Entry {
            id: n,
            path,
            modified: when(16, 136),
            accessed: when(8, 140),
            created: (inode.len() >= 148 && u16le(inode, 128) >= 20).then(|| when(144, 148)).flatten(),
            folder,
            encrypted: flags & FL_ENCRYPT != 0,
            compressed: flags & FL_COMPRESSED != 0,
            attributes: u32::from(u16le(inode, 0)),
            link: mode == 0xA000,
            other: !matches!(mode, 0x8000 | 0x4000 | 0xA000),
            ..Default::default()
        };
        // a short link is in the block map
        let attribute_blocks = if u32le(inode, 104) != 0 { self.bs / 512 * self.ratio } else { 0 };
        let short = mode == 0xA000 && u64::from(u32le(inode, 28)) == attribute_blocks && size < 60;
        if flags & FL_INLINE != 0 || short {
            e.resident = true;
        } else if matches!(mode, 0x8000 | 0x4000 | 0xA000) {
            let mut whole = true;
            e.extents = self.extents(inode, size, seen, &mut whole);
            e.broken = !whole;
        }
        if !folder && matches!(mode, 0x8000 | 0xA000) {
            (e.size, e.valid) = (size, size);
        }
        e
    }

    /// The names of one folder block: (inode, name).
    fn names(block: &[u8], out: &mut Vec<(u64, String)>) {
        let mut at = 0;
        while at + 8 <= block.len() {
            let inode = u64::from(u32le(block, at));
            let mut len = usize::from(u16le(block, at + 4));
            if len == 0 || len == 0xFFFF {
                len = 65536;
            }
            let name_len = usize::from(block[at + 6]);
            if len < 8 || len % 4 != 0 || len > block.len() - at {
                return;
            }
            if inode != 0 && name_len > 0 && 8 + name_len <= len {
                let name = &block[at + 8..at + 8 + name_len];
                if name != b"." && name != b".." {
                    out.push((inode, clean(String::from_utf8_lossy(name).into_owned())));
                }
            }
            at += len;
        }
    }

    fn system_entries(&self, seen: &mut Bits, visit: &mut Visit) -> Result<(), Fail> {
        let parts = self.metadata();
        for (what, name) in [(0u8, "/$Superblock"), (1, "/$BlockBitmaps"), (2, "/$InodeBitmaps"), (3, "/$InodeTables")] {
            let mut e = Entry { path: name.into(), system: true, ..Default::default() };
            if what == 0 && self.first_block == 1 {
                // the boot block
                push(&mut e.extents, 0, Some(0), self.bs, false);
                e.size = self.bs;
            }
            for (start, n, _) in parts.iter().filter(|p| p.2 == what) {
                let size = e.size;
                if self.block_extent(&mut e.extents, size / self.bs, *start, *n, false) {
                    e.size += n * self.bs;
                }
            }
            e.valid = e.size;
            visit(e)?;
        }
        if self.compat & HAS_JOURNAL != 0 {
            if let Some(i) = self.inode(JOURNAL, &mut Cache::default()) {
                let mut e = self.entry_of(JOURNAL, "/$Journal".into(), &i, seen);
                e.system = true;
                visit(e)?;
            }
        }
        Ok(())
    }
}

impl Ext {
    fn entries(&self, what: Walk, all_names: bool, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        // metadata blocks and inodes that the walk used: each one counts one time
        let mut seen = Bits::new(self.blocks);
        let mut inodes = Bits::new(self.inodes + 1);
        let mut folder_blocks = Bits::new(self.blocks);
        let mut cache = Cache::default();
        // the files with more than one name, for `all_names`
        let mut hard = std::collections::HashMap::<u64, Entry>::new();
        if what.system {
            self.system_entries(&mut Bits::new(self.blocks), visit)?;
        }
        let root = self.inode(ROOT, &mut cache).ok_or_else(|| damaged("the root folder is missing"))?;
        inodes.take(ROOT);
        let e = self.entry_of(ROOT, "/".into(), &root, &mut seen);
        let mut queue = vec![(e.clone(), root)];
        visit(e)?;
        let mut done = 0;
        let mut names = Vec::new();
        while let Some((folder, inode)) = queue.pop() {
            let mut blocks: Vec<Vec<u8>> = Vec::new();
            if folder.resident {
                let (head, rest) = self.inline(&inode);
                blocks.push(head[4..].to_vec());
                blocks.push(rest);
            }
            let mut extents = folder.extents.iter().filter(|x| !x.unwritten);
            let mut x = extents.next();
            let mut at = 0;
            loop {
                tick(done.min(self.inodes), self.inodes)?;
                if blocks.is_empty() {
                    let Some(extent) = x else { break };
                    let Some(start) = extent.offset.filter(|_| at < extent.length) else {
                        (x, at) = (extents.next(), 0);
                        continue;
                    };
                    let block = (start + at) / self.bs;
                    at += self.bs;
                    if folder_blocks.take(block) {
                        if let Ok(b) = read_bytes(&*self.dev, block * self.bs, self.bs as usize) {
                            blocks.push(b);
                        }
                    }
                    continue;
                }
                let block = blocks.remove(0);
                Self::names(&block, &mut names);
                for (n, name) in names.drain(..) {
                    let path = join(&folder.path, &name);
                    if n > self.inodes || path.len() > PATH_MOST {
                        continue;
                    }
                    if !inodes.take(n) {
                        if let Some(first) = hard.get(&n) {
                            visit(Entry { path, ..first.clone() })?;
                        }
                        continue;
                    }
                    let Some(i) = self.inode(n, &mut cache) else { continue };
                    if u16le(&i, 0) == 0 {
                        continue;
                    }
                    done += 1;
                    let e = self.entry_of(n, path, &i, &mut seen);
                    if e.folder {
                        queue.push((e.clone(), i));
                    } else if all_names && u16le(&i, 26) > 1 && hard.len() < 1 << 20 {
                        hard.insert(n, e.clone());
                    }
                    visit(e)?;
                }
            }
        }
        Ok(())
    }
}

impl FileSystem for Ext {
    fn lost(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.lost_files(tick, visit)
    }
    fn entry(&self, id: u64, mark: u64) -> Option<Entry> {
        self.lost_entry(id, mark)
    }
    fn kind(&self) -> Kind {
        self.kind
    }
    fn layout(&self) -> Layout {
        self.layout
    }
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.entries(what, false, tick, visit)
    }
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.entries(Walk::default(), true, tick, visit)
    }
    fn used(&self, f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        let meta = if self.groups.iter().any(|g| g.uninit) { self.metadata() } else { Vec::new() };
        let clusters = self.layout.clusters;
        let per = self.per_group / self.ratio;
        let mut runs = Runs::default();
        for (g, d) in self.groups.iter().enumerate() {
            let base = g as u64 * per;
            if base >= clusters {
                break;
            }
            let count = per.min(clusters - base);
            if d.uninit {
                // the bitmap is not written: only the metadata in this group is used
                let (from, to) = (self.group_start(g as u64), self.group_start(g as u64 + 1));
                let mut next = base;
                let start = meta.partition_point(|m| m.0 + m.1 <= from);
                for (s, n, _) in meta[start..].iter().take_while(|m| m.0 < to) {
                    let a = ((s.max(&from) - self.first_block) / self.ratio).max(next);
                    let b = ((s + n).min(to) - self.first_block).div_ceil(self.ratio).min(base + count);
                    if a < b {
                        runs.add(a, b - a, f)?;
                        next = b;
                    }
                }
                continue;
            }
            if d.block_bitmap >= self.blocks {
                return Err(damaged("a block bitmap is not on the volume"));
            }
            let map = read_bytes(&*self.dev, d.block_bitmap * self.bs, self.bs as usize)?;
            runs.bits(&map, base, count, f)?;
        }
        runs.end(f)
    }

    fn clean(&self) -> bool {
        // the journal waits for a replay (RECOVER), no journal and not unmounted (bit 0 of s_state is off), or the file system has errors
        read_bytes(&*self.dev, 1024, 1024).is_ok_and(|s| u32le(&s, 96) & 4 == 0 && u16le(&s, 58) & 3 == 1)
    }
    fn label(&self) -> String {
        let s = read_bytes(&*self.dev, 1024, 1024).unwrap_or_default();
        let name = s.get(120..136).unwrap_or_default();
        clean(String::from_utf8_lossy(name.split(|c| *c == 0).next().unwrap_or_default()).into_owned())
    }

    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        if entry.encrypted {
            return Err(Fail::unsupported("The file is encrypted."));
        }
        if !entry.resident {
            return read_extents(&*self.dev, entry, offset, buf);
        }
        if offset >= entry.size || buf.is_empty() {
            return Ok(0);
        }
        let inode = if entry.mark != 0 { read_bytes(&*self.dev, entry.mark, self.inode_size as usize).ok() } else { self.inode(entry.id, &mut Cache::default()) };
        let inode = inode.ok_or_else(|| damaged("the inode is missing"))?;
        let (mut data, rest) = self.inline(&inode);
        data.extend_from_slice(&rest);
        let n = (entry.size - offset).min(buf.len() as u64) as usize;
        let from = usize::try_from(offset).ok().and_then(|o| data.get(o..)).unwrap_or_default();
        let have = from.len().min(n);
        buf[..have].copy_from_slice(&from[..have]);
        buf[have..n].fill(0);
        Ok(n)
    }
}
