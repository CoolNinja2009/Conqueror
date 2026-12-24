//! `edit` changes entries of a partition table, and `serial` changes the serial number or the UUID of a file system. No data is lost.
//!
//! A GPT gets its copy first and then the main table, so one of the two is complete at each moment. All fields and entries that the
//! writer does not know stay as they are, because it changes the bytes of the old table and makes no new one.
use serde_json::Value;

use super::change::{bytes_of, guid_of, new_guid, no, overlap, understood, Made, Out1, Part, Put, Random, Stage, Stop};
use super::request::{flag, list, number, object, text};
use super::{ids, tables};
use crate::dev::{read_bytes, Dev};
use crate::fs::{fat, u16le, u32le, u64le};
use crate::image::crc32c;
use crate::job::Fail;
use crate::table::{self, crc32, Partition, Style, Table};

const ATTRIBUTES: &[(&str, u32)] = &[("required", 0), ("no_block_io", 1), ("legacy_boot", 2), ("read_only", 60), ("shadow", 61), ("hidden", 62), ("no_letter", 63)];
const HIDDEN: u64 = 1 << 62 | 1 << 63;
/// The types of an MBR that have a hidden form: the same number with 0x10.
const CAN_HIDE: &[u8] = &[0x01, 0x04, 0x06, 0x07, 0x0B, 0x0C, 0x0E];

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Kind {
    Guid([u8; 16]),
    Mbr(u8),
}

/// The changes of one partition.
#[derive(Debug, Clone, Default)]
pub struct Edit {
    pub number: u32,
    /// Where the partition starts. The caller can have another number for it than the table.
    pub start: Option<u64>,
    pub kind: Option<Kind>,
    pub name: Option<String>,
    /// Some(None): a new one.
    pub guid: Option<Option<[u8; 16]>>,
    pub set: u64,
    pub clear: u64,
    pub active: Option<bool>,
    pub hidden: Option<bool>,
}

/// A type in a request: a GUID, or the number of an MBR type as "0x07".
pub fn kind(t: &str) -> Option<Kind> {
    match t.strip_prefix("0x") {
        Some(h) => bytes_of(h).filter(|b| b.len() == 1).map(|b| Kind::Mbr(b[0])),
        None => guid_of(t).map(Kind::Guid),
    }
}

/// A name of a GPT partition: at most 36 UTF-16 units.
pub fn name(v: &Value) -> Result<String, Fail> {
    let n = text(v, "name")?;
    if n.encode_utf16().count() > 36 {
        return Err(Fail::protocol("A partition name has at most 36 characters."));
    }
    Ok(n)
}

fn bits(v: Option<&Value>) -> Result<u64, Fail> {
    let mut out = 0;
    for one in v.map_or(Ok(&[][..]), |v| list(v, "attributes", 16))? {
        let n = text(one, "attribute")?;
        let bit = ATTRIBUTES.iter().find(|a| a.0 == n).ok_or_else(|| Fail::protocol(format!("Unknown attribute: {n}.")))?.1;
        out |= 1 << bit;
    }
    Ok(out)
}

