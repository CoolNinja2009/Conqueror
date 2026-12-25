//! ISO 9660 with Joliet or Rock Ridge: the reader of a disc image, and `iso_make`. `udf.rs` reads UDF.
use std::collections::{HashSet, VecDeque};
use std::fs::{self, File};
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

use super::put;
use crate::dev::{read_bytes, Dev};
use crate::fs::{join, push, u16le, u32le, Entry};
use crate::job::Fail;

const SECTOR: u64 = 2048;
const MOST_ENTRIES: usize = 1 << 20;
const MOST_FOLDER: u64 = 16 << 20;
const MOST_DEPTH: usize = 64;
/// The most bytes of one extent: a whole number of sectors below 4 GiB.
const MOST_EXTENT: u64 = 0xFFFF_F800;

#[derive(Clone, Copy, PartialEq)]
enum Names {
    Plain,
    Joliet,
    Rock,
}

struct Record<'a> {
    extent: u64,
    length: u64,
    time: Option<i64>,
    flags: u8,
    name: &'a [u8],
    system: &'a [u8],
}

fn record(b: &[u8]) -> Option<Record<'_>> {
    let len = usize::from(*b.first()?);
    let r = b.get(..len).filter(|_| len >= 34)?;
    let name_len = usize::from(r[32]);
    let name = r.get(33..33 + name_len)?;
    let system = r.get(33 + name_len + usize::from(name_len.is_multiple_of(2))..).unwrap_or_default();
    Some(Record {
        extent: u64::from(u32le(r, 2)) + u64::from(r[1]),
        length: u64::from(u32le(r, 10)),
        time: record_time(&r[18..25]),
        flags: r[25],
        name,
        system,
    })
}

/// Days from 1970-01-01 of a date.
pub(super) fn days(y: i64, m: i64, d: i64) -> i64 {
    let y = if m <= 2 { y - 1 } else { y };
    let era = y.div_euclid(400);
    let yoe = y - era * 400;
    let doy = (153 * (if m > 2 { m - 3 } else { m + 9 }) + 2) / 5 + d - 1;
    era * 146_097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719_468
}

fn record_time(t: &[u8]) -> Option<i64> {
    let (y, m, d) = (1900 + i64::from(t[0]), i64::from(t[1]), i64::from(t[2]));
    if !(1..=12).contains(&m) || !(1..=31).contains(&d) {
        return None;
    }
    let local = days(y, m, d) * 86_400 + i64::from(t[3]) * 3600 + i64::from(t[4]) * 60 + i64::from(t[5]);
    Some(local - i64::from(t[6] as i8) * 900)
}

/// What the Rock Ridge entries of a record say.
#[derive(Default)]
struct Rock {
    name: Vec<u8>,
    mode: Option<u32>,
    link: bool,
    child: Option<u64>,
    moved: bool,
}

/// Reads the system use area, with its continuations.
fn rock(dev: &dyn Dev, area: &[u8]) -> Rock {
    let mut out = Rock::default();
    let mut area = area.to_vec();
    for _ in 0..16 {
        let mut next = None;
        let mut at = 0;
        while at + 4 <= area.len() {
            let len = usize::from(area[at + 2]);
            let Some(e) = area.get(at..at + len).filter(|_| len >= 4) else { break };
            match &e[..2] {
                b"NM" if e.len() > 5 && out.name.len() < 4096 => out.name.extend_from_slice(&e[5..]),
                b"PX" if e.len() >= 12 => out.mode = Some(u32le(e, 4)),
                b"SL" => out.link = true,
                b"CL" if e.len() >= 12 => out.child = Some(u64::from(u32le(e, 4))),
                b"RE" => out.moved = true,
                b"CE" if e.len() >= 28 => next = Some((u64::from(u32le(e, 4)), u64::from(u32le(e, 12)), u64::from(u32le(e, 20)))),
                _ => {}
            }
            at += len;
        }
        let Some((block, offset, length)) = next.filter(|n| n.2 <= 65536) else { break };
        let at = block.saturating_mul(SECTOR).saturating_add(offset);
        match read_bytes(dev, at, length as usize) {
            Ok(more) => area = more,
            Err(_) => break,
        }
    }
    out
}

