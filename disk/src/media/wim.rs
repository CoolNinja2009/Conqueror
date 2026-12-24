//! WIM files (Windows Imaging Format 1.13): the header, the lookup table, the split into parts for FAT32, and the check of each resource.
//!
//! A split moves each packed resource as it is. A file with solid resources (ESD) or with a feature that is not known here is refused.
use std::io;
use std::ops::Range;
use std::sync::Arc;

use sha1::{Digest, Sha1};

use super::unpack;
use crate::dev::{read_bytes, Dev};
use crate::fs::{u16le, u32le, u64le, Entry as File};
use crate::job::Fail;

pub const HEADER: usize = 208;
const VERSION: u32 = 0x10D00;
const MOST_TABLE: u64 = 64 << 20;
/// Bytes of one entry of the lookup table.
const ENTRY: usize = 50;

// flags of the header
const COMPRESSED: u32 = 0x2;
const SPANNED: u32 = 0x8;
const RESOURCE_ONLY: u32 = 0x10;
const METADATA_ONLY: u32 = 0x20;
const WRITING: u32 = 0x40;
const XPRESS: u32 = 0x2_0000;
const LZX: u32 = 0x4_0000;
const LZMS: u32 = 0x8_0000;
// flags of a resource
const FREE: u8 = 0x1;
pub const METADATA: u8 = 0x2;
const PACKED: u8 = 0x4;
const SOLID: u8 = 0x10;

fn damaged(what: &str) -> Fail {
    Fail::new("damaged", format!("The Windows image is damaged: {what}."))
}

#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Res {
    pub at: u64,
    /// The bytes in the file, and the bytes after the unpack.
    pub stored: u64,
    pub size: u64,
    pub flags: u8,
}
impl Res {
    fn read(b: &[u8]) -> Res {
        let word = u64le(b, 0);
        Res { at: u64le(b, 8), stored: word & 0x00FF_FFFF_FFFF_FFFF, size: u64le(b, 16), flags: (word >> 56) as u8 }
    }
    fn write(&self, b: &mut [u8]) {
        b[..8].copy_from_slice(&(self.stored | u64::from(self.flags) << 56).to_le_bytes());
        b[8..16].copy_from_slice(&self.at.to_le_bytes());
        b[16..24].copy_from_slice(&self.size.to_le_bytes());
    }
    fn end(&self) -> u64 {
        self.at.saturating_add(self.stored)
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Entry {
    pub res: Res,
    pub part: u16,
    pub uses: u32,
    pub sha1: [u8; 20],
}

pub struct Wim {
    pub header: Vec<u8>,
    pub version: u32,
    pub flags: u32,
    pub chunk: u32,
    pub part: u16,
    pub parts: u16,
    pub images: u32,
    pub entries: Vec<Entry>,
    /// The text about the images as it is in the file, and as text.
    raw_xml: Vec<u8>,
    pub xml: String,
}

/// A file of a disc or of a file system as a device.
pub struct View {
    pub dev: Arc<dyn Dev>,
    pub file: File,
}
impl Dev for View {
    fn size(&self) -> u64 {
        self.file.size
    }
    fn sector(&self) -> u32 {
        1
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let n = crate::fs::read_extents(&*self.dev, &self.file, offset, buf).map_err(|e| io::Error::other(e.text))?;
        if n == buf.len() { Ok(()) } else { Err(io::ErrorKind::UnexpectedEof.into()) }
    }
}

pub fn open(dev: &dyn Dev) -> Result<Wim, Fail> {
    let get = |r: Res, most: u64, what: &str| -> Result<Vec<u8>, Fail> {
        if r.flags & (PACKED | SOLID) != 0 || r.stored != r.size {
            return Err(Fail::unsupported(format!("The {what} of the Windows image is packed.")));
        }
        if r.stored > most || r.end() > dev.size() {
            return Err(damaged(&format!("the {what} is outside the file")));
        }
        Ok(read_bytes(dev, r.at, r.stored as usize)?)
    };
    if dev.size() < HEADER as u64 {
        return Err(damaged("it is too short"));
    }
    let h = read_bytes(dev, 0, HEADER)?;
    if &h[..8] != b"MSWIM\0\0\0" || u32le(&h, 8) as usize != HEADER {
        return Err(damaged("the header is wrong"));
    }
    let table = get(Res::read(&h[48..]), MOST_TABLE, "lookup table")?;
    if table.len() % ENTRY != 0 {
        return Err(damaged("the lookup table is wrong"));
    }
    let raw_xml = get(Res::read(&h[72..]), MOST_TABLE, "description")?;
    let entries = table.chunks_exact(ENTRY).map(|e| Entry { res: Res::read(e), part: u16le(e, 24), uses: u32le(e, 26), sha1: e[30..50].try_into().unwrap_or_default() }).collect();
    Ok(Wim {
        version: u32le(&h, 12),
        flags: u32le(&h, 16),
        chunk: u32le(&h, 20),
        part: u16le(&h, 40),
        parts: u16le(&h, 42),
        images: u32le(&h, 44),
        entries,
        xml: crate::fs::utf16(&raw_xml).trim_start_matches('\u{feff}').to_string(),
        raw_xml,
        header: h,
    })
}

/// One edition in the image.
#[derive(Debug, Clone, PartialEq)]
pub struct Edition {
    pub index: u32,
    pub name: String,
    /// The bytes of its files.
    pub size: u64,
    /// The machine of a PE file. 0: not known.
    pub machine: u16,
}

/// The text of each image in the description, at most 64. Each search ends at the next image, so a wrong text does not cost time.
pub fn images(xml: &str) -> impl Iterator<Item = &str> {
    xml.split("<IMAGE ").skip(1).take(64).map(|i| i.split("</IMAGE>").next().unwrap_or(i))
}

/// The editions in the text of a WIM or ESD.
pub fn editions(xml: &str) -> Vec<Edition> {
    let mut out = Vec::new();
    for own in images(xml) {
        let index = own.split('>').next().and_then(|h| h.split("INDEX=\"").nth(1)).and_then(|h| h.split('"').next()).and_then(|n| n.parse().ok());
        let name = element(own, "DISPLAYNAME").or_else(|| element(own, "NAME")).unwrap_or("Windows");
        let machine = match element(own, "ARCH") {
            Some("9") => 0x8664,
            Some("12") => 0xAA64,
            Some("0") => 0x14C,
            _ => 0,
        };
        if let Some(index) = index {
            out.push(Edition { index, name: name.replace("&amp;", "&").chars().take(80).collect(), size: element(own, "TOTALBYTES").and_then(|n| n.parse().ok()).unwrap_or(0), machine });
        }
    }
    out
}

/// The text of the first element `name` behind `from`.
pub fn element<'a>(xml: &'a str, name: &str) -> Option<&'a str> {
    let open = xml.find(&format!("<{name}>"))? + name.len() + 2;
    let len = xml[open..].find(&format!("</{name}>"))?;
    Some(&xml[open..open + len])
}

