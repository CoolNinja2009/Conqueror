//! VHD, fixed and dynamic. All numbers are big-endian. A footer of 512 bytes is at the end; a dynamic disk also has a
//! copy of it at the start, a header at 512 and a table (BAT) of blocks. A block is a bitmap and then its data.
use std::fs::File;
use std::io;

use super::make::DiskWriter;
use super::{be32, be64, damaged, hex, pieces, put, random, unsupported, within, write_at, Hole, Image, Info, Src};
use crate::dev::Dev;
use crate::job::Fail;

/// The largest disk that Windows accepts in this format: 2,040 GB.
pub const MOST: u64 = 2040 << 30;
pub const BLOCK: u32 = 2 << 20;
const NONE: u32 = u32::MAX;
const MOST_ENTRIES: u64 = 1 << 22;

fn checksum(b: &[u8], skip: usize) -> u32 {
    !b.iter().enumerate().filter(|(i, _)| !(skip..skip + 4).contains(i)).fold(0u32, |s, (_, c)| s.wrapping_add(u32::from(*c)))
}

pub fn possible(size: u64, sector: u32) -> Result<(), Fail> {
    if sector != 512 {
        return Err(Fail::unsupported("A VHD file can't have sectors of 4096 bytes. Use VHDX."));
    }
    if size > MOST {
        return Err(Fail::new("too_large", "A VHD file can hold at most 2,040 GB. Use VHDX."));
    }
    Ok(())
}

/// The footer of the file: its bytes are checked.
fn footer(src: &Src) -> Result<Vec<u8>, Fail> {
    let size = src.size();
    if size < 512 {
        return Err(damaged("it is too short"));
    }
    let good = |f: &[u8]| f.starts_with(b"conectix") && be32(f, 64) == checksum(f, 64);
    let end = src.vec(size - 512, 512)?;
    if good(&end) {
        return Ok(end);
    }
    // a dynamic disk has a copy at the start
    let start = src.vec(0, 512)?;
    if good(&start) && be32(&start, 60) == 3 {
        return Ok(start);
    }
    Err(damaged("the footer is wrong"))
}

struct Dynamic {
    block: u64,
    bitmap: u64,
    header_at: u64,
    table: Vec<u32>,
}

pub struct Vhd {
    src: Src,
    size: u64,
    uuid: Vec<u8>,
    dynamic: Option<Dynamic>,
}

/// The bytes of the bitmap of a block, in whole sectors.
fn bitmap_len(block: u64) -> u64 {
    (block / 512 / 8).next_multiple_of(512)
}

impl Vhd {
    pub fn open(src: Src) -> Result<Vhd, Fail> {
        let f = footer(&src)?;
        let size = be64(&f, 48);
        if size == 0 || size > MOST || !size.is_multiple_of(512) {
            return Err(damaged("the size of the disk is not possible"));
        }
        let uuid = f[68..84].to_vec();
        let dynamic = match be32(&f, 60) {
            2 => {
                if size > src.size() - 512 {
                    return Err(damaged("the file is shorter than the disk"));
                }
                None
            }
            3 => {
                let header_at = be64(&f, 16);
                if header_at.checked_add(1024).is_none_or(|e| e > src.size()) {
                    return Err(damaged("the dynamic header is outside the file"));
                }
                let h = src.vec(header_at, 1024)?;
                if !h.starts_with(b"cxsparse") || be32(&h, 36) != checksum(&h, 36) {
                    return Err(damaged("the dynamic header is wrong"));
                }
                let (table_at, entries, block) = (be64(&h, 16), u64::from(be32(&h, 28)), u64::from(be32(&h, 32)));
                if !block.is_power_of_two() || !(4096..=256 << 20).contains(&block) || entries > MOST_ENTRIES || entries < size.div_ceil(block) {
                    return Err(damaged("the block size or the table size is wrong"));
                }
                let need = size.div_ceil(block);
                if table_at.checked_add(need * 4).is_none_or(|e| e > src.size()) {
                    return Err(damaged("the table of blocks is outside the file"));
                }
                let raw = src.vec(table_at, (need * 4) as usize)?;
                let table: Vec<u32> = raw.as_chunks::<4>().0.iter().map(|c| u32::from_be_bytes(*c)).collect();
                let bitmap = bitmap_len(block);
                if table.iter().any(|e| *e != NONE && (u64::from(*e) * 512).checked_add(bitmap + block).is_none_or(|end| end > src.size())) {
                    return Err(damaged("a block is outside the file"));
                }
                Some(Dynamic { block, bitmap, header_at, table })
            }
            4 => return Err(unsupported("it is a differencing disk, which needs a parent")),
            _ => return Err(damaged("the type of the disk is unknown")),
        };
        Ok(Vhd { src, size, uuid, dynamic })
    }

