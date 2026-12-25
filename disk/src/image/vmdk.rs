//! VMDK, read only: one sparse file, a stream-optimized file, or a descriptor with flat, zero and sparse extents in the
//! same folder. A file with a parent is not supported.
use std::io;
use std::path::Path;
use std::sync::Mutex;

use miniz_oxide::inflate::decompress_to_vec_zlib_with_limit;

use super::{damaged, pieces, unsupported, within, Hole, Image, Info, Src, MOST_SIZE};
use crate::dev::Dev;
use crate::fs::{u16le, u32le, u64le};
use crate::job::Fail;

const MAGIC: &[u8] = b"KDMV";
const AT_END: u64 = u64::MAX;
const MOST_DIRECTORY: u64 = 1 << 22;
const MOST_DESCRIPTOR: u64 = 1 << 20;
const MOST_EXTENTS: usize = 4096;

const ZEROED: u32 = 0x4;
const COMPRESSED: u32 = 0x1_0000;

struct Sparse {
    src: Src,
    /// Bytes of one grain.
    grain: u64,
    /// Entries of one grain table.
    per_table: u64,
    directory: Vec<u32>,
    flags: u32,
    /// The last grain table that was read.
    table: Mutex<(u64, Vec<u32>)>,
    /// The last compressed grain that was unpacked.
    cache: Mutex<(u64, Vec<u8>)>,
}

/// The values of the header of a sparse extent.
struct Header {
    flags: u32,
    capacity: u64,
    grain: u64,
    descriptor_at: u64,
    descriptor_size: u64,
    per_table: u64,
    directory_at: u64,
    compression: u16,
}

fn header(b: &[u8]) -> Result<Header, Fail> {
    if !b.starts_with(MAGIC) || !(1..=3).contains(&u32le(b, 4)) {
        return Err(damaged("the header of the extent is wrong"));
    }
    Ok(Header {
        flags: u32le(b, 8),
        capacity: u64le(b, 12),
        grain: u64le(b, 20),
        descriptor_at: u64le(b, 28),
        descriptor_size: u64le(b, 36),
        per_table: u64::from(u32le(b, 44)),
        directory_at: u64le(b, 56),
        compression: u16le(b, 77),
    })
}

impl Sparse {
    /// The extent and its size in bytes.
    fn open(src: Src) -> Result<(Sparse, u64, String), Fail> {
        if src.size() < 512 {
            return Err(damaged("it is too short"));
        }
        let mut h = header(&src.vec(0, 512)?)?;
        if h.directory_at == AT_END {
            // stream-optimized: the real header is before the end marker
            if src.size() < 1536 {
                return Err(damaged("the footer is missing"));
            }
            h = header(&src.vec(src.size() - 1024, 512)?)?;
        }
        let descriptor = if h.descriptor_at > 0 && h.descriptor_size > 0 {
            let (at, len) = (h.descriptor_at.saturating_mul(512), h.descriptor_size.saturating_mul(512));
            if len > MOST_DESCRIPTOR || at.checked_add(len).is_none_or(|e| e > src.size()) {
                return Err(damaged("the descriptor is outside the file"));
            }
            String::from_utf8_lossy(&src.vec(at, len as usize)?).trim_end_matches('\0').to_string()
        } else {
            String::new()
        };
        let capacity = h.capacity.checked_mul(512).filter(|c| *c <= MOST_SIZE).ok_or_else(|| damaged("the capacity is too large"))?;
        if !h.grain.is_power_of_two() || !(8..=4096).contains(&h.grain) || !(1..=4096).contains(&h.per_table) || h.compression > 1 {
            return Err(damaged("the grain size or the table size is wrong"));
        }
        let grain = h.grain * 512;
        let tables = capacity.div_ceil(grain).div_ceil(h.per_table);
        let at = h.directory_at.saturating_mul(512);
        if tables > MOST_DIRECTORY || at.checked_add(tables * 4).is_none_or(|e| e > src.size()) {
            return Err(damaged("the grain directory is outside the file"));
        }
        let raw = src.vec(at, (tables * 4) as usize)?;
        let directory = raw.as_chunks::<4>().0.iter().map(|c| u32::from_le_bytes(*c)).collect();
        let s = Sparse { src, grain, per_table: h.per_table, directory, flags: h.flags, table: Mutex::new((AT_END, Vec::new())), cache: Mutex::new((AT_END, Vec::new())) };
        Ok((s, capacity, descriptor))
    }

