//! A folder that Clonezilla saved, as the disk that it came from, read only: the partition table from its small files and the
//! content of the partitions from the images of partclone. The path is the folder, or `<disk>-pt.sf` when it has more than one disk.
use std::fs;
use std::io;
use std::path::{Path, PathBuf};

use serde_json::{json, Value};

use super::packed::Packed;
use super::partclone::{parts, Partclone};
use super::{bad, damaged, put, unsupported, within, Hole, Image, Info, Src, MOST_SIZE};
use crate::dev::Dev;
use crate::job::Fail;
use crate::fs::u64le;

const SECTOR: u64 = 512;
const MOST_SMALL: u64 = 16 << 20;

/// A partition of the file of sfdisk.
struct Row {
    name: String,
    start: u64,
    length: u64,
    /// The type of an MBR partition.
    kind: Option<u8>,
    swap: bool,
}

enum Content {
    Volume(Box<Partclone>),
    /// `dd`: all bytes of the partition.
    Raw(Packed),
    /// The folder has no content for it. It reads as an error, because zeros would hide the loss.
    Missing(String),
    /// Swap space and an extended partition have no content.
    Nothing,
}

struct Part {
    start: u64,
    length: u64,
    content: Content,
}

pub struct Clonezilla {
    size: u64,
    /// Small pieces of the disk: the tables. They come before the partitions. Sorted, without an overlap.
    pieces: Vec<(u64, Vec<u8>)>,
    parts: Vec<Part>,
    files: (u64, u32),
    meta: Value,
}

fn folder_and_disk(path: &Path) -> Option<(PathBuf, Option<String>)> {
    if path.is_dir() {
        return Some((path.to_path_buf(), None));
    }
    let name = path.file_name()?.to_str()?;
    let disk = name.strip_suffix("-pt.sf");
    let known = disk.is_some() || ["clonezilla-img", "parts", "disk"].contains(&name);
    known.then(|| (path.parent().unwrap_or(Path::new(".")).to_path_buf(), disk.map(str::to_string)))
}

fn disks(folder: &Path) -> Vec<String> {
    let names = fs::read_dir(folder).into_iter().flatten().flatten().filter_map(|e| e.file_name().into_string().ok());
    let mut list: Vec<String> = names.filter_map(|n| n.strip_suffix("-pt.sf").map(str::to_string)).collect();
    list.sort();
    list
}

pub fn is(path: &Path) -> bool {
    folder_and_disk(path).is_some_and(|(f, _)| f.join("parts").is_file() && !disks(&f).is_empty())
}

fn small(path: &Path) -> Result<Option<Vec<u8>>, Fail> {
    match fs::metadata(path) {
        Ok(m) if m.len() > MOST_SMALL => Err(damaged("a table file is too large")),
        Ok(_) => Ok(Some(fs::read(path)?)),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(e) => Err(e.into()),
    }
}

/// The text of `sfdisk -d`, in its old and its new form.
fn table(text: &str) -> Result<Vec<Row>, Fail> {
    let mut rows = Vec::new();
    for line in text.lines() {
        let line = line.trim();
        if let Some(n) = line.strip_prefix("sector-size:") {
            if n.trim() != "512" {
                return Err(unsupported("its sectors do not have 512 bytes"));
            }
        }
        let Some((name, values)) = line.strip_prefix("/dev/").and_then(|l| l.split_once(" :").or_else(|| l.split_once(':'))) else { continue };
        let value = |key: &str| values.split(',').find_map(|v| v.split_once('=').filter(|(k, _)| k.trim() == key).map(|(_, v)| v.trim().trim_matches('"')));
        let number = |key: &str| value(key).and_then(|v| v.parse::<u64>().ok()).filter(|n| *n <= MOST_SIZE / SECTOR);
        let (Some(start), Some(size)) = (number("start"), number("size")) else { return Err(damaged("the list of the partitions is wrong")) };
        if size == 0 {
            continue;
        }
        let word = value("type").or(value("Id")).unwrap_or("");
        let kind = if word.len() <= 2 { u8::from_str_radix(word, 16).ok() } else { None };
        let swap = kind == Some(0x82) || word.eq_ignore_ascii_case("0657FD6D-A4AB-43C4-84E5-0933C84B4F4F");
        rows.push(Row { name: name.trim().to_string(), start: start * SECTOR, length: size * SECTOR, kind, swap });
        if rows.len() > 1024 {
            return Err(damaged("it has too many partitions"));
        }
    }
    Ok(rows)
}

