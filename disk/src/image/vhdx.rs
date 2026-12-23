//! VHDX, fixed and dynamic (the specification [MS-VHDX]). All numbers are little-endian. Two headers, two region tables,
//! a log, a region of metadata and a table of blocks (BAT). A log that is not empty is replayed in memory only.
use std::collections::HashMap;
use std::fs::File;
use std::io;

use super::make::DiskWriter;
use super::{crc32c, damaged, hex, pieces, put, random, unsupported, within, write_at, Hole, Image, Info, Src, MOST_SIZE};
use crate::dev::Dev;
use crate::fs::{u16le, u32le, u64le};
use crate::job::Fail;

const MB: u64 = 1 << 20;
const KB64: u64 = 1 << 16;
const MOST_ENTRIES: u64 = 1 << 25;
const MOST_LOG: u64 = 64 * MB;

/// A GUID in its form on disk.
const fn guid(a: u32, b: u16, c: u16, d: [u8; 8]) -> [u8; 16] {
    let (a, b, c) = (a.to_le_bytes(), b.to_le_bytes(), c.to_le_bytes());
    [a[0], a[1], a[2], a[3], b[0], b[1], c[0], c[1], d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7]]
}
const BAT: [u8; 16] = guid(0x2DC27766, 0xF623, 0x4200, [0x9D, 0x64, 0x11, 0x5E, 0x9B, 0xFD, 0x4A, 0x08]);
const METADATA: [u8; 16] = guid(0x8B7CA206, 0x4790, 0x4B9A, [0xB8, 0xFE, 0x57, 0x5F, 0x05, 0x0F, 0x88, 0x6E]);
const FILE_PARAMETERS: [u8; 16] = guid(0xCAA16737, 0xFA36, 0x4D43, [0xB3, 0xB6, 0x33, 0xF0, 0xAA, 0x44, 0xE7, 0x6B]);
const DISK_SIZE: [u8; 16] = guid(0x2FA54224, 0xCD1B, 0x4876, [0xB2, 0x11, 0x5D, 0xBE, 0xD8, 0x3B, 0xF4, 0xB8]);
const DISK_ID: [u8; 16] = guid(0xBECA12AB, 0xB2E6, 0x4523, [0x93, 0xEF, 0xC3, 0x09, 0xE0, 0x00, 0xC7, 0x46]);
const LOGICAL: [u8; 16] = guid(0x8141BF1D, 0xA96F, 0x4709, [0xBA, 0x47, 0xF2, 0x33, 0xA8, 0xFA, 0xAB, 0x5F]);
const PHYSICAL: [u8; 16] = guid(0xCDA348C7, 0x445D, 0x4471, [0x9C, 0xC9, 0xE9, 0x88, 0x52, 0x51, 0xC5, 0x56]);

const ZERO: u64 = 2;
const FULL: u64 = 6;
const PARTIAL: u64 = 7;

/// The CRC of a structure, with its own field as zero.
fn crc_ok(b: &[u8]) -> bool {
    let mut copy = b.to_vec();
    put(&mut copy, 4, &[0; 4]);
    u32le(b, 4) == crc32c(&copy)
}
fn seal(b: &mut [u8]) {
    put(b, 4, &[0; 4]);
    let c = crc32c(b);
    put(b, 4, &c.to_le_bytes());
}

pub fn possible(size: u64, sector: u32) -> Result<(), Fail> {
    if ![512, 4096].contains(&sector) {
        return Err(Fail::unsupported("A VHDX file needs sectors of 512 or 4096 bytes."));
    }
    if size > 64 << 40 {
        return Err(Fail::new("too_large", "A VHDX file can hold at most 64 TB."));
    }
    Ok(())
}

