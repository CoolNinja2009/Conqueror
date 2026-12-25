//! What a partition gets on a disk with another sector size, and the volumes that the program makes for a target: FAT32 with the files of
//! a FAT volume, and an empty EFI partition.
//!
//! A system refuses a file system whose blocks are smaller than a sector of the disk, and some file systems have the sector size in their
//! structures:
//! - ext: the block size decides. Blocks of 4096 bytes work on all disks, so the copy is the same byte for byte.
//! - FAT: the boot sector, the FATs and the clusters count in sectors. The program makes a new FAT32 with the same files.
//! - NTFS: a disk with 4096-byte sectors has file records of 4096 bytes, and all other disks have records of 1024 bytes. A change is a new
//!   MFT and new indexes. No test here can prove such a volume, so the program refuses it.
//! - exFAT: only the boot regions count in sectors. They are made again when all areas are on whole new sectors (exfat_sector.rs).
//! - encrypted and unknown contents: refused.
use std::collections::BTreeMap;
use std::io;
use std::sync::Arc;

use super::change::{Data, Put, Stop};
use super::content::{Content, Wanted};
use super::fatfill::{File, Tree};
use super::mkfat::{self, Shape};
use crate::dev::{read_bytes, Dev};
use crate::fs::{self, fat, u16le, u32le, Kind, Walk};
use crate::job::Fail;

const MIB: u64 = 1 << 20;

/// The device of the source in sectors of the target. Its size is in whole sectors: bytes behind the end of the source are zeros.
struct Resized {
    dev: Arc<dyn Dev>,
    sector: u32,
}
impl Dev for Resized {
    fn size(&self) -> u64 {
        self.dev.size().next_multiple_of(u64::from(self.sector))
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        if offset.checked_add(buf.len() as u64).is_none_or(|e| e > self.size()) {
            return Err(io::ErrorKind::UnexpectedEof.into());
        }
        let have = self.dev.size().saturating_sub(offset).min(buf.len() as u64) as usize;
        buf[have..].fill(0);
        if have > 0 {
            buf[..have].copy_from_slice(&read_bytes(&*self.dev, offset, have)?);
        }
        Ok(())
    }
}

enum From {
    Bytes(Vec<u8>),
    /// A place on the source partition.
    Source(u64),
}

/// A new volume: some bytes in memory, and the files at their places on the source. All other bytes are zeros.
pub struct Made {
    size: u64,
    sector: u32,
    source: Option<Arc<dyn Dev>>,
    /// By the place in the volume: (length, what). They don't overlap.
    parts: BTreeMap<u64, (u64, From)>,
}
impl Made {
    fn add(&mut self, puts: Vec<Put>) {
        for p in puts {
            // zeros are there without an entry
            if let Data::Bytes(b) = p.data {
                self.parts.insert(p.at, (b.len() as u64, From::Bytes(b)));
            }
        }
    }
    /// The parts in a range as (place in the volume, length, place in the part, part).
    fn hits(&self, from: u64, to: u64) -> impl Iterator<Item = (u64, u64, u64, &From)> {
        let first = self.parts.range(..=from).next_back().map_or(from, |p| *p.0);
        self.parts.range(first..to).filter_map(move |(at, (len, what))| {
            let (a, b) = (from.max(*at), to.min(at + len));
            (a < b).then(|| (a, b - a, a - at, what))
        })
    }
    /// The place on the source partition of the first file in this range. None: the program made all of it.
    pub fn origin(&self, at: u64, len: u64) -> Option<u64> {
        self.hits(at, at + len).find_map(|(_, _, skip, what)| if let From::Source(s) = what { Some(s + skip) } else { None })
    }
}
impl Dev for Made {
    fn size(&self) -> u64 {
        self.size
    }
    fn sector(&self) -> u32 {
        self.sector
    }
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        let end = offset.checked_add(buf.len() as u64).filter(|e| *e <= self.size).ok_or(io::ErrorKind::UnexpectedEof)?;
        buf.fill(0);
        for (at, len, skip, what) in self.hits(offset, end) {
            let to = &mut buf[(at - offset) as usize..(at - offset + len) as usize];
            match (what, &self.source) {
                (From::Bytes(b), _) => to.copy_from_slice(&b[skip as usize..(skip + len) as usize]),
                (From::Source(s), Some(dev)) => to.copy_from_slice(&read_bytes(&**dev, s + skip, len as usize)?),
                (From::Source(_), None) => return Err(io::ErrorKind::UnexpectedEof.into()),
            }
        }
        Ok(())
    }
}

/// The place where a content comes from, for the copy.
pub enum Answer {
    Content(Content),
    /// The content can't go to a disk with this sector size: why.
    No(String),
}