#[derive(Debug)]
pub struct Disc {
    pub entries: Vec<Entry>,
    pub label: String,
}

fn damaged(what: &str) -> Fail {
    super::damaged(what)
}

fn ucs2(b: &[u8]) -> String {
    char::decode_utf16(b.as_chunks::<2>().0.iter().map(|c| u16::from_be_bytes(*c))).map(|c| c.unwrap_or('\u{fffd}')).collect()
}

/// A Joliet name has at most 16 characters. The other name of the disc has the rest of it, and Linux uses both (blkid).
fn full_label(joliet: &str, primary: &str) -> String {
    let (short, long) = (joliet.trim_end_matches([' ', '\0']), primary.trim_end_matches([' ', '\0']));
    let same = |(a, b): (char, char)| a.eq_ignore_ascii_case(&b) || b == '_';
    if short.chars().count() == 16 && long.is_ascii() && long.len() > 16 && short.chars().zip(long.chars()).all(same) { format!("{short}{}", &long[16..]) } else { joliet.to_string() }
}

/// All files and folders of the disc, with their places.
pub fn read(dev: &dyn Dev, tick: &mut dyn FnMut() -> Result<(), Fail>) -> Result<Disc, Fail> {
    let mut primary = None;
    let mut joliet = None;
    for i in 16..64u64 {
        let d = read_bytes(dev, i * SECTOR, SECTOR as usize).map_err(|_| Fail::unsupported("Conqueror can't read this disc format."))?;
        if d.get(1..6) != Some(b"CD001") {
            break;
        }
        match d[0] {
            1 if primary.is_none() => primary = Some(d),
            2 if matches!(&d[88..91], b"%/@" | b"%/C" | b"%/E") => joliet = Some(d),
            255 => break,
            _ => {}
        }
    }
    let primary = primary.ok_or_else(|| Fail::unsupported("Conqueror can't read this disc format."))?;
    if u16le(&primary, 128) != SECTOR as u16 {
        return Err(Fail::unsupported("Conqueror can't read discs with this block size."));
    }
    let root = record(&primary[156..190]).ok_or_else(|| damaged("the root folder is wrong"))?;
    // Rock Ridge shows itself with "SP" in the record "." of the root
    let first = read_bytes(dev, root.extent.saturating_mul(SECTOR), SECTOR as usize).map_err(|_| damaged("the root folder is outside the disc"))?;
    let has_rock = record(&first).is_some_and(|r| r.system.starts_with(b"SP\x07\x01\xbe\xef"));
    let (names, volume) = match &joliet {
        _ if has_rock => (Names::Rock, &primary),
        Some(j) => (Names::Joliet, j),
        None => (Names::Plain, &primary),
    };
    let label = if names == Names::Joliet { full_label(&ucs2(&volume[40..72]), &String::from_utf8_lossy(&primary[40..72])) } else { String::from_utf8_lossy(&volume[40..72]).into_owned() };
    let root = record(&volume[156..190]).ok_or_else(|| damaged("the root folder is wrong"))?;

    let mut entries = vec![Entry { path: "/".into(), folder: true, ..Default::default() }];
    let mut seen = HashSet::from([root.extent]);
    // (path, place, length, depth)
    let mut queue = VecDeque::from([("/".to_string(), root.extent, root.length, 0)]);
    while let Some((folder, extent, length, depth)) = queue.pop_front() {
        tick()?;
        if length > MOST_FOLDER {
            return Err(damaged("a folder is too long"));
        }
        let at = extent.checked_mul(SECTOR).ok_or_else(|| damaged("a folder is outside the disc"))?;
        let data = read_bytes(dev, at, length as usize).map_err(|_| damaged("a folder is outside the disc"))?;
        let mut at = 0;
        // the file whose next part comes in the next record
        let mut open: Option<Entry> = None;
        while at < data.len() {
            if data[at] == 0 {
                // the rest of the sector is empty
                at = (at / SECTOR as usize + 1) * SECTOR as usize;
                continue;
            }
            let Some(r) = record(&data[at..]) else { return Err(damaged("a folder record is wrong")) };
            at += usize::from(data[at]);
            if r.name == [0] || r.name == [1] {
                continue;
            }
            let ridge = if names == Names::Rock { rock(dev, r.system) } else { Rock::default() };
            if ridge.moved {
                continue;
            }
            let name = match names {
                Names::Rock if !ridge.name.is_empty() => String::from_utf8_lossy(&ridge.name).into_owned(),
                Names::Joliet => ucs2(r.name),
                _ => String::from_utf8_lossy(r.name).into_owned(),
            };
            let name = match name.rsplit_once(';') {
                Some((n, v)) if names != Names::Rock && v.parse::<u16>().is_ok() => n,
                _ => &name,
            };
            let name = if names == Names::Plain { name.strip_suffix('.').unwrap_or(name) } else { name };
            let name = crate::fs::clean(name.to_string());
            let path = join(&folder, &name);
            if name.is_empty() || name == "." || name == ".." || path.len() > 32 * 1024 {
                continue;
            }
            let mut folder_at = (r.flags & 2 != 0).then_some((r.extent, r.length));
            if let Some(child) = ridge.child {
                // a folder that was moved, because it was too deep: its first record has its length
                let head = read_bytes(dev, child.saturating_mul(SECTOR), SECTOR as usize).map_err(|_| damaged("a moved folder is outside the disc"))?;
                folder_at = record(&head).map(|h| (child, h.length));
            }
            let size = if folder_at.is_some() { 0 } else { r.length };
            let mut e = open.take().filter(|o| o.path == path).unwrap_or_else(|| Entry {
                id: entries.len() as u64,
                path,
                folder: folder_at.is_some(),
                modified: r.time,
                attributes: ridge.mode.unwrap_or(0),
                link: ridge.link || ridge.mode.is_some_and(|m| m & 0xF000 == 0xA000),
                other: ridge.mode.is_some_and(|m| !matches!(m & 0xF000, 0x8000 | 0x4000 | 0xA000)),
                ..Default::default()
            });
            if size > 0 {
                let place = r.extent.checked_mul(SECTOR).filter(|p| p.checked_add(size).is_some_and(|end| end <= dev.size()));
                let place = place.ok_or_else(|| damaged("a file is outside the disc"))?;
                push(&mut e.extents, e.size, Some(place), size, false);
                e.size += size;
                e.valid = e.size;
            }
            if r.flags & 0x80 != 0 {
                open = Some(e);
                continue;
            }
            if entries.len() >= MOST_ENTRIES {
                return Err(damaged("it has too many files"));
            }
            if let Some((extent, length)) = folder_at {
                if depth < MOST_DEPTH && seen.insert(extent) {
                    queue.push_back((e.path.clone(), extent, length, depth + 1));
                }
            }
            entries.push(e);
        }
    }
    let label = label.trim_end_matches([' ', '\0']).to_string();
    Ok(Disc { entries, label })
}

