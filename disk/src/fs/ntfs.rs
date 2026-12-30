//! NTFS. `walk` reads the MFT one time, in large pieces, and then makes the paths.
use std::collections::HashMap;
use std::sync::Arc;

use super::*;

const PIECE: u64 = 1 << 20;
const MOST_RECORDS: u64 = 1 << 26;
const MOST_VCN: u64 = 1 << 50;
const MOST_DEPTH: usize = 256;
const MOST_OLD: usize = 1 << 20;
const ROOT: u32 = 5;
/// Records below this number belong to the file system.
const RESERVED: u32 = 24;

pub struct Ntfs {
    dev: Arc<dyn Dev>,
    layout: Layout,
    record: usize,
    /// The place of the MFT.
    mft: Vec<Extent>,
    records: u64,
    /// Not 0: the MFT is an older one, and the records below this number are from the newer one.
    old_from: u64,
}

/// A mark in the `id` of an entry: its record is in an older MFT, which starts at the same place and is longer.
const OLD: u64 = 1 << 62;
/// The records without a sign of an older MFT that end the search.
const MISSES: u64 = 1024;

#[derive(Clone, Copy)]
struct Run {
    /// -1: a hole.
    lcn: i64,
    len: u64,
}

/// One part of an attribute. A long attribute has more than one, in more than one record.
struct Part {
    kind: u32,
    name: Box<str>,
    vcn: u64,
    runs: Vec<Run>,
    size: u64,
    valid: u64,
    flags: u16,
    unit: u8,
    resident: bool,
}

#[derive(Default)]
struct Node {
    seen: bool,
    used: bool,
    folder: bool,
    seq: u16,
    parent: u64,
    space: u8,
    name: Box<str>,
    /// The other names of the file (hard links): (parent, name).
    more: Vec<(u64, Box<str>)>,
    times: [u64; 3],
    parts: Vec<Part>,
    attributes: u32,
    link: bool,
}

fn time(t: u64) -> Option<i64> {
    (t != 0).then(|| (t / 10_000_000) as i64 - 11_644_473_600)
}

/// Puts back the last two bytes of each 512 bytes of a record. False: the record is torn or is not a record.
fn fixup(r: &mut [u8]) -> bool {
    let (at, count) = (usize::from(u16le(r, 4)), usize::from(u16le(r, 6)));
    if &r[..4] != b"FILE" || count != r.len() / 512 + 1 || at + count * 2 > 510 {
        return false;
    }
    for i in 1..count {
        let end = i * 512 - 2;
        if r[end..end + 2] != r[at..at + 2] {
            return false;
        }
        r.copy_within(at + i * 2..at + i * 2 + 2, end);
    }
    true
}

/// The attributes of a record: (type, the bytes of the attribute).
fn attributes(r: &[u8]) -> impl Iterator<Item = (u32, &[u8])> {
    let mut at = usize::from(u16le(r, 20));
    std::iter::from_fn(move || {
        let kind = u32le(r, at);
        let len = u32le(r, at + 4) as usize;
        if kind == u32::MAX || kind == 0 || len < 24 || !len.is_multiple_of(8) {
            return None;
        }
        let a = r.get(at..at.checked_add(len)?)?;
        at += len;
        Some((kind, a))
    })
}

fn resident(a: &[u8]) -> Option<&[u8]> {
    if a[8] != 0 {
        return None;
    }
    let (len, at) = (u32le(a, 16) as usize, usize::from(u16le(a, 20)));
    a.get(at..at.checked_add(len)?)
}

fn attribute_name(a: &[u8]) -> Box<str> {
    let (len, at) = (usize::from(a[9]) * 2, usize::from(u16le(a, 10)));
    a.get(at..at + len).map_or_else(Box::default, |b| clean(utf16(b)).into_boxed_str())
}

