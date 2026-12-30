//! `clear`, `layout` and `format_fat32`: a disk without partitions, a new table, and a new FAT32 file system. All of them lose data.
//!
//! The order of `layout` is the one of a clone: zeros over the old table and over the heads of the new partitions, the file systems without
//! their boot sectors, the boot sectors, and the table last.
use serde_json::{Map, Value};

use super::change::{cluster, merge, new_guid, no, understood, Data, Made, Out1, Part, Put, Random, Stage, Stop, MIB};
use super::edit::{self, Edit, Kind};
use super::mkfat::{self, Shape};
use super::plan::not_understood;
use super::request::{list, number, object, text};
use super::tables::{self, Entry};
use crate::dev::{read_bytes, Dev};
use crate::fs::{u16le, u64le};
use crate::job::Fail;
use crate::table::{self, Style};

/// (name in a request, GUID, MBR type). 0: an MBR has no such type.
const KINDS: &[(&str, &str, u8)] = &[
    ("data", "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7", 0x07),
    ("efi", "c12a7328-f81f-11d2-ba4b-00a0c93ec93b", 0xEF),
    ("msr", "e3c9e316-0b5c-4db8-817d-f92df00215ae", 0),
    ("recovery", "de94bba4-06d1-4d40-a16a-bfd50179d6ac", 0x27),
    ("linux", "0fc63daf-8483-4772-8e79-3d69d8477de4", 0x83),
    ("swap", "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f", 0x82),
];
/// Microsoft: a recovery partition is required and has no letter.
const RECOVERY: u64 = 1 << 63 | 1;

#[derive(Debug, Clone, Copy, PartialEq)]
enum Size {
    Bytes(u64),
    /// Percent of the space that the fixed sizes leave.
    Share(u64),
    Rest,
}

#[derive(Debug, Clone)]
struct New {
    size: Size,
    guid: [u8; 16],
    mbr: u8,
    boot: u8,
    attributes: u64,
    name: String,
    /// FAT32 with this cluster size and label.
    fat: Option<(u64, Option<[u8; 11]>)>,
}

#[derive(Debug, Clone)]
pub struct Wanted {
    /// None: the style of the saved table.
    style: Option<Style>,
    parts: Vec<New>,
    saved: Option<Value>,
}

/// The label of a request. Null or empty: none.
pub fn label(v: Option<&Value>) -> Result<Option<[u8; 11]>, Fail> {
    let Some(v) = v.filter(|v| !v.is_null()) else { return Ok(None) };
    let t = text(v, "label")?;
    if t.trim().is_empty() {
        return Ok(None);
    }
    mkfat::label(&t).map(Some).ok_or_else(|| Fail::protocol("A FAT32 label has at most 11 characters: English letters, digits, spaces and simple marks."))
}

fn guid(text: &str) -> [u8; 16] {
    super::change::guid_of(text).unwrap_or_default()
}

pub fn parse(o: &Map<String, Value>) -> Result<Wanted, Fail> {
    let style = match o.get("style").map(|s| s.as_str()) {
        Some(Some("gpt")) => Some(Style::Gpt),
        Some(Some("mbr")) => Some(Style::Mbr),
        None if o.contains_key("from_table") => None,
        _ => return Err(Fail::protocol("`style` is not gpt or mbr.")),
    };
    let mut out = Wanted { style, parts: Vec::new(), saved: o.get("from_table").cloned() };
    if out.saved.is_some() {
        return if o.contains_key("parts") { Err(Fail::protocol("`parts` and `from_table` don't go together.")) } else { Ok(out) };
    }
    for one in list(o.get("parts").unwrap_or(&Value::Null), "parts", 128)? {
        let p = object(one, "part", &["size", "share", "type", "name", "fs", "label", "cluster"])?;
        let size = match (p.get("size"), p.get("share")) {
            (Some(s), None) => Size::Bytes(number(s, "size")?),
            (None, Some(s)) => Size::Share(number(s, "share")?),
            (None, None) => Size::Rest,
            _ => return Err(Fail::protocol("`size` and `share` don't go together.")),
        };
        if matches!(size, Size::Bytes(0) | Size::Share(0 | 101..)) || matches!(size, Size::Bytes(n) if n > 1 << 60) {
            return Err(Fail::protocol("The size of a partition is not valid."));
        }
        let fat = match p.get("fs") {
            None | Some(Value::Null) if !p.contains_key("label") && !p.contains_key("cluster") => None,
            Some(f) if f == "fat32" => Some((cluster(p.get("cluster"))?, label(p.get("label"))?)),
            _ => return Err(Fail::protocol("`fs` is not fat32. Only fat32 takes `label` and `cluster`.")),
        };
        let kind = p.get("type").map_or(Ok("data".to_string()), |t| text(t, "type"))?;
        let known = KINDS.iter().find(|k| k.0 == kind);
        let (guid, mut mbr) = match (known, edit::kind(&kind)) {
            (Some(k), _) => (guid(k.1), k.2),
            // zeros: this kind of table does not have the type
            (None, Some(Kind::Guid(g))) => (g, 0),
            (None, Some(Kind::Mbr(t))) => ([0; 16], t),
            _ => return Err(Fail::protocol(format!("Unknown type of a partition: {kind}."))),
        };
        if fat.is_some() && kind == "data" {
            mbr = 0x0C;
        }
        let attributes = if kind == "recovery" { RECOVERY } else { 0 };
        let name = p.get("name").map_or(Ok(String::new()), edit::name)?;
        out.parts.push(New { size, guid, mbr, boot: 0, attributes, name, fat });
    }
    if out.parts.iter().map(|p| if let Size::Share(s) = p.size { s } else { 0 }).sum::<u64>() > 100 {
        return Err(Fail::protocol("The shares are more than 100 percent."));
    }
    if out.parts.is_empty() {
        return Err(Fail::protocol("`parts` is empty."));
    }
    Ok(out)
}