/// The size of the disc from its primary volume descriptor, in bytes.
pub fn volume_size(dev: &dyn Dev) -> Result<u64, Fail> {
    let d = read_bytes(dev, 16 * SECTOR, SECTOR as usize)?;
    if d.get(1..6) != Some(b"CD001") || d[0] != 1 {
        return Err(Fail::unsupported("Conqueror can't read this disc format."));
    }
    Ok(u64::from(u32le(&d, 80)) * u64::from(u16le(&d, 128)))
}

// The writer.

struct Node {
    name: String,
    /// The names in the two folder trees.
    short: String,
    long: Vec<u16>,
    source: PathBuf,
    folder: bool,
    size: u64,
    time: i64,
    children: Vec<usize>,
    parent: usize,
    /// Sectors: the folder extent in each tree, or the data of the file.
    at: [u64; 2],
    length: [u64; 2],
}

/// Both byte orders of a number.
fn both16(v: u16) -> [u8; 4] {
    let (l, b) = (v.to_le_bytes(), v.to_be_bytes());
    [l[0], l[1], b[0], b[1]]
}
fn both32(v: u32) -> [u8; 8] {
    let mut out = [0; 8];
    out[..4].copy_from_slice(&v.to_le_bytes());
    out[4..].copy_from_slice(&v.to_be_bytes());
    out
}

