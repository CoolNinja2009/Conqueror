//! A small, strict reader of the FAT32 partition of a rescue image. It gives each file as a list of byte ranges of the
//! image file, so the servers send the files without a copy on the disk. It never writes.

use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};

const EFI_PARTITION: [u8; 16] = [0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11, 0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b];
/// The largest file allocation table that this reader takes (8 million clusters).
const MAX_FAT: u64 = 32 << 20;
/// The largest folder.
const MAX_DIR: u64 = 1 << 20;

pub struct Fat {
    file: File,
    table: Vec<u8>,
    cluster: u64,
    data: u64,
    root: u32,
}

fn bad(why: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, why)
}

fn le16(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}
fn le32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}
fn le64(b: &[u8], at: usize) -> u64 {
    u64::from(le32(b, at)) | u64::from(le32(b, at + 4)) << 32
}

fn read_at(f: &mut File, at: u64, buf: &mut [u8]) -> io::Result<()> {
    f.seek(SeekFrom::Start(at))?;
    f.read_exact(buf)
}

/// The first byte of the EFI partition of a GPT disk image.
fn efi_start(f: &mut File) -> io::Result<u64> {
    let mut h = [0u8; 512];
    read_at(f, 512, &mut h)?;
    if &h[..8] != b"EFI PART" {
        return Err(bad("no partition table"));
    }
    let (lba, count, size) = (le64(&h, 72), le32(&h, 80), le32(&h, 84));
    if size < 128 || size > 512 || count > 256 || lba > 1 << 20 {
        return Err(bad("bad partition table"));
    }
    let mut table = vec![0u8; (count * size) as usize];
    read_at(f, lba * 512, &mut table)?;
    for e in table.chunks_exact(size as usize) {
        if e[..16] == EFI_PARTITION {
            let first = le64(e, 32);
            if first == 0 || first > 1 << 32 {
                return Err(bad("bad partition"));
            }
            return Ok(first * 512);
        }
    }
    Err(bad("no EFI partition"))
}

/// A file of the image: (offset in the image file, length) ranges, in order.
pub type Ranges = Vec<(u64, u64)>;

struct Item {
    name: String,
    folder: bool,
    cluster: u32,
    size: u32,
}

impl Fat {
    pub fn open(mut file: File) -> io::Result<Fat> {
        let start = efi_start(&mut file)?;
        let mut b = [0u8; 512];
        read_at(&mut file, start, &mut b)?;
        let sector = u64::from(le16(&b, 11));
        let per = u64::from(b[13]);
        let reserved = u64::from(le16(&b, 14));
        let fats = u64::from(b[16]);
        let fat_sectors = u64::from(le32(&b, 36));
        let root = le32(&b, 44);
        if le16(&b, 510) != 0xAA55 || sector != 512 || !per.is_power_of_two() || reserved == 0 || !(1..=2).contains(&fats) || fat_sectors == 0 || le16(&b, 22) != 0 {
            return Err(bad("not a FAT32 partition"));
        }
        if fat_sectors * sector > MAX_FAT {
            return Err(bad("the partition is too large"));
        }
        let mut table = vec![0u8; (fat_sectors * sector) as usize];
        read_at(&mut file, start + reserved * sector, &mut table)?;
        Ok(Fat { file, table, cluster: per * sector, data: start + (reserved + fats * fat_sectors) * sector, root })
    }

    /// The ranges of a chain of clusters. `size` limits the bytes; None reads the whole chain.
    fn chain(&self, first: u32, size: Option<u64>, max: u64) -> io::Result<Ranges> {
        let mut out: Ranges = Vec::new();
        let (mut c, mut total) = (first, 0u64);
        let want = size.unwrap_or(max);
        if want == 0 {
            return Ok(out);
        }
        // Each step adds a cluster of 512 bytes or more, so `want` bounds the loop, also for a chain with a circle.
        while total < want {
            if c < 2 || c as usize * 4 + 4 > self.table.len() {
                return Err(bad("a file has a bad cluster chain"));
            }
            let at = self.data + u64::from(c - 2) * self.cluster;
            let n = self.cluster.min(want - total);
            match out.last_mut() {
                Some(last) if last.0 + last.1 == at => last.1 += n,
                _ => out.push((at, n)),
            }
            total += n;
            let next = le32(&self.table, c as usize * 4) & 0x0FFF_FFFF;
            if next >= 0x0FFF_FFF8 {
                break;
            }
            c = next;
        }
        if size.is_some_and(|s| total != s) {
            return Err(bad("a file is shorter than its size"));
        }
        Ok(out)
    }

    fn folder(&mut self, first: u32) -> io::Result<Vec<Item>> {
        let mut bytes = Vec::new();
        for (at, n) in self.chain(first, None, MAX_DIR)? {
            let old = bytes.len();
            bytes.resize(old + n as usize, 0);
            read_at(&mut self.file, at, &mut bytes[old..])?;
        }
        let mut out = Vec::new();
        let mut long: Vec<u16> = Vec::new();
        for e in bytes.chunks_exact(32) {
            if e[0] == 0 {
                break;
            }
            if e[0] == 0xE5 {
                long.clear();
                continue;
            }
            if e[11] & 0x3F == 0x0F {
                // A part of a long name. The parts come in reverse order.
                if e[0] & 0x40 != 0 {
                    long.clear();
                }
                let part = [1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30].map(|i| le16(e, i));
                if long.len() <= 260 {
                    long.splice(0..0, part);
                }
                continue;
            }
            if e[11] & 0x08 != 0 {
                long.clear();
                continue;
            }
            let name = if long.is_empty() {
                let base = String::from_utf8_lossy(&e[..8]).trim_end().to_string();
                let ext = String::from_utf8_lossy(&e[8..11]).trim_end().to_string();
                if ext.is_empty() {
                    base
                } else {
                    format!("{base}.{ext}")
                }
            } else {
                let end = long.iter().position(|&c| c == 0).unwrap_or(long.len());
                String::from_utf16_lossy(&long[..end])
            };
            long.clear();
            out.push(Item { name, folder: e[11] & 0x10 != 0, cluster: u32::from(le16(e, 20)) << 16 | u32::from(le16(e, 26)), size: le32(e, 28) });
        }
        Ok(out)
    }

    /// The ranges and the size of a file, by a path with "/". Names match without case, as on FAT.
    pub fn find(&mut self, path: &str) -> io::Result<(Ranges, u64)> {
        let mut at = self.root;
        let mut parts = path.split('/').peekable();
        while let Some(p) = parts.next() {
            let item = self.folder(at)?.into_iter().find(|i| i.name.eq_ignore_ascii_case(p)).ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, path.to_string()))?;
            if parts.peek().is_none() && !item.folder {
                let size = u64::from(item.size);
                return Ok((self.chain(item.cluster, Some(size), size)?, size));
            }
            if !item.folder {
                break;
            }
            at = item.cluster;
        }
        Err(io::Error::new(io::ErrorKind::NotFound, path.to_string()))
    }
}
