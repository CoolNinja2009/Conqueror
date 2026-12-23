//! The partition tables that the writer makes: GPT with its protective MBR, MBR, and the saved form of a table (`table_write`).
use std::io;

use serde_json::{json, Value};
use sha2::{Digest, Sha256};

use crate::dev::{read_bytes, Dev};
use crate::job::Fail;
use crate::table::{self, crc32};

/// One partition of the table that a run makes. `start` and `length` are bytes.
#[derive(Debug, Clone, Default)]
pub struct Entry {
    pub n: u32,
    pub start: u64,
    pub length: u64,
    pub type_guid: [u8; 16],
    pub guid: [u8; 16],
    pub attributes: u64,
    pub name: String,
    pub mbr_type: u8,
    pub boot: u8,
}

/// The writes of a table, in stages. The disk saves each stage before the next one starts.
pub type Stages = Vec<Vec<(u64, Vec<u8>)>>;

fn put(b: &mut [u8], at: usize, v: &[u8]) {
    b[at..at + v.len()].copy_from_slice(v);
}

pub struct Gpt {
    pub disk_guid: [u8; 16],
    /// The number of entries and the size of one entry.
    pub count: u32,
    pub size: u32,
    /// The first and the last sector that a partition can use.
    pub first: u64,
    pub last: u64,
    pub entries: Vec<Entry>,
}

impl Gpt {
    /// The sectors of the list of entries.
    pub fn list_sectors(count: u32, size: u32, sector: u64) -> u64 {
        (u64::from(count) * u64::from(size)).div_ceil(sector)
    }

    fn list(&self, sector: u64) -> Vec<u8> {
        let size = self.size as usize;
        let mut list = vec![0; (Self::list_sectors(self.count, self.size, sector) * sector) as usize];
        for e in &self.entries {
            let at = (e.n as usize - 1) * size;
            let b = &mut list[at..at + size];
            put(b, 0, &e.type_guid);
            put(b, 16, &e.guid);
            put(b, 32, &(e.start / sector).to_le_bytes());
            put(b, 40, &((e.start + e.length) / sector - 1).to_le_bytes());
            put(b, 48, &e.attributes.to_le_bytes());
            for (i, c) in e.name.encode_utf16().take(36).enumerate() {
                put(b, 56 + i * 2, &c.to_le_bytes());
            }
        }
        list
    }

    fn header(&self, sector: u64, my: u64, other: u64, at: u64, list: &[u8]) -> Vec<u8> {
        let mut h = vec![0; sector as usize];
        put(&mut h, 0, b"EFI PART");
        put(&mut h, 8, &0x0001_0000u32.to_le_bytes());
        put(&mut h, 12, &92u32.to_le_bytes());
        put(&mut h, 24, &my.to_le_bytes());
        put(&mut h, 32, &other.to_le_bytes());
        put(&mut h, 40, &self.first.to_le_bytes());
        put(&mut h, 48, &self.last.to_le_bytes());
        put(&mut h, 56, &self.disk_guid);
        put(&mut h, 72, &at.to_le_bytes());
        put(&mut h, 80, &self.count.to_le_bytes());
        put(&mut h, 84, &self.size.to_le_bytes());
        put(&mut h, 88, &crc32(&list[..(u64::from(self.count) * u64::from(self.size)) as usize]).to_le_bytes());
        let crc = crc32(&h[..92]);
        put(&mut h, 16, &crc.to_le_bytes());
        h
    }

    /// The two copies for a disk of `disk` bytes: (the main one at its start, the backup at its end).
    fn copies(&self, disk: u64, sector: u64) -> [Vec<(u64, Vec<u8>)>; 2] {
        let list = self.list(sector);
        let last = disk / sector - 1;
        let backup_at = last - list.len() as u64 / sector;
        let main = vec![(2 * sector, list.clone()), (sector, self.header(sector, 1, last, 2, &list))];
        let backup = vec![(backup_at * sector, list.clone()), (last * sector, self.header(sector, last, 1, backup_at, &list))];
        [main, backup]
    }

    /// For a disk without a table: sector 0 comes last, so no system sees a table before it is complete.
    pub fn new_disk(&self, disk: u64, sector: u64, boot_code: &[u8]) -> Stages {
        let [main, backup] = self.copies(disk, sector);
        let mut zero = mbr_sector(sector, boot_code, 0, &[]);
        let sectors = u32::try_from(disk / sector - 1).unwrap_or(u32::MAX);
        put(&mut zero, 446, &[0, 0, 2, 0, 0xEE, 0xFF, 0xFF, 0xFF, 1, 0, 0, 0]);
        put(&mut zero, 458, &sectors.to_le_bytes());
        vec![[backup, main].concat(), vec![(0, zero)]]
    }

    /// For a disk that has this table already: one copy is valid at each moment.
    pub fn change(&self, disk: u64, sector: u64) -> Stages {
        let [main, backup] = self.copies(disk, sector);
        vec![backup, main]
    }
}