/// A date of the calendar from days after 1970-01-01.
fn date(z: i64) -> (i64, i64, i64) {
    let z = z + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    (yoe + era * 400 + i64::from(m <= 2), m, d)
}

fn dir_time(t: i64) -> [u8; 7] {
    let (y, m, d) = date(t.div_euclid(86_400));
    let s = t.rem_euclid(86_400);
    [(y - 1900).clamp(0, 255) as u8, m as u8, d as u8, (s / 3600) as u8, (s / 60 % 60) as u8, (s % 60) as u8, 0]
}

fn dir_record(name: &[u8], at: u64, length: u32, time: i64, flags: u8) -> Vec<u8> {
    let len = 33 + name.len() + usize::from(name.len().is_multiple_of(2));
    let mut r = vec![0; len];
    r[0] = len as u8;
    put(&mut r, 2, &both32(at as u32));
    put(&mut r, 10, &both32(length));
    put(&mut r, 18, &dir_time(time));
    r[25] = flags;
    put(&mut r, 28, &both16(1));
    r[32] = name.len() as u8;
    put(&mut r, 33, name);
    r
}

/// The name for the ISO 9660 tree: capital letters, digits and "_", at most 30 characters.
fn short_name(name: &str, folder: bool) -> String {
    let clean = |s: &str| -> String { s.chars().map(|c| if c.is_ascii_alphanumeric() { c.to_ascii_uppercase() } else { '_' }).collect() };
    let (stem, ending) = match name.rsplit_once('.') {
        Some((s, e)) if !folder && !s.is_empty() => (clean(s), clean(e)),
        _ => (clean(name), String::new()),
    };
    let ending: String = ending.chars().take(8).collect();
    let stem: String = stem.chars().take(30 - ending.len()).collect();
    if folder { stem } else { format!("{stem}.{ending}") }
}

/// The name for the Joliet tree, at most 103 characters. The ending stays.
fn long_name(name: &str) -> Vec<u16> {
    let name: String = name.chars().map(|c| if c < ' ' || "*/:;?\\".contains(c) { '_' } else { c }).collect();
    let all: Vec<u16> = name.encode_utf16().collect();
    if all.len() <= 103 {
        return all;
    }
    let (stem, ending) = match name.rsplit_once('.') {
        Some((s, e)) if e.encode_utf16().count() <= 16 => (s, format!(".{e}")),
        _ => (name.as_str(), String::new()),
    };
    let ending: Vec<u16> = ending.encode_utf16().collect();
    let mut out: Vec<u16> = stem.encode_utf16().take(103 - ending.len()).collect();
    // no half of a pair
    if out.last().is_some_and(|c| (0xD800..0xDC00).contains(c)) {
        out.pop();
    }
    out.extend(ending);
    out
}

/// Adds a number until no other name of the folder is the same.
fn unique<T: std::hash::Hash + Eq + Clone>(seen: &mut HashSet<T>, first: T, next: impl Fn(u32) -> T) -> T {
    let mut name = first;
    let mut n = 1;
    while !seen.insert(name.clone()) {
        name = next(n);
        n += 1;
    }
    name
}

fn numbered(name: &str, n: u32) -> String {
    match name.rsplit_once('.') {
        Some((s, e)) => format!("{s}~{n}.{e}"),
        None => format!("{name}~{n}"),
    }
}