/// The file with the changes of its log.
struct Logged {
    src: Src,
    /// Changed pieces of 4096 bytes, by their offset. None: zeros.
    patched: HashMap<u64, Option<Vec<u8>>>,
    size: u64,
}
impl Logged {
    fn read(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        within(offset, buf.len(), self.size).map_err(|_| super::bad("the file ends too early"))?;
        if self.patched.is_empty() {
            return self.src.read(offset, buf);
        }
        for (i, inside, out) in pieces(offset, buf, 4096) {
            let at = i * 4096;
            match self.patched.get(&at) {
                Some(Some(d)) => out.copy_from_slice(&d[inside as usize..inside as usize + out.len()]),
                Some(None) => out.fill(0),
                None => {
                    // past the end of the real file, the replay has zeros
                    let real = self.src.size().saturating_sub(at + inside).min(out.len() as u64) as usize;
                    out[real..].fill(0);
                    if real > 0 {
                        self.src.read(at + inside, &mut out[..real])?;
                    }
                }
            }
        }
        Ok(())
    }
    fn vec(&self, offset: u64, len: usize) -> Result<Vec<u8>, Fail> {
        within(offset, len, self.size).map_err(|_| damaged("a structure is outside the file"))?;
        let mut b = vec![0; len];
        self.read(offset, &mut b)?;
        Ok(b)
    }
}

/// The current header: (its number 0 or 1, its bytes).
fn header(src: &Src) -> Result<(usize, Vec<u8>), Fail> {
    let mut best: Option<(u64, usize, Vec<u8>)> = None;
    for (i, at) in [KB64, 2 * KB64].into_iter().enumerate() {
        let h = src.vec(at, 4096)?;
        if h.starts_with(b"head") && crc_ok(&h) && u16le(&h, 66) == 1 {
            let n = u64le(&h, 8);
            if best.as_ref().is_none_or(|b| n > b.0) {
                best = Some((n, i, h));
            }
        }
    }
    best.map(|b| (b.1, b.2)).ok_or_else(|| damaged("both headers are wrong"))
}

/// One valid entry of the log.
struct LogEntry {
    length: u64,
    tail: u64,
    number: u64,
    data: Vec<u8>,
}

fn log_entry(log: &[u8], at: u64, id: &[u8]) -> Option<LogEntry> {
    let size = log.len() as u64;
    // the log is a circle
    let piece = |from: u64, len: u64| -> Vec<u8> {
        (0..len.div_ceil(4096)).flat_map(|k| {
            let p = ((from + k * 4096) % size) as usize;
            log[p..p + 4096].iter().copied()
        }).collect()
    };
    let head = &log[at as usize..at as usize + 4096];
    if !head.starts_with(b"loge") || head.get(32..48) != Some(id) {
        return None;
    }
    let length = u64::from(u32le(head, 8));
    let tail = u64::from(u32le(head, 12));
    let number = u64le(head, 16);
    if length < 4096 || !length.is_multiple_of(4096) || length > size || !tail.is_multiple_of(4096) || tail >= size || number == 0 {
        return None;
    }
    let data = piece(at, length);
    crc_ok(&data).then_some(LogEntry { length, tail, number, data })
}

/// Changed pieces of 4096 bytes, by their offset. None: zeros.
type Patches = HashMap<u64, Option<Vec<u8>>>;