fn extended(r: &Row) -> bool {
    matches!(r.kind, Some(5 | 0xF | 0x85))
}

/// The places of the logical partitions are only in the text file, so the chain of their tables is made new.
fn logical(rows: &[Row]) -> Vec<(u64, Vec<u8>)> {
    let Some(ext) = rows.iter().find(|r| extended(r)) else { return Vec::new() };
    let mut inside: Vec<&Row> = rows.iter().filter(|r| !extended(r) && r.start > ext.start && r.start + r.length <= ext.start + ext.length).collect();
    inside.sort_by_key(|r| r.start);
    let mut end = ext.start;
    let mut places = Vec::new();
    for (i, r) in inside.iter().enumerate() {
        // the usual places are 1 MiB or 63 sectors before the partition
        let gap = r.start.saturating_sub(end) / SECTOR;
        let back = if gap >= 2048 { 2048 } else if gap >= 63 { 63 } else { 1 };
        if gap == 0 {
            return Vec::new();
        }
        places.push(if i == 0 { ext.start } else { r.start - back * SECTOR });
        end = r.start + r.length;
    }
    let word = |bytes: u64| ((bytes / SECTOR) as u32).to_le_bytes();
    let mut out = Vec::new();
    for (i, r) in inside.iter().enumerate() {
        let mut s = vec![0; SECTOR as usize];
        put(&mut s, 446, &[0, 0xFE, 0xFF, 0xFF, r.kind.unwrap_or(0x83), 0xFE, 0xFF, 0xFF]);
        put(&mut s, 454, &word(r.start - places[i]));
        put(&mut s, 458, &word(r.length));
        if let (Some(next), Some(at)) = (inside.get(i + 1), places.get(i + 1)) {
            put(&mut s, 462, &[0, 0xFE, 0xFF, 0xFF, 5, 0xFE, 0xFF, 0xFF]);
            put(&mut s, 470, &word(at - ext.start));
            put(&mut s, 474, &word(next.start + next.length - at));
        }
        put(&mut s, 510, &[0x55, 0xAA]);
        out.push((places[i], s));
    }
    out
}

/// The files with the content of a partition: `<name>.<file system>-ptcl-img…`.
fn content(names: &[String], folder: &Path, r: &Row, direct: bool) -> Result<Content, Fail> {
    if extended(r) {
        return Ok(Content::Nothing);
    }
    let mine: Vec<&String> = names.iter().filter(|n| n.strip_prefix(r.name.as_str()).is_some_and(|n| n.starts_with('.'))).collect();
    let mut image: Vec<&&String> = mine.iter().filter(|n| n.contains("-ptcl-img")).collect();
    image.sort();
    let Some(first) = image.first() else {
        return Ok(if r.swap || names.contains(&format!("swappt-{}.info", r.name)) {
            Content::Nothing
        } else if mine.iter().any(|n| n.contains("-img")) {
            Content::Missing("its image is not from partclone".into())
        } else {
            Content::Missing("the folder has no image of it".into())
        });
    };
    let packing = first.split("-ptcl-img").nth(1).unwrap_or("").trim_start_matches('.').split('.').next().unwrap_or("");
    if ["bz2", "xz", "lzma", "lzo", "lz4", "lrz", "lz"].contains(&packing) {
        return Ok(Content::Missing(format!("it is packed with {packing}")));
    }
    let data = Packed::open(Src::open_all(&parts(&folder.join(first.as_str()))?, direct)?)?;
    if first.contains(".dd-ptcl-img") {
        let mut b = [0; 15];
        if data.read(0, &mut b).is_err() || &b != b"partclone-image" {
            return Ok(Content::Raw(data));
        }
    }
    let v = Partclone::new(data).map_err(|e| Fail::new(e.code, format!("{} ({})", e.text, r.name)))?;
    Ok(Content::Volume(Box::new(v)))
}