pub fn parse(v: &Value) -> Result<Vec<Edit>, Fail> {
    let mut all: Vec<Edit> = Vec::new();
    for one in list(v, "edits", 128)? {
        let o = object(one, "edit", &["number", "start", "type", "name", "guid", "attributes", "active", "hidden"])?;
        let mut e = Edit { number: u32::try_from(number(&one["number"], "number")?).map_err(|_| Fail::protocol("A partition number is too large."))?, start: one.get("start").map(|v| number(v, "start")).transpose()?, ..Default::default() };
        if let Some(t) = o.get("type") {
            e.kind = Some(kind(&text(t, "type")?).ok_or_else(|| Fail::protocol("`type` is not a GUID or a number such as 0x07."))?);
        }
        if let Some(n) = o.get("name") {
            e.name = Some(name(n)?);
        }
        if let Some(g) = o.get("guid") {
            let t = text(g, "guid")?;
            e.guid = Some(if t == "new" { None } else { Some(guid_of(&t).filter(|g| *g != [0; 16]).ok_or_else(|| Fail::protocol("`guid` is not \"new\" or a GUID."))?) });
        }
        if let Some(a) = o.get("attributes") {
            let a = object(a, "attributes", &["set", "clear"])?;
            (e.set, e.clear) = (bits(a.get("set"))?, bits(a.get("clear"))?);
        }
        let one_of = |key: &str| if o.contains_key(key) { flag(o, key, false).map(Some) } else { Ok(None) };
        (e.active, e.hidden) = (one_of("active")?, one_of("hidden")?);
        let wrong = if o.keys().all(|k| k == "number" || k == "start") || o.contains_key("attributes") && e.set | e.clear == 0 {
            "An edit has no change."
        } else if e.set & e.clear != 0 || e.hidden.is_some() && (e.set | e.clear) & HIDDEN != 0 {
            "An edit sets and clears the same attribute."
        } else if e.hidden.is_some() && matches!(e.kind, Some(Kind::Mbr(_))) {
            "`type` and `hidden` don't go together on an MBR disk."
        } else if all.iter().any(|x| x.number == e.number) {
            "A partition is in `edits` two times."
        } else if e.active == Some(true) && all.iter().any(|x| x.active == Some(true)) {
            "Only one partition can be active."
        } else {
            all.push(e);
            continue;
        };
        return Err(Fail::protocol(wrong));
    }
    if all.is_empty() {
        return Err(Fail::protocol("`edits` is empty."));
    }
    Ok(all)
}

/// Types that change how a full disk works. The writer does not understand such a disk after the change.
pub fn forbidden(k: Kind) -> bool {
    match k {
        Kind::Guid(g) => g == [0; 16] || matches!(table::guid_name(&g), "MBR partition scheme" | "Storage Spaces" | "Windows dynamic disk data" | "Windows dynamic disk metadata"),
        Kind::Mbr(t) => matches!(t, 0x00 | 0x05 | 0x0F | 0x85 | 0xEE | 0x42 | 0xE7),
    }
}

/// The partitions of an edit that start a system: the facts of the running system do not always name them.
pub fn starts_the_system(dev: &dyn Dev, edits: &[Edit]) -> bool {
    let t = table::read(dev);
    let parts = t.partitions(dev);
    edits.iter().any(|e| {
        let of_windows = parts.iter().filter(|p| p.n == e.number).any(|p| match (p.type_guid, p.mbr_type) {
            (Some(g), _) => matches!(table::guid_name(&g), "EFI system" | "BIOS boot" | "Microsoft reserved" | "Windows recovery" | "Linux extended boot"),
            (_, Some(k)) => matches!(k, 0x27 | 0xEF) || t.mbr.as_ref().and_then(|m| m.entries.get(e.number as usize - 1)).is_some_and(|m| m.boot == 0x80),
            _ => true,
        });
        // the flag also leaves the partition that has it now
        of_windows || e.active.is_some()
    })
}

/// One copy of a GPT, as bytes.
struct Copy {
    header_at: u64,
    header: Vec<u8>,
    list_at: u64,
    list: Vec<u8>,
}