/// The data runs of a non-resident attribute. None: a run is wrong.
fn runs(b: &[u8], clusters: u64) -> Option<Vec<Run>> {
    let mut list = Vec::new();
    let (mut at, mut lcn, mut total) = (0usize, 0i64, 0u64);
    loop {
        let head = *b.get(at)?;
        if head == 0 {
            return Some(list);
        }
        let (ln, on) = (usize::from(head & 15), usize::from(head >> 4));
        at += 1;
        if ln == 0 || ln > 8 || on > 8 {
            return None;
        }
        let len = b.get(at..at + ln)?.iter().rev().fold(0u64, |v, c| v << 8 | u64::from(*c));
        at += ln;
        total = total.checked_add(len)?;
        if len == 0 || total > MOST_VCN {
            return None;
        }
        if on == 0 {
            list.push(Run { lcn: -1, len });
            continue;
        }
        let o = b.get(at..at + on)?;
        at += on;
        let raw = o.iter().rev().fold(0u64, |v, c| v << 8 | u64::from(*c));
        let shift = 64 - on as u32 * 8;
        lcn = lcn.checked_add((raw << shift) as i64 >> shift)?;
        if lcn < 0 || (lcn as u64).checked_add(len).is_none_or(|e| e > clusters) {
            return None;
        }
        list.push(Run { lcn, len });
    }
}

/// A part of a $DATA or $INDEX_ALLOCATION attribute.
fn part(kind: u32, a: &[u8], clusters: u64) -> Option<Part> {
    let name = attribute_name(a);
    let flags = u16le(a, 12);
    if a[8] == 0 {
        let n = resident(a)?.len() as u64;
        return Some(Part { kind, name, vcn: 0, runs: Vec::new(), size: n, valid: n, flags, unit: 0, resident: true });
    }
    if a.len() < 64 {
        return None;
    }
    let list = runs(a.get(usize::from(u16le(a, 32))..)?, clusters)?;
    let vcn = u64le(a, 16);
    if vcn > MOST_VCN {
        return None;
    }
    let unit = u16le(a, 34).min(16) as u8;
    Some(Part { kind, name, vcn, runs: list, size: u64le(a, 48), valid: u64le(a, 56), flags, unit, resident: false })
}

/// Puts the data of one record into the node of its file.
fn take(node: &mut Node, r: &[u8], clusters: u64) {
    for (kind, a) in attributes(r) {
        match kind {
            0x10 => {
                if let Some(v) = resident(a).filter(|v| v.len() >= 32) {
                    node.times = [u64le(v, 0), u64le(v, 8), u64le(v, 24)];
                    node.attributes = u32le(v, 32);
                }
            }
            // a symbolic link, a junction or a link of the Linux subsystem
            0xC0 => node.link = resident(a).is_some_and(|v| matches!(u32le(v, 0), 0xA000_000C | 0xA000_0003 | 0xA000_001D)),
            0x30 => {
                let Some(v) = resident(a).filter(|v| v.len() >= 66) else { continue };
                let (len, space) = (usize::from(v[64]) * 2, v[65]);
                // Win32 names first, then POSIX names, then DOS names
                let rank = |s: u8| match s {
                    1 | 3 => 3,
                    0 => 2,
                    2 => 1,
                    _ => 0,
                };
                if let Some(name) = v.get(66..66 + len).filter(|_| len > 0) {
                    // a DOS name is only the short form of another one
                    if !node.name.is_empty() && space != 2 && node.space != 2 && node.more.len() < 1024 {
                        let other = if rank(space) > rank(node.space) { (node.parent, node.name.clone()) } else { (u64le(v, 0), clean(utf16(name)).into_boxed_str()) };
                        node.more.push(other);
                    }
                    if node.name.is_empty() || rank(space) > rank(node.space) {
                        node.name = clean(utf16(name)).into_boxed_str();
                        node.space = space;
                        node.parent = u64le(v, 0);
                        if node.times == [0; 3] {
                            node.times = [u64le(v, 8), u64le(v, 16), u64le(v, 32)];
                        }
                    }
                }
            }
            0x80 | 0xA0
                if node.parts.len() < 100_000 => {
                    node.parts.extend(part(kind, a, clusters));
                }
            _ => {}
        }
    }
}

