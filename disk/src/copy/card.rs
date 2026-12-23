//! The date and the camera of a picture or a video, for the folders of a camera card. The files are not trusted: each read and each
//! count has a limit.
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

use crate::job::Fail;
use crate::sys::copy as sys;

#[derive(Default, Debug, PartialEq)]
pub struct Shot {
    pub date: Option<(u32, u32, u32)>,
    pub camera: String,
}

const BOXES: u32 = 4000;
/// Seconds from 1904 to 1970.
const MAC: u64 = 2_082_844_800;

struct Bytes<'a, R: Read + Seek> {
    file: &'a mut R,
    /// The count of reads that are left.
    left: u32,
}
impl<R: Read + Seek> Bytes<'_, R> {
    fn at(&mut self, at: u64, len: usize) -> Option<Vec<u8>> {
        self.left = self.left.checked_sub(1)?;
        self.file.seek(SeekFrom::Start(at)).ok()?;
        let mut b = vec![0u8; len.min(64 * 1024)];
        self.file.read_exact(&mut b).ok()?;
        Some(b)
    }
}

/// "2024:05:06 10:11:12".
fn exif_date(b: &[u8]) -> Option<(u32, u32, u32)> {
    let n = |a: usize, z: usize| std::str::from_utf8(b.get(a..z)?).ok()?.parse::<u32>().ok();
    let (y, m, d) = (n(0, 4)?, n(5, 7)?, n(8, 10)?);
    ((1826..=9999).contains(&y) && (1..=12).contains(&m) && (1..=31).contains(&d)).then_some((y, m, d))
}

#[derive(Default)]
struct Tags {
    make: String,
    model: String,
    taken: Option<(u32, u32, u32)>,
    changed: Option<(u32, u32, u32)>,
}

/// One TIFF block that starts at `base`: the first folder of tags, and the EXIF folder.
fn tiff<R: Read + Seek>(b: &mut Bytes<R>, base: u64, tags: &mut Tags) -> Option<()> {
    let head = b.at(base, 8)?;
    let little = match head.get(..2)? {
        b"II" => true,
        b"MM" => false,
        _ => return None,
    };
    let u16_ = |s: &[u8]| if little { u16::from_le_bytes([s[0], s[1]]) } else { u16::from_be_bytes([s[0], s[1]]) };
    let u32_ = |s: &[u8]| if little { u32::from_le_bytes([s[0], s[1], s[2], s[3]]) } else { u32::from_be_bytes([s[0], s[1], s[2], s[3]]) };
    let mut folders = vec![u64::from(u32_(&head[4..]))];
    // at most the first folder and the EXIF folder
    for i in 0..2 {
        let Some(&at) = folders.get(i) else { break };
        let count = u16_(&b.at(base + at, 2)?).min(512) as usize;
        let list = b.at(base + at + 2, count * 12)?;
        for e in list.as_chunks::<12>().0 {
            let (tag, len, value) = (u16_(e), u32_(&e[4..]), u32_(&e[8..]));
            let mut text = || -> Option<Vec<u8>> {
                let len = (len as usize).min(128);
                if len <= 4 { Some(e[8..8 + len].to_vec()) } else { b.at(base + u64::from(value), len) }
            };
            let word = |t: Vec<u8>| String::from_utf8_lossy(t.split(|c| *c == 0).next().unwrap_or(&[])).trim().to_string();
            match tag {
                0x010F => tags.make = text().map(word).unwrap_or_default(),
                0x0110 => tags.model = text().map(word).unwrap_or_default(),
                0x0132 => tags.changed = text().as_deref().and_then(exif_date),
                0x9003 => tags.taken = text().as_deref().and_then(exif_date),
                0x8769 if i == 0 => folders.push(u64::from(value)),
                _ => {}
            }
        }
    }
    Some(())
}

/// The EXIF block of a JPEG file.
fn jpeg<R: Read + Seek>(b: &mut Bytes<R>, tags: &mut Tags) -> Option<()> {
    let mut at = 2u64;
    for _ in 0..200 {
        let h = b.at(at, 4)?;
        if h[0] != 0xFF || h[1] == 0xDA {
            return None;
        }
        let len = u64::from(u16::from_be_bytes([h[2], h[3]]));
        if h[1] == 0xE1 && b.at(at + 4, 6).as_deref() == Some(b"Exif\0\0") {
            return tiff(b, at + 10, tags);
        }
        at += 2 + len.max(2);
    }
    None
}