impl Clonezilla {
    pub fn open(path: &Path, direct: bool) -> Result<Clonezilla, Fail> {
        let (folder, chosen) = folder_and_disk(path).ok_or_else(|| Fail::protocol("This is not a folder of Clonezilla."))?;
        let list = disks(&folder);
        let disk = match (chosen, &list[..]) {
            (Some(d), _) => d,
            (None, [d]) => d.clone(),
            (None, []) => return Err(damaged("the folder has no list of partitions")),
            _ => return Err(Fail::new("choose", format!("This folder has more than one disk. Open one of these files: {}.", list.iter().map(|d| format!("{d}-pt.sf")).collect::<Vec<_>>().join(", ")))),
        };
        let file = |end: &str| small(&folder.join(format!("{disk}{end}")));
        let text = |b: Option<Vec<u8>>| b.map(|b| String::from_utf8_lossy(&b).into_owned()).unwrap_or_default();
        let mut rows = table(&text(file("-pt.sf")?))?;
        rows.sort_by_key(|r| r.start);
        if rows.is_empty() {
            return Err(damaged("the list of the partitions is empty"));
        }
        let mut names = Vec::new();
        let mut files = (0u64, 0u32);
        for e in fs::read_dir(&folder)? {
            let e = e?;
            let m = e.metadata()?;
            if m.is_file() {
                files = (files.0 + m.len(), files.1 + 1);
                names.extend(e.file_name().into_string().ok());
            }
        }
        // the tables, the most important one last
        let mut tables: Vec<(u64, Vec<u8>)> = Vec::new();
        let mut size = 0;
        let last = rows.iter().map(|r| r.start + r.length).max().unwrap_or(0);
        for line in text(file("-pt.parted")?).lines() {
            if let Some((_, n)) = line.strip_prefix("Disk /dev/").and_then(|l| l.rsplit_once(": ")) {
                size = n.trim().strip_suffix('s').and_then(|n| n.parse::<u64>().ok()).and_then(|n| n.checked_mul(SECTOR)).unwrap_or(0);
            }
        }
        tables.extend(file("-hidden-data-after-mbr")?.map(|d| (SECTOR, d)));
        tables.extend(logical(&rows));
        tables.extend(file("-mbr")?.map(|mut d| {
            d.truncate(SECTOR as usize);
            (0, d)
        }));
        let gpt = file("-gpt-1st")?.filter(|d| d.get(512..520) == Some(b"EFI PART"));
        if let Some(d) = gpt {
            let end = u64le(&d, 512 + 32).saturating_add(1).saturating_mul(SECTOR);
            size = if size == 0 { end } else { size };
            tables.push((0, d));
            if let Some(d) = file("-gpt-2nd")?.filter(|d| d.len() % 512 == 0 && d.len() >= 1024 && &d[d.len() - 512..][..8] == b"EFI PART") {
                if end == size && size > d.len() as u64 {
                    tables.push((size - d.len() as u64, d));
                }
            }
        }
        size = size.max(last);
        if size > MOST_SIZE {
            return Err(damaged("the size of the disk is wrong"));
        }
        let mut out = Vec::new();
        let (mut told, mut without) = (Vec::new(), Vec::new());
        for r in &rows {
            let content = content(&names, &folder, r, direct)?;
            let what = match &content {
                Content::Volume(v) => v.fs.clone(),
                Content::Raw(_) => "raw".into(),
                Content::Missing(why) => {
                    without.push(json!({"name": r.name, "start": r.start, "text": why}));
                    String::new()
                }
                Content::Nothing => String::new(),
            };
            told.push(json!({"name": r.name, "start": r.start, "length": r.length, "fs": what}));
            if !extended(r) {
                out.push(Part { start: r.start, length: r.length, content });
            }
        }
        if out.windows(2).any(|w| w[0].start + w[0].length > w[1].start) {
            return Err(damaged("two partitions overlap"));
        }
        // one row of pieces: a later one replaces the bytes of the earlier ones, and no piece is inside a partition
        let mut pieces: Vec<(u64, Vec<u8>)> = Vec::new();
        for (at, d) in tables {
            let mut left = Vec::new();
            for (a, mut p) in std::mem::take(&mut pieces) {
                let (end, a_end) = (at + d.len() as u64, a + p.len() as u64);
                if a_end > end && a < end {
                    let cut = p.split_off((end.max(a) - a) as usize);
                    left.push((end.max(a), cut));
                } else if a >= end {
                    left.push((a, p));
                    continue;
                }
                p.truncate(at.saturating_sub(a) as usize);
                left.push((a, p));
            }
            left.push((at, d));
            left.retain(|p| !p.1.is_empty());
            pieces = left;
        }
        for p in &mut pieces {
            let end = out.iter().map(|x| x.start).filter(|s| *s > p.0).min().unwrap_or(size).min(size);
            p.1.truncate(end.saturating_sub(p.0) as usize);
        }
        pieces.retain(|p| !p.1.is_empty() && !out.iter().any(|x| x.start <= p.0 && p.0 < x.start + x.length));
        pieces.sort_by_key(|p| p.0);
        let meta = json!({"name": disk, "partitions": told, "without": without});
        Ok(Clonezilla { size, pieces, parts: out, files, meta })
    }
}