impl Ntfs {
    pub fn open(dev: Arc<dyn Dev>) -> Result<Ntfs, Fail> {
        let b = read_bytes(&*dev, 0, 512)?;
        let bps = u64::from(u16le(&b, 11));
        let spc = match u8at(&b, 13) {
            n @ 0..=0x80 => u64::from(n),
            n => 1u64 << (256 - u32::from(n)).min(40),
        };
        let cluster = bps.saturating_mul(spc);
        let total = u64le(&b, 0x28);
        if &b[3..11] != b"NTFS    " || !matches!(bps, 256 | 512 | 1024 | 2048 | 4096) || !spc.is_power_of_two() || cluster > 2 << 20 {
            return Err(damaged("the boot sector is not NTFS"));
        }
        let clusters = total / spc;
        if clusters == 0 || clusters.checked_mul(cluster).is_none_or(|n| n > dev.size()) {
            return Err(damaged("the volume is larger than the partition"));
        }
        let record = match u8at(&b, 0x40) as i8 {
            n @ 1.. => cluster.saturating_mul(n as u64),
            n => 1u64 << u32::from(n.unsigned_abs()).min(40),
        };
        if !matches!(record, 512 | 1024 | 2048 | 4096 | 8192 | 16384 | 32768 | 65536) {
            return Err(damaged("the size of a file record is wrong"));
        }
        let lcn = u64le(&b, 0x30);
        if lcn >= clusters {
            return Err(damaged("the MFT is not on the volume"));
        }
        let layout = Layout { cluster_size: cluster, clusters, first: 0 };
        let start = Extent { file_offset: 0, offset: Some(lcn * cluster), length: record.max(cluster), unwritten: false };
        let mut fs = Ntfs { dev, layout, record: record as usize, mft: vec![start], records: 1, old_from: 0 };
        fs.find_mft()?;
        Ok(fs)
    }

    /// Finds the place of the whole MFT from its record 0, and from its extension records.
    fn find_mft(&mut self) -> Result<(), Fail> {
        let r = self.record_at(0)?;
        let mut node = Node::default();
        take(&mut node, &r, self.layout.clusters);
        let listed = self.listed(&r)?;
        self.set_mft(&mut node)?;
        for n in listed {
            // each extension record is in a part of the MFT that the records before it describe
            if let Ok(x) = self.record_at(n) {
                take(&mut node, &x, self.layout.clusters);
                self.set_mft(&mut node)?;
            }
        }
        Ok(())
    }

    fn set_mft(&mut self, node: &mut Node) -> Result<(), Fail> {
        let s = self.stream(&mut node.parts, 0x80, "").ok_or_else(|| damaged("the MFT has no data"))?;
        let mut covered = 0;
        for x in &s.extents {
            if x.offset.is_none() || x.file_offset != covered {
                break;
            }
            covered += x.length;
        }
        let records = s.size.min(covered) / self.record as u64;
        if records == 0 || records > MOST_RECORDS || covered > self.dev.size() {
            return Err(damaged("the size of the MFT is wrong"));
        }
        self.mft = s.extents;
        self.records = records;
        Ok(())
    }

    /// The other records that the attribute list of a record names for $DATA.
    fn listed(&self, r: &[u8]) -> Result<Vec<u64>, Fail> {
        let Some((_, a)) = attributes(r).find(|(k, _)| *k == 0x20) else { return Ok(Vec::new()) };
        let value = match resident(a) {
            Some(v) => v.to_vec(),
            None => {
                let p = part(0x20, a, self.layout.clusters).ok_or_else(|| damaged("the attribute list is wrong"))?;
                let size = p.size;
                let extents = self.extents(&p.runs, 0);
                if size > 256 * 1024 {
                    return Err(damaged("the attribute list is too long"));
                }
                read_stream(&*self.dev, &extents, 0, size as usize)?
            }
        };
        let mut list = Vec::new();
        let mut at = 0;
        while at + 26 <= value.len() {
            let len = usize::from(u16le(&value, at + 4));
            let n = u64le(&value, at + 16) & 0xFFFF_FFFF_FFFF;
            if u32le(&value, at) == 0x80 && n != 0 && !list.contains(&n) && list.len() < 4096 {
                list.push(n);
            }
            if len < 26 {
                break;
            }
            at += len;
        }
        Ok(list)
    }

    fn extents(&self, runs: &[Run], vcn: u64) -> Vec<Extent> {
        let cs = self.layout.cluster_size;
        let mut list = Vec::new();
        let mut at = vcn;
        for r in runs {
            let (Some(from), Some(len)) = (at.checked_mul(cs), r.len.checked_mul(cs)) else { break };
            push(&mut list, from, (r.lcn >= 0).then(|| r.lcn as u64 * cs), len, false);
            at = at.saturating_add(r.len);
        }
        list
    }