    pub fn is_fixed(&self) -> bool {
        self.dynamic.is_none()
    }
}

impl Dev for Vhd {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        512
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        within(offset, buf.len(), self.size)?;
        let Some(d) = &self.dynamic else { return self.src.read(offset, buf) };
        for (i, inside, out) in pieces(offset, buf, d.block) {
            match d.table.get(i as usize).copied().unwrap_or(NONE) {
                NONE => out.fill(0),
                sector => self.src.read(u64::from(sector) * 512 + d.bitmap + inside, out)?,
            }
        }
        Ok(())
    }
}

impl Image for Vhd {
    fn info(&self) -> Info {
        Info {
            format: "vhd",
            kind: if self.dynamic.is_some() { "dynamic" } else { "fixed" },
            file_size: self.src.size(),
            parts: 1,
            block: self.dynamic.as_ref().map_or(0, |d| d.block as u32),
            uuid: Some(hex(&self.uuid)),
            ..Default::default()
        }
    }
    fn hole(&self, offset: u64, length: u64) -> Option<Hole> {
        let d = self.dynamic.as_ref()?;
        let mut blocks = offset / d.block..offset.saturating_add(length).div_ceil(d.block);
        blocks.all(|i| d.table.get(i as usize).copied().unwrap_or(NONE) == NONE).then_some(Hole::Zero)
    }
}

/// The numbers of cylinders, heads and sectors of the specification.
fn geometry(size: u64) -> (u16, u8, u8) {
    let sectors = (size / 512).min(65535 * 16 * 255);
    let (cth, heads, per);
    if sectors >= 65535 * 16 * 63 {
        (per, heads) = (255, 16);
        cth = sectors / per;
    } else {
        let mut p = 17;
        let mut c = sectors / p;
        let mut h = c.div_ceil(1024).max(4);
        if c >= h * 1024 || h > 16 {
            (p, h) = (31, 16);
            c = sectors / p;
        }
        if c >= h * 1024 {
            (p, h) = (63, 16);
            c = sectors / p;
        }
        (per, heads, cth) = (p, h, c);
    }
    ((cth / heads) as u16, heads as u8, per as u8)
}

fn make_footer(size: u64, fixed: bool, uuid: &[u8; 16]) -> Vec<u8> {
    let mut f = vec![0; 512];
    put(&mut f, 0, b"conectix");
    put(&mut f, 8, &2u32.to_be_bytes());
    put(&mut f, 12, &0x0001_0000u32.to_be_bytes());
    put(&mut f, 16, &if fixed { u64::MAX } else { 512u64 }.to_be_bytes());
    // seconds since 2000
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs().saturating_sub(946_684_800) as u32);
    put(&mut f, 24, &now.to_be_bytes());
    // the creator "win " tells other programs to take the size from the field and not from the geometry
    put(&mut f, 28, b"win ");
    put(&mut f, 32, &0x000A_0000u32.to_be_bytes());
    put(&mut f, 36, b"Wi2k");
    put(&mut f, 40, &size.to_be_bytes());
    put(&mut f, 48, &size.to_be_bytes());
    let (c, h, s) = geometry(size);
    put(&mut f, 56, &c.to_be_bytes());
    put(&mut f, 58, &[h, s]);
    put(&mut f, 60, &if fixed { 2u32 } else { 3 }.to_be_bytes());
    put(&mut f, 68, uuid);
    let sum = checksum(&f, 64);
    put(&mut f, 64, &sum.to_be_bytes());
    f
}

fn make_header(table_at: u64, entries: u32, block: u32) -> Vec<u8> {
    let mut h = vec![0; 1024];
    put(&mut h, 0, b"cxsparse");
    put(&mut h, 8, &u64::MAX.to_be_bytes());
    put(&mut h, 16, &table_at.to_be_bytes());
    put(&mut h, 24, &0x0001_0000u32.to_be_bytes());
    put(&mut h, 28, &entries.to_be_bytes());
    put(&mut h, 32, &block.to_be_bytes());
    let sum = checksum(&h, 36);
    put(&mut h, 36, &sum.to_be_bytes());
    h
}

/// Writes a new VHD file.
pub struct Writer {
    file: File,
    size: u64,
    fixed: bool,
    footer: Vec<u8>,
    table: Vec<u32>,
    /// The end of the blocks.
    end: u64,
}

const TABLE_AT: u64 = 1536;