/// Whole MiB. The limit of a size in a request keeps this below 2^64.
fn up(n: u64) -> u64 {
    n.next_multiple_of(MIB)
}

/// The length of each partition in `room` bytes. None: they do not fit.
fn lengths(parts: &[New], room: u64) -> Option<Vec<u64>> {
    let room = room / MIB;
    let fixed: u64 = parts.iter().map(|p| if let Size::Bytes(n) = p.size { up(n) / MIB } else { 0 }).sum();
    let left = room.checked_sub(fixed)?;
    let mut out: Vec<u64> = parts.iter().map(|p| match p.size {
        Size::Bytes(n) => up(n) / MIB,
        Size::Share(s) => (u128::from(left) * u128::from(s) / 100) as u64,
        Size::Rest => 0,
    }).collect();
    let mut rest = room.checked_sub(out.iter().sum())?;
    let open: Vec<usize> = (0..parts.len()).filter(|i| parts[*i].size == Size::Rest).collect();
    let each = rest / open.len().max(1) as u64;
    for i in &open {
        out[*i] = each;
        rest -= each;
    }
    let shares = |p: &New| if let Size::Share(s) = p.size { s } else { 0 };
    // the last open partition, or the last of the shares when they are 100 percent, gets what the division leaves
    let last = open.last().copied().or_else(|| (parts.iter().map(shares).sum::<u64>() == 100).then(|| parts.iter().rposition(|p| shares(p) > 0)).flatten());
    if let Some(i) = last {
        out[i] += rest;
    }
    out.iter().all(|n| *n > 0).then(|| out.iter().map(|n| n * MIB).collect())
}

