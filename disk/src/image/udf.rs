//! UDF 1.02 to 2.60, only for reading: the files of a Windows ISO. A disc with a virtual (VAT) or a sparable partition is refused.
//!
//! All values come from outside. Each descriptor has a checksum, and each place is compared with the size of the disc.
use std::collections::{HashSet, VecDeque};

use super::iso::{self, Disc};
use crate::dev::{read_bytes, Dev};
use crate::fs::{join, push, u16le, u32le, u64le, Entry, Extent};
use crate::job::Fail;

const SECTOR: u64 = 2048;
const MOST_ENTRIES: usize = 1 << 20;
const MOST_FOLDER: u64 = 64 << 20;
const MOST_DEPTH: usize = 64;
const MOST_EXTENTS: usize = 1 << 16;

fn damaged(what: &str) -> Fail {
    super::damaged(what)
}

/// CRC-16 with the polynomial 0x1021, as ECMA-167 has it.
fn crc(data: &[u8]) -> u16 {
    data.iter().fold(0u16, |c, b| (0..8).fold(c ^ u16::from(*b) << 8, |c, _| if c & 0x8000 != 0 { c << 1 ^ 0x1021 } else { c << 1 }))
}

/// A descriptor with a correct tag: its number. None: it is not valid.
fn tag(b: &[u8]) -> Option<u16> {
    let head = b.get(..16)?;
    let sum = head.iter().enumerate().filter(|(i, _)| *i != 4).fold(0u8, |s, (_, c)| s.wrapping_add(*c));
    let body = b.get(16..16 + usize::from(u16le(b, 10)))?;
    (sum == head[4] && crc(body) == u16le(b, 8) && u16le(b, 0) != 0).then(|| u16le(b, 0))
}

/// A text of OSTA CS0: the first byte tells 8 or 16 bits for each character.
fn cs0(b: &[u8]) -> String {
    match b.split_first() {
        Some((8 | 254, t)) => t.iter().map(|c| char::from(*c)).collect(),
        Some((16 | 255, t)) => char::decode_utf16(t.as_chunks::<2>().0.iter().map(|c| u16::from_be_bytes(*c))).map(|c| c.unwrap_or('\u{fffd}')).collect(),
        _ => String::new(),
    }
}
/// A field of a fixed size: its last byte is the length.
fn dstring(b: &[u8]) -> String {
    let n = usize::from(b.last().copied().unwrap_or(0)).min(b.len().saturating_sub(1));
    cs0(&b[..n]).trim_end_matches([' ', '\0']).to_string()
}

fn time(b: &[u8]) -> Option<i64> {
    let (zone, y) = (u16le(b, 0), i64::from(u16le(b, 2) as i16));
    let (m, d) = (i64::from(b[4]), i64::from(b[5]));
    if !(1..=12).contains(&m) || !(1..=31).contains(&d) || !(1970..=9999).contains(&y) {
        return None;
    }
    // 12 bits with a sign. -2047: the zone is not known
    let minutes = i64::from((zone << 4) as i16 >> 4);
    let local = iso::days(y, m, d) * 86_400 + i64::from(b[6]) * 3600 + i64::from(b[7]) * 60 + i64::from(b[8]);
    Some(if (-1440..=1440).contains(&minutes) { local - minutes * 60 } else { local })
}

#[derive(Clone)]
enum Map {
    /// The first byte and the length of the partition.
    Plain(u64, u64),
    /// The metadata file: its extents on the disc.
    Metadata(Vec<Extent>),
}

struct Volume<'a> {
    dev: &'a dyn Dev,
    block: u64,
    maps: Vec<Map>,
}

/// What a file entry says.
struct File {
    kind: u8,
    size: u64,
    time: Option<i64>,
    extents: Vec<Extent>,
}

