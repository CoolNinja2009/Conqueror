//! `to_basic`: a dynamic disk of Windows becomes a basic disk, and no byte of a volume changes.
//!
//! A dynamic disk has a database of the Logical Disk Manager (LDM): the volumes of all disks of its group. Its partition table names no
//! volume. This file reads the database (`PRIVHEAD`, `TOCBLOCK`, `VMDB`, `VBLK`) and writes a usual table with one partition for each
//! volume. That is possible only when each volume of the disk is one piece on this disk. It refuses a spanned, striped, mirrored or RAID-5
//! volume, a database with a change that is not complete, and each difference between the database and the disk.
//!
//! The database stays in its place on an MBR disk, but nothing names it. All numbers of the database are big-endian, and its places count
//! in sectors of 512 bytes. Prior art for the format: the documents of the Linux LDM driver and of libldm.
use std::sync::Arc;

use super::change::{new_guid, no, overlap, Made, Out1, Random, Stage, Stop};
use super::edit;
use super::kinds::{self, BASIC};
use super::repair::{differ, kind_for};
use super::tables::{self, Entry};
use crate::dev::{read_bytes, Dev};
use crate::job::Fail;
use crate::recover::{parts, patch::Patch};
use crate::table::{self, guid_name, Style};

const SECTOR: u64 = 512;
/// The type of a partition of a dynamic MBR disk.
const DYNAMIC: u8 = 0x42;
/// The largest database that this program reads. Windows makes 1 MiB.
const MOST_CONFIG: u64 = 8 << 20;
const MOST_RECORDS: usize = 65536;
/// The parts of one record.
const MOST_PIECES: usize = 4;
const MOST_VOLUMES: usize = 128;
const DAMAGED: &str = "Conqueror changes nothing on this disk. Copy its files to another disk.";

fn damaged<T>(what: &str) -> Result<T, Stop> {
    no("database", format!("The records of the dynamic disk are damaged: {what}."), DAMAGED)
}

fn be(b: &[u8]) -> u64 {
    b.iter().fold(0, |n, x| n << 8 | u64::from(*x))
}
fn at(b: &[u8], from: usize, len: usize) -> u64 {
    b.get(from..from + len).map_or(0, be)
}
fn text(b: &[u8]) -> String {
    b.iter().take_while(|c| **c != 0).map(|c| if (0x20..0x7F).contains(c) { char::from(*c) } else { '?' }).collect()
}

/// A volume of this disk, in sectors.
#[derive(Debug, Clone, PartialEq)]
pub struct Volume {
    pub name: String,
    pub first: u64,
    pub count: u64,
    /// The type of an MBR that Windows saved for it.
    pub kind: u8,
}

/// What the database says about this disk.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Database {
    pub volumes: Vec<Volume>,
    /// How many other disks the group has.
    pub others: usize,
    /// (first sector, sectors) of the database.
    pub config: (u64, u64),
}

/// The header of the database: where the volumes and the database are.
#[derive(Debug, Clone, PartialEq)]
struct Head {
    disk: [u8; 16],
    first: u64,
    count: u64,
    config: u64,
    config_count: u64,
}

/// A GUID as text, in the order of its digits.
fn digits(b: &[u8]) -> Option<[u8; 16]> {
    let t = text(b);
    let t = t.trim_start_matches('{').trim_end_matches('}');
    let mut g = super::change::guid_of(t)?;
    g[..4].reverse();
    g[4..6].reverse();
    g[6..8].reverse();
    Some(g)
}

fn head(b: &[u8]) -> Result<Option<Head>, Stop> {
    if b.get(..8) != Some(b"PRIVHEAD") {
        return Ok(None);
    }
    let version = (at(b, 0x0C, 2), at(b, 0x0E, 2));
    if !matches!(version, (2, 11 | 12)) {
        return no("version", format!("Conqueror doesn't know version {}.{} of the records of a dynamic disk.", version.0, version.1), DAMAGED);
    }
    let Some(disk) = digits(&b[0x30..0x70]) else { return damaged("the disk has no ID") };
    Ok(Some(Head { disk, first: at(b, 0x11B, 8), count: at(b, 0x123, 8), config: at(b, 0x12B, 8), config_count: at(b, 0x133, 8) }))
}