/// The partitions of a saved table for `room` bytes: the same sizes when they fit. Else the partitions of the system keep their sizes
/// and the others become smaller in proportion, or all of them when there is too little space for that.
fn scaled(v: &Value, room: u64) -> Result<(Style, Vec<New>), Stop> {
    let dev = tables::load(v)?;
    let t = table::read(&dev);
    if t.style == Style::None {
        return no("table", "The saved layout has no partitions.", "");
    }
    if let Some(why) = not_understood(&dev, &t) {
        return no("table", format!("Conqueror doesn't understand the saved layout. {why}"), "");
    }
    if t.mbr.as_ref().is_some_and(|m| t.style == Style::Mbr && m.entries.iter().any(|e| e.used() && e.extended())) {
        return no("logical", "The saved layout has logical partitions.", "Use a clone, or a layout without them.");
    }
    let mut from = t.partitions(&dev);
    from.sort_by_key(|p| p.start);
    let mut parts = Vec::new();
    for p in &from {
        let mut n = New { size: Size::Bytes(p.length), guid: p.type_guid.unwrap_or_default(), mbr: p.mbr_type.unwrap_or(0), boot: 0, attributes: 0, name: p.name.clone(), fat: None };
        if let Some(e) = t.gpt().filter(|_| t.style == Style::Gpt).and_then(|g| g.entries.iter().find(|e| e.n == p.n)) {
            n.attributes = e.attributes;
        } else if let Some(e) = t.mbr.as_ref().and_then(|m| m.entries.get(p.n as usize - 1)) {
            n.boot = e.boot;
        }
        parts.push((n, p.length));
    }
    let sizes = |keep: &dyn Fn(&New) -> bool| -> Option<Vec<u64>> {
        let kept: u64 = parts.iter().filter(|p| keep(&p.0)).map(|p| up(p.1)).sum();
        let others: u128 = parts.iter().filter(|p| !keep(&p.0)).map(|p| u128::from(p.1)).sum();
        let left = u128::from(room.checked_sub(kept)?);
        if others == 0 {
            return Some(parts.iter().map(|p| up(p.1)).collect());
        }
        let list: Vec<u64> = parts.iter().map(|p| if keep(&p.0) { up(p.1) } else { (left * u128::from(p.1) / others) as u64 / MIB * MIB }).collect();
        list.iter().all(|n| *n > 0).then_some(list)
    };
    let system = |n: &New| matches!(table::guid_name(&n.guid), "EFI system" | "Microsoft reserved" | "Windows recovery" | "BIOS boot") || matches!(n.mbr, 0x27 | 0xEF);
    let list = match sizes(&|_| true) {
        Some(l) => Some(l),
        None => sizes(&system).or_else(|| sizes(&|_| false)),
    };
    let Some(list) = list else { return no("size", "The disk is too small for the saved layout.", "Use a larger disk.") };
    let parts = parts.into_iter().zip(list).map(|(p, n)| New { size: Size::Bytes(n), ..p.0 }).collect();
    Ok((t.style, parts))
}

/// Zeros over both ends of the disk. The system forgets the old partitions after them.
fn wipe(size: u64, more: Vec<(u64, u64)>) -> Stage {
    let n = MIB.min(size);
    let list = merge([more, vec![(0, n), (size - n, n)]].concat());
    Stage { puts: list.into_iter().map(Put::zeros).collect(), stop: true, forget: true }
}

/// The first and the last MiB of a range: no old file system shows again.
pub fn ends(start: u64, length: u64) -> [(u64, u64); 2] {
    let n = MIB.min(length);
    [(start, n), (start + length - n, n)]
}

/// The stages of a new table.
fn new_table(style: Style, size: u64, sector: u64, mut entries: Vec<Entry>, random: &mut Random) -> Result<Vec<Stage>, Stop> {
    let stages = match style {
        Style::None => return Ok(Vec::new()),
        Style::Gpt => {
            for e in &mut entries {
                e.guid = new_guid(random)?;
            }
            let list = tables::Gpt::list_sectors(128, 128, sector);
            tables::Gpt { disk_guid: new_guid(random)?, count: 128, size: 128, first: 2 + list, last: size / sector - 2 - list, entries }.new_disk(size, sector, &[])
        }
        Style::Mbr => {
            let mut b = [0; 4];
            random(&mut b)?;
            vec![vec![(0, tables::mbr_sector(sector, &[], u32::from_le_bytes(b).max(1), &entries))]]
        }
    };
    Ok(stages.into_iter().map(|s| Stage::of(s.into_iter().map(|(at, d)| Put::new(at, d)).collect())).collect())
}

/// The size of the disk in whole sectors. A disk that is too small for a table is refused.
pub fn disk_size(dev: &dyn Dev) -> Result<u64, Stop> {
    let sector = u64::from(dev.sector());
    let size = dev.size() / sector * sector;
    if size < 4 * MIB {
        return no("size", "The disk is too small.", "Use a larger disk.");
    }
    Ok(size)
}

