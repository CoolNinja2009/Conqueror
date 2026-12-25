//! What one partition of the target gets: which bytes of the source go to which place, and which bytes are new.
use std::collections::BTreeMap;
use std::sync::Arc;

use super::convert::Made;
use super::ntfs_fit;
use crate::dev::{read_bytes, Dev};
use crate::fs::{self, u16le, u32le, u64le, Kind};
use crate::job::Fail;

/// The head of a partition is written last: until then the target shows no file system.
pub const HEAD: u64 = 128 * 1024;

/// A range of the target partition, and where its bytes come from. No source: zeros (and patches).
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Piece {
    pub at: u64,
    pub len: u64,
    pub src: Option<u64>,
}

pub struct Content {
    /// The source partition.
    pub dev: Arc<dyn Dev>,
    /// The bytes that the file system says it has. Without one: the whole partition.
    pub volume: u64,
    /// The smallest length of the target partition.
    pub min: u64,
    pub kind: Option<Kind>,
    /// Sorted, without overlap, in whole sectors, and without the held ranges.
    pub pieces: Vec<Piece>,
    /// The ranges (offset, length) that are written last: the head, and the backup boot sector of NTFS.
    pub held: Vec<(u64, u64)>,
    /// The pieces inside the held ranges.
    pub held_pieces: Vec<Piece>,
    /// New bytes by their offset in the target partition.
    pub patches: BTreeMap<u64, Vec<u8>>,
    /// `dev` is a volume that the program makes.
    pub made: Option<Arc<Made>>,
}

pub struct Wanted {
    /// The length of the target partition. 0: not known yet, only `min` is of use.
    pub length: u64,
    pub used: bool,
    pub clean: bool,
    /// The source is a snapshot, or a lock keeps it still. Then the log of NTFS can have entries, and the bitmap is still correct.
    pub settled: bool,
}

struct Fat {
    bps: u64,
    spc: u64,
    data: u64,
    least: u64,
}

fn fat_facts(boot: &[u8], kind: Kind) -> Fat {
    let bps = u64::from(u16le(boot, 11)).max(1);
    let spc = u64::from(boot[13]).max(1);
    let size16 = u64::from(u16le(boot, 22));
    let fat_size = if size16 != 0 { size16 } else { u64::from(u32le(boot, 36)) };
    let data = u64::from(u16le(boot, 14)) + u64::from(boot[16]) * fat_size + (u64::from(u16le(boot, 17)) * 32).div_ceil(bps);
    // the number of clusters says which FAT it is
    let least = match kind {
        Kind::Fat32 => 65_525,
        Kind::Fat16 => 4_085,
        _ => 1,
    };
    Fat { bps, spc, data, least }
}

/// FAT in a smaller partition: the new number of sectors in both boot sectors, and the new free count of FAT32.
fn fat_shrink(dev: &dyn Dev, facts: &Fat, kind: Kind, length: u64, used: u64, patches: &mut BTreeMap<u64, Vec<u8>>) -> Result<(), Fail> {
    let bps = facts.bps;
    let total = u32::try_from(length / bps).unwrap_or(u32::MAX);
    let mut boot = read_bytes(dev, 0, bps as usize)?;
    let small = u16le(&boot, 19) != 0 && total < 65_536;
    boot[19..21].copy_from_slice(&(if small { total as u16 } else { 0 }).to_le_bytes());
    boot[32..36].copy_from_slice(&(if small { 0 } else { total }).to_le_bytes());
    let (info, backup) = if kind == Kind::Fat32 { (u64::from(u16le(&boot, 48)), u64::from(u16le(&boot, 50))) } else { (0, 0) };
    let reserved = u64::from(u16le(&boot, 14));
    let free = u32::try_from((u64::from(total).saturating_sub(facts.data) / facts.spc).saturating_sub(used)).unwrap_or(u32::MAX);
    patches.insert(0, boot.clone());
    if backup > 0 && backup < reserved {
        patches.insert(backup * bps, boot);
    }
    for at in [info, if backup > 0 { backup + info } else { 0 }] {
        if at > 0 && at < reserved {
            let mut s = read_bytes(dev, at * bps, bps as usize)?;
            if u32le(&s, 0) == 0x4161_5252 {
                s[488..492].copy_from_slice(&free.to_le_bytes());
                s[492..496].fill(0xFF);
                patches.insert(at * bps, s);
            }
        }
    }
    Ok(())
}