fn chs(lba: u64) -> [u8; 3] {
    let (c, h, s) = (lba / (255 * 63), lba / 63 % 255, lba % 63 + 1);
    if c > 1023 {
        return [0xFE, 0xFF, 0xFF];
    }
    [h as u8, (s | (c >> 2 & 0xC0)) as u8, c as u8]
}

/// Sector 0 of an MBR disk. `entries`: the primary partitions, with their slot in `n` (1 to 4).
pub fn mbr_sector(sector: u64, boot_code: &[u8], signature: u32, entries: &[Entry]) -> Vec<u8> {
    let mut b = vec![0; sector as usize];
    let code = boot_code.len().min(440);
    put(&mut b, 0, &boot_code[..code]);
    put(&mut b, 440, &signature.to_le_bytes());
    for e in entries.iter().filter(|e| (1..=4).contains(&e.n)) {
        let at = 446 + (e.n as usize - 1) * 16;
        let (first, count) = (e.start / sector, e.length / sector);
        b[at] = e.boot;
        put(&mut b, at + 1, &chs(first));
        b[at + 4] = e.mbr_type;
        put(&mut b, at + 5, &chs(first + count.saturating_sub(1)));
        put(&mut b, at + 8, &(first as u32).to_le_bytes());
        put(&mut b, at + 12, &(count as u32).to_le_bytes());
    }
    put(&mut b, 510, &[0x55, 0xAA]);
    b
}

/// The ranges of a disk that describe its table: sector 0, sector 1, the last sector and each place of the table.
pub fn areas(dev: &dyn Dev) -> Vec<(u64, u64)> {
    let sector = u64::from(dev.sector().max(1));
    let size = dev.size() / sector * sector;
    let mut list = table::read(dev).areas(dev);
    list.extend([(0, sector), (sector, sector), (size.saturating_sub(sector), sector)]);
    list.retain(|(at, len)| *len > 0 && *len <= 8 << 20 && at.checked_add(*len).is_some_and(|e| e <= size));
    list.sort_unstable();
    list.dedup();
    list
}

pub fn hex(b: &[u8]) -> String {
    b.iter().map(|c| format!("{c:02x}")).collect()
}

/// The `layout` of an identity: SHA-256 of each area as offset, length and bytes (numbers little-endian, 8 bytes).
pub fn layout_hash(dev: &dyn Dev) -> Result<String, Fail> {
    let mut h = Sha256::new();
    for (at, len) in areas(dev) {
        h.update(at.to_le_bytes());
        h.update(len.to_le_bytes());
        h.update(read_bytes(dev, at, len as usize)?);
    }
    Ok(hex(&h.finalize()))
}

/// The saved form of the table of a disk.
pub fn save(dev: &dyn Dev) -> Result<Value, Fail> {
    let mut list = Vec::new();
    for (at, len) in areas(dev) {
        list.push(json!({"offset": at, "data": hex(&read_bytes(dev, at, len as usize)?)}));
    }
    Ok(json!({"v": 1, "sector": dev.sector(), "size": dev.size(), "areas": list}))
}

/// A saved table as a disk: its areas, and zeros at all other places.
pub struct Saved {
    size: u64,
    sector: u32,
    areas: Vec<(u64, Vec<u8>)>,
}
impl Dev for Saved {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let end = offset.checked_add(buf.len() as u64).filter(|e| *e <= self.size).ok_or(io::ErrorKind::UnexpectedEof)?;
        buf.fill(0);
        for (at, data) in &self.areas {
            let (from, to) = (offset.max(*at), end.min(at + data.len() as u64));
            if from < to {
                buf[(from - offset) as usize..(to - offset) as usize].copy_from_slice(&data[(from - at) as usize..(to - at) as usize]);
            }
        }
        Ok(())
    }
}

pub fn load(v: &Value) -> Result<Saved, Fail> {
    let bad = || Fail::protocol("The saved table is not valid.");
    let sector = v["sector"].as_u64().filter(|s| matches!(s, 512 | 4096)).ok_or_else(bad)?;
    let size = v["size"].as_u64().filter(|s| *s >= 64 * sector && s % sector == 0 && *s <= 1 << 60).ok_or_else(bad)?;
    if v["v"] != 1 {
        return Err(bad());
    }
    let mut areas = Vec::new();
    for a in v["areas"].as_array().filter(|a| a.len() <= 1024).ok_or_else(bad)? {
        let at = a["offset"].as_u64().ok_or_else(bad)?;
        let text = a["data"].as_str().filter(|t| t.len() % 2 == 0 && t.is_ascii()).ok_or_else(bad)?;
        let data: Vec<u8> = (0..text.len() / 2).map(|i| u8::from_str_radix(&text[i * 2..i * 2 + 2], 16)).collect::<Result<_, _>>().map_err(|_| bad())?;
        at.checked_add(data.len() as u64).filter(|e| *e <= size).ok_or_else(bad)?;
        areas.push((at, data));
    }
    Ok(Saved { size, sector: sector as u32, areas })
}