pub fn clear(dev: &dyn Dev, style: Style, random: &mut Random) -> Result<Made, Stop> {
    let sector = u64::from(dev.sector());
    let size = disk_size(dev)?;
    let mut made = Made { zone: vec![(0, size)], locks: vec![(0, size)], min: 4 * MIB, ..Default::default() };
    let mut heads = Vec::new();
    for p in table::read(dev).partitions(dev) {
        heads.extend(ends(p.start, p.length));
        // NTFS can be smaller than its partition: its second boot sector is at the end of the volume. A bad sector here is no reason to stop
        let boot = read_bytes(&Part { dev, start: p.start, length: p.length }, 0, 512.min(p.length as usize)).unwrap_or_default();
        if boot.get(3..11) == Some(b"NTFS    ") {
            let at = u64le(&boot, 0x28).checked_mul(u64::from(u16le(&boot, 11))).map(|n| n / sector * sector).filter(|n| *n < p.length);
            heads.extend(at.map(|n| (p.start + n, sector)));
        }
        made.steps.push(("wipe", p.n, p.start, p.length));
    }
    let heads: Vec<(u64, u64)> = merge(heads).into_iter().filter(|r| r.0 < size).map(|r| (r.0, r.1.min(size - r.0) / sector * sector)).collect();
    // the partitions before the table: a run that stopped finds them again
    if !heads.is_empty() {
        made.stages.push(Stage { puts: heads.into_iter().map(Put::zeros).collect(), stop: true, forget: false });
    }
    made.stages.push(wipe(size, table::areas(dev)));
    made.stages.extend(new_table(style, size, sector, Vec::new(), random)?);
    made.steps.extend([("wipe", 0, 0, 0), ("check", 0, 0, 0)]);
    if style != Style::None {
        made.steps.push(("table", 0, 0, 0));
    }
    Ok(made)
}

/// The stages of a file system in the partition at `start`: zeros, the rest, the boot sector.
fn fat_stages(s: &Shape, start: u64, length: u64, label: Option<[u8; 11]>, random: &mut Random) -> Result<[Vec<Put>; 3], Stop> {
    let mut serial = [0; 4];
    random(&mut serial)?;
    let boot = s.boot(start / s.sector, serial, label);
    let moved = |list: Vec<Put>| list.into_iter().map(|p| Put { at: start + p.at, ..p }).collect::<Vec<_>>();
    let zeros = s.zeros(length).into_iter().map(Put::zeros).collect();
    let body = s.body(&boot, label);
    Ok([moved(zeros), moved(body), moved(vec![Put { at: 0, data: Data::Bytes(boot) }])])
}

pub fn layout(dev: &dyn Dev, w: &Wanted, random: &mut Random) -> Result<Made, Stop> {
    let sector = u64::from(dev.sector());
    let size = disk_size(dev)?;
    let end = |style: Style| {
        let kept = if style == Style::Gpt { (tables::Gpt::list_sectors(128, 128, sector) + 1) * sector } else { 0 };
        let most = if style == Style::Mbr { (u64::from(u32::MAX) * sector).min(size) } else { size - kept };
        (kept, most / MIB * MIB)
    };
    let (style, parts) = match &w.saved {
        Some(v) => {
            // the saved table tells its style, and the style tells the space
            let style = table::read(&tables::load(v)?).style;
            if w.style.is_some_and(|s| s != style) {
                return no("style", "The saved layout has the other kind of partition table.", "Leave the style out.");
            }
            scaled(v, end(style).1 - MIB)?
        }
        None => (w.style.unwrap_or(Style::Gpt), w.parts.clone()),
    };
    let (kept, limit) = end(style);
    if style == Style::Mbr && parts.len() > 4 {
        return no("count", "An MBR disk has at most 4 primary partitions.", "Use GPT.");
    }
    if parts.len() > 128 {
        return no("count", "The disk would get more than 128 partitions.", "");
    }
    for p in &parts {
        let bad = if style == Style::Gpt { edit::forbidden(Kind::Guid(p.guid)) } else { edit::forbidden(Kind::Mbr(p.mbr)) };
        if bad {
            return no("type", "This kind of partition table doesn't have this type of partition.", "Choose another type.");
        }
        if style == Style::Mbr && !p.name.is_empty() {
            return no("style", "Names of partitions are only for GPT disks.", "Use GPT, or remove the names.");
        }
    }
    let least = |p: &New| p.fat.map_or(MIB, |(cluster, _)| mkfat::smallest(sector, cluster));
    let min = up(parts.iter().map(|p| if let (Size::Bytes(n), None) = (p.size, &w.saved) { up(n) } else { least(p) }).fold(MIB, u64::saturating_add).saturating_add(kept));
    let Some(lengths) = lengths(&parts, limit - MIB) else {
        return no("size", format!("The partitions don't fit on the disk. It needs at least {min} bytes."), "Use a larger disk or smaller partitions.");
    };
    let mut made = Made { zone: vec![(0, size)], locks: vec![(0, size)], min, ..Default::default() };
    made.steps.push(("wipe", 0, 0, 0));
    let (mut zeros, mut body, mut boots, mut entries) = (Vec::new(), Vec::new(), Vec::new(), Vec::new());
    let mut start = MIB;
    for (i, (p, length)) in parts.iter().zip(lengths).enumerate() {
        let n = i as u32 + 1;
        let mut one = Out1 { number: n, start, length, min: least(p), ..Default::default() };
        zeros.extend(ends(start, length));
        if let Some((cluster, label)) = p.fat {
            let s = match mkfat::shape(sector, length, cluster) {
                Err(Stop::No { id, detail, fix }) => return Err(Stop::No { id, detail: format!("Partition {n}: {detail}"), fix }),
                r => r?,
            };
            let [z, b, boot] = fat_stages(&s, start, length, label, random)?;
            zeros.extend(z.iter().map(|p| (p.at, p.len())));
            body.extend(b);
            boots.extend(boot);
            (one.fs, one.fs_size) = (Some("fat32"), s.volume());
            made.steps.push(("format", n, start, length));
        }
        entries.push(Entry { n, start, length, type_guid: p.guid, attributes: p.attributes, name: p.name.clone(), mbr_type: p.mbr, boot: p.boot, ..Default::default() });
        made.parts.push(one);
        start += length;
    }
    made.stages.push(wipe(size, zeros));
    if !body.is_empty() {
        made.stages.push(Stage { puts: body, stop: true, forget: false });
        made.stages.push(Stage::of(boots));
    }
    made.stages.extend(new_table(style, size, sector, entries, random)?);
    made.steps.extend([("check", 0, 0, 0), ("table", 0, 0, 0)]);
    Ok(made)
}