/// The boxes of an MP4, MOV, CR3 or HEIC file.
fn boxes<R: Read + Seek>(b: &mut Bytes<R>, mut at: u64, end: u64, depth: u32, tags: &mut Tags, made: &mut Option<u64>) {
    let mut n = 0;
    while at + 8 <= end && n < BOXES && depth < 6 {
        n += 1;
        let Some(h) = b.at(at, 8) else { return };
        let mut size = u64::from(u32::from_be_bytes([h[0], h[1], h[2], h[3]]));
        let mut head = 8;
        if size == 1 {
            let Some(l) = b.at(at + 8, 8) else { return };
            size = u64::from_be_bytes(l.try_into().unwrap_or_default());
            head = 16;
        } else if size == 0 {
            size = end - at;
        }
        let Some(next) = at.checked_add(size).filter(|n| size >= head && *n <= end) else { return };
        match &h[4..8] {
            b"moov" => boxes(b, at + head, next, depth + 1, tags, made),
            // the box of Canon: 16 bytes of its ID come first
            b"uuid" if depth == 1 => boxes(b, at + head + 16, next, depth + 1, tags, made),
            b"CMT1" | b"CMT2" => {
                tiff(b, at + head, tags);
            }
            b"mvhd" => {
                if let Some(v) = b.at(at + head, 12) {
                    let t = if v[0] == 1 { u64::from_be_bytes(v[4..12].try_into().unwrap_or_default()) } else { u64::from(u32::from_be_bytes([v[4], v[5], v[6], v[7]])) };
                    *made = (t > MAC).then(|| t - MAC);
                }
            }
            _ => {}
        }
        at = next;
    }
}

/// A HEIC file keeps its EXIF block in the data: it starts with "Exif\0\0".
fn search<R: Read + Seek>(b: &mut Bytes<R>, len: u64, tags: &mut Tags) -> Option<()> {
    const STEP: u64 = 60 * 1024;
    let mut at = 0;
    while at + 16 < len.min(4 << 20) {
        let piece = b.at(at, (len - at).min(STEP + 16) as usize)?;
        if let Some(i) = piece.windows(8).position(|w| &w[..6] == b"Exif\0\0" && (&w[6..] == b"II" || &w[6..] == b"MM")) {
            return tiff(b, at + i as u64 + 6, tags);
        }
        at += STEP;
    }
    None
}

pub fn read<R: Read + Seek>(file: &mut R, len: u64) -> Shot {
    let mut b = Bytes { file, left: 20_000 };
    let mut tags = Tags::default();
    let mut made = None;
    if let Some(head) = b.at(0, len.min(12) as usize) {
        if head.starts_with(&[0xFF, 0xD8]) {
            jpeg(&mut b, &mut tags);
        } else if head.starts_with(b"II") || head.starts_with(b"MM") {
            tiff(&mut b, 0, &mut tags);
        } else if head.get(4..8) == Some(b"ftyp") {
            boxes(&mut b, 0, len, 0, &mut tags, &mut made);
            let heic = head.get(8..12).is_some_and(|m| matches!(m, b"heic" | b"heix" | b"mif1" | b"avif"));
            if heic && tags.taken.is_none() {
                search(&mut b, len, &mut tags);
            }
        }
    }
    let date = tags.taken.or(tags.changed).or_else(|| made.and_then(|s| sys::local_date(i64::try_from(s).ok()?)));
    let camera = if tags.model.is_empty() { tags.make } else { tags.model };
    Shot { date, camera }
}

/// A name of a camera as a part of a folder name.
fn clean(name: &str) -> String {
    let s: String = name.chars().map(|c| if c < ' ' || "\\/:*?\"<>|".contains(c) { '_' } else { c }).take(60).collect();
    let s = s.trim().trim_end_matches(['.', ' ']);
    if s.is_empty() { "Camera".into() } else { s.into() }
}

/// The folder of a file of a camera card, below the target, with `/`. `mtime` in nanoseconds counts when the file has no date.
pub fn folder(pattern: &str, path: &Path, mtime: i64, is_file: bool) -> Result<String, Fail> {
    let shot = match sys::open_read(path) {
        Ok(mut f) if is_file => {
            let len = f.metadata().map_or(0, |m| m.len());
            read(&mut f as &mut File, len)
        }
        _ => Shot::default(),
    };
    let (y, m, d) = shot.date.or_else(|| sys::local_date(mtime.div_euclid(1_000_000_000))).unwrap_or((1970, 1, 1));
    let camera = clean(&shot.camera);
    let names: Vec<String> = pattern
        .split(['/', '\\'])
        .filter(|n| !n.is_empty())
        .map(|n| n.replace("{yyyy}", &format!("{y:04}")).replace("{mm}", &format!("{m:02}")).replace("{dd}", &format!("{d:02}")).replace("{camera}", &camera))
        .collect();
    if names.iter().any(|n| !super::util::name_safe(n)) {
        return Err(Fail::protocol("card_folders is not valid."));
    }
    Ok(names.join("/"))
}
