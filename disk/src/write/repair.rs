//! The repairs: a found partition goes into the table, a GPT or a file system gets its damaged part from a copy, and an MBR gets its start
//! code. `repair_fs.rs` has the file systems. No data is lost: each repair writes only sectors that differ, and first saves the old
//! bytes of these sectors in a file on another disk (`undo`). The operation `undo` puts them back.
//!
//! A repair needs a proof before it writes: the new bytes must lead to a structure that is really there. Without a proof it refuses.
use std::io::Write;
use std::path::Path;
use std::sync::Arc;

use serde_json::{json, Map, Value};

use super::change::{no, overlap, understood, Made, Out1, Put, Random, Stage, Stop};
use super::dev::{Fence, Sys};
use super::edit::{self, Kind};
use super::request::{number, text};
use super::tables::{self, Entry};
use super::{dynamic, repair_fs};
use crate::dev::{read_bytes, Dev};
use crate::fs::u32le;
use crate::image::hex;
use crate::job::Fail;
use crate::table::{self, crc32, Style};

/// The most bytes that one repair changes, so the file with the old bytes stays small.
pub const MOST: u64 = 16 << 20;
/// The largest file that `undo` reads.
const MOST_FILE: u64 = 80 << 20;

#[derive(Debug, Clone)]
pub enum What {
    Add { start: u64, length: u64, kind: Option<Kind> },
    /// Some(true): keep the main table. Some(false): keep the copy.
    Gpt { keep: Option<bool> },
    Boot { values: bool },
    Code,
    Mirror,
    Fat,
    Super,
    /// A dynamic disk becomes a basic one (dynamic.rs). `gpt`: with a GPT in the place of its MBR.
    Dynamic { gpt: bool },
    Undo,
}

#[derive(Debug, Clone)]
pub struct Repair {
    pub what: What,
    /// The partition of the request, for the repairs of a file system.
    pub number: u32,
    pub start: Option<u64>,
    /// The file for the old bytes. For `What::Undo`: the file to read.
    pub file: String,
}

/// The operations, with the members that each one has.
pub const OPS: &[(&str, &[&str])] = &[
    ("table_add", &["start", "length", "type", "undo"]),
    ("gpt_repair", &["keep", "undo"]),
    ("boot_repair", &["number", "start", "from", "undo"]),
    ("mbr_code", &["undo"]),
    ("mft_mirror", &["number", "start", "undo"]),
    ("fat_repair", &["number", "start", "undo"]),
    ("ext4_super", &["number", "start", "undo"]),
    ("to_basic", &["style", "undo"]),
    ("undo", &["file"]),
];

pub fn parse(op: &str, o: &Map<String, Value>) -> Result<Repair, Fail> {
    let get = |k: &str| o.get(k).unwrap_or(&Value::Null);
    let what = match op {
        "table_add" => {
            let kind = match get("type") {
                Value::Null => None,
                t => Some(edit::kind(&text(t, "type")?).ok_or_else(|| Fail::protocol("`type` is not a GUID or a number such as 0x07."))?),
            };
            What::Add { start: number(get("start"), "start")?, length: number(get("length"), "length")?, kind }
        }
        "gpt_repair" => What::Gpt {
            keep: match get("keep") {
                Value::Null => None,
                k if k == "main" => Some(true),
                k if k == "backup" => Some(false),
                _ => return Err(Fail::protocol("`keep` is not null, main or backup.")),
            },
        },
        "boot_repair" => What::Boot {
            values: match get("from").as_str() {
                Some("backup") => false,
                Some("values") => true,
                _ => return Err(Fail::protocol("`from` is not backup or values.")),
            },
        },
        "mbr_code" => What::Code,
        "mft_mirror" => What::Mirror,
        "fat_repair" => What::Fat,
        "ext4_super" => What::Super,
        "to_basic" => What::Dynamic {
            gpt: match get("style") {
                Value::Null => false,
                s if s == "gpt" => true,
                _ => return Err(Fail::protocol("`style` is not null or gpt.")),
            },
        },
        _ => What::Undo,
    };
    let of_volume = matches!(what, What::Boot { .. } | What::Mirror | What::Fat | What::Super);
    let n = if of_volume { u32::try_from(number(get("number"), "number")?).map_err(|_| Fail::protocol("A partition number is too large."))? } else { 0 };
    let start = if of_volume { o.get("start").map(|v| number(v, "start")).transpose()? } else { None };
    let file = text(get(if matches!(what, What::Undo) { "file" } else { "undo" }), "undo")?;
    if !Path::new(&file).is_absolute() || file.starts_with("\\\\") || file.starts_with("//") || file.contains('\0') {
        return Err(Fail::protocol("The file for the old bytes needs a full path on a local disk."));
    }
    Ok(Repair { what, number: n, start, file })
}