/// The type that a partition with FAT32 gets. None: it stays.
fn fat_type(t: &table::Table, p: &table::Partition) -> Option<Kind> {
    match (t.style, p.type_guid, p.mbr_type) {
        (Style::Gpt, Some(g), _) => (!matches!(table::guid_name(&g), "Basic data" | "EFI system")).then(|| Kind::Guid(guid(KINDS[0].1))),
        (_, _, Some(k)) => (!matches!(k, 0x0C | 0x1C | 0xEF)).then_some(Kind::Mbr(0x0C)),
        _ => None,
    }
}

pub fn format(dev: &dyn Dev, number: u32, label: Option<[u8; 11]>, cluster: u64, full: bool, random: &mut Random) -> Result<Made, Stop> {
    let sector = u64::from(dev.sector());
    let t = understood(dev)?;
    let Some(p) = t.partitions(dev).into_iter().find(|p| p.n == number) else { return no("number", format!("The disk has no partition {number}."), "") };
    let s = mkfat::shape(sector, p.length, cluster)?;
    let mut made = Made { zone: vec![(p.start, p.length)], locks: vec![(p.start, p.length)], min: mkfat::smallest(sector, cluster), ..Default::default() };
    let [zeros, body, boot] = fat_stages(&s, p.start, p.length, label, random)?;
    let zeros = if full { vec![Put::zeros((p.start, p.length))] } else { zeros };
    made.stages.push(Stage { puts: zeros, stop: true, forget: false });
    made.stages.push(Stage { puts: body, stop: true, forget: false });
    made.steps.push((if full { "wipe" } else { "format" }, number, p.start, p.length));
    if full {
        made.steps.push(("format", number, p.start, p.length));
    }
    // a run that stopped between the two copies of the GPT leaves them different: write the type again
    let torn = || p.type_guid.filter(|_| !t.differences(dev).is_empty()).map(Kind::Guid);
    if let Some(kind) = fat_type(&t, &p).or_else(torn) {
        // the attributes of a recovery partition ("no drive letter") are not for the new volume
        let clear = if p.type_guid.is_some_and(|g| Kind::Guid(g) != kind) { u64::MAX } else { 0 };
        let change = [Edit { number, kind: Some(kind), clear, ..Default::default() }];
        made.stages.extend(if t.style == Style::Gpt { edit::gpt(dev, &t, &change, random)?.0 } else { edit::mbr(dev, &t, &change)? });
        made.zone.extend(table::areas(dev));
        made.steps.push(("table", number, p.start, p.length));
    }
    made.stages.push(Stage::of(boot));
    made.steps.push(("check", 0, 0, 0));
    made.parts.push(Out1 { number, start: p.start, length: p.length, min: made.min, fs: Some("fat32"), fs_size: s.volume() });
    Ok(made)
}
