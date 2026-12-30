//! exFAT.
use std::sync::Arc;

use super::*;

const MOST_FAT: u64 = 1 << 30;

pub struct Exfat {
    dev: Arc<dyn Dev>,
    layout: Layout,
    fat: Vec<u8>,
    fat_at: u64,
    fat_bytes: u64,
    fats: u64,
    root: u64,
}

impl Exfat {
    pub fn open(dev: Arc<dyn Dev>) -> Result<Exfat, Fail> {
        let b = read_bytes(&*dev, 0, 512)?;
        let (bps_shift, spc_shift) = (u8at(&b, 108), u8at(&b, 109));
        if &b[3..11] != b"EXFAT   " || !(9..=12).contains(&bps_shift) || u32::from(bps_shift) + u32::from(spc_shift) > 25 {
            return Err(damaged("the boot sector is not exFAT"));
        }
        let bps = 1u64 << bps_shift;
        let cluster = bps << spc_shift;
        let fats = u64::from(u8at(&b, 110));
        let fat_sectors = u64::from(u32le(&b, 84));
        let heap = u64::from(u32le(&b, 88)) * bps;
        let clusters = u64::from(u32le(&b, 92));
        let fat_first = u64::from(u32le(&b, 80)) * bps;
        let need = (clusters + 2) * 4;
        let end = clusters.checked_mul(cluster).and_then(|n| n.checked_add(heap));
        if !(1..=2).contains(&fats) || clusters == 0 || end.is_none_or(|e| e > dev.size()) || need > fat_sectors * bps || need > MOST_FAT {
            return Err(damaged("the sizes of the boot sector are wrong"));
        }
        // the flag ActiveFat selects the second FAT of TexFAT
        let second = u64::from(u16le(&b, 106) & 1);
        let fat_at = fat_first + if fats == 2 { second * fat_sectors * bps } else { 0 };
        let fat = read_bytes(&*dev, fat_at, need as usize)?;
        let root = u64::from(u32le(&b, 96));
        let layout = Layout { cluster_size: cluster, clusters, first: heap };
        Ok(Exfat { dev, layout, fat, fat_at: fat_first, fat_bytes: fat_sectors * bps, fats, root })
    }

    fn valid(&self, c: u64) -> bool {
        c >= 2 && c - 2 < self.layout.clusters
    }
    fn place(&self, c: u64) -> u64 {
        self.layout.first + (c - 2) * self.layout.cluster_size
    }

    /// The extents of a chain in the FAT, at most `most` clusters. A cluster of another chain ends it.
    fn chain(&self, mut c: u64, most: u64, claimed: &mut Bits) -> Vec<Extent> {
        let cs = self.layout.cluster_size;
        let mut list = Vec::new();
        let mut n = 0;
        while n < most && self.valid(c) && claimed.take(c) {
            push(&mut list, n * cs, Some(self.place(c)), cs, false);
            n += 1;
            c = u64::from(u32le(&self.fat, c as usize * 4));
        }
        list
    }
    /// Clusters in one piece.
    fn run(&self, c: u64, size: u64) -> Vec<Extent> {
        if !self.valid(c) || size == 0 {
            return Vec::new();
        }
        let n = size.div_ceil(self.layout.cluster_size).min(self.layout.clusters - (c - 2));
        vec![Extent { file_offset: 0, offset: Some(self.place(c)), length: n * self.layout.cluster_size, unwritten: false }]
    }
    fn free(&self, c: u64) -> bool {
        u32le(&self.fat, c as usize * 4) == 0
    }
    /// The clusters of a deleted folder: they must have the entries of files. Empty: it is not a folder now.
    fn lost_folder(&self, first: u64, size: u64, chained: bool, claimed: &mut Bits) -> Vec<Extent> {
        let cs = self.layout.cluster_size;
        let mut list = Vec::new();
        let most = size.div_ceil(cs).clamp(1, 1024);
        let mut c = first;
        while self.valid(c) && c - first < most && !claimed.has(c) {
            let Ok(head) = read_bytes(&*self.dev, self.place(c), 32) else { break };
            // a file entry or a part of one, in use or deleted
            if !matches!(head[0] & 0x7F, 0x05 | 0x40 | 0x41) || (chained && !self.free(c)) {
                break;
            }
            claimed.take(c);
            push(&mut list, (c - first) * cs, Some(self.place(c)), cs, false);
            c += 1;
        }
        list
    }
    fn extents(&self, c: u64, size: u64, no_chain: bool, claimed: &mut Bits) -> Vec<Extent> {
        if no_chain { self.run(c, size) } else { self.chain(c, size.div_ceil(self.layout.cluster_size), claimed) }
    }