/// The two copies: (the main one, the copy at the end). They must agree, except for what an earlier run of the same change left.
/// The result also has the list to start from, and true after such a run.
fn copies(dev: &dyn Dev, t: &Table, numbers: &[u32]) -> Result<([Copy; 2], Vec<u8>, bool), Stop> {
    let sector = u64::from(dev.sector());
    let repair = "Repair the table first.";
    let (Some(a), Some(b)) = (&t.main, &t.copy) else { return no("table", "One of the two copies of the GPT is missing.", repair) };
    if !a.header_ok || !b.header_ok {
        return no("table", "A header of the GPT is damaged.", repair);
    }
    let (x, y) = (&a.header, &b.header);
    let last = dev.size() / sector - 1;
    let same = (x.disk_guid, x.first_usable, x.last_usable, x.entry_count, x.entry_size) == (y.disk_guid, y.first_usable, y.last_usable, y.entry_count, y.entry_size);
    if !same || y.my_lba != last || x.alternate_lba != last || y.alternate_lba != 1 {
        return no("table", "The two copies of the GPT don't agree.", repair);
    }
    if !(128..=4096).contains(&x.entry_size) || !x.entry_size.is_power_of_two() || !(1..=1024).contains(&x.entry_count) {
        return no("table", "The GPT has entries of an unknown size.", repair);
    }
    let count = tables::Gpt::list_sectors(x.entry_count, x.entry_size, sector);
    let good = |at: u64, from: u64, to: u64| at >= from && at.checked_add(count).is_some_and(|e| e <= to);
    let inside = |at: u64| a.entries.iter().chain(&b.entries).any(|e| overlap((at, count), (e.first_lba, (e.last_lba.saturating_sub(e.first_lba)).saturating_add(1))));
    if !good(x.entries_lba, 2, last) || !good(y.entries_lba, 2, last) || overlap((x.entries_lba, count), (y.entries_lba, count)) || inside(x.entries_lba) || inside(y.entries_lba) {
        return no("table", "The lists of the GPT are not at a safe place.", repair);
    }
    let read = |h: &table::GptHeader| -> Result<Copy, Stop> {
        Ok(Copy { header_at: h.my_lba * sector, header: read_bytes(dev, h.my_lba * sector, sector as usize)?, list_at: h.entries_lba * sector, list: read_bytes(dev, h.entries_lba * sector, (count * sector) as usize)? })
    };
    let pair = [read(x)?, read(y)?];
    let size = x.entry_size as usize;
    // the lists without the values that this change writes
    let masked = |l: &[u8]| {
        let mut l = l.to_vec();
        for n in numbers {
            if let Some(e) = l.get_mut((*n as usize - 1) * size..*n as usize * size) {
                e[..32].fill(0);
                e[48..128].fill(0);
            }
        }
        l
    };
    if !a.entries_ok && !b.entries_ok {
        return no("table", "Both lists of the GPT are damaged.", repair);
    }
    let clean = a.entries_ok && b.entries_ok && pair[0].list == pair[1].list;
    if !clean && masked(&pair[0].list) != masked(&pair[1].list) {
        return no("table", "The two copies of the GPT don't agree.", repair);
    }
    let base = pair[if a.entries_ok { 0 } else { 1 }].list.clone();
    Ok((pair, base, !clean))
}

/// The two stages of a change of a GPT: the copy, then the main table.
pub fn gpt(dev: &dyn Dev, t: &Table, edits: &[Edit], random: &mut Random) -> Result<(Vec<Stage>, bool), Stop> {
    let numbers: Vec<u32> = edits.iter().map(|e| e.number).collect();
    if numbers.contains(&0) {
        return no("number", "The disk has no partition 0.", "");
    }
    let (pair, mut list, again) = copies(dev, t, &numbers)?;
    let header = t.main.as_ref().map(|g| g.header.clone()).unwrap_or_default();
    let size = header.entry_size as usize;
    let used = |l: &[u8], i: usize| l[i * size..i * size + 16] != [0; 16];
    for e in edits {
        let at = (e.number as usize - 1) * size;
        if e.number > header.entry_count || !used(&list, e.number as usize - 1) {
            return no("number", format!("The disk has no partition {}.", e.number), "");
        }
        if e.active.is_some() || matches!(e.kind, Some(Kind::Mbr(_))) {
            return no("style", "The active flag and types such as 0x07 are only for MBR disks.", "");
        }
        if e.kind.is_some_and(forbidden) {
            return no("type", "Conqueror doesn't give a partition this type.", "Choose another type.");
        }
        if let Some(Kind::Guid(g)) = e.kind {
            list[at..at + 16].copy_from_slice(&g);
        }
        if let Some(g) = e.guid {
            let taken = |l: &[u8], g: &[u8; 16]| (0..header.entry_count as usize).any(|i| i != e.number as usize - 1 && used(l, i) && l[i * size + 16..i * size + 32] == *g);
            let g = match g {
                Some(g) if taken(&list, &g) || g == header.disk_guid => return no("guid_used", format!("The disk or another partition has the GUID {} already.", table::guid_text(&g)), "Choose a new GUID."),
                Some(g) => g,
                None => new_guid(random)?,
            };
            list[at + 16..at + 32].copy_from_slice(&g);
        }
        let mut bits = u64le(&list, at + 48) & !e.clear | e.set;
        if let Some(h) = e.hidden {
            bits = if h { bits | HIDDEN } else { bits & !HIDDEN };
        }
        list[at + 48..at + 56].copy_from_slice(&bits.to_le_bytes());
        if let Some(n) = &e.name {
            list[at + 56..at + 128].fill(0);
            for (i, c) in n.encode_utf16().take(36).enumerate() {
                list[at + 56 + i * 2..at + 58 + i * 2].copy_from_slice(&c.to_le_bytes());
            }
        }
    }
    Ok((stages(pair, &list, header.entry_count as usize * size), again))
}

