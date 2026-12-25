//! Deleted files of ext. ext3 and ext4 clear the block map of an inode when they delete a file, so the map comes from the older copies of
//! the inode tables in the journal. ext2 keeps the map in the inode. The names come from the free space of the folder blocks, and from their
//! older copies in the journal.
use std::collections::{HashMap, HashSet};

use super::*;

const MAGIC: u32 = 0xC03B_3998;
/// The most blocks of a journal: 4 GiB with blocks of 4096 bytes.
const MOST_JOURNAL: u64 = 1 << 20;
const MOST_NAMES: usize = 4_000_000;
const PIECE: u64 = 1 << 20;
const DEPTH: usize = 64;

fn u32be(b: &[u8], at: usize) -> u32 {
    u32le(b, at).swap_bytes()
}

/// A name that a deleted entry of a folder has: the inode of the folder (0: not known) and the name.
type Name = (u64, String);

fn live(inode: &[u8]) -> bool {
    u16le(inode, 0) != 0 && u16le(inode, 26) != 0 && u32le(inode, 20) == 0
}

/// True when an inode names the blocks of a file with content.
fn has_map(inode: &[u8]) -> bool {
    let size = u64::from(u32le(inode, 4)) | u64::from(u32le(inode, 108)) << 32;
    let flags = u32le(inode, 32);
    let map = &inode[40..100];
    u16le(inode, 0) & 0xF000 == 0x8000
        && size > 0
        && size < 1 << 60
        && if flags & FL_INLINE != 0 {
            true
        } else if flags & FL_EXTENTS != 0 {
            u16le(map, 0) == 0xF30A && u16le(map, 2) > 0
        } else {
            map.iter().any(|b| *b != 0)
        }
}

/// The names of a folder block, also those in the space that a deleted entry left. `all`: also the entries that are in use.
fn old_names(block: &[u8], inodes: u64, all: bool, out: &mut Vec<(u64, String)>) {
    let entry = |at: usize, end: usize| -> Option<(u64, String, usize)> {
        let (inode, len, n) = (u64::from(u32le(block, at)), usize::from(u16le(block, at + 4)), usize::from(u8at(block, at + 6)));
        let need = (8 + n).next_multiple_of(4);
        if n == 0 || n > 255 || len < need || len % 4 != 0 || u8at(block, at + 7) > 7 || at + 8 + n > end {
            return None;
        }
        let name = &block[at + 8..at + 8 + n];
        let good = inode > 0 && inode <= inodes && !name.iter().any(|c| matches!(c, 0 | b'/')) && name != b"." && name != b"..";
        Some((if good { inode } else { 0 }, String::from_utf8_lossy(name).into_owned(), need))
    };
    let mut at = 0;
    while at + 8 <= block.len() {
        let len = usize::from(u16le(block, at + 4));
        if len < 8 || len % 4 != 0 || at + len > block.len() {
            return;
        }
        let end = at + len;
        let mut from = at;
        if u32le(block, at) != 0 {
            if let Some((n, name, _)) = entry(at, end).filter(|e| all && e.0 != 0) {
                out.push((n, name));
            }
            from = at + (8 + usize::from(u8at(block, at + 6))).next_multiple_of(4);
        }
        while from + 12 <= end {
            match entry(from, end) {
                Some((n, name, need)) => {
                    if n != 0 {
                        out.push((n, name));
                    }
                    from += need;
                }
                None => from += 4,
            }
        }
        at = end;
    }
}