/// The text of a refusal is not for an answer: the id and the detail are.
fn why(s: Stop) -> Result<String, Fail> {
    match s {
        Stop::No { detail, .. } => Ok(detail),
        Stop::Fail(e) => Err(e),
    }
}

/// The content of the partition `dev` for a disk with sectors of `to` bytes. `hidden`: the first sector of the partition in its boot sector.
/// `plain`: the type of the partition says that its bytes don't belong to a file system, so an old one in it says nothing.
pub fn content(dev: Arc<dyn Dev>, wanted: &Wanted, to: u32, hidden: u64, plain: bool) -> Result<Answer, Fail> {
    let from = dev.sector();
    if plain {
        return Content::whole(Arc::new(Resized { dev, sector: to }), wanted).map(Answer::Content);
    }
    if from == to {
        return Content::of(dev, wanted).map(Answer::Content);
    }
    let same = |dev: Arc<dyn Dev>| Content::of(Arc::new(Resized { dev, sector: to }), wanted).map(Answer::Content);
    let no = |what: &str| Ok(Answer::No(format!("has {what} for sectors of {from} bytes. It doesn't work on a disk with sectors of {to} bytes.")));
    let head = read_bytes(&*dev, 0, dev.size().min(4096) as usize)?;
    // the disk of BitLocker To Go looks like FAT32
    if head.get(3..11) == Some(b"-FVE-FS-") || crate::ident::bitlocker_go(&head) {
        return no("BitLocker encryption");
    }
    let system = match fs::open(dev.clone()) {
        Ok(s) => s,
        // the header of a swap area is in pages of 4096 bytes
        Err(_) if head.get(4086..4096) == Some(b"SWAPSPACE2") => return same(dev),
        Err(_) => return Ok(Answer::No(format!("has a content that Conqueror can't read, so it can't tell if this works on a disk with sectors of {to} bytes."))),
    };
    if let Some(owner) = crate::ident::over(&*dev) {
        return Ok(Answer::No(format!("has {owner}, and Conqueror can't tell if this works on a disk with sectors of {to} bytes.")));
    }
    match system.kind() {
        Kind::Ext2 | Kind::Ext3 | Kind::Ext4 => {
            let block = 1024u64 << u32le(&head, 1024 + 24).min(6);
            if block < u64::from(to) {
                return no(&format!("{} with blocks of {block} bytes, which is", system.kind().name()));
            }
            same(dev)
        }
        Kind::Fat12 | Kind::Fat16 | Kind::Fat32 => {
            // the mark of a mirror near the end does not come to a new file system
            if crate::ident::identify(&*dev)?.kind == "mdraid" {
                return no("a FAT volume of a Linux RAID");
            }
            let volume = fat::Fat::open(dev.clone())?;
            fat32(dev, &volume, wanted, to, hidden)
        }
        Kind::Ntfs if u32::from(u16le(&head, 11)) == to => same(dev),
        Kind::Exfat if head.get(108).is_some_and(|s| 1u32.checked_shl(u32::from(*s)) == Some(to)) => same(dev),
        // only the boot regions of exFAT count in sectors
        Kind::Exfat => match super::exfat_sector::convert(Arc::new(Resized { dev, sector: to }), to, hidden)? {
            Some(converted) => Content::of(converted, wanted).map(Answer::Content),
            None => no("exFAT"),
        },
        k => no(if k == Kind::Ntfs { "NTFS" } else { "a file system" }),
    }
}

/// The areas of a FAT32 of this length that has space for the files. The clusters get smaller when the usual ones lose too much space.
fn shape(tree: &Tree, sector: u64, length: u64) -> Option<Shape> {
    let first = mkfat::shape(sector, length, 0).ok()?;
    let fits = |s: &Shape| tree.space(s.per * s.sector) <= s.clusters * s.per * s.sector;
    let mut per = first.per;
    let mut s = Some(first);
    while s.as_ref().is_none_or(|s| !fits(s)) {
        per /= 2;
        if per == 0 {
            return None;
        }
        s = mkfat::shape(sector, length, per * sector).ok();
    }
    s
}

/// The smallest length for the files, in whole MiB.
fn smallest(tree: &Tree, sector: u64) -> u64 {
    let mut good = mkfat::smallest(sector, 0).max(tree.space(sector).next_multiple_of(MIB));
    let mut bad = good - MIB;
    while shape(tree, sector, good).is_none() && good < 16 << 40 {
        (bad, good) = (good, good * 2);
    }
    while bad + MIB < good {
        let middle = (bad + good) / 2 / MIB * MIB;
        if shape(tree, sector, middle).is_some() { good = middle } else { bad = middle }
    }
    good
}