/// The new bytes of a range, as the sectors that differ from the disk. A sector that the disk can't read differs too.
pub fn differ(dev: &dyn Dev, at: u64, new: &[u8]) -> Result<Vec<Put>, Stop> {
    let sector = dev.sector() as usize;
    if at % sector as u64 != 0 || new.len() % sector != 0 {
        return Err(Fail::new("engine", "A repair is not in whole sectors.").into());
    }
    let old = read_bytes(dev, at, new.len()).ok();
    let mut puts: Vec<Put> = Vec::new();
    let mut run: Option<usize> = None;
    let end = new.len() / sector;
    for i in 0..=end {
        let same = i == end || {
            let r = i * sector..(i + 1) * sector;
            match &old {
                Some(o) => o[r.clone()] == new[r],
                None => read_bytes(dev, at + r.start as u64, sector).is_ok_and(|o| o == new[r]),
            }
        };
        match (same, run) {
            (false, None) => run = Some(i),
            (true, Some(from)) => {
                puts.push(Put::new(at + (from * sector) as u64, new[from * sector..i * sector].to_vec()));
                run = None;
            }
            _ => {}
        }
    }
    Ok(puts)
}

/// The partition of a request: (its number in the table, start, length). A disk without a table is partition 0.
fn place(dev: &dyn Dev, r: &Repair) -> Result<(u32, u64, u64), Stop> {
    if table::read(dev).style == Style::None && r.number == 0 && r.start.unwrap_or(0) == 0 {
        return Ok((0, 0, dev.size()));
    }
    let t = understood(dev)?;
    let list = t.partitions(dev);
    let own: Vec<_> = list.iter().filter(|p| r.start.map_or(p.n == r.number, |s| p.start == s)).collect();
    match own[..] {
        [p] => Ok((p.n, p.start, p.length)),
        _ => no("number", format!("The disk has no partition {} there.", r.number), ""),
    }
}

/// What a repair does to this disk. It only reads.
pub fn make(r: &Repair, dev: &Arc<dyn Dev>, random: &mut Random) -> Result<Made, Stop> {
    let mut made = match &r.what {
        What::Add { start, length, kind } => add(dev, *start, *length, *kind, random)?,
        What::Gpt { keep } => gpt(dev, *keep)?,
        What::Code => code(&**dev)?,
        What::Undo => undo(dev, &r.file)?,
        What::Dynamic { gpt } => dynamic::make(dev, *gpt, random)?,
        What::Boot { .. } | What::Mirror | What::Fat | What::Super => {
            let (n, start, length) = place(&**dev, r)?;
            let sector = u64::from(dev.sector());
            if start % sector != 0 || start.checked_add(length).is_none_or(|e| e > dev.size()) {
                return no("table", "The partition is not on the disk.", "Repair the table first.");
            }
            let part: Arc<dyn Dev> = Arc::new(crate::dev::Window::new(dev.clone(), start, length / sector * sector));
            let fix = repair_fs::make(&r.what, &part, start / sector, random)?;
            let mut made = Made { zone: vec![(start, length)], locks: vec![(start, length)], notes: fix.notes, ..Default::default() };
            for (at, new) in fix.stages {
                let puts = differ(&*part, at, &new)?.into_iter().map(|p| Put { at: start + p.at, ..p }).collect();
                made.stages.push(Stage::of(puts));
            }
            made.steps.push((fix.step, n, start, length));
            made.parts.push(Out1 { number: if r.start.is_some() { r.number } else { n }, start, length, fs: Some(fix.fs), fs_size: length, ..Default::default() });
            made
        }
    };
    made.stages.retain(|s| !s.puts.is_empty());
    let total: u64 = made.stages.iter().flat_map(|s| &s.puts).map(Put::len).sum();
    if total == 0 {
        return no("good", "There is nothing to repair here.", "");
    }
    if total > MOST {
        return no("size", format!("This repair changes {total} bytes. Conqueror repairs at most {MOST} bytes at one time."), "Copy the files to another disk with Recover files.");
    }
    made.steps.push(("check", 0, 0, 0));
    Ok(made)
}

/// Why this change needs a disk that no volume of the system uses (`offline` in the plan). The driver for dynamic volumes keeps the old volumes until the disk goes
/// offline. With the new table, the system would open the same file system two times and damage it.
pub fn refuse_mounted(made: &Made, facts: &super::dev::Facts) -> Option<&'static str> {
    (made.info["offline"] == true && !facts.mounted.is_empty()).then_some("The system uses the volumes of this disk.")
}