impl Volume<'_> {
    /// The place on the disc of a range that starts at a block of a partition: (offset, bytes that follow in one piece).
    fn place(&self, part: u16, block: u64, len: u64) -> Option<(u64, u64)> {
        let at = block.checked_mul(self.block)?;
        let (from, room) = match self.maps.get(usize::from(part))? {
            Map::Plain(start, length) => (start.checked_add(at)?, length.checked_sub(at)?),
            Map::Metadata(list) => {
                let x = list.iter().find(|x| x.file_offset <= at && at < x.file_offset + x.length)?;
                (x.offset? + (at - x.file_offset), x.length - (at - x.file_offset))
            }
        };
        let n = len.min(room);
        (n > 0 && from.checked_add(n)? <= self.dev.size()).then_some((from, n))
    }

    fn read(&self, part: u16, block: u64, len: u64) -> Option<Vec<u8>> {
        let (at, n) = self.place(part, block, len)?;
        (n == len).then(|| read_bytes(self.dev, at, len as usize).ok()).flatten()
    }

    /// Adds a recorded range of a partition.
    fn add(&self, list: &mut Vec<Extent>, size: &mut u64, part: u16, mut block: u64, mut len: u64) -> Option<()> {
        while len > 0 {
            let (at, n) = self.place(part, block, len)?;
            push(list, *size, Some(at), n, false);
            *size += n;
            len -= n;
            if len > 0 && !n.is_multiple_of(self.block) {
                return None;
            }
            block += n / self.block;
        }
        Some(())
    }

    /// The file entry at a block. None: it is damaged.
    fn file(&self, part: u16, block: u64) -> Option<File> {
        let b = self.read(part, block, self.block)?;
        let (times, long, ads) = match tag(&b)? {
            261 => (84, 168, 176),
            266 => (92, 208, 216),
            _ => return None,
        };
        let (extra, len) = (u32le(&b, long) as usize, u32le(&b, long + 4) as usize);
        let from = extra.checked_add(ads)?;
        let area = b.get(from..from.checked_add(len)?)?;
        let mut f = File { kind: b[27], size: u64le(&b, 56), time: time(b.get(times..times + 12)?), extents: Vec::new() };
        let form = u16le(&b, 34) & 7;
        if form == 3 {
            // the content is in the entry itself
            let (at, _) = self.place(part, block, self.block)?;
            f.size = f.size.min(len as u64);
            push(&mut f.extents, 0, Some(at + from as u64), f.size, false);
            return Some(f);
        }
        let step = match form {
            0 => 8,
            1 => 16,
            _ => return None,
        };
        let mut area = area.to_vec();
        let mut covered = 0;
        let mut count = 0;
        'more: for _ in 0..4096 {
            for a in area.chunks_exact(step) {
                let (word, at) = (u32le(a, 0), u64::from(u32le(a, 4)));
                let (kind, n) = (word >> 30, u64::from(word & 0x3FFF_FFFF));
                let to = if step == 16 { u16le(a, 8) } else { part };
                if n == 0 || covered >= f.size {
                    break 'more;
                }
                count += 1;
                if count > MOST_EXTENTS * 16 {
                    return None;
                }
                match kind {
                    0 => {
                        let n = n.min(f.size - covered);
                        self.add(&mut f.extents, &mut covered, to, at, n)?;
                    }
                    1 | 2 => {
                        push(&mut f.extents, covered, None, n, false);
                        covered += n;
                    }
                    _ => {
                        // the list continues in another block
                        let b = self.read(to, at, n.min(self.block))?;
                        let len = u32le(&b, 20) as usize;
                        area = b.get(24..24usize.checked_add(len)?).filter(|_| tag(&b) == Some(258))?.to_vec();
                        continue 'more;
                    }
                }
            }
            break;
        }
        (covered >= f.size).then_some(f)
    }

    fn content(&self, f: &File) -> Option<Vec<u8>> {
        if f.size > MOST_FOLDER {
            return None;
        }
        let e = Entry { size: f.size, valid: f.size, extents: f.extents.clone(), ..Default::default() };
        let mut b = vec![0; f.size as usize];
        crate::fs::read_extents(self.dev, &e, 0, &mut b).ok()?;
        Some(b)
    }
}