    /// The entry of a grain: a sector, 0 for nothing, 1 for zeros.
    fn entry(&self, grain: u64) -> io::Result<u32> {
        let t = grain / self.per_table;
        let sector = usize::try_from(t).ok().and_then(|t| self.directory.get(t)).copied().unwrap_or(0);
        if sector == 0 {
            return Ok(0);
        }
        let mut table = self.table.lock().map_err(|_| io::Error::other("lock"))?;
        if table.0 != t {
            let raw = self.src.vec(u64::from(sector) * 512, (self.per_table * 4) as usize)?;
            *table = (t, raw.as_chunks::<4>().0.iter().map(|c| u32::from_le_bytes(*c)).collect());
        }
        Ok(table.1.get((grain % self.per_table) as usize).copied().unwrap_or(0))
    }

    fn zero_entry(&self, e: u32) -> bool {
        e == 0 || (e == 1 && self.flags & ZEROED != 0)
    }

    fn read(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        for (g, inside, out) in pieces(offset, buf, self.grain) {
            let e = self.entry(g)?;
            if self.zero_entry(e) {
                out.fill(0);
            } else if self.flags & COMPRESSED == 0 {
                self.src.read(u64::from(e) * 512 + inside, out)?;
            } else {
                let mut cache = self.cache.lock().map_err(|_| io::Error::other("lock"))?;
                if cache.0 != g {
                    *cache = (g, self.unpack(g, u64::from(e) * 512)?);
                }
                out.copy_from_slice(&cache.1[inside as usize..inside as usize + out.len()]);
            }
        }
        Ok(())
    }

    /// A compressed grain: its first sector, its length and zlib data. The result is a whole grain.
    fn unpack(&self, grain: u64, at: u64) -> io::Result<Vec<u8>> {
        let head = self.src.vec(at, 12)?;
        let (sector, len) = (u64le(&head, 0), u64::from(u32le(&head, 8)));
        if sector != grain * (self.grain / 512) || len > self.grain * 2 + 1024 {
            return Err(super::bad("a compressed grain is wrong"));
        }
        let data = self.src.vec(at + 12, len as usize)?;
        let mut plain = decompress_to_vec_zlib_with_limit(&data, self.grain as usize).map_err(|_| super::bad("a compressed grain is wrong"))?;
        // the last grain of a disk can be shorter
        plain.resize(self.grain as usize, 0);
        Ok(plain)
    }
}

enum Extent {
    Flat(Src, u64),
    Zero,
    Sparse(Box<Sparse>),
}

pub struct Vmdk {
    /// (start, length, extent) in the order of the disk.
    extents: Vec<(u64, u64, Extent)>,
    size: u64,
    file_size: u64,
    kind: &'static str,
}

/// The value of `name=value` in a descriptor, without quotes.
fn value<'a>(text: &'a str, name: &str) -> Option<&'a str> {
    text.lines().filter_map(|l| l.split_once('=')).find(|(k, _)| k.trim().eq_ignore_ascii_case(name)).map(|(_, v)| v.trim().trim_matches('"'))
}

fn check_parent(descriptor: &str) -> Result<(), Fail> {
    if value(descriptor, "parentFileNameHint").is_some() || value(descriptor, "parentCID").is_some_and(|c| !c.eq_ignore_ascii_case("ffffffff")) {
        return Err(unsupported("it is a snapshot, which needs a parent"));
    }
    Ok(())
}