/// Why the old bytes can't go into this file. None: they can.
pub fn refuse_file(r: &Repair, sys: &dyn Sys, disk: &str) -> Option<&'static str> {
    let path = Path::new(&r.file);
    let folder = path.parent().filter(|f| f.is_dir());
    let on_disk = |p: &Path| p.to_str().is_none_or(|p| sys.same(p, disk) || !sys.holds(p, disk).is_empty());
    if matches!(r.what, What::Undo) {
        return on_disk(path).then_some("The file with the old bytes is on the disk of the repair. Move it to another disk.");
    }
    match folder {
        None => Some("The folder for the old bytes isn't there."),
        Some(_) if path.symlink_metadata().is_ok() => Some("The file for the old bytes is there already."),
        Some(f) if on_disk(f) => Some("The old bytes must go to another disk."),
        _ => None,
    }
}

/// Bytes that tell a disk and its volume from others, and that no system changes in its usual work: the disk ID, and the serial number or
/// the UUID of the volume that starts at `volume`. `read` gives one sector, or None for a sector that the repair changes.
fn marks(read: &dyn Fn(u64) -> Option<Vec<u8>>, sector: u64, volume: Option<u64>) -> Vec<(u64, Vec<u8>)> {
    let part = |at: u64, len: usize| Some(read(at / sector * sector)?.get((at % sector) as usize..)?.get(..len)?.to_vec());
    let mut list = Vec::new();
    if part(510, 2).is_some_and(|b| b == [0x55, 0xAA]) {
        list.push((440, 4));
    }
    if part(sector, 8).is_some_and(|b| b == b"EFI PART") {
        list.push((sector + 56, 16));
    }
    if let Some(start) = volume {
        if part(start + 510, 2).is_some_and(|b| b == [0x55, 0xAA]) {
            list.push(match part(start, 90).unwrap_or_default() {
                b if b.get(3..11) == Some(b"NTFS    ") => (start + 72, 8),
                b if b.get(3..11) == Some(b"EXFAT   ") => (start + 100, 4),
                b if b.get(82..87) == Some(b"FAT32") => (start + 67, 4),
                _ => (start + 39, 4),
            });
        }
        if part(start + 1024 + 56, 2).is_some_and(|b| b == [0x53, 0xEF]) {
            list.push((start + 1024 + 104, 16));
        }
    }
    list.into_iter().filter_map(|(at, len)| Some((at, part(at, len)?))).collect()
}

/// Saves the old bytes of all sectors that the repair writes. The first write to the disk comes only after this file is on its own disk.
pub fn keep_old(r: &Repair, fence: &Fence, made: &Made) -> Result<(), Fail> {
    if matches!(r.what, What::Undo) {
        return Ok(());
    }
    let sector = fence.sector() as usize;
    let mut areas = Vec::new();
    for p in made.stages.iter().flat_map(|s| &s.puts) {
        let super::change::Data::Bytes(new) = &p.data else { return Err(Fail::new("engine", "A repair writes only bytes.")) };
        let old = match fence.read(p.at, new.len()) {
            Ok(b) => vec![(0, b.to_vec())],
            // a sector that the disk can't read has no old bytes
            Err(_) => (0..new.len() / sector).filter_map(|i| Some((i * sector, fence.read(p.at + (i * sector) as u64, sector).ok()?.to_vec()))).collect(),
        };
        for (at, data) in old {
            areas.push(json!({"offset": p.at + at as u64, "data": hex(&data), "new": hex(&new[at..at + data.len()])}));
        }
    }
    let written: Vec<(u64, u64)> = made.stages.iter().flat_map(|s| &s.puts).map(|p| (p.at, p.len())).collect();
    let of_volume = matches!(r.what, What::Boot { .. } | What::Mirror | What::Fat | What::Super);
    let volume = made.zone.first().filter(|_| of_volume).map(|z| z.0);
    let one = |at: u64| Some(at).filter(|at| !written.iter().any(|w| overlap(*w, (*at, sector as u64)))).and_then(|at| fence.read(at, sector).ok()).map(|b| b.to_vec());
    let own = marks(&one, sector as u64, volume);
    let own: Vec<Value> = own.iter().map(|(at, b)| json!({"offset": at, "data": hex(b)})).collect();
    let body = json!({"v": 1, "kind": "undo", "sector": fence.sector(), "size": fence.size(), "marks": own, "areas": areas}).to_string();
    let bad = |e: std::io::Error| Fail::new("undo", format!("Conqueror can't save the old bytes, so it changed nothing: {e}"));
    let mut f = std::fs::OpenOptions::new().write(true).create_new(true).open(&r.file).map_err(bad)?;
    f.write_all(body.as_bytes()).and_then(|()| f.sync_all()).map_err(|e| {
        // this file is new and not complete, and it must not stop the next try
        drop(f);
        let _ = std::fs::remove_file(&r.file);
        bad(e)
    })
}