/// The changes of the active sequence of the log.
fn replay(src: &Src, offset: u64, length: u64, id: &[u8]) -> Result<(Patches, u64), Fail> {
    if length == 0 || !length.is_multiple_of(MB) || length > MOST_LOG || offset < MB || offset.checked_add(length).is_none_or(|e| e > src.size()) {
        return Err(damaged("the log is outside the file"));
    }
    let log = src.vec(offset, length as usize)?;
    let entries: HashMap<u64, LogEntry> = (0..length / 4096).filter_map(|i| Some((i * 4096, log_entry(&log, i * 4096, id)?))).collect();
    let mut heads: Vec<(&u64, &LogEntry)> = entries.iter().collect();
    heads.sort_by_key(|h| std::cmp::Reverse(h.1.number));
    for (head_at, head) in heads {
        // from the tail to this head, the numbers must follow each other
        let mut chain = Vec::new();
        let mut at = head.tail;
        let mut next = None;
        let complete = loop {
            let Some(e) = entries.get(&at) else { break false };
            if next.is_some_and(|n| n != e.number) || chain.len() as u64 > length / 4096 {
                break false;
            }
            chain.push(e);
            if at == *head_at {
                break true;
            }
            next = Some(e.number + 1);
            at = (at + e.length) % length;
        };
        if !complete {
            continue;
        }
        let mut patched = HashMap::new();
        let mut end = 0;
        let mut budget = 1u64 << 20;
        for e in chain {
            let d = &e.data;
            let count = u64::from(u32le(d, 24));
            if 64 + count * 32 > e.length {
                return Err(damaged("a log entry has too many descriptors"));
            }
            // the descriptors fill whole sectors, then come the data sectors
            let mut data_at = ((64 + count * 32).next_multiple_of(4096)) as usize;
            for k in 0..count as usize {
                let x = &d[64 + k * 32..96 + k * 32];
                let target = u64le(x, 16);
                if u64le(x, 24) != e.number || !target.is_multiple_of(4096) || target >= MOST_SIZE {
                    return Err(damaged("a log descriptor is wrong"));
                }
                if x.starts_with(b"zero") {
                    let len = u64le(x, 8);
                    if !len.is_multiple_of(4096) || len / 4096 > budget {
                        return Err(damaged("the log has a range of zeros that is too long"));
                    }
                    budget -= len / 4096;
                    for p in 0..len / 4096 {
                        patched.insert(target + p * 4096, None);
                    }
                    end = end.max(target + len);
                } else if x.starts_with(b"desc") {
                    let s = d.get(data_at..data_at + 4096).ok_or_else(|| damaged("a log entry is too short"))?;
                    let number = u64::from(u32le(s, 4)) << 32 | u64::from(u32le(s, 4092));
                    if !s.starts_with(b"data") || number != e.number {
                        return Err(damaged("a data sector of the log is wrong"));
                    }
                    let mut whole = x[8..16].to_vec();
                    whole.extend_from_slice(&s[8..4092]);
                    whole.extend_from_slice(&x[4..8]);
                    patched.insert(target, Some(whole));
                    end = end.max(target + 4096);
                    data_at += 4096;
                } else {
                    return Err(damaged("a log descriptor is unknown"));
                }
            }
            end = end.max(u64le(d, 56));
        }
        return Ok((patched, end.min(MOST_SIZE)));
    }
    Err(damaged("the log has no complete sequence"))
}

struct Region {
    at: u64,
    length: u64,
}

/// The places of the BAT and the metadata, from the first region table that is right.
fn regions(f: &Logged) -> Result<(Region, Region), Fail> {
    for table_at in [3 * KB64, 4 * KB64] {
        let t = f.vec(table_at, KB64 as usize)?;
        if !t.starts_with(b"regi") || !crc_ok(&t) || u32le(&t, 8) > 2047 {
            continue;
        }
        let (mut bat, mut meta) = (None, None);
        for e in t[16..].as_chunks::<32>().0.iter().take(u32le(&t, 8) as usize) {
            let region = Region { at: u64le(e, 16), length: u64::from(u32le(e, 24)) };
            if region.at < MB || region.at.checked_add(region.length).is_none_or(|end| end > f.size) {
                return Err(damaged("a region is outside the file"));
            }
            match e[..16].try_into().unwrap_or([0; 16]) {
                BAT => bat = Some(region),
                METADATA => meta = Some(region),
                _ if u32le(e, 28) & 1 != 0 => return Err(unsupported("it has a region that Conqueror doesn't know")),
                _ => {}
            }
        }
        return bat.zip(meta).ok_or_else(|| damaged("a region is missing"));
    }
    Err(damaged("both region tables are wrong"))
}

pub struct Vhdx {
    file: Logged,
    size: u64,
    sector: u32,
    block: u64,
    /// Blocks in each chunk. After each chunk of the BAT is one entry for a bitmap.
    ratio: u64,
    fixed: bool,
    uuid: Vec<u8>,
    bat: Vec<u64>,
    bat_region: (u64, u64),
    meta_region: (u64, u64),
    log_used: bool,
}

/// The entries of the BAT of a disk without a parent.
fn bat_entries(size: u64, block: u64, ratio: u64) -> u64 {
    let blocks = size.div_ceil(block);
    if blocks == 0 { 0 } else { blocks + (blocks - 1) / ratio }
}

