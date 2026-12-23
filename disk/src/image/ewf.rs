//! EWF version 1 (`.E01` of EnCase and FTK Imager), read only: more than one segment file, zlib chunks, the checksum of each
//! chunk and the MD5 of the disk. Logical evidence files (`.L01`), SMART files (`.s01`) and `.Ex01` are not supported.
use std::io;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

use miniz_oxide::inflate::core::{decompress, inflate_flags, DecompressorOxide};
use miniz_oxide::inflate::TINFLStatus;
use serde_json::json;

use super::{bad, damaged, hex, pieces, unsupported, within, Image, Info, Src, MOST_SIZE};
use crate::dev::Dev;
use crate::job::Fail;
use crate::fs::{u16le, u32le, u64le};

pub const MAGIC: &[u8] = b"EVF\x09\x0d\x0a\xff\x00";
const SECTION: u64 = 76;
const MOST_ENTRIES: u64 = 1 << 21;
const MOST_SECTIONS: usize = 1 << 20;
const PACKED: u32 = 1 << 31;

pub fn adler32(data: &[u8]) -> u32 {
    let (mut a, mut b) = (1u32, 0u32);
    // the largest number of bytes before a sum can pass 32 bits
    for piece in data.chunks(5552) {
        for x in piece {
            a += u32::from(*x);
            b += a;
        }
        a %= 65521;
        b %= 65521;
    }
    b << 16 | a
}

/// The offsets of the chunks in one table section. All places are in the row of all segment files.
#[derive(Clone)]
struct Table {
    first: u64,
    count: u64,
    /// The table header, and the one of its copy.
    at: Vec<u64>,
    /// The start of the segment file.
    file: u64,
    /// The area with the data of the chunks.
    from: u64,
    to: u64,
}

/// The place of each chunk: (offset, end, compressed).
type Places = Vec<(u64, u64, bool)>;

pub struct Ewf {
    src: Src,
    size: u64,
    sector: u32,
    chunk: u64,
    tables: Vec<Table>,
    md5: Option<[u8; 16]>,
    sha1: Option<[u8; 20]>,
    places: Mutex<Option<(usize, Arc<Places>)>>,
    last: Mutex<(u64, Arc<Vec<u8>>)>,
}

/// The name ending of a segment: E01 to E99, then EAA to EZZ, FAA to ZZZ. `first`: "E" or "e".
fn ending(number: u32, first: u8) -> Option<String> {
    if number < 100 {
        return Some(format!("{}{number:02}", first as char));
    }
    let n = number - 100;
    let (a, b, c) = (n / 676, n / 26 % 26, n % 26);
    let base = if first.is_ascii_lowercase() { b'a' } else { b'A' };
    let head = u32::from(first) + a;
    (head <= u32::from(base) + 25).then(|| [head as u8, base + b as u8, base + c as u8].iter().map(|b| *b as char).collect())
}

struct Volume {
    chunks: u64,
    chunk: u64,
    sector: u32,
    size: u64,
    set: [u8; 16],
}

fn volume(d: &[u8]) -> Result<Volume, Fail> {
    let end = d.len() - 4;
    if adler32(&d[..end]) != u32le(d, end) {
        return Err(damaged("the facts of the disk are wrong"));
    }
    let long = d.len() >= 1052;
    let (chunks, per, sector) = (u64::from(u32le(d, 4)), u64::from(u32le(d, 8)), u32le(d, 12));
    let sectors = if long { u64le(d, 16) } else { u64::from(u32le(d, 16)) };
    let size = sectors.checked_mul(u64::from(sector)).filter(|s| (1..=MOST_SIZE).contains(s));
    let chunk = per * u64::from(sector);
    match size {
        Some(size) if [512, 1024, 2048, 4096].contains(&sector) && (1..=16 << 20).contains(&chunk) => {
            let set = if long { d[64..80].try_into().unwrap_or_default() } else { [0; 16] };
            Ok(Volume { chunks, chunk, sector, size, set })
        }
        _ => Err(damaged("the size of the disk is wrong")),
    }
}