/// Puts the old bytes of a repair back. Each sector must have the bytes of the repair, or the old ones when the repair or an earlier `undo` stopped.
fn undo(disk: &Arc<dyn Dev>, file: &str) -> Result<Made, Stop> {
    let dev = &**disk;
    let damaged = || no("file", "The file with the old bytes is damaged, or it is not from Conqueror.", "");
    let data = match std::fs::metadata(file).ok().filter(|m| m.is_file() && m.len() <= MOST_FILE).and_then(|_| std::fs::read(file).ok()) {
        Some(d) => d,
        None => return no("file", "Conqueror can't read the file with the old bytes.", ""),
    };
    let Ok(v) = serde_json::from_slice::<Value>(&data) else { return damaged() };
    if v["v"] != 1 || v["kind"] != "undo" {
        return damaged();
    }
    let sector = dev.sector() as usize;
    if v["size"] != dev.size() || v["sector"] != dev.sector() {
        return no("other_disk", "The file with the old bytes is from another disk.", "");
    }
    // two disks of one kind can have the same size and the same bytes at these places
    let Some(own) = v["marks"].as_array() else { return damaged() };
    for m in own {
        let (Some(at), Some(b)) = (m["offset"].as_u64(), m["data"].as_str().and_then(super::change::bytes_of)) else { return damaged() };
        if b.len() > 64 || at.checked_add(64).is_none_or(|e| e > dev.size()) {
            return damaged();
        }
        if read_bytes(dev, at, b.len())? != b {
            return no("other_disk", "The file with the old bytes is from another disk or another volume.", "");
        }
    }
    let mut made = Made::default();
    let mut puts = Vec::new();
    for a in v["areas"].as_array().map_or(&[][..], Vec::as_slice) {
        let get = |k: &str| a[k].as_str().and_then(super::change::bytes_of);
        let (Some(at), Some(old), Some(new)) = (a["offset"].as_u64(), get("data"), get("new")) else { return damaged() };
        if old.len() != new.len() || old.len() % sector != 0 || at % sector as u64 != 0 || at.checked_add(old.len() as u64).is_none_or(|e| e > dev.size()) {
            return damaged();
        }
        let now = read_bytes(dev, at, old.len())?;
        let parts = now.chunks(sector).zip(old.chunks(sector).zip(new.chunks(sector)));
        if parts.clone().any(|(n, (o, w))| n != o && n != w) {
            return no("changed", "These sectors changed after the repair, so the old bytes don't fit any more.", "");
        }
        puts.extend(differ(dev, at, &old)?);
        made.zone.push((at, old.len() as u64));
    }
    made.stages = vec![Stage::of(puts)];
    let t = table::read(dev);
    let areas = t.areas(dev);
    // the way back to a dynamic disk
    if made.stages[0].puts.iter().any(|p| p.at == 0 || p.at == sector as u64) {
        let parts = made.stages[0].puts.iter().filter_map(|p| if let super::change::Data::Bytes(b) = &p.data { Some((p.at, b.clone())) } else { None }).collect();
        let old = crate::recover::patch::Patch::new(disk.clone(), parts);
        if dynamic::is(&table::read(&old)) {
            made.info = json!({"offline": true});
        }
    }
    for p in t.partitions(dev) {
        let own = (p.start, p.length);
        // the table tells where all partitions are
        if made.zone.iter().any(|z| overlap(*z, own) || areas.iter().any(|a| overlap(*z, *a))) {
            made.locks.push(own);
        }
    }
    made.steps.push(("undo", 0, 0, 0));
    Ok(made)
}

/// The type of a partition for a file system: (GPT, MBR).
pub fn kind_for(fs: &str) -> ([u8; 16], u8) {
    let guid = |t: &str| super::change::guid_of(t).unwrap_or(super::kinds::BASIC);
    match fs {
        "fat12" => (super::kinds::BASIC, 0x01),
        "fat16" => (super::kinds::BASIC, 0x0E),
        "fat32" => (super::kinds::BASIC, 0x0C),
        "swap" => (guid("0657fd6d-a4ab-43c4-84e5-0933c84b4f4f"), 0x82),
        "luks" => (guid("ca7d7ccb-63ed-4c53-861c-1742536059cc"), 0x83),
        "hfsplus" => (guid("48465300-0000-11aa-aa11-00306543ecac"), 0xAF),
        "apfs" => (guid("7c3457ef-0000-11aa-aa11-00306543ecac"), 0xAF),
        "ext2" | "ext3" | "ext4" | "btrfs" | "xfs" => (guid("0fc63daf-8483-4772-8e79-3d69d8477de4"), 0x83),
        _ => (super::kinds::BASIC, 0x07),
    }
}