impl Vhdx {
    pub fn open(src: Src) -> Result<Vhdx, Fail> {
        if src.size() < MB || src.vec(0, 8)? != b"vhdxfile" {
            return Err(damaged("the start of the file is wrong"));
        }
        let (_, h) = header(&src)?;
        let id = &h[48..64];
        let log_used = id.iter().any(|b| *b != 0);
        let (patched, end) = if log_used { replay(&src, u64le(&h, 72), u64::from(u32le(&h, 68)), id)? } else { (HashMap::new(), 0) };
        let size = src.size().max(end);
        let file = Logged { src, patched, size };
        let (bat, meta) = regions(&file)?;
        if !(KB64..=16 * MB).contains(&meta.length) {
            return Err(damaged("the metadata region has a wrong size"));
        }
        let m = file.vec(meta.at, meta.length as usize)?;
        if !m.starts_with(b"metadata") || u16le(&m, 10) > 2047 {
            return Err(damaged("the table of metadata is wrong"));
        }
        let item = |want: [u8; 16], len: usize| -> Result<&[u8], Fail> {
            let found = m[32..KB64 as usize].as_chunks::<32>().0.iter().take(usize::from(u16le(&m, 10))).find(|e| e[..16] == want);
            let e = found.ok_or_else(|| damaged("a value of the metadata is missing"))?;
            let at = u32le(e, 16) as usize;
            m.get(at..).filter(|_| at >= KB64 as usize && u32le(e, 20) as usize >= len).and_then(|s| s.get(..len)).ok_or_else(|| damaged("a value of the metadata is outside its region"))
        };
        let p = item(FILE_PARAMETERS, 8)?;
        let (block, flags) = (u64::from(u32le(p, 0)), u32le(p, 4));
        if flags & 2 != 0 {
            return Err(unsupported("it is a differencing disk, which needs a parent"));
        }
        let disk = u64le(item(DISK_SIZE, 8)?, 0);
        let sector = u32le(item(LOGICAL, 4)?, 0);
        let uuid = item(DISK_ID, 16)?.to_vec();
        if !block.is_power_of_two() || !(MB..=256 * MB).contains(&block) || ![512, 4096].contains(&sector) || disk == 0 || disk > MOST_SIZE || !disk.is_multiple_of(u64::from(sector)) {
            return Err(damaged("the sizes of the disk are wrong"));
        }
        let ratio = (u64::from(sector) << 23) / block;
        let entries = bat_entries(disk, block, ratio);
        if ratio == 0 || entries > MOST_ENTRIES || entries * 8 > bat.length {
            return Err(damaged("the table of blocks is too short"));
        }
        let raw = file.vec(bat.at, (entries * 8) as usize)?;
        let table: Vec<u64> = raw.as_chunks::<8>().0.iter().map(|c| u64::from_le_bytes(*c)).collect();
        for (i, e) in table.iter().enumerate() {
            let bitmap = (i as u64 + 1).is_multiple_of(ratio + 1);
            if bitmap {
                continue;
            }
            match e & 7 {
                0..=3 => {}
                FULL if (e >> 20).checked_mul(MB).and_then(|at| at.checked_add(block)).is_some_and(|end| end <= file.size) => {}
                PARTIAL => return Err(damaged("a block needs a parent")),
                _ => return Err(damaged("a block is outside the file")),
            }
        }
        Ok(Vhdx {
            file,
            size: disk,
            sector,
            block,
            ratio,
            fixed: flags & 1 != 0,
            uuid,
            bat: table,
            bat_region: (bat.at, bat.length),
            meta_region: (meta.at, meta.length),
            log_used,
        })
    }

    fn entry(&self, block: u64) -> u64 {
        usize::try_from(block + block / self.ratio).ok().and_then(|i| self.bat.get(i)).copied().unwrap_or(0)
    }
    pub fn is_fixed(&self) -> bool {
        self.fixed
    }
}

impl Dev for Vhdx {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        within(offset, buf.len(), self.size)?;
        for (i, inside, out) in pieces(offset, buf, self.block) {
            let e = self.entry(i);
            if e & 7 == FULL {
                self.file.read((e >> 20) * MB + inside, out)?;
            } else {
                out.fill(0);
            }
        }
        Ok(())
    }
}

impl Image for Vhdx {
    fn info(&self) -> Info {
        Info {
            format: "vhdx",
            kind: if self.fixed { "fixed" } else { "dynamic" },
            file_size: self.file.src.size(),
            parts: 1,
            block: self.block as u32,
            uuid: Some(hex(&self.uuid)),
            ..Default::default()
        }
    }
    fn hole(&self, offset: u64, length: u64) -> Option<Hole> {
        let mut blocks = offset / self.block..offset.saturating_add(length).div_ceil(self.block);
        blocks.all(|i| matches!(self.entry(i) & 7, 0 | ZERO | 3)).then_some(Hole::Zero)
    }
}