/// The bytes of a part of a split file.
#[derive(Debug, Clone)]
pub enum Seg {
    Bytes(Arc<Vec<u8>>),
    /// A range of the whole WIM file.
    From(Range<u64>),
}
impl Seg {
    pub fn len(&self) -> u64 {
        match self {
            Seg::Bytes(b) => b.len() as u64,
            Seg::From(r) => r.end - r.start,
        }
    }
}

impl Wim {
    /// Why this file can't be split. None: it can.
    pub fn no_split(&self) -> Option<&'static str> {
        let known = COMPRESSED | 0x4 | 0x80 | 0x1_0000 | XPRESS | LZX | LZMS;
        if self.version != VERSION || self.entries.iter().any(|e| e.res.flags & SOLID != 0) {
            return Some("The Windows image is packed as one block (ESD), and such a file can't be split.");
        }
        if self.parts != 1 || self.part != 1 || self.flags & (SPANNED | RESOURCE_ONLY | METADATA_ONLY) != 0 {
            return Some("The Windows image is only one part of a set.");
        }
        if self.flags & WRITING != 0 {
            return Some("The Windows image isn't complete.");
        }
        if self.flags & !known != 0 || self.entries.iter().any(|e| e.res.flags & !(FREE | METADATA | PACKED) != 0 || e.part != 1) {
            return Some("The Windows image has a feature that Conqueror doesn't know.");
        }
        None
    }

    /// The parts of a set with files of at most `limit` bytes. `size`: the size of the whole file.
    pub fn split(&self, size: u64, limit: u64) -> Result<Vec<Vec<Seg>>, Fail> {
        if let Some(why) = self.no_split() {
            return Err(Fail::unsupported(why));
        }
        let used: Vec<&Entry> = self.entries.iter().filter(|e| e.res.flags & FREE == 0).collect();
        if used.iter().any(|e| e.res.end() > size || e.res.at < HEADER as u64 && e.res.stored > 0) {
            return Err(damaged("a resource is outside the file"));
        }
        // the first part has the metadata of all images, in the order of the images
        let (meta, mut data): (Vec<&Entry>, Vec<&Entry>) = used.into_iter().partition(|e| e.res.flags & METADATA != 0);
        data.sort_by_key(|e| e.res.at);
        let own = (HEADER + self.raw_xml.len()) as u64;
        let mut sets: Vec<Vec<&Entry>> = vec![meta];
        let cost = |e: &Entry| e.res.stored + ENTRY as u64;
        let mut total = own + sets[0].iter().map(|e| cost(e)).sum::<u64>();
        for e in data {
            if own + cost(e) > limit || total > limit {
                return Err(Fail::new("too_large", "The Windows image has a part that is too large for FAT32."));
            }
            if total + cost(e) > limit {
                sets.push(Vec::new());
                total = own;
            }
            total += cost(e);
            sets.last_mut().into_iter().for_each(|s| s.push(e));
        }
        if total > limit || sets.len() > 999 {
            return Err(Fail::new("too_large", "The Windows image has a part that is too large for FAT32."));
        }
        let count = sets.len() as u16;
        Ok(sets.iter().enumerate().map(|(i, s)| self.part_file(s, i as u16 + 1, count)).collect())
    }

    fn part_file(&self, set: &[&Entry], part: u16, parts: u16) -> Vec<Seg> {
        let mut at = HEADER as u64;
        let mut segs: Vec<Seg> = Vec::new();
        let mut table = vec![0; set.len() * ENTRY];
        for (e, b) in set.iter().zip(table.chunks_exact_mut(ENTRY)) {
            Res { at, ..e.res }.write(b);
            b[24..26].copy_from_slice(&part.to_le_bytes());
            b[26..30].copy_from_slice(&e.uses.to_le_bytes());
            b[30..50].copy_from_slice(&e.sha1);
            at += e.res.stored;
            match segs.last_mut() {
                Some(Seg::From(r)) if r.end == e.res.at => r.end = e.res.end(),
                _ if e.res.stored == 0 => {}
                _ => segs.push(Seg::From(e.res.at..e.res.end())),
            }
        }
        let mut h = self.header.clone();
        h[16..20].copy_from_slice(&(self.flags | SPANNED).to_le_bytes());
        h[40..42].copy_from_slice(&part.to_le_bytes());
        h[42..44].copy_from_slice(&parts.to_le_bytes());
        let len = table.len() as u64;
        Res { at, stored: len, size: len, flags: h[55] }.write(&mut h[48..72]);
        let xml = self.raw_xml.len() as u64;
        Res { at: at + len, stored: xml, size: xml, flags: h[79] }.write(&mut h[72..96]);
        // a set can't start a PC by itself, and it has no integrity table
        h[96..148].fill(0);
        segs.insert(0, Seg::Bytes(Arc::new(h)));
        table.extend_from_slice(&self.raw_xml);
        segs.push(Seg::Bytes(Arc::new(table)));
        segs
    }

    /// Unpacks a resource and compares its SHA-1. False: the kind of its packing is not known here (LZMS), so nothing was compared.
    pub fn check(&self, dev: &dyn Dev, e: &Entry, tick: &mut dyn FnMut(u64) -> Result<(), Fail>) -> Result<bool, Fail> {
        let mut h = Sha1::new();
        let r = e.res;
        if e.sha1 == [0; 20] {
            return Ok(true);
        }
        if r.end() > dev.size() {
            return Err(damaged("a resource is outside the file"));
        }
        if r.flags & PACKED == 0 {
            let mut at = 0;
            while at < r.stored {
                let n = (r.stored - at).min(1 << 20);
                h.update(read_bytes(dev, r.at + at, n as usize)?);
                tick(n)?;
                at += n;
            }
        } else {
            if self.flags & (XPRESS | LZX) == 0 || self.flags & LZMS != 0 {
                return Ok(false);
            }
            self.unpack(dev, r, &mut h, tick)?;
        }
        if h.finalize()[..] != e.sha1 {
            return Err(damaged("a file in it has the wrong hash"));
        }
        Ok(true)
    }

    fn unpack(&self, dev: &dyn Dev, r: Res, h: &mut Sha1, tick: &mut dyn FnMut(u64) -> Result<(), Fail>) -> Result<(), Fail> {
        let bad = || damaged("a file in it can't be unpacked");
        let chunk = u64::from(self.chunk);
        if !chunk.is_power_of_two() || !(4096..=2 << 20).contains(&chunk) {
            return Err(bad());
        }
        let count = r.size.div_ceil(chunk);
        let wide = if r.size > u64::from(u32::MAX) { 8 } else { 4 };
        let list = count.saturating_sub(1).checked_mul(wide).filter(|n| *n <= r.stored && *n <= MOST_TABLE).ok_or_else(bad)?;
        let raw = read_bytes(dev, r.at, list as usize)?;
        // the places of the chunks behind their list, with the end of the last one
        let mut places = vec![0];
        places.extend(raw.chunks_exact(wide as usize).map(|b| if wide == 8 { u64le(b, 0) } else { u64::from(u32le(b, 0)) }));
        places.push(r.stored - list);
        if places.windows(2).any(|w| w[0] > w[1] || w[1] - w[0] > chunk) {
            return Err(bad());
        }
        let threads = std::thread::available_parallelism().map_or(2, |n| n.get() / 2).clamp(1, 6);
        let batch = ((8 << 20) / chunk).max(threads as u64);
        let mut i = 0;
        while i < count {
            let end = (i + batch).min(count);
            let (from, to) = (places[i as usize], places[end as usize]);
            let data = read_bytes(dev, r.at + list + from, (to - from) as usize)?;
            let mut out = vec![0; ((end * chunk).min(r.size) - i * chunk) as usize];
            let one = |n: u64, out: &mut [u8]| -> Option<()> {
                let part = &data[(places[n as usize] - from) as usize..(places[n as usize + 1] - from) as usize];
                if part.len() == out.len() {
                    out.copy_from_slice(part);
                    return Some(());
                }
                if self.flags & LZX != 0 { unpack::lzx(part, out, self.chunk, false) } else { unpack::xpress(part, out) }
            };
            let each = (end - i).div_ceil(threads as u64);
            let good = std::thread::scope(|s| {
                let work: Vec<_> = out
                    .chunks_mut((each * chunk) as usize)
                    .enumerate()
                    .map(|(t, out)| {
                        let first = i + t as u64 * each;
                        let one = &one;
                        s.spawn(move || out.chunks_mut(chunk as usize).enumerate().all(|(k, o)| one(first + k as u64, o).is_some()))
                    })
                    .collect();
                work.into_iter().all(|w| w.join().unwrap_or(false))
            });
            if !good {
                return Err(bad());
            }
            h.update(&out);
            tick(to - from)?;
            i = end;
        }
        Ok(())
    }
}