    /// Joins the parts of one attribute into an entry without a path.
    fn stream(&self, parts: &mut [Part], kind: u32, name: &str) -> Option<Entry> {
        parts.sort_by_key(|p| p.vcn);
        let cs = self.layout.cluster_size;
        let mut e = Entry::default();
        let (mut next, mut found, mut sparse) = (0u64, false, false);
        for p in parts.iter().filter(|p| p.kind == kind && &*p.name == name) {
            if p.vcn == 0 && !found {
                e.size = p.size;
                e.valid = p.valid.min(p.size);
                e.resident = p.resident;
                e.compressed = p.flags & 0xFF != 0;
                sparse = p.flags & 0x80FF != 0;
                e.encrypted = p.flags & 0x4000 != 0;
                if e.compressed && p.unit > 0 && p.unit <= 8 && cs << p.unit <= 4 << 20 {
                    e.unit = (cs << p.unit) as u32;
                }
                found = true;
            }
            if !found || p.vcn < next {
                continue;
            }
            if p.vcn > next {
                push(&mut e.extents, next.saturating_mul(cs), None, (p.vcn - next).saturating_mul(cs), false);
                next = p.vcn;
            }
            for r in &p.runs {
                let (Some(from), Some(len)) = (next.checked_mul(cs), r.len.checked_mul(cs)) else { break };
                push(&mut e.extents, from, (r.lcn >= 0).then(|| r.lcn as u64 * cs), len, false);
                next = next.saturating_add(r.len);
            }
        }
        // a file has a cluster for each of its bytes. Only a sparse or a compressed file has holes.
        let have = e.extents.last().map_or(0, |x| x.file_offset.saturating_add(x.length));
        e.broken = found && !e.resident && (have < e.size || (!sparse && holes(&e)));
        found.then_some(e)
    }

    /// One record of the MFT, with its fixups done.
    fn record_at(&self, n: u64) -> Result<Vec<u8>, Fail> {
        let wrong = || damaged("a record number is wrong");
        let at = (n & !OLD).checked_mul(self.record as u64).ok_or_else(wrong)?;
        let mut r = if n & OLD != 0 {
            let start = self.mft.first().and_then(|x| x.offset).ok_or_else(wrong)?;
            read_bytes(&*self.dev, start.checked_add(at).ok_or_else(wrong)?, self.record)?
        } else {
            read_stream(&*self.dev, &self.mft, at, self.record)?
        };
        if !fixup(&mut r) {
            return Err(damaged("a file record is wrong"));
        }
        Ok(r)
    }

    /// The older MFT. A quick format writes a short MFT over the start of the old one, so the rest of the old one is still there.
    fn older(&self, tick: &mut Tick) -> Result<Option<Ntfs>, Fail> {
        let size = self.record as u64;
        let Some(first) = self.mft.first().copied() else { return Ok(None) };
        let Some(start) = first.offset else { return Ok(None) };
        let from = first.length / size;
        let limit = ((self.layout.end().min(self.dev.size()) - start) / size).min(MOST_RECORDS);
        let (mut n, mut end) = (from, from);
        while n < limit && n - end < MISSES {
            tick(0, 1)?;
            let count = (limit - n).min((PIECE / size).max(1)).min(MISSES);
            let data = read_bytes(&*self.dev, start + n * size, (count * size) as usize).unwrap_or_default();
            for (i, r) in data.chunks_exact(self.record).enumerate() {
                // a record of NTFS 3.1 has its own number
                if r.starts_with(b"FILE") && u64::from(u32le(r, 44)) == n + i as u64 {
                    end = n + i as u64 + 1;
                }
            }
            n += count;
        }
        if end == from {
            return Ok(None);
        }
        let mft = vec![Extent { file_offset: 0, offset: Some(start), length: end * size, unwritten: false }];
        Ok(Some(Ntfs { dev: self.dev.clone(), layout: self.layout, record: self.record, mft, records: end, old_from: from }))
    }