fn region_table(bat: (u64, u64), meta: (u64, u64)) -> Vec<u8> {
    let mut t = vec![0; KB64 as usize];
    put(&mut t, 0, b"regi");
    put(&mut t, 8, &2u32.to_le_bytes());
    for (i, (id, r)) in [(BAT, bat), (METADATA, meta)].into_iter().enumerate() {
        let at = 16 + i * 32;
        put(&mut t, at, &id);
        put(&mut t, at + 16, &r.0.to_le_bytes());
        put(&mut t, at + 24, &(r.1 as u32).to_le_bytes());
        put(&mut t, at + 28, &1u32.to_le_bytes());
    }
    seal(&mut t);
    t
}

fn metadata(size: u64, sector: u32, block: u64, fixed: bool, uuid: &[u8; 16]) -> Vec<u8> {
    let mut m = vec![0; MB as usize];
    put(&mut m, 0, b"metadata");
    put(&mut m, 10, &5u16.to_le_bytes());
    let parameters = [(block as u32).to_le_bytes(), u32::from(fixed).to_le_bytes()].concat();
    // flags: 2 of the virtual disk, 4 required
    let items: [([u8; 16], Vec<u8>, u32); 5] = [
        (FILE_PARAMETERS, parameters, 4),
        (DISK_SIZE, size.to_le_bytes().to_vec(), 6),
        (DISK_ID, uuid.to_vec(), 6),
        (LOGICAL, sector.to_le_bytes().to_vec(), 6),
        (PHYSICAL, 4096u32.to_le_bytes().to_vec(), 6),
    ];
    let mut at = KB64 as usize;
    for (i, (id, value, flags)) in items.iter().enumerate() {
        let e = 32 + i * 32;
        put(&mut m, e, id);
        put(&mut m, e + 16, &(at as u32).to_le_bytes());
        put(&mut m, e + 20, &(value.len() as u32).to_le_bytes());
        put(&mut m, e + 24, &flags.to_le_bytes());
        put(&mut m, at, value);
        at += value.len().next_multiple_of(16);
    }
    m
}

fn new_header(number: u64, ids: &[u8]) -> Vec<u8> {
    let mut h = vec![0; 4096];
    put(&mut h, 0, b"head");
    put(&mut h, 8, &number.to_le_bytes());
    put(&mut h, 16, &ids[..32]);
    put(&mut h, 66, &1u16.to_le_bytes());
    put(&mut h, 68, &(MB as u32).to_le_bytes());
    put(&mut h, 72, &MB.to_le_bytes());
    seal(&mut h);
    h
}

/// Writes a new VHDX file.
pub struct Writer {
    file: File,
    size: u64,
    block: u64,
    ratio: u64,
    bat: Vec<u64>,
    bat_length: u64,
    end: u64,
    head: Vec<u8>,
    meta: Vec<u8>,
}

const META_AT: u64 = 2 * MB;
const BAT_AT: u64 = 3 * MB;

impl Writer {
    pub fn new(file: File, size: u64, sector: u32, fixed: bool) -> Result<Writer, Fail> {
        possible(size, sector)?;
        if !size.is_multiple_of(u64::from(sector)) || size == 0 {
            return Err(Fail::protocol("The size is not a whole number of sectors."));
        }
        // small blocks waste less space; large disks need large ones for a short table
        let block = if size <= 4 << 40 { 2 * MB } else { 32 * MB };
        let ratio = (u64::from(sector) << 23) / block;
        let entries = bat_entries(size, block, ratio);
        let bat_length = (entries * 8).next_multiple_of(MB).max(MB);
        let mut ids = [0u8; 48];
        random(&mut ids)?;
        let uuid: [u8; 16] = ids[32..].try_into().unwrap_or_default();
        let mut w = Writer {
            file,
            size,
            block,
            ratio,
            bat: vec![0; entries as usize],
            bat_length,
            end: BAT_AT + bat_length,
            head: ids.to_vec(),
            meta: metadata(size, sector, block, fixed, &uuid),
        };
        if fixed {
            for i in 0..size.div_ceil(block) {
                w.allocate(i);
            }
        }
        w.file.set_len(w.end)?;
        Ok(w)
    }

    /// The place of a block in the file. It makes one at the end when there is none.
    fn allocate(&mut self, block: u64) -> u64 {
        let i = (block + block / self.ratio) as usize;
        if self.bat[i] == 0 {
            self.bat[i] = (self.end / MB) << 20 | FULL;
            self.end += self.block;
        }
        (self.bat[i] >> 20) * MB
    }
}