impl Ewf {
    pub fn open(path: &Path, direct: bool) -> Result<Ewf, Fail> {
        // all names come from the first segment, also when the user chose another one
        let old = path.extension().and_then(|e| e.to_str()).unwrap_or("").as_bytes().first().copied().unwrap_or(b'E');
        let letter = if old.is_ascii_lowercase() { b'e' } else { b'E' };
        let mut files: Vec<PathBuf> = Vec::new();
        let (mut at, mut tables) = (0u64, Vec::<Table>::new());
        let (mut facts, mut md5, mut sha1) = (None::<Volume>, None, None);
        let mut chunks = 0u64;
        let mut seen = 0;
        loop {
            let number = files.len() as u32 + 1;
            let name = ending(number, letter).ok_or_else(|| damaged("it has too many files"))?;
            let file = if number == 1 && Src::open(path, false).and_then(|s| s.vec(0, 13)).is_ok_and(|h| u16le(&h, 9) == 1) { path.to_path_buf() } else { path.with_extension(name) };
            let name = file.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            let src = Src::open(&file, false).map_err(|e| if e.kind() == io::ErrorKind::NotFound { damaged(format!("the file {name} is missing")) } else { e.into() })?;
            let len = src.size();
            let head = src.vec(0, 13).map_err(|_| damaged(format!("{name} is too short")))?;
            if !head.starts_with(MAGIC) || head[8] != 1 || u32::from(u16le(&head, 9)) != number & 0xFFFF {
                return Err(damaged(format!("{name} is not file {number} of the image")));
            }
            let mut here = 13u64;
            let mut data = (0, 0);
            let more = loop {
                seen += 1;
                if seen > MOST_SECTIONS {
                    return Err(damaged("it has too many sections"));
                }
                let h = src.vec(here, SECTION as usize).map_err(|_| damaged(format!("{name} has no end")))?;
                if adler32(&h[..72]) != u32le(&h, 72) {
                    return Err(damaged(format!("a section of {name} is wrong")));
                }
                let kind = h[..16].split(|b| *b == 0).next().unwrap_or_default();
                let next = u64le(&h, 16);
                match kind {
                    b"next" => break true,
                    b"done" => break false,
                    _ => {}
                }
                if next < here + SECTION || next > len {
                    return Err(damaged(format!("a section of {name} is wrong")));
                }
                let (body, size) = (here + SECTION, next - here - SECTION);
                match kind {
                    b"volume" | b"disk" | b"data" if size >= 94 => {
                        let v = volume(&src.vec(body, if size >= 1052 { 1052 } else { 94 })?)?;
                        match &facts {
                            None => facts = Some(v),
                            Some(f) if f.set != v.set || f.size != v.size => return Err(damaged(format!("{name} is from another image"))),
                            _ => {}
                        }
                    }
                    b"sectors" => data = (body, next),
                    b"table" if size >= 24 => {
                        let count = u64::from(u32le(&src.vec(body, 24)?, 0));
                        if count > MOST_ENTRIES || 24 + count * 4 > size {
                            return Err(damaged(format!("a table of {name} is wrong")));
                        }
                        // the first version of the format has the data in the table section
                        let (from, to) = if data.1 > 0 { data } else { (body + 24 + count * 4, next) };
                        tables.push(Table { first: chunks, count, at: vec![at + body], file: at, from: at + from, to: at + to });
                        chunks += count;
                        data = (0, 0);
                    }
                    b"table2" if size >= 24 => {
                        if let Some(t) = tables.last_mut().filter(|t| t.at.len() == 1 && 24 + t.count * 4 <= size) {
                            t.at.push(at + body);
                        }
                    }
                    b"hash" if size >= 36 => {
                        let d = src.vec(body, 36)?;
                        if adler32(&d[..32]) != u32le(&d, 32) {
                            return Err(damaged("the MD5 has a wrong checksum"));
                        }
                        md5 = d.first_chunk().copied().filter(|m| *m != [0; 16]).or(md5);
                    }
                    b"digest" if size >= 80 => {
                        let d = src.vec(body, 80)?;
                        if adler32(&d[..76]) != u32le(&d, 76) {
                            return Err(damaged("the MD5 has a wrong checksum"));
                        }
                        md5 = md5.or(d.first_chunk().copied().filter(|m| *m != [0; 16]));
                        sha1 = d[16..].first_chunk().copied().filter(|m| *m != [0; 20]);
                    }
                    b"ltree" | b"ltypes" => return Err(unsupported("it has files and not a disk")),
                    _ => {}
                }
                here = next;
            };
            files.push(file);
            at += len;
            if !more {
                break;
            }
        }
        let v = facts.ok_or_else(|| damaged("it has no facts of the disk"))?;
        let need = v.size.div_ceil(v.chunk);
        if chunks < need || v.chunks != 0 && v.chunks < need {
            return Err(damaged("a part of the disk is missing"));
        }
        let src = Src::open_all(&files, direct)?;
        Ok(Ewf { src, size: v.size, sector: v.sector, chunk: v.chunk, tables, md5, sha1, places: Mutex::new(None), last: Mutex::new((u64::MAX, Arc::default())) })
    }

    pub fn md5(&self) -> Option<[u8; 16]> {
        self.md5
    }