    /// Calls `f` for each 32-byte entry of a folder and its place, until the end mark or until `f` gives false.
    fn entries(&self, extents: &[Extent], f: &mut dyn FnMut(&[u8], u64) -> Result<bool, Fail>) -> Result<(), Fail> {
        for x in extents {
            let Some(start) = x.offset else { continue };
            let mut at = 0;
            while at < x.length {
                let take = (x.length - at).min(64 * 1024);
                let Ok(data) = read_bytes(&*self.dev, start + at, take as usize) else { return Ok(()) };
                let place = start + at;
                at += take;
                for (i, e) in data.as_chunks::<32>().0.iter().enumerate() {
                    if e[0] == 0 || !f(e, place + i as u64 * 32)? {
                        return Ok(());
                    }
                }
            }
        }
        Ok(())
    }

    fn root_extents(&self, claimed: &mut Bits) -> Vec<Extent> {
        self.chain(self.root, self.layout.clusters, claimed)
    }
}

/// One file of a folder: its File entry, its Stream entry and its name entries.
struct Set {
    file: [u8; 32],
    stream: Option<[u8; 32]>,
    name: Vec<u8>,
    left: u8,
    deleted: bool,
    place: u64,
}

impl FileSystem for Exfat {
    fn clean(&self) -> bool {
        // bit 1 of VolumeFlags: VolumeDirty
        read_bytes(&*self.dev, 0, 512).is_ok_and(|b| u16le(&b, 106) & 2 == 0)
    }
    fn label(&self) -> String {
        let mut label = String::new();
        let mut claimed = Bits::new(self.layout.clusters + 2);
        let root = self.root_extents(&mut claimed);
        let _ = self.entries(&root, &mut |e, _| {
            if e[0] == 0x83 {
                label = clean(utf16(&e[2..2 + usize::from(e[1].min(11)) * 2]));
            }
            Ok(label.is_empty())
        });
        label
    }
    fn kind(&self) -> Kind {
        Kind::Exfat
    }
    fn layout(&self) -> Layout {
        self.layout
    }

    fn used(&self, f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        let mut claimed = Bits::new(self.layout.clusters + 2);
        let root = self.root_extents(&mut claimed);
        let mut bitmap = None;
        self.entries(&root, &mut |e, _| {
            // bit 0 of the flags names the second bitmap of TexFAT
            if e[0] == 0x81 && e[1] & 1 == 0 {
                bitmap = Some((u64::from(u32le(e, 20)), u64le(e, 24)));
            }
            Ok(bitmap.is_none())
        })?;
        let (first, size) = bitmap.ok_or_else(|| damaged("the allocation bitmap is missing"))?;
        let need = self.layout.clusters.div_ceil(8);
        if size < need {
            return Err(damaged("the allocation bitmap is too short"));
        }
        let mut claimed = Bits::new(self.layout.clusters + 2);
        let extents = self.chain(first, need.div_ceil(self.layout.cluster_size), &mut claimed);
        let mut runs = Runs::default();
        let mut at = 0;
        while at < need {
            let take = (need - at).min(1 << 20);
            let data = read_stream(&*self.dev, &extents, at, take as usize)?;
            runs.bits(&data, at * 8, self.layout.clusters - at * 8, f)?;
            at += take;
        }
        runs.end(f)
    }