impl Writer {
    pub fn new(file: File, size: u64, fixed: bool) -> Result<Writer, Fail> {
        possible(size, 512)?;
        let mut uuid = [0; 16];
        random(&mut uuid)?;
        let footer = make_footer(size, fixed, &uuid);
        let entries = size.div_ceil(u64::from(BLOCK)) as usize;
        let end = TABLE_AT + (entries as u64 * 4).next_multiple_of(512);
        if fixed {
            // a fixed disk has all its bytes: no holes
            file.set_len(size)?;
        }
        Ok(Writer { file, size, fixed, footer, table: vec![NONE; if fixed { 0 } else { entries }], end })
    }
}

impl DiskWriter for Writer {
    fn write(&mut self, offset: u64, data: &[u8]) -> Result<(), Fail> {
        if offset.checked_add(data.len() as u64).is_none_or(|e| e > self.size) {
            return Err(Fail::new("engine", "A write past the end of the disk."));
        }
        if self.fixed {
            return Ok(write_at(&self.file, offset, data)?);
        }
        let block = u64::from(BLOCK);
        let bitmap = bitmap_len(block);
        let mut at = 0;
        while at < data.len() {
            let here = offset + at as u64;
            let (i, inside) = ((here / block) as usize, here % block);
            let n = (block - inside).min((data.len() - at) as u64) as usize;
            if self.table[i] == NONE {
                self.table[i] = (self.end / 512) as u32;
                write_at(&self.file, self.end, &vec![0xFF; bitmap as usize])?;
                self.end += bitmap + block;
                self.file.set_len(self.end)?;
            }
            write_at(&self.file, u64::from(self.table[i]) * 512 + bitmap + inside, &data[at..at + n])?;
            at += n;
        }
        Ok(())
    }

    fn finish(self: Box<Self>) -> Result<(), Fail> {
        if self.fixed {
            write_at(&self.file, self.size, &self.footer)?;
        } else {
            write_at(&self.file, 0, &self.footer)?;
            write_at(&self.file, 512, &make_header(TABLE_AT, self.table.len() as u32, BLOCK))?;
            let mut t: Vec<u8> = self.table.iter().flat_map(|e| e.to_be_bytes()).collect();
            t.resize(t.len().next_multiple_of(512), 0xFF);
            write_at(&self.file, TABLE_AT, &t)?;
            write_at(&self.file, self.end, &self.footer)?;
        }
        Ok(self.file.sync_all()?)
    }
}

/// Makes a disk larger. All checks come first. The new size is in one write of 512 bytes (the footer at the end).
pub fn grow(file: &File, image: Vhd, size: u64) -> Result<(), Fail> {
    possible(size, 512)?;
    let old = image.size;
    let mut f = footer(&image.src)?;
    put(&mut f, 48, &size.to_be_bytes());
    let (c, h, s) = geometry(size);
    put(&mut f, 56, &c.to_be_bytes());
    put(&mut f, 58, &[h, s]);
    let sum = checksum(&f, 64);
    put(&mut f, 64, &sum.to_be_bytes());
    let file_size = image.src.size();
    let Some(d) = &image.dynamic else {
        // the footer of before is inside the new data: it becomes zeros after the new one is safe
        if file_size != old + 512 {
            return Err(unsupported("the file has more bytes than the disk"));
        }
        write_at(file, size, &f)?;
        file.sync_all()?;
        write_at(file, old, &[0; 512])?;
        return Ok(file.sync_all()?);
    };
    let entries = size.div_ceil(d.block);
    if entries > MOST_ENTRIES {
        return Err(Fail::new("too_large", "The disk would have too many blocks."));
    }
    let old_footer = footer(&image.src)?;
    if entries <= d.table.len() as u64 {
        // the table is long enough
        write_at(file, file_size - 512, &f)?;
        file.sync_all()?;
    } else {
        let table_at = file_size.next_multiple_of(512);
        let mut table: Vec<u8> = d.table.iter().flat_map(|e| e.to_be_bytes()).collect();
        table.resize((entries * 4).next_multiple_of(512) as usize, 0xFF);
        let end = table_at + table.len() as u64;
        // 1. a new table and the footer of before at the new end: the disk is as before
        write_at(file, end, &old_footer)?;
        write_at(file, table_at, &table)?;
        file.sync_all()?;
        // 2. the header points to the new table, which also is as before
        write_at(file, d.header_at, &make_header(table_at, entries as u32, d.block as u32))?;
        file.sync_all()?;
        // 3. the new size
        write_at(file, end, &f)?;
        file.sync_all()?;
    }
    write_at(file, 0, &f)?;
    Ok(file.sync_all()?)
}