/// Finds the header and compares its copies. `area`: the partition with the database of a GPT disk, in sectors.
fn find_head(dev: &dyn Dev, area: Option<(u64, u64)>) -> Result<Head, Stop> {
    let sectors = dev.size() / SECTOR;
    let sector = |n: u64| read_bytes(dev, n * SECTOR, SECTOR as usize);
    let main = area.map_or(6, |a| a.0 + a.1 - 1);
    let Some(h) = head(&sector(main)?)? else { return damaged("their first header is missing") };
    let end = |a: u64, n: u64| a.checked_add(n).filter(|e| *e <= sectors);
    let (Some(last), Some(config_end)) = (end(h.first, h.count), end(h.config, h.config_count)) else { return damaged("they name a place that is not on the disk") };
    if h.count == 0 || h.config_count < 64 || h.config_count * SECTOR > MOST_CONFIG {
        return damaged("the sizes are not possible");
    }
    match area {
        Some(a) if h.config < a.0 || config_end > a.0 + a.1 => return damaged("they are not in their partition"),
        None if last > h.config || h.config <= 6 => return damaged("they are not behind the volumes"),
        _ => {}
    }
    // the copies in the database. Windows makes one near its end and one in its last sector
    let mut copies = 0;
    for place in [1856, h.config_count - 1].into_iter().filter(|p| *p < h.config_count).map(|p| h.config + p) {
        match head(&sector(place)?)? {
            Some(c) if c != h => return damaged("their headers are different"),
            Some(_) => copies += 1,
            None => {}
        }
    }
    if copies == 0 {
        return damaged("no copy of their header is there");
    }
    Ok(h)
}

/// The place of the records in the database, in sectors from its start. All tables of contents must agree.
fn find_records(config: &[u8]) -> Result<(usize, usize), Stop> {
    let count = config.len() / SECTOR as usize;
    let mut found: Option<(usize, usize)> = None;
    for n in [1, 2, count - 3, count - 2] {
        let b = &config[n * SECTOR as usize..][..SECTOR as usize];
        if !b.starts_with(b"TOCBLOCK") {
            continue;
        }
        let areas = [0x24, 0x46].map(|p| (text(&b[p..p + 10]), at(b, p + 10, 8), at(b, p + 18, 8)));
        let Some((_, first, len)) = areas.into_iter().find(|a| a.0 == "config") else { return damaged("a table of contents has no entry for them") };
        let end = first.checked_add(len).filter(|e| first > 0 && len > 1 && *e <= count as u64);
        if end.is_none() || found.is_some_and(|f| f != (first as usize, len as usize)) {
            return damaged("the tables of contents are different or not possible");
        }
        found = Some((first as usize, len as usize));
    }
    found.map_or_else(|| damaged("no table of contents is there"), Ok)
}

/// The fields of a record, in their order. A field with a length can't go over the end of the record.
struct Fields<'a> {
    b: &'a [u8],
    at: usize,
}
impl<'a> Fields<'a> {
    fn skip(&mut self, n: usize) -> Option<&'a [u8]> {
        let b = self.b.get(self.at..self.at.checked_add(n)?)?;
        self.at += n;
        Some(b)
    }
    fn var(&mut self) -> Option<&'a [u8]> {
        let n = self.skip(1)?[0];
        self.skip(usize::from(n))
    }
    fn number(&mut self) -> Option<u64> {
        self.var().filter(|b| (1..=8).contains(&b.len())).map(be)
    }
}

#[derive(Debug, Clone)]
struct Vol {
    id: u64,
    name: String,
    raid: bool,
    children: u64,
    size: u64,
    kind: u8,
}
#[derive(Debug, Clone)]
struct Comp {
    id: u64,
    kind: u8,
    children: u64,
    parent: u64,
}
#[derive(Debug, Clone)]
struct Piece {
    start: u64,
    offset: u64,
    size: u64,
    parent: u64,
    disk: u64,
}
#[derive(Debug, Default)]
struct Records {
    ids: Vec<u64>,
    volumes: Vec<Vol>,
    comps: Vec<Comp>,
    pieces: Vec<Piece>,
    /// (ID in the database, GUID of the disk)
    disks: Vec<(u64, [u8; 16])>,
    groups: usize,
}