    /// Reads all records into nodes, one node for each file.
    fn load(&self, tick: &mut Tick) -> Result<Vec<Option<Box<Node>>>, Fail> {
        let size = self.record as u64;
        let each = (PIECE / size).max(1);
        let mut nodes: Vec<Option<Box<Node>>> = Vec::new();
        let mut old: Vec<(u64, Vec<Part>)> = Vec::new();
        nodes.resize_with(self.records as usize, || None);
        let mut n = 0;
        while n < self.records {
            tick(n, self.records)?;
            let count = each.min(self.records - n);
            let mut data = match read_stream(&*self.dev, &self.mft, n * size, (count * size) as usize) {
                Ok(d) => d,
                // a bad sector: read the records of this piece one at a time
                Err(_) => {
                    let mut d = vec![0; (count * size) as usize];
                    for (i, r) in d.chunks_exact_mut(self.record).enumerate() {
                        if let Ok(one) = read_stream(&*self.dev, &self.mft, (n + i as u64) * size, self.record) {
                            r.copy_from_slice(&one);
                        }
                    }
                    d
                }
            };
            for (i, r) in data.chunks_exact_mut(self.record).enumerate() {
                if !fixup(r) {
                    continue;
                }
                let number = n + i as u64;
                let flags = u16le(r, 22);
                let base = u64le(r, 32) & 0xFFFF_FFFF_FFFF;
                // an extension record that is not in use is old data. It can belong to a deleted file.
                if base != 0 && flags & 1 == 0 {
                    if old.len() < MOST_OLD {
                        let mut n = Box::<Node>::default();
                        take(&mut n, r, self.layout.clusters);
                        old.push((u64le(r, 32), n.parts));
                    }
                    continue;
                }
                let target = if base == 0 { number } else { base };
                let Some(slot) = nodes.get_mut(target as usize) else { continue };
                let node = slot.get_or_insert_with(Box::default);
                if base == 0 {
                    node.seen = true;
                    node.used = flags & 1 != 0;
                    node.folder = flags & 2 != 0;
                    node.seq = u16le(r, 16);
                }
                take(node, r, self.layout.clusters);
            }
            n += count;
        }
        for (base, parts) in old {
            let node = nodes.get_mut((base & 0xFFFF_FFFF_FFFF) as usize).and_then(Option::as_mut);
            // Windows adds 1 to the sequence number of a record when it deletes the file
            if let Some(node) = node.filter(|n| n.seen && !n.used && n.seq == ((base >> 48) as u16).wrapping_add(1)) {
                node.parts.extend(parts);
            }
        }
        Ok(nodes)
    }

    /// The path of the folder `number`. `seq` is the sequence number that the child names.
    fn folder_path(nodes: &[Option<Box<Node>>], cache: &mut HashMap<u32, Arc<str>>, parent: u64, deleted: bool) -> Option<Arc<str>> {
        let mut chain: Vec<u32> = Vec::new();
        let mut at = parent;
        // a deleted file keeps the folders that are known, below the place for lost files
        let lost = |chain: &[u32]| (deleted && !chain.is_empty()).then(|| Arc::from("/$Orphan"));
        let base: Arc<str> = loop {
            let n = (at & 0xFFFF_FFFF_FFFF) as usize;
            let seq = (at >> 48) as u16;
            let Some(node) = nodes.get(n).and_then(Option::as_deref) else { break lost(&chain)? };
            // a deleted folder has a higher sequence number than its old children name
            let fits = seq == 0 || node.seq == seq || (deleted && !node.used && node.seq == seq.wrapping_add(1));
            if !node.seen || !node.folder || !fits || (!node.used && !deleted) {
                break lost(&chain)?;
            }
            if n == ROOT as usize {
                break "/".into();
            }
            if let Some(p) = cache.get(&(n as u32)) {
                break p.clone();
            }
            if node.name.is_empty() || chain.len() >= MOST_DEPTH || chain.contains(&(n as u32)) {
                break lost(&chain)?;
            }
            chain.push(n as u32);
            at = node.parent;
        };
        let mut path = base;
        for n in chain.into_iter().rev() {
            let name = &nodes[n as usize].as_deref()?.name;
            let p = join(&path, name);
            if p.len() > PATH_MOST {
                return None;
            }
            path = p.into();
            cache.insert(n, path.clone());
        }
        Some(path)
    }
}