/// The writes of a new list: the copy, then the main table.
fn stages(pair: [Copy; 2], list: &[u8], used: usize) -> Vec<Stage> {
    let sum = crc32(&list[..used]);
    let one = |mut c: Copy| {
        c.header[88..92].copy_from_slice(&sum.to_le_bytes());
        c.header[16..20].fill(0);
        let len = u32le(&c.header, 12) as usize;
        let own = crc32(&c.header[..len]);
        c.header[16..20].copy_from_slice(&own.to_le_bytes());
        Stage::of(vec![Put::new(c.list_at, list.to_vec()), Put::new(c.header_at, c.header)])
    };
    pair.into_iter().rev().map(one).collect()
}

/// Puts one more entry into a GPT. `fill` writes its bytes. The result has its number.
pub fn gpt_add(dev: &dyn Dev, t: &Table, fill: impl Fn(&mut [u8])) -> Result<(Vec<Stage>, u32), Stop> {
    let (pair, mut list, _) = copies(dev, t, &[])?;
    let header = t.main.as_ref().map(|g| g.header.clone()).unwrap_or_default();
    let size = header.entry_size as usize;
    let used = header.entry_count as usize * size;
    let Some(i) = list[..used].chunks_exact(size).position(|e| e[..16] == [0; 16]) else { return no("full", "The GPT has no free entry.", "") };
    list[i * size..(i + 1) * size].fill(0);
    fill(&mut list[i * size..(i + 1) * size]);
    Ok((stages(pair, &list, used), i as u32 + 1))
}

/// The two stages of a change of the list of a GPT. `change` gets the list of both copies, and the size of an entry.
pub fn gpt_list(dev: &dyn Dev, t: &Table, change: impl FnOnce(&mut [u8], usize)) -> Result<Vec<Stage>, Stop> {
    let (pair, mut list, _) = copies(dev, t, &[])?;
    let header = t.main.as_ref().map(|g| g.header.clone()).unwrap_or_default();
    let size = header.entry_size as usize;
    let used = header.entry_count as usize * size;
    change(&mut list[..used], size);
    Ok(stages(pair, &list, used))
}

/// The change of an MBR: the sectors of the logical partitions, then sector 0. Each sector is good by itself.
pub fn mbr(dev: &dyn Dev, t: &Table, edits: &[Edit]) -> Result<Vec<Stage>, Stop> {
    let sector = u64::from(dev.sector());
    let m = t.mbr.clone().unwrap_or_default();
    let mut zero = read_bytes(dev, 0, sector as usize)?;
    let mut first = false;
    let mut chain: Vec<Put> = Vec::new();
    let parts = t.partitions(dev);
    let extended = m.entries.iter().find(|e| e.used() && e.extended()).map(|e| (u64::from(e.first_lba), u64::from(e.sectors)));
    for e in edits {
        if !parts.iter().any(|p| p.n == e.number) {
            return no("number", format!("The disk has no partition {}, or it is the extended partition.", e.number), "");
        }
        if e.name.is_some() || e.guid.is_some() || e.set | e.clear != 0 || matches!(e.kind, Some(Kind::Guid(_))) {
            return no("style", "Names, GUIDs and attributes are only for GPT disks.", "");
        }
        let logical = (e.number as usize).checked_sub(5).and_then(|i| m.logical.get(i));
        let mut new = match logical {
            Some(l) => {
                let place = (l.ebr_lba, 1);
                let safe = extended.is_some_and(|x| x.0 <= l.ebr_lba && l.ebr_lba < x.0 + x.1) && !parts.iter().any(|p| overlap(place, (p.start / sector, p.length.div_ceil(sector))));
                if !safe || m.logical.iter().filter(|o| o.ebr_lba == l.ebr_lba).count() != 1 {
                    return no("table", "The table of the logical partitions is not at a safe place.", "Repair the table first.");
                }
                read_bytes(dev, l.ebr_lba * sector, sector as usize)?
            }
            None => zero.clone(),
        };
        let at = if logical.is_some() { 446 } else { 446 + (e.number as usize - 1) * 16 };
        let old = new[at + 4];
        if let Some(Kind::Mbr(k)) = e.kind {
            if forbidden(Kind::Mbr(k)) {
                return no("type", format!("Conqueror doesn't give a partition the type 0x{k:02x}."), "Choose another type.");
            }
            new[at + 4] = k;
        }
        match e.hidden {
            Some(true) if CAN_HIDE.contains(&old) => new[at + 4] = old | 0x10,
            Some(false) if CAN_HIDE.contains(&(old ^ 0x10)) => new[at + 4] = old ^ 0x10,
            Some(h) if !(CAN_HIDE.contains(&(old ^ 0x10)) && h || CAN_HIDE.contains(&old) && !h) => {
                return no("type", format!("The type 0x{old:02x} has no hidden form."), "Remove the drive letter instead.");
            }
            _ => {}
        }
        if let Some(on) = e.active {
            if logical.is_some() {
                return no("active", "Only a primary partition can be active.", "");
            }
            if on {
                (0..4).for_each(|i| new[446 + i * 16] = 0);
            }
            new[at] = if on { 0x80 } else { 0 };
        }
        match logical {
            Some(l) => chain.push(Put::new(l.ebr_lba * sector, new)),
            None => (zero, first) = (new, true),
        }
    }
    let mut stages = Vec::new();
    if !chain.is_empty() {
        stages.push(Stage::of(chain));
    }
    if first {
        stages.push(Stage::of(vec![Put::new(0, zero)]));
    }
    Ok(stages)
}