    fn load(&self, t: &Table, at: u64) -> io::Result<Places> {
        let wrong = || bad("a table is wrong");
        let h = self.src.vec(at, 24)?;
        if adler32(&h[..20]) != u32le(&h, 20) || u64::from(u32le(&h, 0)) != t.count {
            return Err(wrong());
        }
        let base = u64le(&h, 8);
        let raw = self.src.vec(at + 24, t.count as usize * 4)?;
        // the first version of the format has no checksum here
        if t.from != at + 24 + t.count * 4 && self.src.vec(at + 24 + t.count * 4, 4)? != adler32(&raw).to_le_bytes() {
            return Err(wrong());
        }
        let mut list = Places::with_capacity(t.count as usize);
        let (mut before, mut over) = (0, false);
        for e in raw.as_chunks::<4>().0.iter().map(|c| u32::from_le_bytes(*c)) {
            // EnCase 6.7 used bit 31 for the offset after 2 GiB. Such chunks are not compressed
            over |= e & !PACKED < before;
            before = e & !PACKED;
            let offset = if over { e } else { before };
            let start = base.checked_add(t.file + u64::from(offset)).filter(|s| (t.from..t.to).contains(s)).ok_or_else(wrong)?;
            if let Some(l) = list.last_mut() {
                l.1 = start;
            }
            list.push((start, t.to, e & PACKED != 0 && !over));
        }
        if list.iter().any(|p| p.0 >= p.1) {
            return Err(wrong());
        }
        Ok(list)
    }

    fn place(&self, i: u64) -> io::Result<(u64, u64, bool)> {
        let n = self.tables.partition_point(|t| t.first + t.count <= i);
        let t = self.tables.get(n).ok_or_else(|| bad("a part of the disk is missing"))?;
        let mut have = self.places.lock().map_err(|_| io::Error::other("lock"))?;
        let places = match &*have {
            Some((k, p)) if *k == n => p.clone(),
            _ => {
                let mut result = Err(bad("a table is wrong"));
                for at in &t.at {
                    result = self.load(t, *at);
                    if result.is_ok() {
                        break;
                    }
                }
                let p = Arc::new(result?);
                *have = Some((n, p.clone()));
                p
            }
        };
        places.get((i - t.first) as usize).copied().ok_or_else(|| bad("a table is wrong"))
    }

    fn unpack(&self, i: u64) -> io::Result<Arc<Vec<u8>>> {
        {
            let last = self.last.lock().map_err(|_| io::Error::other("lock"))?;
            if last.0 == i {
                return Ok(last.1.clone());
            }
        }
        let want = (self.size - i * self.chunk).min(self.chunk) as usize;
        let (from, to, packed) = self.place(i)?;
        let wrong = || bad(format!("the checksum of the block at byte {} is wrong", i * self.chunk));
        let data = if packed {
            let raw = self.src.vec(from, (to - from).min(self.chunk * 2 + 4096) as usize)?;
            let mut out = vec![0; self.chunk as usize];
            let mut d = Box::<DecompressorOxide>::default();
            let (status, _, n) = decompress(&mut d, &raw, &mut out, 0, inflate_flags::TINFL_FLAG_PARSE_ZLIB_HEADER | inflate_flags::TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
            if status != TINFLStatus::Done || n < want {
                return Err(wrong());
            }
            out
        } else {
            let len = (to - from).min(self.chunk + 4) as usize;
            if len < want + 4 {
                return Err(wrong());
            }
            let mut raw = self.src.vec(from, len)?;
            if adler32(&raw[..len - 4]) != u32le(&raw, len - 4) {
                return Err(wrong());
            }
            raw.truncate(len - 4);
            raw
        };
        let data = Arc::new(data);
        *self.last.lock().map_err(|_| io::Error::other("lock"))? = (i, data.clone());
        Ok(data)
    }
}

impl Dev for Ewf {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        within(offset, buf.len(), self.size)?;
        for (i, inside, out) in pieces(offset, buf, self.chunk) {
            let data = self.unpack(i)?;
            let from = data.get(inside as usize..inside as usize + out.len()).ok_or_else(|| bad("a block is too short"))?;
            out.copy_from_slice(from);
        }
        Ok(())
    }
}

impl Image for Ewf {
    fn info(&self) -> Info {
        let meta = json!({"md5": self.md5.map(|m| hex(&m)), "sha1": self.sha1.map(|m| hex(&m))});
        Info { format: "ewf", kind: "full", file_size: self.src.size(), parts: self.src.parts(), block: self.chunk as u32, meta, ..Default::default() }
    }
    fn md5(&self) -> Option<[u8; 16]> {
        self.md5
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_and_checksum() {
        let name = |n| ending(n, b'E').unwrap_or_default();
        assert_eq!([name(1), name(99), name(100), name(125), name(126), name(775), name(776)], ["E01", "E99", "EAA", "EAZ", "EBA", "EZZ", "FAA"]);
        assert_eq!((ending(14971, b'E').as_deref(), ending(14972, b'E'), ending(100, b'e').as_deref()), (Some("ZZZ"), None, Some("eaa")));
        assert_eq!((adler32(b""), adler32(b"Wikipedia")), (1, 0x11E6_0398));
    }
}