/// LZNT1: the compressed bytes of one compression unit into `out`, which starts as zeros.
pub fn decompress(mut src: &[u8], out: &mut [u8]) {
    for chunk in out.chunks_mut(4096) {
        let head = u16le(src, 0);
        if head == 0 {
            return;
        }
        let len = usize::from(head & 0xFFF) + 1;
        let Some(data) = src.get(2..2 + len) else { return };
        src = &src[2 + len..];
        if head & 0x8000 == 0 {
            let n = data.len().min(chunk.len());
            chunk[..n].copy_from_slice(&data[..n]);
            continue;
        }
        let (mut at, mut to) = (0, 0);
        while at < data.len() {
            let flags = data[at];
            at += 1;
            for bit in 0..8 {
                if at >= data.len() {
                    break;
                }
                if flags >> bit & 1 == 0 {
                    let Some(c) = chunk.get_mut(to) else { return };
                    *c = data[at];
                    at += 1;
                    to += 1;
                    continue;
                }
                if at + 2 > data.len() || to == 0 {
                    return;
                }
                let t = usize::from(u16le(data, at));
                at += 2;
                let (mut i, mut shift) = (to - 1, 0);
                while i >= 0x10 {
                    i >>= 1;
                    shift += 1;
                }
                let length = (t & (0xFFF >> shift)) + 3;
                let back = (t >> (12 - shift)) + 1;
                if back > to || to + length > chunk.len() {
                    return;
                }
                for _ in 0..length {
                    chunk[to] = chunk[to - back];
                    to += 1;
                }
            }
        }
    }
}

impl Ntfs {
    /// The newer one of the two restart pages of $LogFile says that the log was closed, or the log was never in use.
    fn log_closed(&self) -> Result<bool, Fail> {
        let r = self.record_at(2)?;
        let mut node = Node::default();
        take(&mut node, &r, self.layout.clusters);
        let log = self.stream(&mut node.parts, 0x80, "").filter(|s| !s.resident && s.size >= 8192).ok_or_else(|| damaged("the log is wrong"))?;
        let pages = read_stream(&*self.dev, &log.extents, 0, 8192)?;
        let mut newest: Option<(u64, bool)> = None;
        for page in pages.chunks(4096).filter(|p| p.starts_with(b"RSTR")) {
            let Some(area) = page.get(usize::from(u16le(page, 0x18))..).filter(|a| a.len() >= 16) else { return Ok(false) };
            // no client uses the log, or the flag "volume is clean"
            let closed = u16le(area, 12) == 0xFFFF || u16le(area, 14) & 2 != 0;
            if newest.is_none_or(|n| u64le(area, 0) > n.0) {
                newest = Some((u64le(area, 0), closed));
            }
        }
        Ok(newest.map_or_else(|| pages.iter().all(|b| *b == 0xFF), |n| n.1))
    }

    /// The value of a resident attribute of the record `n`.
    fn value_of(&self, n: u64, kind: u32) -> Option<Vec<u8>> {
        let r = self.record_at(n).ok()?;
        let v = attributes(&r).find(|(k, _)| *k == kind).and_then(|(_, a)| resident(a)).map(<[u8]>::to_vec);
        v
    }