/// Reads the folder into nodes. `told` gets each file that is left out or gets another name.
fn scan(folder: &Path, told: &mut dyn FnMut(&Path, &str), alive: &dyn Fn() -> Result<(), Fail>) -> Result<Vec<Node>, Fail> {
    let node = |name: String, source: PathBuf, folder: bool, size: u64, time: i64, parent: usize| Node {
        name,
        short: String::new(),
        long: Vec::new(),
        source,
        folder,
        size,
        time,
        children: Vec::new(),
        parent,
        at: [0; 2],
        length: [0; 2],
    };
    let seconds = |m: &fs::Metadata| m.modified().ok().and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok()).map_or(0, |d| d.as_secs() as i64);
    let top = fs::metadata(folder)?;
    if !top.is_dir() {
        return Err(Fail::protocol("The source isn't a folder."));
    }
    let mut nodes = vec![node(String::new(), folder.to_path_buf(), true, 0, seconds(&top), 0)];
    let mut i = 0;
    while i < nodes.len() {
        alive()?;
        if !nodes[i].folder {
            i += 1;
            continue;
        }
        let path = nodes[i].source.clone();
        let mut list: Vec<(String, PathBuf, fs::Metadata)> = Vec::new();
        for e in fs::read_dir(&path)? {
            let e = e?;
            let meta = e.path().symlink_metadata()?;
            let name = e.file_name().to_string_lossy().into_owned();
            if meta.is_symlink() || !(meta.is_dir() || meta.is_file()) {
                told(&e.path(), "A link or special file isn't copied.");
                continue;
            }
            list.push((name, e.path(), meta));
        }
        list.sort_by(|a, b| a.0.cmp(&b.0));
        let mut short = HashSet::new();
        let mut long = HashSet::new();
        for (name, source, meta) in list {
            let dir = meta.is_dir();
            let first = long_name(&name);
            let l = unique(&mut long, first.clone(), |n| long_name(&numbered(&String::from_utf16_lossy(&first), n)));
            if l != name.encode_utf16().collect::<Vec<_>>() {
                told(&source, "The name is changed on the disc.");
            }
            let base = short_name(&name, dir);
            let s = unique(&mut short, base.clone(), |n| {
                let (stem, ending) = base.split_once('.').map_or((base.as_str(), None), |(s, e)| (s, Some(e)));
                let stem: String = stem.chars().take(20).collect();
                ending.map_or_else(|| format!("{stem}_{n}"), |e| format!("{stem}_{n}.{e}"))
            });
            if nodes.len() >= MOST_ENTRIES {
                return Err(Fail::new("too_large", "The folder has too many files for a disc."));
            }
            let mut n = node(name, source, dir, if dir { 0 } else { meta.len() }, seconds(&meta), i);
            (n.short, n.long) = (if dir { s } else { format!("{s};1") }, l);
            let at = nodes.len();
            nodes.push(n);
            nodes[i].children.push(at);
        }
        i += 1;
    }
    Ok(nodes)
}

fn id(n: &Node, joliet: bool) -> Vec<u8> {
    if joliet { n.long.iter().flat_map(|c| c.to_be_bytes()).collect() } else { n.short.clone().into_bytes() }
}

/// The records of one folder, in the order of the standard, without any record across a sector.
fn folder_data(nodes: &[Node], i: usize, tree: usize) -> Vec<u8> {
    let joliet = tree == 1;
    let me = &nodes[i];
    let up = &nodes[me.parent];
    let mut records = vec![
        dir_record(&[0], me.at[tree], me.length[tree] as u32, me.time, 2),
        dir_record(&[1], up.at[tree], up.length[tree] as u32, up.time, 2),
    ];
    let mut children = me.children.clone();
    children.sort_by_cached_key(|c| id(&nodes[*c], joliet));
    for c in children {
        let n = &nodes[c];
        let name = id(n, joliet);
        if n.folder {
            records.push(dir_record(&name, n.at[tree], n.length[tree] as u32, n.time, 2));
            continue;
        }
        // a large file has more than one record
        let mut done = 0;
        loop {
            let part = (n.size - done).min(MOST_EXTENT);
            let more = done + part < n.size;
            records.push(dir_record(&name, n.at[0] + done / SECTOR, part as u32, n.time, if more { 0x80 } else { 0 }));
            done += part;
            if !more {
                break;
            }
        }
    }
    let mut out = Vec::new();
    for r in records {
        let room = SECTOR as usize - out.len() % SECTOR as usize;
        if r.len() > room {
            out.resize(out.len() + room, 0);
        }
        out.extend(r);
    }
    out.resize(out.len().next_multiple_of(SECTOR as usize), 0);
    out
}