/// A new FAT32 with the files of a FAT volume.
fn fat32(dev: Arc<dyn Dev>, volume: &fat::Fat, wanted: &Wanted, to: u32, hidden: u64) -> Result<Answer, Fail> {
    use crate::fs::FileSystem;
    let sector = u64::from(to);
    let (mut files, mut folders) = (Vec::new(), Vec::new());
    let mut wrong = None;
    // how many items each folder must have, and how many came
    let (mut parents, mut have) = (Vec::new(), BTreeMap::new());
    volume.walk(Walk::default(), &mut |_, _| Ok(()), &mut |e| {
        if e.folder {
            parents.push((e.path.clone(), volume.children(&e)));
        }
        if e.path == "/" {
            return Ok(());
        }
        *have.entry(e.path.rsplit_once('/').map_or("/", |p| if p.0.is_empty() { "/" } else { p.0 }).to_string()).or_insert(0usize) += 1;
        // a file whose clusters are not all there would come to the copy with zeros
        if e.broken || e.extents.iter().any(|x| x.offset.is_none()) {
            wrong.get_or_insert(format!("has a damaged file ({}), so Conqueror can't make a new file system with its files.", e.path));
        }
        if e.path.contains('\u{fffd}') {
            wrong.get_or_insert(format!("has a damaged name ({}), so Conqueror can't make a new file system with its files.", e.path));
        }
        if !volume.sure_name(&e) {
            wrong.get_or_insert(format!("has a file name in an old character set ({}), so Conqueror can't make a new file system with its files.", e.path));
        }
        if e.folder { folders.push(e) } else { files.push(e) }
        Ok(())
    })?;
    // a folder that can't be read to its end would come to the copy with a part of its files
    if let Some((path, _)) = parents.iter().find(|(path, n)| *n != Some(have.get(path).copied().unwrap_or(0))) {
        wrong.get_or_insert(format!("has a damaged folder ({path}), so Conqueror can't make a new file system with its files."));
    }
    if let Some(w) = wrong {
        return Ok(Answer::No(w));
    }
    // the folders and the files get an order that does not depend on the old table
    folders.sort_by(|a, b| a.path.cmp(&b.path));
    files.sort_by(|a, b| a.path.cmp(&b.path));
    let list = files.iter().map(|e| File { path: e.path.clone(), size: e.size, time: e.modified, attributes: e.attributes as u8 }).collect();
    let names: Vec<String> = folders.iter().map(|e| e.path.clone()).collect();
    let mut tree = match Tree::new(list, &names) {
        Ok(t) => t,
        Err(s) => return Ok(Answer::No(format!("can't get a new file system. {}", why(s)?))),
    };
    for e in &folders {
        tree.folder_facts(&e.path, e.attributes as u8, e.modified);
    }
    let min = smallest(&tree, sector);
    let Some(s) = shape(&tree, sector, wanted.length).filter(|_| wanted.length >= min) else { return Ok(Answer::Content(Content::none(dev, Some(Kind::Fat32), min))) };
    let head = read_bytes(&*dev, 0, 512)?;
    let serial = super::ids::serial(&head).and_then(|s| s.first_chunk().copied()).unwrap_or_default();
    let v = match tree.fill(&s, hidden, serial, volume.volume_label()) {
        Ok(v) => v,
        Err(s) => return Ok(Answer::No(format!("can't get a new file system. {}", why(s)?))),
    };
    let mut made = Made { size: s.volume(), sector: to, source: Some(dev), parts: BTreeMap::new() };
    made.add(v.puts);
    made.parts.insert(0, (v.boot.len() as u64, From::Bytes(v.boot)));
    for (e, at) in files.iter().zip(&v.at) {
        for x in &e.extents {
            let len = x.length.min(e.size.saturating_sub(x.file_offset));
            if let Some(place) = x.offset.filter(|_| len > 0) {
                made.parts.insert(at + x.file_offset, (len, From::Source(place)));
            }
        }
    }
    Ok(Answer::Content(Content::made(made, Kind::Fat32, min, v.used, wanted)))
}

/// An empty FAT32 for the start files of UEFI. `start`: the place of the partition on the disk.
pub fn efi(sector: u32, start: u64, length: u64, serial: [u8; 4]) -> Result<Content, Stop> {
    let s = mkfat::shape(u64::from(sector), length, 0)?;
    let boot = s.boot(start / u64::from(sector), serial, None);
    let mut made = Made { size: s.volume(), sector, source: None, parts: BTreeMap::new() };
    made.add(s.body(&boot, None));
    made.parts.insert(0, (boot.len() as u64, From::Bytes(boot)));
    let used = s.data() + s.per * s.sector;
    Ok(Content::made(made, Kind::Fat32, mkfat::smallest(u64::from(sector), 0), used, &Wanted { length, used: true, clean: true, settled: true }))
}