    fn entry(&self, _id: u64, mark: u64) -> Option<Entry> {
        // the stream entry is the next one. A set that goes on in another cluster is rare, and the walk finds it.
        if (mark + 32).checked_sub(self.layout.first)?.is_multiple_of(self.layout.cluster_size) {
            return None;
        }
        let e = read_bytes(&*self.dev, mark, 64).ok()?;
        if e[0] & 0x7F != 0x05 || e[32] & 0x7F != 0x40 || e[4] & 0x10 != 0 {
            return None;
        }
        let (first, size) = (u64::from(u32le(&e, 52)), u64le(&e, 56));
        let deleted = e[0] & 0x80 == 0;
        let extents = if deleted { self.run(first, size) } else { self.extents(first, size, e[33] & 2 != 0, &mut Bits::new(self.layout.clusters + 2)) };
        let have: u64 = extents.iter().map(|x| x.length).sum();
        let modified = dos_time(u16le(&e, 14), u16le(&e, 12));
        Some(Entry { id: first, size, valid: u64le(&e, 40).min(size), extents, deleted, modified, attributes: u32::from(u16le(&e, 4)), mark, broken: have < size, ..Default::default() })
    }

    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        let total = self.layout.clusters;
        let cs = self.layout.cluster_size;
        let mut claimed = Bits::new(total + 2);
        let system = |path: &str, extents: Vec<Extent>| {
            let size = extents.iter().map(|x| x.length).sum();
            Entry { path: path.into(), size, valid: size, extents, system: true, ..Default::default() }
        };
        let one = |offset, length| vec![Extent { file_offset: 0, offset: Some(offset), length, unwritten: false }];
        if what.system {
            visit(system("/$Boot", one(0, self.fat_at.min(24 * 4096))))?;
            for i in 0..self.fats {
                visit(system(&format!("/$FAT{}", i + 1), one(self.fat_at + i * self.fat_bytes, self.fat_bytes)))?;
            }
        }
        let root = self.root_extents(&mut claimed);
        visit(Entry { id: self.root, path: "/".into(), folder: true, extents: root.clone(), ..Default::default() })?;
        let mut queue = vec![("/".to_string(), root, true, false)];
        // the deleted folders come after all others, so they can't claim a cluster of a folder that is there
        let mut late: Vec<(String, u64, u64, bool)> = Vec::new();
        let mut done = 0u64;
        loop {
            let Some((folder, extents, is_root, gone)) = queue.pop() else {
                let Some((folder, first, size, chained)) = late.pop() else { break };
                let extents = self.lost_folder(first, size, chained, &mut claimed);
                queue.push((folder, extents, false, true));
                continue;
            };
            done += extents.iter().map(|x| x.length / cs).sum::<u64>();
            tick(done.min(total), total)?;
            let mut set: Option<Set> = None;
            self.entries(&extents, &mut |e, place| {
                // all that a deleted folder has is deleted
                let kind = if gone { e[0] & 0x7F } else { e[0] };
                if is_root && what.system && (kind == 0x81 || kind == 0x82) {
                    let (first, size) = (u64::from(u32le(e, 20)), u64le(e, 24));
                    let list = self.chain(first, size.div_ceil(cs), &mut claimed);
                    visit(system(if kind == 0x81 { "/$Bitmap" } else { "/$UpCase" }, list))?;
                    return Ok(true);
                }
                if kind & 0x7F == 0x05 {
                    let deleted = kind & 0x80 == 0;
                    set = (!deleted || what.deleted).then(|| Set { file: e.try_into().unwrap_or([0; 32]), stream: None, name: Vec::new(), left: e[1], deleted, place });
                    return Ok(true);
                }
                let Some(s) = set.as_mut() else { return Ok(true) };
                let deleted = kind & 0x80 == 0;
                match kind | 0x80 {
                    0xC0 if s.stream.is_none() && deleted == s.deleted => s.stream = e.try_into().ok(),
                    0xC1 if s.stream.is_some() && deleted == s.deleted && s.name.len() < 17 * 30 => s.name.extend_from_slice(&e[2..32]),
                    // a benign secondary entry (for example of a vendor): a reader that does not know it ignores it
                    0xE0..=0xFF if s.stream.is_some() && deleted == s.deleted => {}
                    _ => {
                        set = None;
                        return Ok(true);
                    }
                }
                s.left = s.left.saturating_sub(1);
                if s.left > 0 {
                    return Ok(true);
                }
                let Some(s) = set.take() else { return Ok(true) };
                let Some(stream) = s.stream else { return Ok(true) };
                let length = usize::from(stream[3]);
                if length == 0 || s.name.len() < length * 2 {
                    return Ok(true);
                }
                let name = clean(utf16(&s.name[..length * 2]));
                let path = join(&folder, &name);
                if name == "." || name == ".." || path.len() > PATH_MOST {
                    return Ok(true);
                }
                let is_folder = u16le(&s.file, 4) & 0x10 != 0;
                let first = u64::from(u32le(&stream, 20));
                let size = u64le(&stream, 24);
                let no_chain = stream[1] & 2 != 0;
                let extents = if s.deleted {
                    self.run(first, size)
                } else {
                    self.extents(first, size, no_chain, &mut claimed)
                };
                if is_folder && !s.deleted {
                    // a folder in one piece can claim the clusters of another one: take each cluster one time
                    let mut list = extents.clone();
                    if no_chain {
                        list.clear();
                        let mut at = 0;
                        while at < size.min(total.saturating_mul(cs)) && self.valid(first + at / cs) && claimed.take(first + at / cs) {
                            push(&mut list, at, Some(self.place(first + at / cs)), cs, false);
                            at += cs;
                        }
                    }
                    queue.push((path.clone(), list, false, false));
                } else if is_folder && late.len() < 1 << 20 {
                    late.push((path.clone(), first, size, !no_chain));
                }
                let have: u64 = extents.iter().map(|x| x.length).sum();
                let time = |at: usize| dos_time(u16le(&s.file, at + 2), u16le(&s.file, at));
                let size = if is_folder { 0 } else { size };
                visit(Entry {
                    id: first,
                    path,
                    size,
                    valid: u64le(&stream, 8).min(size),
                    extents,
                    created: time(8),
                    modified: time(12),
                    accessed: time(16),
                    folder: is_folder,
                    deleted: s.deleted,
                    attributes: u32::from(u16le(&s.file, 4)),
                    mark: s.place,
                    broken: have < size,
                    ..Default::default()
                })?;
                Ok(true)
            })?;
        }
        Ok(())
    }

    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        read_extents(&*self.dev, entry, offset, buf)
    }
}