/// The path table of one tree, and the order of its folders.
fn path_table(nodes: &[Node], tree: usize, big: bool) -> Vec<u8> {
    let mut order = vec![0];
    let mut number = vec![0u16; nodes.len()];
    number[0] = 1;
    let mut i = 0;
    while i < order.len() {
        let mut folders: Vec<usize> = nodes[order[i]].children.iter().copied().filter(|c| nodes[*c].folder).collect();
        folders.sort_by_cached_key(|c| id(&nodes[*c], tree == 1));
        for f in folders {
            order.push(f);
            number[f] = order.len() as u16;
        }
        i += 1;
    }
    let mut out = Vec::new();
    for f in order {
        let n = &nodes[f];
        let name = if f == 0 { vec![0] } else { id(n, tree == 1) };
        out.push(name.len() as u8);
        out.push(0);
        let at = n.at[tree] as u32;
        out.extend_from_slice(&if big { at.to_be_bytes() } else { at.to_le_bytes() });
        let parent = number[n.parent];
        out.extend_from_slice(&if big { parent.to_be_bytes() } else { parent.to_le_bytes() });
        out.extend_from_slice(&name);
        if name.len() % 2 == 1 {
            out.push(0);
        }
    }
    out
}

fn text(b: &mut [u8], at: usize, len: usize, value: &str, joliet: bool) {
    let bytes: Vec<u8> = if joliet {
        value.encode_utf16().chain(std::iter::repeat(u16::from(b' '))).take(len / 2).flat_map(u16::to_be_bytes).collect()
    } else {
        value.bytes().chain(std::iter::repeat(b' ')).take(len).collect()
    };
    put(b, at, &bytes);
}

pub struct Summary {
    pub files: u64,
    pub bytes: u64,
}

/// The plan of a disc: the places of all parts.
pub struct Plan {
    nodes: Vec<Node>,
    tables: [(u64, u64, u64); 2],
    sectors: u64,
    label: String,
}

impl Plan {
    pub fn new(folder: &Path, label: &str, told: &mut dyn FnMut(&Path, &str), alive: &dyn Fn() -> Result<(), Fail>) -> Result<Plan, Fail> {
        let mut nodes = scan(folder, told, alive)?;
        if nodes.iter().filter(|n| n.folder).count() > 65535 {
            return Err(Fail::new("too_large", "The folder has too many folders for a disc."));
        }
        // the lengths come first, then the places
        let folders: Vec<usize> = (0..nodes.len()).filter(|i| nodes[*i].folder).collect();
        for &i in &folders {
            for tree in 0..2 {
                nodes[i].length[tree] = folder_data(&nodes, i, tree).len() as u64;
            }
        }
        // system area 16, two descriptors and the end mark
        let mut at = 19u64;
        let mut tables = [(0, 0, 0); 2];
        for (tree, t) in tables.iter_mut().enumerate() {
            let len = path_table(&nodes, tree, false).len() as u64;
            let sectors = len.div_ceil(SECTOR);
            *t = (len, at, at + sectors);
            at += sectors * 2;
        }
        for tree in 0..2 {
            for &i in &folders {
                nodes[i].at[tree] = at;
                at += nodes[i].length[tree] / SECTOR;
            }
        }
        for n in nodes.iter_mut().filter(|n| !n.folder) {
            n.at[0] = at;
            at += n.size.div_ceil(SECTOR);
        }
        // the disc has 32-bit numbers of sectors
        if at >= u64::from(u32::MAX) {
            return Err(Fail::new("too_large", "The files are too large for a disc image."));
        }
        let label: String = label.chars().filter(|c| !c.is_control()).take(32).collect();
        Ok(Plan { nodes, tables, sectors: at, label })
    }