/// True when the disk is one volume without a table: a file system, an encrypted volume or a part of LVM. A table would go over its start.
fn one_volume(dev: &Arc<dyn Dev>) -> bool {
    let get = |at: u64| read_bytes(&**dev, at, 512).unwrap_or_default();
    get(0).get(3..11) == Some(b"-FVE-FS-")
        || (0..4).any(|n| get(n * 512).starts_with(b"LABELONE"))
        // the mark of an old swap space is not a volume with data
        || crate::recover::parts::at(dev, 0).is_some_and(|f| f.fs != "swap")
}

/// A found partition as a new entry. The file system must start there, and its end must be in the range.
fn add(dev: &Arc<dyn Dev>, start: u64, length: u64, kind: Option<Kind>, random: &mut Random) -> Result<Made, Stop> {
    let sector = u64::from(dev.sector());
    let sectors = dev.size() / sector;
    let whole = start > 0 && length > 0 && start % sector == 0 && length % sector == 0;
    let Some(end) = start.checked_add(length).filter(|e| whole && *e <= dev.size()) else { return no("place", "The partition is not in whole sectors, or it is not on the disk.", "") };
    if kind.is_some_and(edit::forbidden) {
        return no("type", "Conqueror doesn't give a partition this type.", "Choose another type.");
    }
    let Some(found) = crate::recover::parts::at(dev, start) else {
        return no("fs", "Conqueror finds no file system at this place.", "Look for lost partitions again.");
    };
    // LUKS does not save its length
    if found.fs != "luks" && found.length > length {
        return no("fs", format!("The file system there has {} bytes. It doesn't fit into the partition.", found.length), "");
    }
    let t = table::read(&**dev);
    let own = kind_for(found.fs);
    let mut made = Made { locks: vec![(start, length)], zone: t.areas(&**dev), ..Default::default() };
    let hit = |list: &[table::Partition]| list.iter().find(|p| overlap((p.start, p.length), (start, length))).map(|p| p.n);
    let (first, last) = (start / sector, end / sector - 1);
    let mut number = 1;
    if t.style == Style::None {
        let head = crate::boot::look(&**dev);
        if head.is_some_and(|b| b.main_ok || matches!(b.copy, "same" | "different")) || one_volume(dev) {
            return no("table", "The disk has one file system and no partition table. A table would damage it.", "");
        }
        let zero = read_bytes(&**dev, 0, sector as usize)?;
        let list = tables::Gpt::list_sectors(128, 128, sector);
        let room = first >= 2 + list && last + 1 + list < sectors;
        // a GPT also takes the last sectors of the disk. Bytes there, or behind sector 0, can be of another lost partition or of a start program
        let free = |from: u64, head: u64| {
            let b = read_bytes(&**dev, from * sector, ((1 + list) * sector) as usize).unwrap_or_default();
            let gpt = read_bytes(&**dev, head * sector, 8).is_ok_and(|h| h == b"EFI PART");
            gpt || !b.is_empty() && b.iter().all(|x| *x == 0)
        };
        let as_gpt = match kind {
            Some(Kind::Guid(_)) => true,
            Some(Kind::Mbr(_)) => false,
            None => room && free(1, 1) && free(sectors - 1 - list, sectors - 1),
        };
        if as_gpt && !room {
            return no("place", "A GPT has no space before or after this partition.", "Use a type of an MBR disk, for example 0x07.");
        }
        if !as_gpt && end / sector > u64::from(u32::MAX) {
            return no("place", "The partition is too far from the start of the disk for an MBR.", "Use a type of a GPT disk.");
        }
        let mut e = Entry { n: 1, start, length, type_guid: own.0, mbr_type: own.1, ..Default::default() };
        match kind {
            Some(Kind::Guid(g)) => e.type_guid = g,
            Some(Kind::Mbr(k)) => e.mbr_type = k,
            None => {}
        }
        let stages = if as_gpt {
            e.guid = super::change::new_guid(random)?;
            made.zone = vec![(0, (2 + list) * sector), ((sectors - 1 - list) * sector, (1 + list) * sector)];
            tables::Gpt { disk_guid: super::change::new_guid(random)?, count: 128, size: 128, first: 2 + list, last: sectors - 2 - list, entries: vec![e] }.new_disk(sectors * sector, sector, &zero[..440])
        } else {
            let mut id = [0; 4];
            random(&mut id)?;
            made.zone = vec![(0, sector)];
            vec![vec![(0, tables::mbr_sector(sector, &zero[..440], u32::from_le_bytes(id), &[e]))]]
        };
        for s in stages {
            let mut puts = Vec::new();
            for (at, b) in s {
                puts.extend(differ(&**dev, at, &b)?);
            }
            made.stages.push(Stage::of(puts));
        }
        made.notes.push(("new_table", format!("The disk gets a new {} partition table.", if as_gpt { "GPT" } else { "MBR" })));
    } else {
        let t = understood(&**dev)?;
        if let Some(n) = hit(&t.partitions(&**dev)) {
            return no("overlap", format!("Partition {n} uses a part of this place."), "Remove that partition from the table first, if it is wrong.");
        }
        if t.style == Style::Gpt {
            let h = t.gpt().map(|g| g.header.clone()).unwrap_or_default();
            if first < h.first_usable || last > h.last_usable {
                return no("place", "The partition is outside of the space that the GPT gives to partitions.", "Repair the table first.");
            }
            let kind = match kind {
                None => own.0,
                Some(Kind::Guid(g)) => g,
                Some(Kind::Mbr(_)) => return no("style", "A type such as 0x07 is only for MBR disks.", ""),
            };
            let guid = super::change::new_guid(random)?;
            (made.stages, number) = edit::gpt_add(&**dev, &t, |e| {
                e[..16].copy_from_slice(&kind);
                e[16..32].copy_from_slice(&guid);
                e[32..40].copy_from_slice(&first.to_le_bytes());
                e[40..48].copy_from_slice(&last.to_le_bytes());
            })?;
        } else {
            let m = t.mbr.clone().unwrap_or_default();
            let extended = m.entries.iter().find(|e| e.used() && e.extended());
            if extended.is_some_and(|e| overlap((u64::from(e.first_lba) * sector, u64::from(e.sectors) * sector), (start, length))) {
                return no("overlap", "The place is in the extended partition. Conqueror doesn't add logical partitions.", "Copy the files with Recover files.");
            }
            let Some(slot) = m.entries.iter().position(|e| e.kind == 0) else { return no("full", "The MBR has four partitions already.", "Copy the files with Recover files.") };
            if end / sector > u64::from(u32::MAX) {
                return no("place", "The partition is too far from the start of the disk for an MBR.", "");
            }
            let mbr_type = match kind {
                None => own.1,
                Some(Kind::Mbr(k)) => k,
                Some(Kind::Guid(_)) => return no("style", "A GUID as type is only for GPT disks.", ""),
            };
            number = slot as u32 + 1;
            let mut zero = read_bytes(&**dev, 0, sector as usize)?;
            let one = tables::mbr_sector(sector, &[], 0, &[Entry { n: number, start, length, mbr_type, ..Default::default() }]);
            let at = 446 + slot * 16;
            zero[at..at + 16].copy_from_slice(&one[at..at + 16]);
            made.stages = vec![Stage::of(differ(&**dev, 0, &zero)?)];
        }
    }
    made.steps.push(("table", number, start, length));
    made.parts.push(Out1 { number, start, length, fs: Some(found.fs), fs_size: found.length, ..Default::default() });
    Ok(made)
}