impl Ext {
    /// Reads the journal from its start to its end, not only the part that a replay needs: old transactions stay there until new ones
    /// take their place.
    fn journal(&self, tick: &mut Tick) -> Result<HashMap<u64, Vec<u64>>, Fail> {
        let mut found: HashMap<u64, Vec<u64>> = HashMap::new();
        if self.compat & HAS_JOURNAL == 0 {
            return Ok(found);
        }
        let Some(inode) = self.inode(JOURNAL, &mut Cache::default()) else { return Ok(found) };
        let e = self.entry_of(JOURNAL, String::new(), &inode, &mut Bits::new(self.blocks));
        let bs = self.bs;
        let Ok(head) = read_stream(&*self.dev, &e.extents, 0, bs as usize) else { return Ok(found) };
        if u32be(&head, 0) != MAGIC || !matches!(u32be(&head, 4), 3 | 4) || u64::from(u32be(&head, 12)) != bs {
            return Ok(found);
        }
        let features = if u32be(&head, 4) == 4 { u32be(&head, 40) } else { 0 };
        let have: u64 = e.extents.iter().take_while(|x| x.offset.is_some()).map(|x| x.length / bs).sum();
        let end = u64::from(u32be(&head, 16)).min(have).min(MOST_JOURNAL);
        let first = u64::from(u32be(&head, 20)).max(1);
        let tag = match (features & 0x10 != 0, features & 8 != 0, features & 2 != 0) {
            (true, ..) => 16,
            (_, v2, wide) => 8 + if v2 { 2 } else { 0 } + if wide { 4 } else { 0 },
        };
        // block of the journal -> (transaction, block of the file system). The newest transaction that names a block of the journal wrote it.
        let mut owner: HashMap<u64, (u32, u64)> = HashMap::new();
        let mut heads: HashSet<u64> = HashSet::new();
        let mut at = first;
        while at < end {
            tick(at, end)?;
            let count = (end - at).min((PIECE / bs).max(1));
            let Ok(data) = read_stream(&*self.dev, &e.extents, at * bs, (count * bs) as usize) else {
                at += count;
                continue;
            };
            for (i, b) in data.chunks_exact(bs as usize).enumerate() {
                if u32be(b, 0) != MAGIC {
                    continue;
                }
                let place = at + i as u64;
                heads.insert(place);
                if u32be(b, 4) != 1 {
                    continue;
                }
                let sequence = u32be(b, 8);
                let limit = b.len() - if features & 0x18 != 0 { 4 } else { 0 };
                let (mut t, mut data_at) = (12, place + 1);
                while t + tag <= limit {
                    let (flags, high) = if tag == 16 {
                        (u32be(b, t + 4), u32be(b, t + 8))
                    } else {
                        (u32::from(u16le(b, t + 6).swap_bytes()), if features & 2 != 0 { u32be(b, t + 8) } else { 0 })
                    };
                    let block = u64::from(u32be(b, t)) | u64::from(high) << 32;
                    // the journal is a ring
                    if data_at >= end {
                        data_at = first;
                    }
                    let slot = owner.entry(data_at).or_insert((sequence, block));
                    if sequence.wrapping_sub(slot.0) as i32 > 0 {
                        *slot = (sequence, block);
                    }
                    data_at += 1;
                    t += tag + if flags & 2 == 0 { 16 } else { 0 };
                    if flags & 8 != 0 {
                        break;
                    }
                }
            }
            at += count;
        }
        let mut list: Vec<(u64, u32, u64)> = owner.into_iter().filter(|(at, o)| !heads.contains(at) && o.1 < self.blocks).map(|(at, o)| (o.1, o.0, at)).collect();
        // sequence numbers can wrap: the distance to the newest one gives the order
        let newest = list.iter().map(|l| l.1).reduce(|a, b| if b.wrapping_sub(a) as i32 > 0 { b } else { a }).unwrap_or(0);
        list.sort_unstable_by_key(|l| (l.0, newest.wrapping_sub(l.1), l.2));
        for (block, _, at) in list {
            let x = e.extents.partition_point(|x| x.file_offset + x.length <= at * bs);
            if let Some((o, x)) = e.extents.get(x).and_then(|x| x.offset.map(|o| (o, x))) {
                found.entry(block).or_default().push(o + (at * bs - x.file_offset));
            }
        }
        Ok(found)
    }