impl DiskWriter for Writer {
    fn write(&mut self, offset: u64, data: &[u8]) -> Result<(), Fail> {
        if offset.checked_add(data.len() as u64).is_none_or(|e| e > self.size) {
            return Err(Fail::new("engine", "A write past the end of the disk."));
        }
        let mut at = 0;
        while at < data.len() {
            let here = offset + at as u64;
            let inside = here % self.block;
            let n = (self.block - inside).min((data.len() - at) as u64) as usize;
            let end = self.end;
            let place = self.allocate(here / self.block);
            if self.end != end {
                self.file.set_len(self.end)?;
            }
            write_at(&self.file, place + inside, &data[at..at + n])?;
            at += n;
        }
        Ok(())
    }

    fn finish(self: Box<Self>) -> Result<(), Fail> {
        let mut id = vec![0; 520];
        put(&mut id, 0, b"vhdxfile");
        let creator: Vec<u8> = "Conqueror".encode_utf16().flat_map(u16::to_le_bytes).collect();
        put(&mut id, 8, &creator);
        write_at(&self.file, 0, &id)?;
        write_at(&self.file, KB64, &new_header(1, &self.head))?;
        write_at(&self.file, 2 * KB64, &new_header(2, &self.head))?;
        let table = region_table((BAT_AT, self.bat_length), (META_AT, MB));
        write_at(&self.file, 3 * KB64, &table)?;
        write_at(&self.file, 4 * KB64, &table)?;
        write_at(&self.file, META_AT, &self.meta)?;
        let bat: Vec<u8> = self.bat.iter().flat_map(|e| e.to_le_bytes()).collect();
        write_at(&self.file, BAT_AT, &bat)?;
        Ok(self.file.sync_all()?)
    }
}

/// Makes a disk larger. New structures go to the end of the file first. Then one write of the first region table makes
/// them valid; the second table follows.
pub fn grow(file: &File, image: Vhdx, size: u64) -> Result<(), Fail> {
    possible(size, image.sector)?;
    if image.log_used {
        return Err(unsupported("its log isn't empty. Open it one time in Windows"));
    }
    let entries = bat_entries(size, image.block, image.ratio);
    if entries > MOST_ENTRIES {
        return Err(Fail::new("too_large", "The disk would have too many blocks."));
    }
    let mut bat = image.bat.clone();
    bat.resize(entries as usize, 0);
    let mut end = image.file.src.size().next_multiple_of(MB);
    if image.fixed {
        for i in 0..size.div_ceil(image.block) {
            let k = (i + i / image.ratio) as usize;
            if bat[k] & 7 != FULL {
                bat[k] = (end / MB) << 20 | FULL;
                end += image.block;
            }
        }
    }
    let bat_length = (entries * 8).next_multiple_of(MB).max(image.bat_region.1);
    let (bat_at, meta_at) = (end, end + bat_length);
    let mut meta = image.file.vec(image.meta_region.0, image.meta_region.1 as usize)?;
    let found = (0..usize::from(u16le(&meta, 10))).map(|i| 32 + i * 32).find(|e| meta.get(*e..e + 16) == Some(&DISK_SIZE[..]));
    let at = found.map(|e| u32le(&meta, e + 16) as usize).ok_or_else(|| damaged("the size is missing"))?;
    put(&mut meta, at, &size.to_le_bytes());
    let data: Vec<u8> = bat.iter().flat_map(|e| e.to_le_bytes()).collect();
    file.set_len(meta_at + image.meta_region.1)?;
    write_at(file, bat_at, &data)?;
    write_at(file, meta_at, &meta)?;
    // a new write ID tells other programs that the file changed
    let (current, mut h) = header(&image.file.src)?;
    let number = u64le(&h, 8) + 1;
    put(&mut h, 8, &number.to_le_bytes());
    let mut id = [0; 32];
    random(&mut id)?;
    put(&mut h, 16, &id);
    seal(&mut h);
    write_at(file, if current == 0 { 2 * KB64 } else { KB64 }, &h)?;
    file.sync_all()?;
    let table = region_table((bat_at, bat_length), (meta_at, image.meta_region.1));
    write_at(file, 3 * KB64, &table)?;
    file.sync_all()?;
    write_at(file, 4 * KB64, &table)?;
    Ok(file.sync_all()?)
}