pub fn edit(dev: &dyn Dev, edits: &[Edit], random: &mut Random) -> Result<Made, Stop> {
    let t = understood(dev)?;
    let mut made = Made { zone: table::areas(dev), ..Default::default() };
    made.stages = if t.style == Style::Gpt {
        let (stages, again) = gpt(dev, &t, edits, random)?;
        if again {
            made.notes.push(("table", "An earlier change of these partitions stopped. This one completes it.".into()));
        }
        stages
    } else {
        mbr(dev, &t, edits)?
    };
    let parts = t.partitions(dev);
    for p in edits.iter().filter_map(|e| parts.iter().find(|p| p.n == e.number)) {
        made.parts.push(Out1 { number: p.n, start: p.start, length: p.length, ..Default::default() });
        made.steps.push(("table", p.n, p.start, p.length));
        made.locks.push((p.start, p.length));
    }
    made.steps.push(("check", 0, 0, 0));
    if edits.iter().any(|e| e.active.is_some() || e.kind.is_some() && parts.iter().any(|p| p.n == e.number && starts(p))) {
        made.notes.push(("boot", "A system on this disk may not start after the change.".into()));
    }
    Ok(made)
}

fn starts(p: &Partition) -> bool {
    p.mbr_type == Some(0xEF) || p.type_guid.is_some_and(|g| matches!(table::guid_name(&g), "EFI system" | "BIOS boot"))
}

/// The partition `n`. A disk without a table is partition 0.
fn partition(dev: &dyn Dev, n: u32) -> Result<(u64, u64), Stop> {
    let t = table::read(dev);
    if t.style == Style::None && n == 0 {
        return Ok((0, dev.size()));
    }
    let t = understood(dev)?;
    match t.partitions(dev).iter().find(|p| p.n == n) {
        Some(p) => Ok((p.start, p.length)),
        None => no("number", format!("The disk has no partition {n}."), ""),
    }
}

/// The serial number in the bytes of the volume: a number of `len` bytes, the lowest byte first.
fn wanted(serial: Option<&[u8]>, len: usize, old: &[u8], random: &mut Random) -> Result<[u8; 8], Stop> {
    let mut out = [0; 8];
    match serial {
        Some(s) if s.len() != len => return no("serial_form", format!("A serial number of this file system has {} hex digits.", len * 2), "Use the form that the volume shows now."),
        Some(s) => s.iter().rev().zip(&mut out).for_each(|(from, to)| *to = *from),
        None => {
            random(&mut out[..len])?;
            if out[..len] == *old || out == [0; 8] {
                out[0] ^= 0x5A;
            }
        }
    }
    Ok(out)
}