/// Sorts, joins and rounds to whole sectors. The ranges are (offset, length).
fn rounded(mut list: Vec<(u64, u64)>, sector: u64, end: u64) -> Vec<(u64, u64)> {
    list.sort_unstable();
    let mut out: Vec<(u64, u64)> = Vec::new();
    for (at, len) in list {
        let from = at / sector * sector;
        let to = at.saturating_add(len).div_ceil(sector).saturating_mul(sector).min(end);
        if from >= to {
            continue;
        }
        match out.last_mut() {
            Some(l) if from <= l.0 + l.1 => l.1 = l.1.max(to - l.0),
            _ => out.push((from, to - from)),
        }
    }
    out
}

/// Cuts the pieces at the held ranges: (outside, inside).
fn split(pieces: Vec<Piece>, held: &[(u64, u64)]) -> (Vec<Piece>, Vec<Piece>) {
    let (mut out, mut inside) = (Vec::new(), Vec::new());
    for p in pieces {
        let part = |from: u64, to: u64| Piece { at: from, len: to - from, src: p.src.map(|s| s + (from - p.at)) };
        let mut at = p.at;
        for (start, len) in held {
            let (from, to) = (at.max(*start), (p.at + p.len).min(start + len));
            if from < to {
                if at < from {
                    out.push(part(at, from));
                }
                inside.push(part(from, to));
                at = to;
            }
        }
        if at < p.at + p.len {
            out.push(part(at, p.at + p.len));
        }
    }
    (out, inside)
}

impl Content {
    pub fn of(dev: Arc<dyn Dev>, wanted: &Wanted) -> Result<Content, Fail> {
        // a reader that only lists does not decide what a clone leaves out: its file system is as an unknown one. An old file system below
        // a RAID, a volume group or a pool does not decide it too.
        let system = fs::open(dev.clone()).ok().filter(|s| !s.kind().list_only() && crate::ident::over(&*dev).is_none());
        Content::with(dev, wanted, system)
    }

    /// All bytes of the partition, also when they look like a file system.
    pub fn whole(dev: Arc<dyn Dev>, wanted: &Wanted) -> Result<Content, Fail> {
        Content::with(dev, wanted, None)
    }

    fn with(dev: Arc<dyn Dev>, wanted: &Wanted, system: Option<Box<dyn fs::FileSystem>>) -> Result<Content, Fail> {
        let source = dev.size();
        let sector = u64::from(dev.sector().max(1));
        let kind = system.as_ref().map(|s| s.kind());
        // the volume: the bytes that the file system says it has
        let volume = match kind {
            Some(Kind::Ntfs) => ntfs_fit::volume_bytes(&*dev)?.min(source),
            Some(Kind::Fat12 | Kind::Fat16 | Kind::Fat32) => {
                let boot = read_bytes(&*dev, 0, 512)?;
                let total = if u16le(&boot, 19) != 0 { u64::from(u16le(&boot, 19)) } else { u64::from(u32le(&boot, 32)) };
                (total * u64::from(u16le(&boot, 11))).min(source)
            }
            Some(Kind::Exfat) => {
                let boot = read_bytes(&*dev, 0, 512)?;
                u64le(&boot, 72).saturating_mul(1 << boot[108].min(12)).min(source)
            },
            Some(_) => system.as_ref().map_or(source, |s| s.layout().end().min(source)),
            None => source,
        };
        let min = match (kind, &system) {
            (Some(Kind::Ntfs), _) => match ntfs_fit::smallest(&*dev) {
                Ok(n) => n.min(volume),
                // a smaller target must get the reason, not only the smallest length
                Err(e) if wanted.length != 0 && wanted.length < volume => return Err(e),
                Err(_) => volume,
            },
            (Some(k @ (Kind::Fat12 | Kind::Fat16 | Kind::Fat32)), Some(s)) => {
                let facts = fat_facts(&read_bytes(&*dev, 0, 512)?, k);
                let mut last = 0;
                s.used(&mut |at, n| {
                    last = at + n;
                    Ok(())
                })?;
                ((facts.data + last.max(facts.least) * facts.spc) * facts.bps).min(volume)
            }
            _ => volume,
        };
        let mut content = Content { dev: dev.clone(), volume, min, kind, pieces: Vec::new(), held: Vec::new(), held_pieces: Vec::new(), patches: BTreeMap::new(), made: None };
        let length = wanted.length;
        if length == 0 || length < min {
            return Ok(content);
        }
        let end = source.min(length);
        let mut backup = None;
        let mut pieces: Vec<Piece> = Vec::new();
        if kind == Some(Kind::Ntfs) && length < volume {
            let fit = ntfs_fit::plan(&*dev, length)?;
            pieces = fit.ranges.iter().map(|r| Piece { at: r.0, len: r.1, src: Some(r.2) }).collect();
            backup = Some(fit.backup_boot);
            content.patches = fit.patches;
        } else {
            let mut ranges = vec![(0, end)];
            // the map of a volume that was not closed well can miss blocks of files: copy all
            let closed = |s: &dyn fs::FileSystem| s.clean() && (wanted.settled || kind != Some(Kind::Ntfs) || ntfs_fit::closed_well(&*dev));
            if let Some(s) = system.as_ref().filter(|s| wanted.used && closed(&***s)) {
                let layout = s.layout();
                let mut used = vec![(0, layout.first), (layout.end(), source.saturating_sub(layout.end()))];
                let read = s.used(&mut |at, n| {
                    used.push((layout.first + at * layout.cluster_size, n * layout.cluster_size));
                    Ok(())
                });
                // a map that cannot be read: copy all
                if read.is_ok() {
                    ranges = used;
                }
            }
            for (at, len) in rounded(ranges, sector, end) {
                pieces.push(Piece { at, len, src: Some(at) });
            }
            match kind {
                Some(Kind::Ntfs) => {
                    let boot = read_bytes(&*dev, 0, 512)?;
                    let at = volume.saturating_sub(u64::from(u16le(&boot, 11)));
                    backup = (at + sector <= length).then_some(at);
                }
                Some(k @ (Kind::Fat12 | Kind::Fat16 | Kind::Fat32)) if length < volume => {
                    let mut taken = 0;
                    if let Some(s) = &system {
                        s.used(&mut |_, n| {
                            taken += n;
                            Ok(())
                        })?;
                    }
                    fat_shrink(&*dev, &fat_facts(&read_bytes(&*dev, 0, 512)?, k), k, length, taken, &mut content.patches)?;
                }
                _ => {}
            }
        }
        content.held.push((0, HEAD.min(end)));
        // a backup boot sector behind the head waits for the end, like the head
        if let Some(at) = backup.filter(|at| *at >= HEAD) {
            content.held.push((at, sector));
        }
        if wanted.clean && wanted.used {
            let mut gaps = Vec::new();
            let mut at = 0;
            for p in &pieces {
                if p.at > at {
                    gaps.push(Piece { at, len: p.at - at, src: None });
                }
                at = p.at + p.len;
            }
            if at < length {
                gaps.push(Piece { at, len: length - at, src: None });
            }
            pieces.extend(gaps);
            pieces.sort_unstable_by_key(|p| p.at);
        }
        (content.pieces, content.held_pieces) = split(pieces, &content.held);
        Ok(content)
    }