    fn entries(&self, what: Walk, all_names: bool, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        let mut nodes = self.load(tick)?;
        let mut cache = HashMap::new();
        let orphan: Arc<str> = "/$Orphan".into();
        for number in 0..nodes.len() {
            if number % 4096 == 0 {
                tick(self.records, self.records)?;
            }
            if (number as u64) < self.old_from {
                continue;
            }
            let Some(node) = nodes[number].as_deref_mut() else { continue };
            if !node.seen || (!node.used && !what.deleted) || (node.name.is_empty() && node.parts.is_empty()) {
                continue;
            }
            // the parts move out, so the node table stays free for the path and the memory shrinks
            let mut parts = std::mem::take(&mut node.parts);
            let (folder, used, parent, times) = (node.folder, node.used && self.old_from == 0, node.parent, node.times);
            let (attributes, link, seq) = (node.attributes, node.link, node.seq);
            let more = if all_names { std::mem::take(&mut node.more) } else { Vec::new() };
            let name = node.name.clone();
            let mut system = number < RESERVED as usize && number != ROOT as usize;
            let path = if number == ROOT as usize {
                "/".to_string()
            } else {
                let up = Self::folder_path(&nodes, &mut cache, parent, !used).unwrap_or_else(|| orphan.clone());
                let p = join(&up, if name.is_empty() { "?" } else { &name });
                system |= up.starts_with("/$Extend");
                p
            };
            if system && !what.system {
                continue;
            }
            let base = Entry {
                id: number as u64 | if self.old_from > 0 { OLD } else { 0 },
                seq,
                created: time(times[0]),
                modified: time(times[1]),
                accessed: time(times[2]),
                folder,
                deleted: !used,
                system,
                attributes,
                link,
                mark: u64::from(seq),
                ..Default::default()
            };
            // the streams of the file
            let mut names: Vec<Box<str>> = parts.iter().filter(|p| p.kind == 0x80 && !p.name.is_empty()).map(|p| p.name.clone()).collect();
            names.sort();
            names.dedup();
            let data = if folder { self.stream(&mut parts, 0xA0, "$I30") } else { self.stream(&mut parts, 0x80, "") };
            let mut main = base.clone();
            main.path = path.clone();
            if let Some(s) = data {
                main.extents = s.extents;
                if !folder {
                    (main.size, main.valid, main.unit) = (s.size, s.valid, s.unit);
                    (main.resident, main.compressed, main.encrypted) = (s.resident, s.compressed, s.encrypted);
                    main.broken = s.broken;
                }
            }
            // Windows can keep a file compressed in a named stream (WOF). The main stream is then a hole, not the content.
            if names.iter().any(|n| &**n == "WofCompressedData") {
                (main.compressed, main.unit) = (true, 0);
            }
            for (parent, name) in more.iter().filter(|_| !system) {
                let Some(up) = Self::folder_path(&nodes, &mut cache, *parent, !used) else { continue };
                let other = join(&up, name);
                if !up.starts_with("/$Extend") && other != main.path {
                    visit(Entry { path: other, ..main.clone() })?;
                }
            }
            visit(main)?;
            for n in names.iter().take(1000) {
                let Some(mut s) = self.stream(&mut parts, 0x80, n) else { continue };
                s.path = format!("{path}:{n}");
                (s.id, s.created, s.modified, s.accessed) = (base.id, base.created, base.modified, base.accessed);
                (s.deleted, s.system) = (base.deleted, base.system);
                visit(s)?;
            }
        }
        Ok(())
    }
}

fn holes(e: &Entry) -> bool {
    e.extents.iter().any(|x| x.offset.is_none())
}