/// One record, without the headers of its parts. None: a field goes over its end, or it has a type that this program does not know.
fn record(r: &mut Records, b: &[u8]) -> Option<()> {
    let (flags, kind, len) = (*b.get(2)?, *b.get(3)?, at(b, 4, 4) as usize);
    let mut f = Fields { b: b.get(8..8usize.checked_add(len)?)?, at: 0 };
    let id = f.number()?;
    let name = text(f.var()?);
    match kind {
        0x51 => {
            let raid = f.var()? != b"gen";
            f.var()?;
            // the state, and 7 values that tell nothing about a place
            let state = f.skip(21)?;
            let children = f.number()?;
            f.skip(16)?;
            let size = f.number()?;
            let kind = f.skip(21)?[4];
            r.volumes.push(Vol { id, name, raid: raid || state[14] == 4, children, size, kind });
        }
        0x32 => {
            f.var()?;
            let kind = f.skip(5)?[0];
            let children = f.number()?;
            f.skip(16)?;
            r.comps.push(Comp { id, kind: if flags & 0x10 != 0 { 1 } else { kind }, children, parent: f.number()? });
        }
        0x33 => {
            let b = f.skip(28)?;
            r.pieces.push(Piece { start: at(b, 12, 8), offset: at(b, 20, 8), size: f.number()?, parent: f.number()?, disk: f.number()? });
        }
        0x34 => r.disks.push((id, digits(f.var()?)?)),
        0x44 => r.disks.push((id, f.skip(16)?.try_into().ok()?)),
        0x35 | 0x45 => r.groups += 1,
        _ => return None,
    }
    r.ids.push(id);
    Some(())
}

/// All records of the database (`VMDB`, then the blocks `VBLK`). A record can have up to 4 blocks, in any order.
fn records(db: &[u8]) -> Result<Records, Stop> {
    if !db.starts_with(b"VMDB") {
        return damaged("their start is missing");
    }
    let version = (at(db, 0x12, 2), at(db, 0x14, 2));
    if version != (4, 10) {
        return no("version", format!("Conqueror doesn't know version {}.{} of the records of a dynamic disk.", version.0, version.1), DAMAGED);
    }
    if at(db, 0x10, 2) != 1 || at(db, 0x75, 8) != at(db, 0x7D, 8) {
        return no("unfinished", "Windows didn't complete the last change of this dynamic disk.", "Connect the disk to a PC with Windows, so it can complete the change.");
    }
    let (count, size, first) = (at(db, 4, 4) as usize, at(db, 8, 4) as usize, at(db, 0x0C, 4) as usize);
    if !(64..=4096).contains(&size) || !size.is_power_of_two() || first < SECTOR as usize || first % size != 0 || count > MOST_RECORDS || count * size > db.len() {
        return damaged("the sizes are not possible");
    }
    let mut r = Records::default();
    // (group, number of blocks, the blocks that are there)
    let mut open: Vec<(u64, usize, Vec<Option<&[u8]>>)> = Vec::new();
    for b in db[..count * size].chunks_exact(size).skip(first / size) {
        if !b.starts_with(b"VBLK") {
            return damaged("a record is missing");
        }
        let (group, n, of) = (at(b, 8, 4), at(b, 0x0C, 2) as usize, at(b, 0x0E, 2) as usize);
        if of == 0 {
            continue;
        }
        if of > MOST_PIECES || n >= of {
            return damaged("a record has wrong parts");
        }
        let i = match open.iter().position(|o| o.0 == group).filter(|_| of > 1) {
            Some(i) => i,
            None => {
                open.push((group, of, vec![None; of]));
                open.len() - 1
            }
        };
        if open[i].1 != of || open[i].2[n].replace(&b[16..]).is_some() {
            return damaged("a record has wrong parts");
        }
        if open[i].2.iter().all(Option::is_some) {
            let whole: Vec<u8> = open.swap_remove(i).2.into_iter().flatten().flatten().copied().collect();
            if record(&mut r, &whole).is_none() {
                return damaged("a record has a form that Conqueror doesn't know");
            }
        }
    }
    let ids = r.ids.len();
    r.ids.sort_unstable();
    r.ids.dedup();
    if !open.is_empty() || r.ids.len() != ids {
        return damaged("a record is not complete, or it is there two times");
    }
    let saved = [0x85, 0x89, 0x8D, 0x91].map(|p| at(db, p, 4) as usize);
    if saved != [r.volumes.len(), r.comps.len(), r.pieces.len(), r.disks.len()] || r.groups != 1 {
        return damaged("the number of the records is wrong");
    }
    Ok(r)
}