/// True when the disc says that it has UDF.
pub fn is_there(dev: &dyn Dev) -> bool {
    (16..64u64).map(|i| read_bytes(dev, i * SECTOR, 6).unwrap_or_default()).any(|b| matches!(b.get(1..6), Some(b"NSR02" | b"NSR03")))
}

/// The descriptors of the volume: the newest of each kind.
struct Found {
    logical: Vec<u8>,
    /// (number, first byte, length)
    parts: Vec<(u16, u64, u64)>,
}

fn sequence(dev: &dyn Dev, sector: u64, at: u64, len: u64) -> Option<Found> {
    let mut logical: Option<(u32, Vec<u8>)> = None;
    let mut parts: Vec<(u16, u64, u64)> = Vec::new();
    for i in 0..(len / sector).min(1024) {
        let b = read_bytes(dev, at.checked_add(i)?.checked_mul(sector)?, sector as usize).ok()?;
        match tag(&b) {
            Some(5) => {
                let p = (u16le(&b, 22), u64::from(u32le(&b, 188)) * sector, u64::from(u32le(&b, 192)) * sector);
                parts.retain(|o| o.0 != p.0);
                parts.push(p);
            }
            Some(6) if logical.as_ref().is_none_or(|l| u32le(&b, 16) >= l.0) => logical = Some((u32le(&b, 16), b)),
            Some(8) | None => break,
            _ => {}
        }
    }
    Some(Found { logical: logical?.1, parts })
}

fn volume(dev: &dyn Dev) -> Result<(Volume<'_>, Vec<u8>), Fail> {
    // a disc has sectors of 2048 bytes. On a stick or a hard disk, UDF uses the sectors of the device
    let places = [2048, 512, 4096, 1024].into_iter().flat_map(|sector| {
        let last = dev.size() / sector;
        [256, last.saturating_sub(1), last.saturating_sub(257)].map(|at| (sector, at))
    });
    let mut found = None;
    for (sector, at) in places {
        let Ok(b) = read_bytes(dev, at.saturating_mul(sector), sector as usize) else { continue };
        if tag(&b) != Some(2) {
            continue;
        }
        // the main sequence of descriptors, then its copy
        found = [16, 24].into_iter().find_map(|o| sequence(dev, sector, u64::from(u32le(&b, o + 4)), u64::from(u32le(&b, o))));
        if found.is_some() {
            break;
        }
    }
    let Found { logical, parts } = found.ok_or_else(|| damaged("the UDF volume has no descriptor"))?;
    let block = u64::from(u32le(&logical, 212));
    if !matches!(block, 512 | 1024 | 2048 | 4096) {
        return Err(Fail::unsupported("Conqueror can't read discs with this block size."));
    }
    let plain = |n: u16| parts.iter().find(|p| p.0 == n).map(|p| Map::Plain(p.1, p.2)).ok_or_else(|| damaged("a UDF partition is missing"));
    let mut v = Volume { dev, block, maps: Vec::new() };
    let table = logical.get(440..440 + u32le(&logical, 264) as usize).ok_or_else(|| damaged("the UDF partition map is wrong"))?;
    let mut rest = table;
    let mut metadata = Vec::new();
    while v.maps.len() < 8 && rest.len() >= 6 {
        let len = usize::from(rest[1]);
        let m = rest.get(..len).filter(|_| len >= 6).ok_or_else(|| damaged("the UDF partition map is wrong"))?;
        rest = &rest[len..];
        match (m[0], m.get(5..28)) {
            (1, _) => v.maps.push(plain(u16le(m, 4))?),
            (2, Some(name)) if name.starts_with(b"*UDF Metadata Partition") && len >= 64 => {
                metadata.push((v.maps.len(), u32le(m, 40), u32le(m, 44)));
                v.maps.push(plain(u16le(m, 38))?);
            }
            _ => return Err(Fail::unsupported("Conqueror can't read this kind of UDF disc.")),
        }
    }
    for (i, main, mirror) in metadata {
        // both files are in the plain partition with the same number
        let f = [main, mirror].into_iter().find_map(|at| v.file(i as u16, u64::from(at)).filter(|f| matches!(f.kind, 250 | 251)));
        let f = f.ok_or_else(|| damaged("the UDF metadata can't be read"))?;
        v.maps[i] = Map::Metadata(f.extents);
    }
    Ok((v, logical))
}