    pub fn size(&self) -> u64 {
        self.sectors * SECTOR
    }

    pub fn summary(&self) -> Summary {
        let files = self.nodes.iter().filter(|n| !n.folder);
        Summary { files: files.clone().count() as u64, bytes: files.map(|n| n.size).sum() }
    }

    fn descriptor(&self, joliet: bool) -> Vec<u8> {
        let tree = usize::from(joliet);
        let mut d = vec![0; SECTOR as usize];
        d[0] = if joliet { 2 } else { 1 };
        put(&mut d, 1, b"CD001\x01");
        text(&mut d, 8, 32, "", joliet);
        let label = if joliet { self.label.clone() } else { self.label.chars().map(|c| if c.is_ascii_alphanumeric() { c.to_ascii_uppercase() } else { '_' }).collect() };
        text(&mut d, 40, 32, &label, joliet);
        put(&mut d, 80, &both32(self.sectors as u32));
        if joliet {
            put(&mut d, 88, b"%/E");
        }
        put(&mut d, 120, &both16(1));
        put(&mut d, 124, &both16(1));
        put(&mut d, 128, &both16(SECTOR as u16));
        let (len, little, big) = self.tables[tree];
        put(&mut d, 132, &both32(len as u32));
        put(&mut d, 140, &(little as u32).to_le_bytes());
        put(&mut d, 148, &(big as u32).to_be_bytes());
        let root = &self.nodes[0];
        put(&mut d, 156, &dir_record(&[0], root.at[tree], root.length[tree] as u32, root.time, 2));
        for (at, len) in [(190, 128), (318, 128), (446, 128), (574, 128), (702, 37), (739, 37), (776, 37)] {
            text(&mut d, at, len, if at == 574 { "CONQUEROR" } else { "" }, joliet);
        }
        // no dates of the volume
        for at in [813, 830, 847, 864] {
            put(&mut d, at, b"0000000000000000");
        }
        d[881] = 1;
        d
    }

    /// Writes the disc into `out`. `told` gets each file whose size changed since the plan.
    pub fn write(&self, out: &mut File, told: &mut dyn FnMut(&Path, &str), done: &mut dyn FnMut(u64) -> Result<(), Fail>) -> Result<(), Fail> {
        let mut w = io::BufWriter::with_capacity(1 << 20, out);
        w.write_all(&vec![0; 16 * SECTOR as usize])?;
        w.write_all(&self.descriptor(false))?;
        w.write_all(&self.descriptor(true))?;
        let mut end = vec![0; SECTOR as usize];
        put(&mut end, 0, b"\xffCD001\x01");
        w.write_all(&end)?;
        for tree in 0..2 {
            for big in [false, true] {
                let mut t = path_table(&self.nodes, tree, big);
                t.resize(t.len().next_multiple_of(SECTOR as usize), 0);
                w.write_all(&t)?;
            }
        }
        for tree in 0..2 {
            for (i, _) in self.nodes.iter().enumerate().filter(|n| n.1.folder) {
                w.write_all(&folder_data(&self.nodes, i, tree))?;
            }
        }
        let mut total = 0;
        let mut buf = vec![0; 1 << 20];
        for n in self.nodes.iter().filter(|n| !n.folder) {
            let mut f = File::open(&n.source)?;
            let mut left = n.size;
            while left > 0 {
                let want = left.min(buf.len() as u64) as usize;
                let got = f.read(&mut buf[..want])?;
                if got == 0 {
                    return Err(Fail::new("changed", format!("A file became shorter while Conqueror read it: {}", n.name)));
                }
                w.write_all(&buf[..got])?;
                left -= got as u64;
                total += got as u64;
                done(total)?;
            }
            if f.seek(SeekFrom::End(0))? != n.size {
                told(&n.source, "The file changed while Conqueror read it.");
            }
            let pad = (SECTOR - n.size % SECTOR) % SECTOR;
            w.write_all(&vec![0; pad as usize])?;
        }
        w.flush()?;
        Ok(())
    }
}