/// The changed sectors of a boot area: `backup` first, then `main`. Both are ranges in bytes of the partition.
fn boot_stages(part: &dyn Dev, new: &[u8], main: u64, backup: Option<(u64, u64)>) -> Vec<Stage> {
    let sector = u64::from(part.sector());
    let main = main.next_multiple_of(sector);
    let cut = |from: u64, to: u64| Put::new(from, new[from as usize..to as usize].to_vec());
    let mut stages = Vec::new();
    if let Some((at, len)) = backup {
        let (from, to) = ((at / sector * sector).max(main), (at + len).next_multiple_of(sector));
        if from < to {
            stages.push(Stage::of(vec![cut(from, to)]));
        }
    }
    stages.push(Stage::of(vec![cut(0, main)]));
    stages
}

type Volume = (&'static str, u64, Vec<Stage>);

/// NTFS, FAT and exFAT: the number in the boot sector and in its copy. None: another file system.
fn boot_serial(part: &dyn Dev, serial: Option<&[u8]>, random: &mut Random, notes: &mut Vec<(&'static str, String)>) -> Result<Option<Volume>, Stop> {
    let sector = u64::from(part.sector());
    let boot = read_bytes(part, 0, 512)?;
    let damaged = |what: &str| no("volume", format!("The file system is damaged: {what}."), "Check the volume first.");
    let bps = u64::from(u16le(&boot, 11));
    if &boot[3..11] == b"NTFS    " {
        if !(512..=4096).contains(&bps) || !bps.is_power_of_two() {
            return damaged("its sector size is not valid");
        }
        let volume = u64le(&boot, 0x28).checked_add(1).and_then(|s| s.checked_mul(bps)).filter(|v| *v <= part.size() && *v > 32 * sector.max(bps));
        let Some(volume) = volume else { return damaged("its size is not valid") };
        let new = wanted(serial, 8, &boot[0x48..0x50], random)?;
        let mut head = read_bytes(part, 0, sector as usize)?;
        let at = volume - bps;
        let from = at / sector * sector;
        let mut end = read_bytes(part, from, sector.max(bps) as usize)?;
        let skip = (at - from) as usize;
        let copy = &end[skip..];
        let has_copy = copy.len() >= 512 && &copy[3..11] == b"NTFS    " && u64le(copy, 0x28) == u64le(&boot, 0x28);
        ids::apply(&mut head, has_copy.then_some(&mut end[skip..]), Some(new), (0, 0));
        let mut stages = Vec::new();
        if has_copy {
            stages.push(Stage::of(vec![Put::new(from, end)]));
        } else {
            notes.push(("volume", "The copy of the boot sector is not at its place, so only the main one changes.".into()));
        }
        stages.push(Stage::of(vec![Put::new(0, head)]));
        return Ok(Some(("ntfs", volume, stages)));
    }
    if &boot[3..11] == b"EXFAT   " {
        let shift = boot[108];
        if !(9..=12).contains(&shift) {
            return damaged("its sector size is not valid");
        }
        let region = 12u64 << shift;
        let volume = u64le(&boot, 72).checked_mul(1 << shift).filter(|v| *v <= part.size() && *v >= 4 * region);
        let Some(volume) = volume else { return damaged("its size is not valid") };
        let new = wanted(serial, 4, &boot[100..104], random)?;
        let mut head = read_bytes(part, 0, (2 * region).next_multiple_of(sector) as usize)?;
        let has_copy = head[region as usize..][3..11] == *b"EXFAT   ";
        ids::apply(&mut head, None, Some(new), (0, 0));
        if !has_copy {
            notes.push(("volume", "The copy of the boot sectors is damaged, so only the main ones change.".into()));
        }
        return Ok(Some(("exfat", volume, boot_stages(part, &head, region, has_copy.then_some((region, region))))));
    }
    // the first KiB of an ext file system can have anything
    if u16le(&boot, 510) != 0xAA55 || !fat::looks_like(&boot) || u16le(&read_bytes(part, 1024 + 56, 2)?, 0) == 0xEF53 {
        return Ok(None);
    }
    let fat32 = u16le(&boot, 22) == 0;
    let at = if fat32 { 67 } else { 39 };
    if !matches!(boot[at - 1], 0x28 | 0x29) {
        return no("fs", "This FAT volume has no serial number.", "");
    }
    let sectors = if u16le(&boot, 19) != 0 { u64::from(u16le(&boot, 19)) } else { u64::from(u32le(&boot, 32)) };
    let volume = sectors * bps;
    let reserved = u64::from(u16le(&boot, 14)) * bps;
    if volume > part.size() || volume < reserved + 512 {
        return damaged("its size is not valid");
    }
    let new = wanted(serial, 4, &boot[at..at + 4], random)?;
    let backup = Some(u64::from(u16le(&boot, 50)) * bps).filter(|b| fat32 && *b > 0 && b + 512 <= reserved);
    let mut head = read_bytes(part, 0, backup.map_or(512, |b| b + 512).next_multiple_of(sector) as usize)?;
    let backup = backup.filter(|b| u16le(&head[*b as usize..], 510) == 0xAA55 && fat::looks_like(&head[*b as usize..]));
    if fat32 && backup.is_none() {
        notes.push(("volume", "The copy of the boot sector is not at its place, so only the main one changes.".into()));
    }
    ids::apply(&mut head, None, Some(new), (0, 0));
    let clusters = sectors.saturating_sub((reserved / bps) + u64::from(boot[16]) * u64::from(u16le(&boot, 22)) + (u64::from(u16le(&boot, 17)) * 32).div_ceil(bps)) / u64::from(boot[13]);
    let name = if fat32 { "fat32" } else if clusters < 4085 { "fat12" } else { "fat16" };
    Ok(Some((name, volume, boot_stages(part, &head, 512, backup.map(|b| (b, 512))))))
}

/// True when the group `g` has a copy of the superblock.
fn has_super(sb: &[u8], g: u64) -> bool {
    let power = |of: u64| {
        let mut p = of;
        while p < g {
            p *= of;
        }
        p == g
    };
    if u32le(sb, 0x5C) & 0x200 != 0 {
        g == 0 || g == u64::from(u32le(sb, 0x24C)) || g == u64::from(u32le(sb, 0x250))
    } else {
        u32le(sb, 0x64) & 1 == 0 || g <= 1 || power(3) || power(5) || power(7)
    }
}

/// ext2, ext3 and ext4: the UUID in each superblock.
fn ext_serial(part: &dyn Dev, serial: Option<&[u8]>, random: &mut Random) -> Result<Option<Volume>, Stop> {
    let sector = u64::from(part.sector());
    if part.size() < 64 * 1024 {
        return Ok(None);
    }
    let sb = read_bytes(part, 1024, 1024)?;
    if u16le(&sb, 56) != 0xEF53 {
        return Ok(None);
    }
    let (compat, incompat, ro) = (u32le(&sb, 0x5C), u32le(&sb, 0x60), u32le(&sb, 0x64));
    if incompat & 0x8 != 0 || compat & 0x4 != 0 && u32le(&sb, 0xE0) == 0 {
        return no("fs", "This file system has its journal on another device.", "Use tune2fs for it.");
    }
    if incompat & 0x4 != 0 {
        return no("volume", "The journal of the file system has changes that are not in place yet.", "Mount it and unmount it, then try again.");
    }
    let sums = ro & 0x400 != 0;
    if sums && incompat & 0x2000 == 0 || !sums && ro & 0x10 != 0 || compat & 0x800 != 0 {
        return no("uuid_sums", "The checksums or the encryption of this file system use its UUID, so a new one would make it damaged.", "Use tune2fs -U, which writes all checksums again.");
    }
    let damaged = |what: &str| no("volume", format!("The file system is damaged: {what}."), "Run e2fsck first.");
    let log = u32le(&sb, 24);
    let per = u64::from(u32le(&sb, 32));
    let first = u64::from(u32le(&sb, 20));
    if log > 6 || per < 256 || first > 1 {
        return damaged("its superblock is not valid");
    }
    let bs = 1024u64 << log;
    let blocks = u64::from(u32le(&sb, 4)) | if incompat & 0x80 != 0 { u64::from(u32le(&sb, 0x150)) << 32 } else { 0 };
    let Some(volume) = blocks.checked_mul(bs).filter(|v| *v <= part.size() && blocks > first) else { return damaged("its size is not valid") };
    let groups = (blocks - first).div_ceil(per);
    let mut uuid = [0u8; 16];
    match serial {
        Some(s) if s.len() == 16 => uuid.copy_from_slice(s),
        Some(_) => return no("serial_form", "The UUID of this file system has 32 hex digits.", "Use the form that the volume shows now."),
        None => {
            random(&mut uuid)?;
            uuid[6] = uuid[6] & 0x0F | 0x40;
            uuid[8] = uuid[8] & 0x3F | 0x80;
        }
    }
    // the values that are the same in each superblock
    let facts = |s: &[u8]| (u16le(s, 56), u32le(s, 0), u32le(s, 4), u32le(s, 24), u32le(s, 32), u32le(s, 40), u32le(s, 0x150));
    let good = |s: &[u8], id: &[u8]| {
        let mut s = s.to_vec();
        s[0x68..0x78].copy_from_slice(id);
        !crc32c(&s[..1020]) == u32le(&s, 1020)
    };
    let mut copies: Vec<(u64, Vec<u8>)> = Vec::new();
    for g in (1..groups).filter(|g| has_super(&sb, *g)) {
        if copies.len() >= 4096 {
            return no("fs", "This file system has too many copies of its superblock.", "Use tune2fs for it.");
        }
        let at = (first + g * per) * bs;
        if at + 1024 > volume {
            return damaged("a copy of its superblock is not on the volume");
        }
        let copy = read_bytes(part, at, 1024)?;
        if facts(&copy) != facts(&sb) {
            return damaged("a copy of its superblock is not good");
        }
        copies.push((at, copy));
    }
    // an earlier run can have stopped between the two halves of the main superblock: the UUID of its copies is the right one then
    if sums && !good(&sb, &sb[0x68..0x78]) && !copies.iter().any(|c| good(&sb, &c.1[0x68..0x78])) {
        return damaged("the checksum of its superblock is not correct");
    }
    let change = |mut s: Vec<u8>| {
        s[0x68..0x78].copy_from_slice(&uuid);
        if sums {
            let sum = !crc32c(&s[..1020]);
            s[1020..1024].copy_from_slice(&sum.to_le_bytes());
        }
        s
    };
    // the full sectors around a superblock
    let put = |at: u64, s: Vec<u8>| -> Result<Put, Stop> {
        let from = at / sector * sector;
        let mut b = read_bytes(part, from, ((at + 1024).next_multiple_of(sector) - from) as usize)?;
        b[(at - from) as usize..(at - from) as usize + 1024].copy_from_slice(&s);
        Ok(Put::new(from, b))
    };
    let mut stages = Vec::new();
    if !copies.is_empty() {
        stages.push(Stage::of(copies.into_iter().map(|(at, s)| put(at, change(s))).collect::<Result<_, _>>()?));
    }
    let new = change(sb);
    if sector == 512 {
        // first the half with the checksum, then the half with the UUID: see `good` above
        stages.push(Stage::of(vec![Put::new(1536, new[512..].to_vec())]));
        stages.push(Stage::of(vec![Put::new(1024, new[..512].to_vec())]));
    } else {
        stages.push(Stage::of(vec![put(1024, new)?]));
    }
    let name = if incompat & 0x2C0 != 0 || ro & 0x478 != 0 { "ext4" } else if compat & 4 != 0 { "ext3" } else { "ext2" };
    Ok(Some((name, volume, stages)))
}

pub fn serial(dev: &dyn Dev, n: u32, serial: Option<&[u8]>, random: &mut Random) -> Result<Made, Stop> {
    let (start, length) = partition(dev, n)?;
    if length < 64 * 1024 {
        return no("fs", "The partition has no file system that Conqueror knows.", "");
    }
    let part = Part { dev, start, length };
    let mut made = Made { zone: vec![(start, length)], locks: vec![(start, length)], ..Default::default() };
    let found = match boot_serial(&part, serial, random, &mut made.notes)? {
        Some(v) => Some(v),
        None => ext_serial(&part, serial, random)?,
    };
    let Some((fs, size, mut stages)) = found else { return no("fs", "The partition has no serial number that Conqueror can change.", "Use the tool of its file system.") };
    for p in stages.iter_mut().flat_map(|s| &mut s.puts) {
        p.at += start;
    }
    made.stages = stages;
    made.parts.push(Out1 { number: n, start, length, min: 0, fs: Some(fs), fs_size: size });
    made.steps = vec![("serial", n, start, length), ("check", 0, 0, 0)];
    Ok(made)
}