    /// Bytes that are not from a file system: the whole range, one to one.
    pub fn plain(dev: Arc<dyn Dev>) -> Content {
        let size = dev.size();
        Content { dev, volume: size, min: size, kind: None, pieces: vec![Piece { at: 0, len: size, src: Some(0) }], held: Vec::new(), held_pieces: Vec::new(), patches: BTreeMap::new(), made: None }
    }

    /// A partition that the program can't fill: a check of the plan tells why, so no run comes to it.
    pub fn none(dev: Arc<dyn Dev>, kind: Option<Kind>, min: u64) -> Content {
        Content { dev, volume: 0, min, kind, pieces: Vec::new(), held: Vec::new(), held_pieces: Vec::new(), patches: BTreeMap::new(), made: None }
    }

    /// A new volume. Its bytes behind `used` are free clusters.
    pub fn made(volume: Made, kind: Kind, min: u64, used: u64, wanted: &Wanted) -> Content {
        let size = volume.size();
        let volume = Arc::new(volume);
        let mut pieces = vec![Piece { at: 0, len: used, src: Some(0) }];
        if wanted.clean && wanted.length > used {
            pieces.push(Piece { at: used, len: wanted.length - used, src: None });
        }
        let held = vec![(0, HEAD.min(size))];
        let (pieces, held_pieces) = split(pieces, &held);
        Content { dev: volume.clone(), volume: size, min, kind: Some(kind), pieces, held, held_pieces, patches: BTreeMap::new(), made: Some(volume) }
    }

    /// The place on the source partition of the content at `at`.
    pub fn origin(&self, at: u64, len: u64) -> u64 {
        self.made.as_ref().map_or(at, |m| m.origin(at, len).unwrap_or(0))
    }

    /// Puts the new bytes over `buf`, which has the bytes at `at` of the target partition.
    pub fn patch(&self, at: u64, buf: &mut [u8]) {
        let end = at + buf.len() as u64;
        // no patch is longer than one cluster
        for (from, data) in self.patches.range(at.saturating_sub(2 << 20)..end) {
            let (a, b) = (at.max(*from), end.min(from + data.len() as u64));
            if a < b {
                buf[(a - at) as usize..(b - at) as usize].copy_from_slice(&data[(a - from) as usize..(b - from) as usize]);
            }
        }
    }
}