/// The table is one of a dynamic disk.
pub fn is(t: &table::Table) -> bool {
    match t.style {
        Style::Gpt => t.gpt().is_some_and(|g| g.entries.iter().any(|e| guid_name(&e.type_guid).starts_with("Windows dynamic disk"))),
        Style::Mbr => t.mbr.as_ref().is_some_and(|m| m.entries.iter().any(|e| e.used() && e.kind == DYNAMIC)),
        Style::None => false,
    }
}

/// Reads the database of a dynamic disk, and proves that each volume of this disk is one piece on it.
pub fn read(dev: &dyn Dev, t: &table::Table) -> Result<Database, Stop> {
    if u64::from(dev.sector()) != SECTOR {
        return no("sector", "Conqueror converts only dynamic disks with sectors of 512 bytes.", "");
    }
    let area = match t.style {
        Style::Gpt => {
            let list: Vec<_> = t.gpt().map(|g| &g.entries[..]).unwrap_or_default().iter().filter(|e| guid_name(&e.type_guid) == "Windows dynamic disk metadata").collect();
            match list[..] {
                [e] if e.first_lba <= e.last_lba && e.last_lba < dev.size() / SECTOR => Some((e.first_lba, e.last_lba - e.first_lba + 1)),
                [] => return no("style", "This is not a dynamic disk.", ""),
                _ => return damaged("their partition is not possible"),
            }
        }
        Style::Mbr if is(t) => None,
        _ => return no("style", "This is not a dynamic disk.", ""),
    };
    let h = find_head(dev, area)?;
    let config = read_bytes(dev, h.config * SECTOR, (h.config_count * SECTOR) as usize)?;
    let (first, len) = find_records(&config)?;
    let r = records(&config[first * SECTOR as usize..(first + len) * SECTOR as usize])?;

    // a database has the GUID of a disk as text or as bytes, and the bytes can have the order of Windows
    let windows = |g: &[u8; 16]| {
        let mut g = *g;
        g[..4].reverse();
        g[4..6].reverse();
        g[6..8].reverse();
        g
    };
    let own: Vec<u64> = r.disks.iter().filter(|d| d.1 == h.disk || windows(&d.1) == h.disk).map(|d| d.0).collect();
    let [own] = own[..] else { return damaged("this disk is not in them") };
    let mut db = Database { others: r.disks.len() - 1, config: (h.config, h.config_count), ..Default::default() };
    for p in r.pieces.iter().filter(|p| p.disk == own) {
        let Some(c) = r.comps.iter().find(|c| c.id == p.parent) else { return damaged("a part of a volume has no owner") };
        let Some(v) = r.volumes.iter().find(|v| v.id == c.parent) else { return damaged("a part of a volume has no owner") };
        let pieces = r.pieces.iter().filter(|q| q.parent == c.id).count();
        let copies = r.comps.iter().filter(|o| o.parent == v.id).count();
        let what = match c.kind {
            _ if v.raid || c.kind == 3 => "a RAID-5 volume",
            _ if copies != 1 || v.children != 1 => "mirrored",
            1 => "striped over more than one disk",
            2 if pieces != 1 || c.children != 1 => "in more than one piece",
            2 => "",
            _ => return damaged("a volume has a form that Conqueror doesn't know"),
        };
        if !what.is_empty() {
            let is = if v.raid || c.kind == 3 { format!("{} is {what}.", v.name) } else { format!("The volume {} is {what}.", v.name) };
            return no("volume", format!("{is} A basic disk has only simple volumes in one piece."), "Copy the files of this volume to another disk and delete it in Windows Disk Management. For a mirror, remove the copy on the other disk.");
        }
        if p.offset != 0 || p.size != v.size || p.size == 0 {
            return damaged("the size of a volume is wrong");
        }
        let place = p.start.checked_add(p.size).filter(|e| *e <= h.count).map(|_| h.first + p.start);
        let Some(first) = place.filter(|f| *f > 6) else { return damaged("a volume is not on the disk") };
        db.volumes.push(Volume { name: v.name.clone(), first, count: p.size, kind: v.kind });
    }
    db.volumes.sort_by_key(|v| v.first);
    if db.volumes.windows(2).any(|w| w[0].first + w[0].count > w[1].first) || db.volumes.iter().any(|v| overlap((v.first, v.count), db.config)) {
        return damaged("two volumes overlap");
    }
    if db.volumes.is_empty() {
        return no("empty", "This dynamic disk has no volumes.", "Use \"New partition table\". The disk has nothing to keep.");
    }
    if db.volumes.len() > MOST_VOLUMES {
        return no("count", "The disk has too many volumes.", "");
    }
    Ok(db)
}