impl Part {
    fn read(&self, offset: u64, out: &mut [u8]) -> io::Result<()> {
        match &self.content {
            Content::Volume(v) => {
                let n = v.size().saturating_sub(offset).min(out.len() as u64) as usize;
                let (data, rest) = out.split_at_mut(n);
                rest.fill(0);
                if data.is_empty() { Ok(()) } else { v.read_at(offset, data) }
            }
            Content::Raw(p) => {
                p.read(offset, out)?;
                if offset + out.len() as u64 == self.length {
                    p.finish(self.length)?;
                }
                Ok(())
            }
            Content::Missing(why) => Err(bad(format!("the partition at byte {} has no content, because {why}", self.start))),
            Content::Nothing => {
                out.fill(0);
                Ok(())
            }
        }
    }
    fn hole(&self, offset: u64, length: u64) -> bool {
        match &self.content {
            Content::Volume(v) => offset >= v.size() || v.hole(offset, length.min(v.size() - offset)).is_some(),
            Content::Raw(_) | Content::Missing(_) => false,
            Content::Nothing => true,
        }
    }
}

/// The part of `a..a+n` that is inside `at..end`.
fn common(at: u64, end: u64, a: u64, n: u64) -> Option<(u64, u64)> {
    let (from, to) = (at.max(a), end.min(a.saturating_add(n)));
    (from < to).then_some((from, to))
}

impl Dev for Clonezilla {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        SECTOR as u32
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        within(offset, buf.len(), self.size)?;
        buf.fill(0);
        let end = offset + buf.len() as u64;
        for (a, d) in &self.pieces {
            if let Some((from, to)) = common(offset, end, *a, d.len() as u64) {
                buf[(from - offset) as usize..(to - offset) as usize].copy_from_slice(&d[(from - a) as usize..(to - a) as usize]);
            }
        }
        for p in &self.parts {
            if let Some((from, to)) = common(offset, end, p.start, p.length) {
                p.read(from - p.start, &mut buf[(from - offset) as usize..(to - offset) as usize])?;
            }
        }
        Ok(())
    }
}

impl Image for Clonezilla {
    fn info(&self) -> Info {
        Info { format: "clonezilla", kind: "dynamic", file_size: self.files.0, parts: self.files.1, block: 0, meta: self.meta.clone(), ..Default::default() }
    }
    fn hole(&self, offset: u64, length: u64) -> Option<Hole> {
        let end = offset.saturating_add(length);
        let data = self.pieces.iter().any(|(a, d)| common(offset, end, *a, d.len() as u64).is_some());
        let full = |p: &Part| common(offset, end, p.start, p.length).is_some_and(|(a, b)| !p.hole(a - p.start, b - a));
        (!data && !self.parts.iter().any(full)).then_some(Hole::Unused)
    }
}