/// Reads a split set back: each part belongs to the set, and all resources of `whole` are there one time.
pub fn check_set(whole: &Wim, parts: &[Wim]) -> Result<(), Fail> {
    let count = parts.len() as u16;
    for (i, p) in parts.iter().enumerate() {
        if p.part != i as u16 + 1 || p.parts != count || p.header[24..40] != whole.header[24..40] || p.flags != whole.flags | SPANNED || p.images != whole.images || p.xml != whole.xml || p.chunk != whole.chunk {
            return Err(damaged("a part of the split set is wrong"));
        }
        if p.entries.iter().any(|e| e.part != p.part) {
            return Err(damaged("a part of the split set has a wrong list"));
        }
    }
    let key = |e: &Entry| (e.sha1, e.res.flags, e.res.stored, e.res.size, e.uses);
    let sorted = |list: &mut dyn Iterator<Item = &Entry>| {
        let mut v: Vec<_> = list.map(key).collect();
        v.sort_unstable();
        v
    };
    let want = sorted(&mut whole.entries.iter().filter(|e| e.res.flags & FREE == 0));
    if sorted(&mut parts.iter().flat_map(|p| &p.entries)) != want {
        return Err(damaged("the split set doesn't have all files"));
    }
    Ok(())
}

#[cfg(test)]
mod edition_tests {
    use super::*;

    #[test]
    fn the_editions_of_an_image() {
        let xml = "<WIM><TOTALBYTES>9</TOTALBYTES><IMAGE INDEX=\"1\"><TOTALBYTES>500</TOTALBYTES><WINDOWS><ARCH>9</ARCH></WINDOWS><NAME>A</NAME><DISPLAYNAME>Home &amp; x</DISPLAYNAME></IMAGE><IMAGE INDEX=\"6\"><WINDOWS><ARCH>12</ARCH></WINDOWS><NAME>Pro</NAME></IMAGE><IMAGE INDEX=\"x\"></IMAGE></WIM>";
        assert_eq!(editions(xml), [Edition { index: 1, name: "Home & x".into(), size: 500, machine: 0x8664 }, Edition { index: 6, name: "Pro".into(), size: 0, machine: 0xAA64 }]);
        assert!(editions("").is_empty() && editions("<IMAGE ").is_empty());
    }
}