impl Vmdk {
    pub fn open(path: &Path, direct: bool) -> Result<Vmdk, Fail> {
        let src = Src::open(path, direct)?;
        let head = src.vec(0, src.size().min(4) as usize)?;
        if head == MAGIC {
            let file_size = src.size();
            let (sparse, size, descriptor) = Sparse::open(src)?;
            check_parent(&descriptor)?;
            let kind = if sparse.flags & COMPRESSED != 0 { "stream" } else { "sparse" };
            return Ok(Vmdk { extents: vec![(0, size, Extent::Sparse(Box::new(sparse)))], size, file_size, kind });
        }
        if src.size() > MOST_DESCRIPTOR {
            return Err(damaged("the descriptor is too long"));
        }
        let text = String::from_utf8_lossy(&src.vec(0, src.size() as usize)?).into_owned();
        if !text.starts_with("# Disk DescriptorFile") {
            return Err(damaged("the descriptor is wrong"));
        }
        check_parent(&text)?;
        let folder = path.parent().unwrap_or(Path::new("."));
        let mut extents = Vec::new();
        let mut size = 0u64;
        let mut file_size = src.size();
        let mut flat = false;
        for line in text.lines() {
            // RW 4192256 FLAT "name-flat.vmdk" 0
            let mut words = line.split_whitespace();
            if !matches!(words.next(), Some("RW" | "RDONLY" | "NOACCESS")) {
                continue;
            }
            let length = words.next().and_then(|n| n.parse::<u64>().ok()).and_then(|n| n.checked_mul(512));
            let kind = words.next().unwrap_or("");
            let length = length.filter(|l| *l > 0 && size.checked_add(*l).is_some_and(|s| s <= MOST_SIZE)).ok_or_else(|| damaged("an extent has a wrong size"))?;
            let rest = line.split_once('"').and_then(|(_, r)| r.split_once('"'));
            // only a plain name in the same folder: a descriptor must not point to other places
            let file = || -> Result<std::path::PathBuf, Fail> {
                let name = rest.map(|r| r.0).unwrap_or("");
                if name.is_empty() || name.contains(['/', '\\', ':', '\0']) || name == ".." || name == "." {
                    return Err(damaged("an extent names a file outside the folder"));
                }
                Ok(folder.join(name))
            };
            let extent = match kind {
                "ZERO" => Extent::Zero,
                "FLAT" | "VMFS" => {
                    flat = true;
                    let start = rest.and_then(|r| r.1.trim().parse::<u64>().ok()).unwrap_or(0).checked_mul(512);
                    let s = Src::open(&file()?, direct)?;
                    let start = start.filter(|a| a.checked_add(length).is_some_and(|e| e <= s.size())).ok_or_else(|| damaged("an extent file is too short"))?;
                    file_size += s.size();
                    Extent::Flat(s, start)
                }
                "SPARSE" => {
                    let s = Src::open(&file()?, direct)?;
                    file_size += s.size();
                    let (sparse, capacity, _) = Sparse::open(s)?;
                    if capacity < length {
                        return Err(damaged("an extent is shorter than the descriptor says"));
                    }
                    Extent::Sparse(Box::new(sparse))
                }
                _ => return Err(unsupported("it has an extent of an unknown type")),
            };
            if extents.len() >= MOST_EXTENTS {
                return Err(damaged("it has too many extents"));
            }
            extents.push((size, length, extent));
            size += length;
        }
        if extents.is_empty() {
            return Err(damaged("the descriptor has no extents"));
        }
        Ok(Vmdk { extents, size, file_size, kind: if flat { "flat" } else { "split" } })
    }
}

impl Dev for Vmdk {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        512
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        within(offset, buf.len(), self.size)?;
        let mut done = 0;
        let first = self.extents.partition_point(|e| e.0 + e.1 <= offset);
        for (start, length, e) in &self.extents[first..] {
            if done == buf.len() {
                break;
            }
            let at = offset + done as u64 - start;
            let n = (length - at).min((buf.len() - done) as u64) as usize;
            let out = &mut buf[done..done + n];
            match e {
                Extent::Zero => out.fill(0),
                Extent::Flat(src, from) => src.read(from + at, out)?,
                Extent::Sparse(s) => s.read(at, out)?,
            }
            done += n;
        }
        Ok(())
    }
}

impl Image for Vmdk {
    fn info(&self) -> Info {
        Info { format: "vmdk", kind: self.kind, file_size: self.file_size, parts: 1, ..Default::default() }
    }
    fn hole(&self, offset: u64, length: u64) -> Option<Hole> {
        let n = self.extents.partition_point(|e| e.0 + e.1 <= offset);
        let (start, len, e) = self.extents.get(n)?;
        let at = offset.checked_sub(*start)?;
        if at.checked_add(length)? > *len {
            return None;
        }
        match e {
            Extent::Zero => Some(Hole::Zero),
            Extent::Flat(..) => None,
            Extent::Sparse(s) => (at / s.grain..(at + length).div_ceil(s.grain)).all(|g| s.entry(g).is_ok_and(|e| s.zero_entry(e))).then_some(Hole::Zero),
        }
    }
}