/// One good copy of a GPT with the bytes of its header and its list.
struct Good {
    g: table::Gpt,
    header: Vec<u8>,
    list: Vec<u8>,
}

fn good_gpt(dev: &dyn Dev, g: Option<table::Gpt>) -> Option<Good> {
    let g = g.filter(table::Gpt::ok)?;
    let sector = u64::from(dev.sector());
    let sectors = dev.size() / sector;
    let h = &g.header;
    let fine = (128..=4096).contains(&h.entry_size) && (1..=1024).contains(&h.entry_count) && h.first_usable > 2 && h.first_usable <= h.last_usable;
    let mut ranges: Vec<(u64, u64)> = g.entries.iter().map(|e| (e.first_lba, e.last_lba)).collect();
    ranges.sort_unstable();
    let apart = ranges.windows(2).all(|w| w[0].1 < w[1].0);
    let inside = ranges.iter().all(|r| r.0 >= h.first_usable && r.0 <= r.1 && r.1 <= h.last_usable && r.1 < sectors);
    if !fine || !apart || !inside {
        return None;
    }
    let len = tables::Gpt::list_sectors(h.entry_count, h.entry_size, sector) * sector;
    let header = read_bytes(dev, h.my_lba.checked_mul(sector)?, sector as usize).ok()?;
    let list = read_bytes(dev, h.entries_lba.checked_mul(sector)?, len as usize).ok()?;
    Some(Good { g, header, list })
}