    fn block_at(&self, at: u64) -> Option<Vec<u8>> {
        read_bytes(&*self.dev, at, self.bs as usize).ok()
    }

    pub(super) fn lost_entry(&self, n: u64, mark: u64) -> Option<Entry> {
        let inode = if mark == 0 { self.inode(n, &mut Cache::default())? } else { read_bytes(&*self.dev, mark, self.inode_size as usize).ok()? };
        if !has_map(&inode) && !(mark == 0 && live(&inode) && u16le(&inode, 0) & 0xF000 == 0x8000) {
            return None;
        }
        let mut e = self.entry_of(n, String::new(), &inode, &mut Bits::new(self.blocks));
        if e.broken && self.old.get().is_none() {
            let old = self.journal(&mut |_, _| Ok(())).unwrap_or_default();
            let _ = self.old.set(old);
            e = self.entry_of(n, String::new(), &inode, &mut Bits::new(self.blocks));
        }
        (e.mark, e.deleted) = (mark, mark != 0 || !live(&inode));
        Some(e)
    }

    pub(super) fn lost_files(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        if self.old.get().is_none() {
            let _ = self.old.set(self.journal(tick)?);
        }
        let empty = HashMap::new();
        let old = self.old.get().unwrap_or(&empty);
        let (size, per_block) = (self.inode_size as usize, self.bs / self.inode_size);

        // the inodes: (number, generation) -> the entry
        let mut files: Vec<(u64, Entry)> = Vec::new();
        let mut seen: HashSet<(u64, u32)> = HashSet::new();
        let mut take = |fs: &Ext, n: u64, inode: &[u8], mark: u64| {
            if has_map(inode) && files.len() < MOST_NAMES && seen.insert((n, u32le(inode, 100))) {
                let mut e = fs.entry_of(n, String::new(), inode, &mut Bits::new(fs.blocks));
                (e.mark, e.deleted) = (mark, true);
                files.push((n, e));
            }
        };
        let mut tables: Vec<(u64, u64)> = self.groups.iter().enumerate().map(|(g, d)| (d.table, g as u64)).collect();
        tables.sort_unstable();
        let blocks = self.table_blocks();
        let total = old.len() as u64;
        for (i, (block, places)) in old.iter().enumerate() {
            tick(i as u64, total)?;
            let at = tables.partition_point(|t| t.0 <= *block);
            let Some((start, group)) = at.checked_sub(1).map(|i| tables[i]).filter(|t| block - t.0 < blocks) else { continue };
            let Some(now) = self.block_at(block * self.bs) else { continue };
            let base = group * self.inodes_per_group + (block - start) * per_block + 1;
            for place in places {
                let Some(copy) = self.block_at(*place) else { continue };
                for (i, (then, now)) in copy.chunks_exact(size).zip(now.chunks_exact(size)).enumerate() {
                    let n = base + i as u64;
                    let same = u32le(then, 100) == u32le(now, 100);
                    if n > self.inodes || !live(then) || !has_map(then) || (live(now) && same) {
                        continue;
                    }
                    take(self, n, then, place + (i * size) as u64);
                }
            }
        }
        // without a journal, the inode itself can still have the map
        if self.compat & HAS_JOURNAL == 0 {
            for (g, d) in self.groups.iter().enumerate() {
                let count = self.inodes_per_group.saturating_sub(d.unused) * self.inode_size;
                let mut at = 0;
                while at < count {
                    tick(g as u64, self.groups.len() as u64)?;
                    let len = (count - at).min(PIECE);
                    let place = d.table.saturating_mul(self.bs).saturating_add(at);
                    for (i, inode) in read_bytes(&*self.dev, place, len as usize).unwrap_or_default().chunks_exact(size).enumerate() {
                        let n = g as u64 * self.inodes_per_group + at / self.inode_size + i as u64 + 1;
                        if n <= self.inodes && n > ROOT && !live(inode) && u16le(inode, 0) != 0 {
                            take(self, n, inode, 0);
                        }
                    }
                    at += len;
                }
            }
        }
        if files.is_empty() {
            return Ok(());
        }

        // the names. First the folders that are there, with the inode of each one.
        let wanted: HashSet<u64> = files.iter().map(|f| f.0).collect();
        let mut folders: HashMap<u64, Arc<str>> = HashMap::new();
        let mut blocks: Vec<(u64, u64)> = Vec::new();
        let mut now: HashMap<u64, String> = HashMap::new();
        self.entries(Walk::default(), false, tick, &mut |e| {
            if e.folder {
                for x in &e.extents {
                    let Some(o) = x.offset else { continue };
                    if blocks.len() < MOST_NAMES {
                        blocks.extend((0..x.length / self.bs).take(1 << 16).map(|i| (o / self.bs + i, e.id)));
                    }
                }
                folders.insert(e.id, e.path.into());
            } else if wanted.contains(&e.id) {
                now.insert(e.id, e.path);
            }
            Ok(())
        })?;
        let mut names: HashMap<u64, Vec<Name>> = HashMap::new();
        let mut count = 0;
        let mut found = Vec::new();
        let mut add = |parent: u64, found: &mut Vec<(u64, String)>| {
            for (n, name) in found.drain(..) {
                let list = names.entry(n).or_default();
                if count < MOST_NAMES && list.len() < 16 && !list.iter().any(|l| l.0 == parent && l.1 == name) {
                    count += 1;
                    list.push((parent, name));
                }
            }
        };
        for (i, (block, folder)) in blocks.iter().enumerate() {
            tick(i as u64, blocks.len() as u64)?;
            if let Some(b) = self.block_at(block * self.bs) {
                old_names(&b, self.inodes, false, &mut found);
                add(*folder, &mut found);
            }
        }
        let owner: HashMap<u64, u64> = blocks.into_iter().collect();
        for (i, (block, places)) in old.iter().enumerate() {
            tick(i as u64, total)?;
            for place in places {
                let Some(b) = self.block_at(*place) else { continue };
                // the first block of a folder starts with "." and its own inode
                let own = (u16le(&b, 4) == 12 && b.get(6) == Some(&1) && b.get(8) == Some(&b'.') && b.get(20..22) == Some(b"..")).then(|| u64::from(u32le(&b, 0)));
                if let Some(folder) = own.or_else(|| owner.get(block).copied()) {
                    old_names(&b, self.inodes, true, &mut found);
                    add(folder, &mut found);
                }
            }
        }

        // a path from the names. The names of a deleted folder can be there too.
        let path_of = |n: u64| -> Option<String> {
            let mut tail: Vec<&str> = Vec::new();
            let mut at = n;
            let mut depth = 0;
            loop {
                if depth > 0 {
                    if let Some(p) = folders.get(&at) {
                        let mut path = p.to_string();
                        for t in tail.iter().rev() {
                            path = join(&path, t);
                        }
                        return (path.len() <= PATH_MOST).then_some(path);
                    }
                }
                let next = names.get(&at).and_then(|l| l.first()).filter(|_| depth < DEPTH);
                let Some((parent, name)) = next else {
                    let mut path = String::from("/$Orphan");
                    for t in tail.iter().rev() {
                        path = join(&path, t);
                    }
                    return (!tail.is_empty() && path.len() <= PATH_MOST).then_some(path);
                };
                tail.push(name);
                at = *parent;
                depth += 1;
            }
        };
        for (n, mut e) in files {
            tick(0, 1)?;
            // a new file can have the inode and the name now
            e.path = path_of(n).filter(|p| now.get(&n) != Some(p)).unwrap_or_else(|| format!("/$Orphan/inode {n}"));
            visit(e)?;
        }
        Ok(())
    }
}
