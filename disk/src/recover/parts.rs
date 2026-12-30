//! `find_partitions`: partitions that are not in the table. Each file system has a mark at a known place, and most of them have a copy of it
//! in another place. A mark gives the start and the length. Then a second structure proves the place: the MFT, the FAT or the root folder.
use std::collections::HashSet;
use std::sync::Arc;

use serde_json::{json, Value};

use super::volume::{ext_copies, ext_length, ext_place, ext_sum, fat_proof, mft_record, ntfs_shape};
use crate::dev::{read_bytes, Dev, Window};
use crate::fs::{fat, u16le, u32le, u64le, u8at};
use crate::job::{Fail, Job};
use crate::table;

const MIB: u64 = 1 << 20;
const BLOCK: u64 = 4 * MIB;
/// A mark needs at most this many bytes after its sector.
const TAIL: usize = 4096;
const MOST: usize = 1000;
/// Below this score, a find is only a text that looks like a mark.
const LEAST: u32 = 20;
/// From this score on, a second structure proves the place.
const PROVED: u32 = 60;

#[derive(Debug, Clone, PartialEq)]
pub struct Found {
    pub start: u64,
    pub length: u64,
    pub fs: &'static str,
    pub label: String,
    pub score: u32,
    pub why: Vec<String>,
}

struct Partition {
    n: u32,
    start: u64,
    end: u64,
}

struct Search<'a> {
    dev: &'a Arc<dyn Dev>,
    parts: Vec<Partition>,
    tried: HashSet<(u64, u64, &'static str)>,
    found: Vec<Found>,
    /// Proven finds that are in the table: (start, length).
    listed: Vec<(u64, u64)>,
}

fn be32(b: &[u8], at: usize) -> u64 {
    u64::from(u32le(b, at).swap_bytes())
}
fn be64(b: &[u8], at: usize) -> u64 {
    u64le(b, at).swap_bytes()
}
fn text(b: &[u8]) -> String {
    let s = String::from_utf8_lossy(b.split(|c| *c == 0).next().unwrap_or_default());
    s.chars().filter(|c| !c.is_control()).collect::<String>().trim().to_string()
}

/// The Fletcher checksum of an APFS block.
fn apfs_sum(b: &[u8]) -> bool {
    let (mut a, mut c) = (0u64, 0u64);
    for w in b[8..].as_chunks::<4>().0 {
        a = (a + u64::from(u32::from_le_bytes(*w))) % 0xFFFF_FFFF;
        c = (c + a) % 0xFFFF_FFFF;
    }
    let low = 0xFFFF_FFFF - (a + c) % 0xFFFF_FFFF;
    let high = 0xFFFF_FFFF - (a + low) % 0xFFFF_FFFF;
    u64le(b, 0) == high << 32 | low
}

/// Something that a mark can be: the partition starts here, has this length and this file system.
struct Guess {
    start: Option<u64>,
    length: u64,
    fs: &'static str,
    /// The mark is the copy, not the main one.
    copy: bool,
}