/// A partition of the new table.
struct New {
    entry: Entry,
    /// It has this entry of the old table, and it does not change.
    keep: bool,
}

/// `gpt`: the disk gets a GPT in the place of its MBR.
pub fn make(disk: &Arc<dyn Dev>, gpt: bool, random: &mut Random) -> Result<Made, Stop> {
    let dev = &**disk;
    let t = table::read(dev);
    let db = read(dev, &t)?;
    let sectors = dev.size() / SECTOR;
    let mut made = Made { locks: db.volumes.iter().map(|v| (v.first * SECTOR, v.count * SECTOR)).collect(), info: serde_json::json!({"offline": true}), ..Default::default() };

    let mut list = Vec::new();
    for v in &db.volumes {
        let (start, length) = (v.first * SECTOR, v.count * SECTOR);
        let found = parts::at(disk, start).filter(|f| f.fs != "swap");
        let bitlocker = read_bytes(dev, start, 11)?[3..] == *b"-FVE-FS-";
        if let Some(f) = found.as_ref().filter(|f| f.fs != "luks" && f.length > length) {
            return no("fs_size", format!("The file system in {} has {} bytes, and the volume has {length}.", v.name, f.length), DAMAGED);
        }
        if found.is_none() && !bitlocker {
            made.notes.push(("no_fs", format!("Conqueror finds no file system in {}. The volume stays as it is.", v.name)));
        }
        let own = found.as_ref().map(|f| kind_for(f.fs));
        // the type of a recovery partition says more than its file system
        let mbr_type = if v.kind == 0x27 { 0x27 } else { own.map_or(0x07, |o| o.1) };
        let (type_guid, attributes) = if v.kind == 0x27 { kinds::to_gpt(0x27).unwrap_or((BASIC, 0)) } else { (own.map_or(BASIC, |o| o.0), 0) };
        list.push((New { entry: Entry { start, length, mbr_type, type_guid, attributes, ..Default::default() }, keep: false }, found.map(|f| f.fs)));
    }
    let clash = |a: u64, n: u64| db.volumes.iter().any(|v| overlap((v.first, v.count), (a, n)));

    if t.style == Style::Gpt {
        let g = t.gpt().cloned().unwrap_or_default();
        if t.mbr.as_ref().is_some_and(|m| m.entries.iter().any(|e| e.used() && e.kind != 0xEE)) {
            return no("table", "The disk has a hybrid MBR.", "");
        }
        let of_windows = |e: &table::GptEntry| guid_name(&e.type_guid).starts_with("Windows dynamic disk");
        if db.volumes.iter().any(|v| v.first < g.header.first_usable || v.first + v.count - 1 > g.header.last_usable) {
            return damaged("a volume is outside of the space for partitions");
        }
        let mut free: Vec<u32> = (1..=g.header.entry_count).filter(|n| g.entries.iter().all(|e| e.n != *n || of_windows(e))).collect();
        for e in g.entries.iter().filter(|e| !of_windows(e)) {
            // a volume can be a partition of the table too
            let same = db.volumes.iter().position(|v| (v.first, v.first + v.count - 1) == (e.first_lba, e.last_lba));
            match same {
                Some(i) => (list[i].0.entry.n, list[i].0.keep) = (e.n, true),
                None if e.last_lba < e.first_lba || clash(e.first_lba, e.last_lba - e.first_lba + 1) => return damaged("a volume overlaps a partition"),
                None => {}
            }
        }
        for (new, _) in list.iter_mut().filter(|n| !n.0.keep) {
            // the entry of the place that the volume has, or a free one
            let own = g.entries.iter().find(|e| of_windows(e) && e.first_lba * SECTOR == new.entry.start).map(|e| e.n);
            let Some(i) = free.iter().position(|n| own.is_none_or(|o| o == *n)).or(if free.is_empty() { None } else { Some(0) }) else { return no("full", "The GPT has no free entry.", "") };
            new.entry.n = free.remove(i);
            new.entry.guid = new_guid(random)?;
        }
        made.stages = edit::gpt_list(dev, &t, |l, size| {
            for e in g.entries.iter().filter(|e| of_windows(e)) {
                l[(e.n as usize - 1) * size..e.n as usize * size].fill(0);
            }
            for e in list.iter().filter(|n| !n.0.keep).map(|n| &n.0.entry) {
                let b = &mut l[(e.n as usize - 1) * size..e.n as usize * size];
                b.fill(0);
                b[..16].copy_from_slice(&e.type_guid);
                b[16..32].copy_from_slice(&e.guid);
                b[32..40].copy_from_slice(&(e.start / SECTOR).to_le_bytes());
                b[40..48].copy_from_slice(&((e.start + e.length) / SECTOR - 1).to_le_bytes());
                b[48..56].copy_from_slice(&e.attributes.to_le_bytes());
            }
        })?;
        made.zone = t.areas(dev);
    } else {
        let m = t.mbr.clone().unwrap_or_default();
        if m.entries.iter().any(|e| e.used() && (e.extended() || e.kind == 0xEE) || e.odd()) {
            return no("table", "The partition table has entries that a dynamic disk doesn't have.", "");
        }
        // other partitions, for example of the maker of the PC
        let mut kept: Vec<(New, bool)> = Vec::new();
        for (i, e) in m.entries.iter().enumerate().filter(|(_, e)| e.used() && e.kind != DYNAMIC) {
            let (first, count) = (u64::from(e.first_lba), u64::from(e.sectors));
            if first == 0 || first + count > sectors || clash(first, count) || overlap((first, count), db.config) {
                return damaged("a volume overlaps a partition");
            }
            let entry = Entry { n: i as u32 + 1, start: first * SECTOR, length: count * SECTOR, mbr_type: e.kind, boot: e.boot, ..Default::default() };
            kept.push((New { entry, keep: true }, false));
        }
        let zero = read_bytes(dev, 0, SECTOR as usize)?;
        // the active partition starts a PC with BIOS
        for (i, e) in m.entries.iter().enumerate().filter(|(_, e)| e.used() && e.kind == DYNAMIC) {
            if let Some((n, _)) = list.iter_mut().find(|n| n.0.entry.start == u64::from(e.first_lba) * SECTOR) {
                (n.entry.n, n.entry.boot) = (i as u32 + 1, if gpt { 0 } else { e.boot });
            }
        }
        if gpt {
            let count = tables::Gpt::list_sectors(128, 128, SECTOR);
            let (first, last) = (2 + count, sectors - 2 - count);
            let mut entries = Vec::new();
            for (n, _) in kept {
                let mut e = n.entry;
                let Some((g, a)) = kinds::to_gpt(e.mbr_type) else { return no("type", format!("Conqueror has no GPT type for a partition of the type 0x{:02x}.", e.mbr_type), "Keep the MBR.") };
                (e.type_guid, e.attributes) = (g, a);
                entries.push(e);
            }
            entries.extend(list.iter().map(|n| n.0.entry.clone()));
            entries.sort_by_key(|e| e.start);
            if entries.iter().any(|e| e.start / SECTOR < first || (e.start + e.length) / SECTOR - 1 > last) {
                return no("place", "A GPT needs the first 34 and the last 33 sectors of the disk, and a volume is there.", "Keep the MBR.");
            }
            for (i, e) in entries.iter_mut().enumerate() {
                (e.n, e.boot, e.guid) = (i as u32 + 1, 0, new_guid(random)?);
            }
            for (n, _) in &mut list {
                n.entry.n = entries.iter().find(|e| e.start == n.entry.start).map_or(0, |e| e.n);
            }
            let new = tables::Gpt { disk_guid: new_guid(random)?, count: 128, size: 128, first, last, entries }.new_disk(sectors * SECTOR, SECTOR, &zero[..440]);
            for s in new {
                let mut puts = Vec::new();
                for (at, b) in s {
                    puts.extend(differ(dev, at, &b)?);
                }
                made.stages.push(Stage::of(puts));
            }
            made.zone = vec![(0, first * SECTOR), ((last + 1) * SECTOR, (1 + count) * SECTOR)];
            made.notes.push(("boot", "The disk gets a GPT. A PC that starts with BIOS can't start from it any more.".into()));
        } else {
            if list.len() + kept.len() > 4 {
                return no("full", format!("An MBR has room for 4 partitions, and this disk needs {}.", list.len() + kept.len()), "Choose a GPT for the disk.");
            }
            if db.volumes.iter().any(|v| v.first + v.count > u64::from(u32::MAX)) {
                return no("place", "A volume is too far from the start of the disk for an MBR.", "Choose a GPT for the disk.");
            }
            for i in 0..list.len() {
                if list[i].0.entry.n == 0 {
                    let used = |n: &u32| list.iter().map(|l| &l.0).chain(kept.iter().map(|k| &k.0)).any(|o| o.entry.n == *n);
                    list[i].0.entry.n = (1..=4).find(|n| !used(n)).unwrap_or(4);
                }
            }
            let mut sector = tables::mbr_sector(SECTOR, &zero[..440], m.disk_signature, &list.iter().map(|n| n.0.entry.clone()).collect::<Vec<_>>());
            sector[444..446].copy_from_slice(&zero[444..446]);
            for e in kept.iter().map(|k| (k.0.entry.n as usize - 1) * 16 + 446) {
                sector[e..e + 16].copy_from_slice(&zero[e..e + 16]);
            }
            made.stages = vec![Stage::of(differ(dev, 0, &sector)?)];
            made.zone = vec![(0, SECTOR)];
        }
    }
    prove(disk, &t, &db, &made)?;
    if db.others > 0 {
        made.notes.push(("group", format!("{} of this group of dynamic disks will show this disk as missing. Its volumes don't change.", if db.others == 1 { "The other disk".into() } else { format!("The {} other disks", db.others) })));
    }
    for (n, fs) in &list {
        made.steps.push(("table", n.entry.n, n.entry.start, n.entry.length));
        made.parts.push(Out1 { number: n.entry.n, start: n.entry.start, length: n.entry.length, fs: *fs, ..Default::default() });
    }
    Ok(made)
}