impl FileSystem for Ntfs {
    fn entry(&self, id: u64, mark: u64) -> Option<Entry> {
        let r = self.record_at(id).ok()?;
        if u64::from(u16le(&r, 16)) != mark || u64le(&r, 32) != 0 {
            return None;
        }
        let used = u16le(&r, 22) & 1 != 0;
        if u16le(&r, 22) & 2 != 0 {
            return None;
        }
        let mut node = Node::default();
        take(&mut node, &r, self.layout.clusters);
        for n in self.listed(&r).unwrap_or_default() {
            let n = n | (id & OLD);
            // the same rule as in `load`
            let Ok(x) = self.record_at(n) else { continue };
            let (base, in_use) = (u64le(&x, 32), u16le(&x, 22) & 1 != 0);
            let seq = (base >> 48) as u16;
            if base & 0xFFFF_FFFF_FFFF == id & !OLD && (in_use || (!used && u64::from(seq.wrapping_add(1)) == mark)) {
                take(&mut node, &x, self.layout.clusters);
            }
        }
        let wof = node.parts.iter().any(|p| &*p.name == "WofCompressedData");
        let mut e = self.stream(&mut node.parts, 0x80, "")?;
        if wof {
            (e.compressed, e.unit) = (true, 0);
        }
        Some(Entry { id, mark, deleted: !used || id & OLD != 0, modified: time(node.times[1]), attributes: node.attributes, link: node.link, ..e })
    }
    fn kind(&self) -> Kind {
        Kind::Ntfs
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
    fn lost(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        match self.older(tick)? {
            Some(o) => o.entries(Walk { deleted: true, system: false }, false, tick, visit),
            None => Ok(()),
        }
    }
    fn label(&self) -> String {
        self.value_of(3, 0x60).map_or_else(String::new, |v| clean(utf16(&v)))
    }
    fn clean(&self) -> bool {
        // bit 0 of the flags of $VOLUME_INFORMATION: the volume is dirty
        self.value_of(3, 0x70).is_some_and(|v| u16le(&v, 10) & 1 == 0)
    }
    fn log_open(&self) -> bool {
        !self.log_closed().unwrap_or(false)
    }

    fn used(&self, f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        let r = self.record_at(6)?;
        let mut node = Node::default();
        take(&mut node, &r, self.layout.clusters);
        let need = self.layout.clusters.div_ceil(8);
        let s = self.stream(&mut node.parts, 0x80, "").filter(|s| !s.resident && s.size >= need);
        let s = s.ok_or_else(|| damaged("the cluster bitmap is wrong"))?;
        let mut runs = Runs::default();
        let mut at = 0;
        while at < need {
            let take = (need - at).min(PIECE);
            let data = read_stream(&*self.dev, &s.extents, at, take as usize)?;
            runs.bits(&data, at * 8, self.layout.clusters - at * 8, f)?;
            at += take;
        }
        runs.end(f)
    }

    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
        if entry.encrypted {
            return Err(Fail::unsupported("The file is encrypted."));
        }
        if offset >= entry.size || buf.is_empty() {
            return Ok(0);
        }
        let n = (entry.size - offset).min(buf.len() as u64) as usize;
        if entry.resident {
            let r = self.record_at(entry.id)?;
            // only the entry of a named stream has no mark. The name of a file that Linux made can have a colon too.
            let name = if entry.mark != 0 { "" } else { entry.path.rsplit('/').next().and_then(|l| l.rsplit_once(':')).map_or("", |(_, s)| s) };
            let find = |r: &[u8]| attributes(r).filter(|(k, a)| *k == 0x80 && &*attribute_name(a) == name).find_map(|(_, a)| resident(a)).map(<[u8]>::to_vec);
            // a long attribute list can put small data into an extension record
            let value = match find(&r) {
                Some(v) => Some(v),
                None => self.listed(&r)?.into_iter().find_map(|n| self.record_at(n | (entry.id & OLD)).ok().and_then(|x| find(&x))),
            };
            let value = value.ok_or_else(|| damaged("the data of the file is missing"))?;
            let from = value.get(offset as usize..).unwrap_or_default();
            let have = from.len().min(n);
            buf[..have].copy_from_slice(&from[..have]);
            buf[have..n].fill(0);
            return Ok(n);
        }
        if entry.unit == 0 {
            if entry.compressed {
                return Err(Fail::unsupported("The compression of this file is not supported."));
            }
            return read_extents(&*self.dev, entry, offset, buf);
        }
        let unit = u64::from(entry.unit);
        let mut done = 0usize;
        while done < n {
            let at = offset + done as u64;
            let start = at / unit * unit;
            let mut raw = Vec::new();
            for x in &entry.extents {
                let from = start.max(x.file_offset);
                let to = start.saturating_add(unit).min(x.file_offset.saturating_add(x.length));
                if let (Some(o), true) = (x.offset, from < to) {
                    raw.extend_from_slice(&read_bytes(&*self.dev, o + (from - x.file_offset), (to - from) as usize)?);
                }
            }
            // all clusters: the unit is not compressed. Some: compressed. None: zeros.
            let plain = if raw.len() as u64 == unit {
                raw
            } else {
                let mut out = vec![0; unit as usize];
                decompress(&raw, &mut out);
                out
            };
            let skip = (at - start) as usize;
            let take = (plain.len() - skip).min(n - done);
            buf[done..done + take].copy_from_slice(&plain[skip..skip + take]);
            done += take;
        }
        // the bytes after the valid size are zeros
        let valid = entry.valid.saturating_sub(offset).min(n as u64) as usize;
        buf[valid..n].fill(0);
        Ok(n)
    }
}