impl Search<'_> {
    fn read(&self, at: u64, len: usize) -> Vec<u8> {
        read_bytes(&**self.dev, at, len).unwrap_or_default()
    }

    /// The end of a partition whose mark does not tell its length: the next partition of the table, or the end of the disk.
    fn next_end(&self, start: u64) -> u64 {
        self.parts.iter().map(|p| p.start).filter(|s| *s > start).min().unwrap_or(self.dev.size())
    }

    /// What the sector at `at` can be the mark of. `b` starts at that sector.
    fn guesses(&self, at: u64, b: &[u8]) -> Vec<Guess> {
        let mut list = Vec::new();
        let mut add = |start: Option<u64>, length: u64, fs: &'static str, copy: bool| list.push(Guess { start, length, fs, copy });
        let sector = u64::from(self.dev.sector().max(512));
        if u16le(b, 510) == 0xAA55 {
            if let Some(s) = ntfs_shape(b) {
                let to_copy = s.sectors * s.sector;
                add(Some(at), to_copy + s.sector.max(sector), "ntfs", false);
                add(at.checked_sub(to_copy), to_copy + s.sector.max(sector), "ntfs", true);
            } else if b.get(3..11) == Some(b"EXFAT   ") {
                let shift = u8at(b, 108);
                if (9..=12).contains(&shift) && u64le(b, 72) < 1 << 50 {
                    let bps = 1u64 << shift;
                    add(Some(at), u64le(b, 72) * bps, "exfat", false);
                    add(at.checked_sub(12 * bps), u64le(b, 72) * bps, "exfat", true);
                }
            } else if fat::looks_like(b) {
                let bps = u64::from(u16le(b, 11));
                let total = if u16le(b, 19) != 0 { u64::from(u16le(b, 19)) } else { u64::from(u32le(b, 32)) };
                let fat32 = u16le(b, 22) == 0;
                add(Some(at), total * bps, "fat", false);
                if fat32 && (1..=64).contains(&u16le(b, 50)) {
                    add(at.checked_sub(u64::from(u16le(b, 50)) * bps), total * bps, "fat", true);
                }
            }
        }
        if let (Some((place, _)), Some(length)) = (ext_place(b), ext_length(b)) {
            add(at.checked_sub(place), length, "ext", place != 1024);
        }
        if b.starts_with(b"XFSB") {
            let (bs, blocks, each) = (be32(b, 4), be64(b, 8), be32(b, 84));
            let sect = usize::from(u16le(b, 102).swap_bytes());
            let good = bs.is_power_of_two() && (512..=65536).contains(&bs) && blocks < 1 << 48 && each > 0 && matches!(sect, 512 | 1024 | 2048 | 4096);
            if good {
                // the second sector of each group has the number of the group
                let agf = self.read(at + sect as u64, 512);
                let group = if agf.starts_with(b"XAGF") { be32(&agf, 8) } else { 0 };
                add(group.checked_mul(each * bs).and_then(|n| at.checked_sub(n)), blocks * bs, "xfs", group != 0);
            }
        }
        if b.get(64..72) == Some(b"_BHRfS_M") {
            // the superblock has its own place in the file system
            let place = u64le(b, 48);
            if matches!(place, 0x1_0000 | 0x400_0000 | 0x40_0000_0000) {
                add(at.checked_sub(place), u64le(b, 0xD1), "btrfs", place != 0x1_0000);
            }
        }
        if b.get(32..36) == Some(b"NXSB") {
            let (bs, blocks) = (u64::from(u32le(b, 36)), u64le(b, 40));
            if bs.is_power_of_two() && (4096..=65536).contains(&bs) && blocks < 1 << 48 {
                add(Some(at), blocks * bs, "apfs", false);
            }
        }
        if (b.starts_with(b"H+\0\x04") || b.starts_with(b"HX\0\x05")) && be32(b, 40).is_power_of_two() && be32(b, 40) >= 512 {
            let length = be32(b, 40) * be32(b, 44);
            add(at.checked_sub(1024), length, "hfsplus", false);
            add((at + 1024).checked_sub(length), length, "hfsplus", true);
        }
        if b.starts_with(b"LUKS\xba\xbe") && matches!(b.get(6..8), Some([0, 1 | 2])) {
            add(Some(at), self.next_end(at) - at, "luks", false);
        } else if b.starts_with(b"SKUL\xba\xbe") {
            let start = at.checked_sub(be64(b, 256));
            add(start, start.map_or(0, |s| self.next_end(s) - s), "luks", true);
        }
        // the mark of a swap space is at the end of its first 4096 bytes
        let end = sector as usize;
        if b.get(end - 10..end) == Some(b"SWAPSPACE2") {
            let start = (at + sector).checked_sub(4096);
            let head = start.map(|s| self.read(s + 1024, 512)).unwrap_or_default();
            if u32le(&head, 0) == 1 {
                add(start, (u64::from(u32le(&head, 4)) + 1) * 4096, "swap", false);
            }
        }
        list
    }

    /// Looks for the second structure of a guess. The result has the score and the reasons.
    fn prove(&self, g: &Guess, start: u64) -> Option<Found> {
        let mut f = Found { start, length: g.length, fs: g.fs, label: String::new(), score: 0, why: Vec::new() };
        let part = Window::new(self.dev.clone(), start, g.length);
        let get = |at: u64, len: usize| read_bytes(&part, at, len).unwrap_or_default();
        let mark = |f: &mut Found, main: bool, copy: Option<bool>, name: &str| {
            match (main, copy) {
                (true, Some(true)) => f.why.push(format!("The {name} and its copy are both there.")),
                (true, Some(false)) => f.why.push(format!("The {name} is there. Its copy is missing or different.")),
                (true, None) => f.why.push(format!("The {name} is there.")),
                (false, _) => f.why.push(format!("The {name} is missing or damaged. Its copy is there.")),
            }
            match (main, copy) {
                (true, Some(true)) => 40,
                (true, _) => 35,
                (false, _) => 30,
            }
        };
        match g.fs {
            "ntfs" => {
                let head = get(0, 512);
                let first = ntfs_shape(&head);
                let to_copy = g.length - u64::from(self.dev.sector().max(512)).max(first.as_ref().map_or(512, |s| s.sector));
                let last = get(to_copy, 512);
                let second = ntfs_shape(&last);
                f.score = mark(&mut f, first.is_some(), Some(second.is_some() && (first.is_none() || last == head)), "boot sector");
                let s = first.or(second)?;
                let boot = if ntfs_shape(&head).is_some() { &head } else { &last };
                f.why.push(format!("Serial number {:016X}.", u64le(boot, 72)));
                let mft = mft_record(&get(s.mft * s.cluster, s.record as usize), 0);
                let mirror = mft_record(&get(s.mirror * s.cluster, s.record as usize), 0);
                match (mft, mirror) {
                    (true, true) => f.why.push("The MFT and its mirror are at the right places.".into()),
                    (true, false) => f.why.push("The MFT is at the right place. Its mirror is missing.".into()),
                    (false, true) => f.why.push("The mirror of the MFT is at the right place. The start of the MFT is damaged.".into()),
                    _ => f.why.push("The MFT is missing.".into()),
                }
                f.score += match (mft, mirror) {
                    (true, true) => 58,
                    (true, false) => 50,
                    (false, true) => 35,
                    _ => 0,
                };
            }
            "exfat" => {
                let look = crate::boot::look(&part).filter(|b| b.fs == "exfat");
                let (main, copy) = look.as_ref().map_or((false, false), |b| (b.main_ok, matches!(b.copy, "same" | "different")));
                let b = if main { get(0, 512) } else { get(look.as_ref()?.copy_at?, 512) };
                f.score = mark(&mut f, main, Some(copy && look.is_some_and(|b| !main || b.copy == "same")), "boot sector");
                if !main && !copy {
                    return None;
                }
                let at = u64::from(u32le(&b, 80)) << u8at(&b, 108).min(12);
                if get(at, 8) == [0xF8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF] {
                    f.score += 55;
                    f.why.push("The FAT is at the right place.".into());
                } else {
                    f.why.push("The FAT is missing.".into());
                }
            }
            "fat" => {
                let head = get(0, 512);
                let good = |b: &[u8]| fat::looks_like(b) && u16le(b, 510) == 0xAA55;
                let at = u64::from(u16le(&head, 50)) * u64::from(u16le(&head, 11));
                let fat32 = good(&head) && u16le(&head, 22) == 0;
                let second = [at, 6 * 512, 6 * u64::from(self.dev.sector().max(512))].into_iter().filter(|a| *a > 0 && (fat32 || !good(&head))).map(|a| get(a, 512)).find(|b| good(b) && u16le(b, 22) == 0);
                let copy = (fat32 || !good(&head)).then(|| second.as_ref().is_some_and(|s| !good(&head) || *s == head));
                f.score = mark(&mut f, good(&head), copy, "boot sector");
                let b = if good(&head) { head } else { second? };
                if fat_proof(&part, &b) {
                    f.score += 50;
                    f.why.push("The FAT is at the right place.".into());
                } else {
                    f.why.push("The FAT is missing.".into());
                }
                f.fs = if u16le(&b, 22) == 0 {
                    "fat32"
                } else if b.get(54..59) == Some(b"FAT12") {
                    "fat12"
                } else {
                    "fat16"
                };
            }
            "ext" => {
                let head = get(1024, 1024);
                let main = ext_place(&head).is_some_and(|p| p.0 == 1024) && ext_sum(&head);
                let copy = ext_copies(&part).into_iter().next();
                f.score = mark(&mut f, main, Some(copy.is_some()), "superblock");
                let s = if main { head } else { copy?.2 };
                f.fs = match (u32le(&s, 96) & 0x82C0 != 0 || u32le(&s, 100) & 0x400 != 0, u32le(&s, 92) & 4 != 0) {
                    (true, _) => "ext4",
                    (_, true) => "ext3",
                    _ => "ext2",
                };
                f.label = text(&s[120..136]);
            }
            "xfs" => {
                let b = get(0, 512);
                let main = b.starts_with(b"XFSB");
                f.score = mark(&mut f, main, None, "superblock");
                let s = if main { b } else { return Some(Found { score: 45, ..f }) };
                f.label = text(&s[108..120]);
                let sect = u64::from(u16le(&s, 102).swap_bytes());
                if get(sect, 4) == b"XAGF" {
                    f.score += 50;
                    f.why.push("The first group is at the right place.".into());
                }
            }
            "btrfs" => {
                let ok = |b: &[u8], place: u64| b.get(64..72) == Some(b"_BHRfS_M") && u64le(b, 48) == place && (u16le(b, 0xC4) != 0 || crate::image::crc32c(&b[32..4096]) == u32le(b, 0));
                let b = get(0x1_0000, 4096);
                let main = ok(&b, 0x1_0000);
                let second = get(0x400_0000, 4096);
                let copy = ok(&second, 0x400_0000);
                if !main && !copy {
                    return None;
                }
                f.score = 40 + mark(&mut f, main, (g.length > 0x400_1000).then_some(copy), "superblock");
                f.label = text(&(if main { &b } else { &second })[0x12B..0x22B]);
            }
            "apfs" => {
                let b = get(0, u32le(&get(0, 64), 36).clamp(4096, 65536) as usize);
                f.score = mark(&mut f, true, None, "container superblock");
                if b.len() >= 4096 && apfs_sum(&b) {
                    f.score += 45;
                    f.why.push("Its checksum is right.".into());
                }
            }
            "hfsplus" => {
                let good = |b: &[u8]| b.starts_with(b"H+\0\x04") || b.starts_with(b"HX\0\x05");
                let (a, z) = (get(1024, 512), get(g.length.checked_sub(1024)?, 512));
                f.score = mark(&mut f, good(&a), Some(good(&z)), "volume header");
                let b = if good(&a) { &a } else { &z };
                // the first block of the catalog is the head of a tree
                let node = get(be32(b, 272 + 16) * be32(b, 40), 16);
                if u8at(&node, 8) == 1 && be32(&node, 4) == 0 && good(b) {
                    f.score += 50;
                    f.why.push("The catalog is at the right place.".into());
                } else if !(good(&a) && good(&z)) {
                    f.score = 10;
                }
            }
            "luks" => {
                let b = get(0, 4096);
                let main = b.starts_with(b"LUKS\xba\xbe");
                f.score = 40 + mark(&mut f, main, None, "LUKS header");
                if u8at(&b, 7) == 2 && main {
                    f.label = text(&b[24..72]);
                }
                f.why.push("LUKS doesn't save its size. The end is the next partition or the end of the disk.".into());
            }
            "swap" => {
                f.score = 40 + mark(&mut f, true, None, "header of the swap space");
                f.label = text(&get(1052, 16));
            }
            _ => return None,
        }
        // the readers of the crate prove the rest, and give the label
        if matches!(f.fs, "ntfs" | "exfat" | "fat12" | "fat16" | "fat32" | "ext2" | "ext3" | "ext4") && (f.score >= PROVED || g.fs == "ext") {
            let window: Arc<dyn Dev> = Arc::new(Window::new(self.dev.clone(), start, g.length));
            match super::volume::open(window) {
                Ok((v, _)) if v.kind().name() == f.fs || g.fs == "fat" || g.fs == "ext" => {
                    f.fs = v.kind().name();
                    if g.fs == "ext" {
                        // the root folder must be there
                        let mut root = false;
                        let _ = v.walk(Default::default(), &mut |_, _| Ok(()), &mut |e| {
                            root |= e.folder && !e.extents.is_empty();
                            Err(Fail::stopped())
                        });
                        f.score += if root { 50 } else { 0 };
                        f.why.push(if root { "The root folder is at the right place." } else { "The root folder is missing." }.into());
                    }
                    f.label = v.label();
                }
                _ => f.score = f.score.min(50),
            }
        }
        f.label = f.label.chars().filter(|c| !c.is_control()).take(100).collect();
        f.score = f.score.min(100);
        Some(f)
    }

    /// Checks one sector. Gives the partition when it is new.
    fn sector(&mut self, at: u64, b: &[u8]) -> Option<Found> {
        // most sectors have no mark
        let sector = self.dev.sector().max(512) as usize;
        let marked = u16le(b, 510) == 0xAA55
            || u16le(b, 56) == 0xEF53
            || matches!(b.get(..4), Some(b"XFSB" | b"LUKS" | b"SKUL" | b"H+\0\x04" | b"HX\0\x05"))
            || b.get(32..36) == Some(b"NXSB")
            || b.get(64..72) == Some(b"_BHRfS_M")
            || b.get(sector - 10..sector) == Some(b"SWAPSPACE2");
        if !marked {
            return None;
        }
        let size = self.dev.size();
        let mut best: Option<(Found, bool)> = None;
        for g in self.guesses(at, b) {
            let Some(start) = g.start.filter(|s| g.length >= 4096 && s.checked_add(g.length).is_some_and(|e| e <= size)) else { continue };
            if self.listed.contains(&(start, g.length)) || self.found.iter().any(|f| f.start == start && f.length == g.length && f.score >= PROVED) {
                return None;
            }
            if self.tried.len() > 1 << 20 || !self.tried.insert((start, g.length, g.fs)) {
                continue;
            }
            if let Some(f) = self.prove(&g, start) {
                if best.as_ref().is_none_or(|(b, _)| f.score > b.score) {
                    best = Some((f, g.copy));
                }
            }
        }
        let (mut f, copy) = best?;
        // a copy alone can also be the main mark of nothing: only a proof tells which one it is
        if copy && f.score < PROVED {
            f.score = f.score.min(35);
        }
        let end = f.start + f.length;
        // the partition is in the table
        if self.parts.iter().any(|p| p.start == f.start && end <= p.end.next_multiple_of(MIB)) {
            if f.score >= PROVED && self.listed.len() < MOST {
                self.listed.push((f.start, f.length));
            }
            return None;
        }
        // the length of a LUKS partition is a guess, so it hides nothing
        let inside = self.found.iter().any(|o| o.score >= PROVED && o.fs != "luks" && o.start <= f.start && end <= o.start + o.length && (o.start, o.length) != (f.start, f.length));
        if inside && f.score < PROVED {
            return None;
        }
        if inside {
            f.score /= 2;
            f.why.push("It is inside another partition that Conqueror found. It can be a disk image in a file.".into());
        }
        if f.score < LEAST {
            return None;
        }
        Some(f)
    }
}