/// Makes one copy of the GPT from the other one. Sector 0 gets its protective entry when it has none.
fn gpt(disk: &Arc<dyn Dev>, keep: Option<bool>) -> Result<Made, Stop> {
    let dev = &**disk;
    let sector = u64::from(dev.sector());
    let sectors = dev.size() / sector;
    let t = table::read(dev);
    if t.mbr.as_ref().is_some_and(|m| m.entries.iter().any(|e| e.used() && e.kind != 0xEE)) {
        return no("style", "The disk has an MBR with partitions, so its GPT is old or a hybrid.", "");
    }
    if t.mbr.is_none() && (crate::boot::look(dev).is_some_and(|b| b.main_ok) || one_volume(disk)) {
        return no("style", "The disk has one file system and no partition table. Its GPT is old.", "");
    }
    let last = sectors.saturating_sub(1);
    let main = good_gpt(dev, table::read_gpt(dev, 1));
    let copy = good_gpt(dev, table::read_gpt(dev, last)).or_else(|| good_gpt(dev, t.copy.clone()));
    let same = |a: &Good, b: &Good| {
        let (x, y) = (&a.g.header, &b.g.header);
        (x.disk_guid, x.first_usable, x.last_usable, x.entry_count, x.entry_size) == (y.disk_guid, y.first_usable, y.last_usable, y.entry_count, y.entry_size) && a.list == b.list
    };
    let from_main = match (&main, &copy, keep) {
        (None, None, _) => return no("table", "Both copies of the GPT are damaged or missing.", "Look for lost partitions."),
        (Some(m), Some(c), None) if !same(m, c) => {
            let text = format!("Both copies of the GPT are complete, but they are different. The main one has {} partitions, the copy at the end has {}.", m.g.entries.len(), c.g.entries.len());
            return no("keep", text, "Choose which one to keep.");
        }
        (None, _, Some(true)) => return no("keep", "The main GPT is damaged, so Conqueror can't keep it.", "Keep the copy at the end."),
        (_, None, Some(false)) => return no("keep", "The copy at the end is damaged, so Conqueror can't keep it.", "Keep the main one."),
        (Some(_), Some(_), Some(k)) => k,
        (m, ..) => m.is_some(),
    };
    let Some(from) = (if from_main { main } else { copy }) else { return Err(Fail::new("engine", "The GPT has no source.").into()) };
    let h = &from.g.header;
    let count = from.list.len() as u64 / sector;
    let used = from.g.entries.iter().map(|e| e.last_lba).max().unwrap_or(0);
    if h.first_usable < 2 + count || used + 1 + count > last {
        return no("place", "The list of the GPT would lie over a partition.", "");
    }
    let last_usable = h.last_usable.min(last - count - 1);
    let make = |my: u64, other: u64, list: u64| {
        let mut b = from.header.clone();
        b[24..32].copy_from_slice(&my.to_le_bytes());
        b[32..40].copy_from_slice(&other.to_le_bytes());
        b[48..56].copy_from_slice(&last_usable.to_le_bytes());
        b[72..80].copy_from_slice(&list.to_le_bytes());
        b[88..92].copy_from_slice(&crc32(&from.list[..h.entry_count as usize * h.entry_size as usize]).to_le_bytes());
        b[16..20].fill(0);
        let sum = crc32(&b[..(u32le(&b, 12) as usize).clamp(92, b.len())]);
        b[16..20].copy_from_slice(&sum.to_le_bytes());
        b
    };
    let mut both = [
        [differ(dev, 2 * sector, &from.list)?, differ(dev, sector, &make(1, last, 2))?],
        [differ(dev, (last - count) * sector, &from.list)?, differ(dev, last * sector, &make(last, 1, last - count))?],
    ];
    // the good copy comes last, so one copy is complete at each moment
    if from_main {
        both.reverse();
    }
    let mut made = Made { zone: vec![(0, (2 + count) * sector), ((last - count) * sector, (1 + count) * sector)], ..Default::default() };
    made.stages = both.into_iter().map(|p| Stage::of(p.into_iter().flatten().collect())).collect();
    if t.mbr.is_none() {
        let mut zero = read_bytes(dev, 0, sector as usize).unwrap_or_else(|_| vec![0; sector as usize]);
        zero[446..510].fill(0);
        zero[446..458].copy_from_slice(&[0, 0, 2, 0, 0xEE, 0xFF, 0xFF, 0xFF, 1, 0, 0, 0]);
        zero[458..462].copy_from_slice(&u32::try_from(last).unwrap_or(u32::MAX).to_le_bytes());
        zero[510..512].copy_from_slice(&[0x55, 0xAA]);
        made.stages.push(Stage::of(differ(dev, 0, &zero)?));
    }
    for e in &from.g.entries {
        let range = (e.first_lba * sector, (e.last_lba - e.first_lba + 1) * sector);
        made.locks.push(range);
        made.parts.push(Out1 { number: e.n, start: range.0, length: range.1, ..Default::default() });
    }
    // Windows can use the other copy now
    made.locks.extend(t.partitions(dev).iter().map(|p| (p.start, p.length)));
    made.locks = super::change::merge(std::mem::take(&mut made.locks));
    made.steps.push((if from_main { "gpt_from_main" } else { "gpt_from_backup" }, 0, 0, 0));
    Ok(made)
}