/// Reads the new table as another program does, before anything is on the disk: it has each volume and each other partition at its old place.
fn prove(disk: &Arc<dyn Dev>, old: &table::Table, db: &Database, made: &Made) -> Result<(), Stop> {
    let mut patches = Vec::new();
    for p in made.stages.iter().flat_map(|s| &s.puts) {
        let super::change::Data::Bytes(b) = &p.data else { return Err(Fail::new("engine", "A table has only bytes.").into()) };
        patches.push((p.at, b.clone()));
    }
    let new = Patch::new(disk.clone(), patches);
    let t = table::read(&new);
    let mut want: Vec<(u64, u64)> = db.volumes.iter().map(|v| (v.first * SECTOR, v.count * SECTOR)).collect();
    let of_windows = |p: &table::Partition| p.mbr_type == Some(DYNAMIC) || p.type_guid.is_some_and(|g| guid_name(&g).starts_with("Windows dynamic disk"));
    want.extend(old.partitions(&**disk).iter().filter(|p| !of_windows(p)).map(|p| (p.start, p.length)));
    want.sort_unstable();
    want.dedup();
    let mut have: Vec<(u64, u64)> = t.partitions(&new).iter().map(|p| (p.start, p.length)).collect();
    have.sort_unstable();
    let whole = t.style != Style::Gpt || t.main.as_ref().is_some_and(table::Gpt::ok) && t.copy.as_ref().is_some_and(table::Gpt::ok);
    let clear = made.ranges().iter().all(|r| want.iter().all(|w| !overlap(*r, *w)));
    if super::plan::not_understood(&new, &t).is_some() || want != have || !whole || !clear {
        return Err(Fail::new("engine", "The new table would not be correct.").into());
    }
    Ok(())
}