/// The file system that starts at `start`, when a second structure proves it. For a partition that goes into a table.
pub fn at(dev: &Arc<dyn Dev>, start: u64) -> Option<Found> {
    let mut s = Search { dev, parts: Vec::new(), tried: HashSet::new(), found: Vec::new(), listed: Vec::new() };
    let sector = u64::from(dev.sector().max(512));
    let room = dev.size().checked_sub(start)?;
    let mut best: Option<Found> = None;
    // the main marks, and the copies near the start. A copy at the end is in the proof of the main mark.
    for place in [0, 1024, 0x1_0000, 4096 - sector, 6 * sector, 12 * sector].into_iter().filter(|p| p % sector == 0 || *p == 1024) {
        let b = s.read(start.checked_add(place)?, TAIL.min(room.saturating_sub(place) as usize));
        if b.len() < 1024 {
            continue;
        }
        for g in s.guesses(start + place, &b).into_iter().filter(|g| g.start == Some(start) && g.length >= 4096 && g.length <= room) {
            if let Some(f) = s.prove(&g, start).filter(|f| f.score >= PROVED && best.as_ref().is_none_or(|b| f.score > b.score)) {
                best = Some(f);
            }
        }
    }
    s.found.clear();
    best
}

/// Finds partitions, and gives each one to `give` with the numbers of the partitions of the table that it overlaps.
pub fn find(dev: &Arc<dyn Dev>, deep: bool, tick: &mut dyn FnMut(u64, u64) -> Result<(), Fail>, give: &mut dyn FnMut(&Found, &[u32])) -> Result<(), Fail> {
    let size = dev.size();
    let sector = u64::from(dev.sector().max(512));
    let parts: Vec<Partition> = table::read(&**dev).partitions(&**dev).into_iter().map(|p| Partition { n: p.n, start: p.start, end: p.start + p.length }).collect();
    let mut s = Search { dev, parts, tried: HashSet::new(), found: Vec::new(), listed: Vec::new() };
    let mut look = |s: &mut Search, at: u64, len: u64| -> bool {
        let at = at / sector * sector;
        if at >= size || s.found.len() >= MOST {
            return true;
        }
        let len = len.min(size - at);
        let whole = (len + TAIL as u64).min(size - at) as usize;
        let (data, good) = match read_bytes(&**dev, at, whole) {
            Ok(d) => (d, true),
            // a bad sector after this one must not hide its mark: zeros take the place of what is not there
            Err(_) if len <= sector => match read_bytes(&**dev, at, len as usize) {
                Ok(mut d) => {
                    while d.len() < whole {
                        let n = (whole - d.len()).min(sector as usize);
                        let Ok(b) = read_bytes(&**dev, at + d.len() as u64, n) else { break };
                        d.extend(b);
                    }
                    d.resize(whole, 0);
                    (d, true)
                }
                Err(_) => (Vec::new(), false),
            },
            Err(_) => (Vec::new(), false),
        };
        let mut i = 0;
        while i < len && good {
            let b = &data[i as usize..data.len().min(i as usize + sector as usize + TAIL)];
            if b.len() < 512 {
                break;
            }
            if let Some(f) = s.sector(at + i, b) {
                let end = f.start + f.length;
                let over: Vec<u32> = s.parts.iter().filter(|p| p.start < end && f.start < p.end).map(|p| p.n).take(128).collect();
                give(&f, &over);
                s.found.push(f);
            }
            i += sector;
        }
        good
    };

    if deep {
        let mut at = 0;
        while at < size {
            tick(at, size)?;
            // a bad sector costs only its own 64 KB, then its own sector
            if !look(&mut s, at, BLOCK) {
                let mut small = at;
                while small < size.min(at + BLOCK) {
                    tick(small, size)?;
                    if !look(&mut s, small, 64 << 10) {
                        let mut one = small;
                        while one < size.min(small + (64 << 10)) {
                            tick(one, size)?;
                            look(&mut s, one, sector);
                            one += sector;
                        }
                    }
                    small += 64 << 10;
                }
            }
            at += BLOCK;
        }
        return tick(size, size);
    }

    // the usual places: the two ends of the disk, each whole MiB, the old cylinders, and the ends of the partitions
    let near = 64 * sector;
    tick(0, size)?;
    for at in [0, size.saturating_sub(2 * MIB)] {
        for i in 0..32 {
            look(&mut s, at + i * (64 << 10), 64 << 10);
        }
    }
    let edges: Vec<u64> = s.parts.iter().flat_map(|p| [p.start, p.end]).collect();
    for e in edges {
        tick(0, size)?;
        look(&mut s, e.saturating_sub(near), near * 2);
    }
    // a file system that is good and in the table has nothing to find inside
    let good: Vec<(u64, u64)> = s.parts.iter().filter(|p| super::volume::open(Arc::new(Window::new(dev.clone(), p.start, p.end - p.start))).is_ok()).map(|p| (p.start, p.end)).collect();
    let cylinder = 16065 * 512;
    let mut at = 0;
    while at < size {
        tick(at, size)?;
        let over = good.iter().copied().chain(s.found.iter().filter(|f| f.score >= PROVED && f.fs != "luks").map(|f| (f.start, f.start + f.length))).find(|(a, b)| *a < at && at < *b).map(|r| r.1);
        if let Some(end) = over {
            look(&mut s, end - near.min(end), near * 2);
            at = end.next_multiple_of(MIB);
            // the end itself was read
            if at == end {
                look(&mut s, at + (64 << 10), sector);
            }
            continue;
        }
        look(&mut s, at.saturating_sub(4096), 4096 + 16 * sector);
        look(&mut s, at + (64 << 10), sector);
        // the cylinders of old disks between this MiB and the next one
        let c = at.next_multiple_of(cylinder);
        if c < at + MIB {
            look(&mut s, c, sector * 4);
            look(&mut s, c + 63 * sector, sector * 16);
        }
        at += MIB;
    }
    tick(size, size)
}

pub fn run(job: &Job) -> Result<Value, Fail> {
    job.only(&["deep", "image"])?;
    let source = super::Source::open(job)?;
    let deep = super::flag(&job.args, "deep")?;
    let mut count = 0u64;
    let done = find(
        &source.dev,
        deep,
        &mut |done, total| {
            job.progress(if deep { "deep" } else { "quick" }, done, total, 0);
            job.alive()
        },
        &mut |f, over| {
            count += 1;
            job.row(json!({"n": count, "start": f.start, "length": f.length, "fs": f.fs, "label": f.label, "score": f.score, "why": f.why, "overlaps": over}));
        },
    );
    done?;
    Ok(json!({"count": count}))
}