/// The start code of `mbr.asm`: it loads the first sector of the active partition.
pub const MBR_CODE: &str = "\
    fa31c08ed0bc007c8ed88ec0fbfcbe007cbf0006b90001f3a5ea1e060000bdbe07b90400807e0080740a83c510e2f5beb106eb6a8b4608a310078b46\
    0aa31207bf0300b441bbaa5552cd135a721e81fb55aa7518f6c1017413c7060a070100b442be080752cd135a7322eb12b80102bb007c8b4e02528a76\
    01cd135a730e31c052cd135a4f75bcbec806eb12813efe7d55aabee206750789eeea007c0000ac84c07409b40ebb0700cd10ebf2cd18f4ebfb4e6f20\
    61637469766520706172746974696f6e2e0d0a00546865206469736b2063616e277420626520726561642e0d0a005468652061637469766520706172\
    746974696f6e20686173206e6f2073797374656d2e0d0a0010000100007c00000000000000000000";

fn code(dev: &dyn Dev) -> Result<Made, Stop> {
    let t = understood(dev)?;
    if t.style != Style::Mbr || dev.sector() != 512 {
        return no("style", "Only an MBR disk with sectors of 512 bytes has start code.", "");
    }
    let mut zero = read_bytes(dev, 0, 512)?;
    let new = super::change::bytes_of(MBR_CODE).unwrap_or_default();
    let mut made = Made { zone: vec![(0, 512)], ..Default::default() };
    let old = &zero[..440];
    if old.iter().any(|b| *b != 0) && old[..new.len()] != new[..] {
        made.notes.push(("old_code", "The start code that is there goes away. A start menu of Linux on this disk doesn't work after that.".into()));
    }
    // the bytes from 440 on are the ID of the disk and the table
    zero[..440].fill(0);
    zero[..new.len()].copy_from_slice(&new);
    if !t.mbr.as_ref().is_some_and(|m| m.entries.iter().any(|e| e.boot == 0x80 && e.used())) {
        made.notes.push(("active", "No partition is active, so the PC can't start from this disk yet.".into()));
    }
    made.stages = vec![Stage::of(differ(dev, 0, &zero)?)];
    made.steps.push(("start_code", 0, 0, 0));
    Ok(made)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_start_code_leaves_the_table() {
        let c = super::super::change::bytes_of(MBR_CODE).unwrap();
        assert!(c.len() <= 440);
        assert_eq!(table::guid_name(&kind_for("ext4").0), "Linux file system");
        assert_eq!(table::guid_name(&kind_for("ntfs").0), "Basic data");
        assert_eq!(kind_for("fat32").1, 0x0C);
    }

    #[test]
    fn wrong_requests() {
        let ok = |op: &str, v: Value| parse(op, v.as_object().unwrap()).is_ok();
        let file = if cfg!(windows) { "D:\\undo.json" } else { "/tmp/undo.json" };
        assert!(ok("mbr_code", json!({"undo": file})));
        assert!(ok("gpt_repair", json!({"keep": null, "undo": file})));
        for (op, v) in [
            ("mbr_code", json!({})),
            ("mbr_code", json!({"undo": "undo.json"})),
            ("mbr_code", json!({"undo": "\\\\server\\share\\undo"})),
            ("mbr_code", json!({"undo": "\\\\.\\PhysicalDrive1"})),
            ("gpt_repair", json!({"keep": "copy", "undo": file})),
            ("boot_repair", json!({"number": 1, "start": 0, "undo": file})),
            ("table_add", json!({"start": 1, "undo": file})),
            ("table_add", json!({"start": 1, "length": 5, "type": "ntfs", "undo": file})),
            ("mft_mirror", json!({"start": 1, "undo": file})),
            ("undo", json!({})),
        ] {
            assert!(!ok(op, v.clone()), "{op} {v}");
        }
    }
}