/// All files and folders of a UDF volume, with their places.
pub fn read(dev: &dyn Dev, tick: &mut dyn FnMut() -> Result<(), Fail>) -> Result<Disc, Fail> {
    let (v, logical) = volume(dev)?;
    let no_root = || damaged("the root folder can't be read");
    let set = v.read(u16le(&logical, 256), u64::from(u32le(&logical, 252)), v.block).filter(|b| tag(b) == Some(256)).ok_or_else(no_root)?;
    let root = (u16le(&set, 408), u64::from(u32le(&set, 404)));
    let mut entries = vec![Entry { path: "/".into(), folder: true, ..Default::default() }];
    let mut seen = HashSet::from([root]);
    let mut queue = VecDeque::from([("/".to_string(), v.file(root.0, root.1).filter(|f| f.kind == 4).ok_or_else(no_root)?, 0)]);
    let mut pieces = 0;
    while let Some((folder, file, depth)) = queue.pop_front() {
        let data = v.content(&file).ok_or_else(|| damaged("a folder can't be read"))?;
        let mut at = 0;
        while at + 38 <= data.len() {
            tick()?;
            let d = &data[at..];
            if tag(d) != Some(257) {
                return Err(damaged("a folder record is wrong"));
            }
            let (flags, name, more) = (d[18], usize::from(d[19]), usize::from(u16le(d, 36)));
            let raw = d.get(38 + more..38 + more + name).ok_or_else(|| damaged("a folder record is wrong"))?;
            at += (38 + more + name).next_multiple_of(4);
            // deleted, or the folder above
            if flags & 12 != 0 {
                continue;
            }
            let name = crate::fs::clean(cs0(raw));
            let path = join(&folder, &name);
            if name.is_empty() || name == "." || name == ".." || path.len() > 32 * 1024 {
                continue;
            }
            let icb = (u16le(d, 28), u64::from(u32le(d, 24)));
            let f = v.file(icb.0, icb.1).ok_or_else(|| damaged("a file entry is wrong"))?;
            pieces += f.extents.len();
            if entries.len() >= MOST_ENTRIES || pieces > MOST_ENTRIES * 4 {
                return Err(damaged("it has too many files"));
            }
            let is_folder = flags & 2 != 0;
            entries.push(Entry {
                id: entries.len() as u64,
                path: path.clone(),
                folder: is_folder,
                size: if is_folder { 0 } else { f.size },
                valid: if is_folder { 0 } else { f.size },
                extents: if is_folder { Vec::new() } else { f.extents.clone() },
                modified: f.time,
                link: f.kind == 12,
                other: !matches!(f.kind, 4 | 5 | 12 | 0 | 249),
                ..Default::default()
            });
            if is_folder && depth < MOST_DEPTH && seen.insert(icb) {
                queue.push_back((path, f, depth + 1));
            }
        }
    }
    Ok(Disc { entries, label: dstring(&logical[84..212]) })
}

/// The files of a disc: from UDF when it has it, because the ISO 9660 side of a Windows disc has only a note.
pub fn read_any(dev: &dyn Dev, tick: &mut dyn FnMut() -> Result<(), Fail>) -> Result<(Disc, &'static str), Fail> {
    if is_there(dev) {
        match read(dev, tick) {
            Ok(d) => return Ok((d, "udf")),
            Err(e) if e.code == "stopped" => return Err(e),
            Err(e) => {
                // a disc with both: the other side is good when it has more than the note
                return match iso::read(dev, tick) {
                    Ok(d) if d.entries.iter().filter(|e| !e.folder).count() > 1 => Ok((d, "iso9660")),
                    _ => Err(e),
                };
            }
        }
    }
    iso::read(dev, tick).map(|d| (d, "iso9660"))
}
