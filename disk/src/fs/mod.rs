//! Readers of file systems. They only read. Each input can be damaged or hostile, so each reader checks all values before it uses them.
//!
//! All offsets of this module are bytes from the start of the partition (the device that `open` got).
use std::io;
use std::sync::Arc;

use crate::dev::{read_bytes, Dev};
use crate::job::Fail;

mod tree;

pub mod apfs;
pub mod bcachefs;
pub mod btrfs;
mod decmpfs;
pub mod disc;
pub mod erofs;
pub mod exfat;
pub mod ext4;
pub mod f2fs;
pub mod fat;
pub mod hfs;
pub mod hfsplus;
pub mod hpfs;
pub mod jffs2;
pub mod jfs;
pub mod lzo;
pub mod minix;
pub mod nilfs2;
pub mod ntfs;
pub mod reiser4;
pub mod reiserfs;
pub mod squashfs;
pub mod ubifs;
pub mod ufs;
pub mod xfs;
pub mod yaffs2;
pub mod zfs;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    Ntfs,
    Fat12,
    Fat16,
    Fat32,
    Exfat,
    Ext2,
    Ext3,
    Ext4,
    Xfs,
    Btrfs,
    Hfsplus,
    Apfs,
    Hfs,
    F2fs,
    Nilfs2,
    Erofs,
    Squashfs,
    Jfs,
    Reiserfs,
    Reiser4,
    Ufs1,
    Ufs2,
    Zfs,
    Bcachefs,
    Hpfs,
    Minix,
    Iso9660,
    Udf,
    Jffs2,
    Ubifs,
    Yaffs2,
}
impl Kind {
    pub fn name(self) -> &'static str {
        match self {
            Kind::Ntfs => "ntfs",
            Kind::Fat12 => "fat12",
            Kind::Fat16 => "fat16",
            Kind::Fat32 => "fat32",
            Kind::Exfat => "exfat",
            Kind::Ext2 => "ext2",
            Kind::Ext3 => "ext3",
            Kind::Ext4 => "ext4",
            Kind::Xfs => "xfs",
            Kind::Btrfs => "btrfs",
            Kind::Hfsplus => "hfs+",
            Kind::Apfs => "apfs",
            Kind::Hfs => "hfs",
            Kind::F2fs => "f2fs",
            Kind::Nilfs2 => "nilfs2",
            Kind::Erofs => "erofs",
            Kind::Squashfs => "squashfs",
            Kind::Jfs => "jfs",
            Kind::Reiserfs => "reiserfs",
            Kind::Reiser4 => "reiser4",
            Kind::Ufs1 => "ufs1",
            Kind::Ufs2 => "ufs2",
            Kind::Zfs => "zfs",
            Kind::Bcachefs => "bcachefs",
            Kind::Hpfs => "hpfs",
            Kind::Minix => "minix",
            Kind::Iso9660 => "iso9660",
            Kind::Udf => "udf",
            Kind::Jffs2 => "jffs2",
            Kind::Ubifs => "ubifs",
            Kind::Yaffs2 => "yaffs2",
        }
    }

    /// A reader that only lists and copies files. No volume of a real tool checked its map of used space, so no
    /// write, clone or search for lost files relies on it.
    pub fn list_only(self) -> bool {
        !matches!(self, Kind::Ntfs | Kind::Fat12 | Kind::Fat16 | Kind::Fat32 | Kind::Exfat | Kind::Ext2 | Kind::Ext3 | Kind::Ext4)
    }
}

/// The clusters of a file system. Cluster 0 starts at `first`. All bytes before `first` belong to the system.
/// For FAT and exFAT, cluster 0 here is the cluster 2 of the disk. For ext, a cluster is a block (or a group of blocks with bigalloc).
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Layout {
    pub cluster_size: u64,
    pub clusters: u64,
    pub first: u64,
}
impl Layout {
    /// The end of the last cluster.
    pub fn end(&self) -> u64 {
        self.first + self.clusters * self.cluster_size
    }
}

/// One range of the content of a file.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Extent {
    pub file_offset: u64,
    /// The place in the partition. None: a hole (sparse), which reads as zeros and uses no space.
    pub offset: Option<u64>,
    pub length: u64,
    /// The space is reserved but not written. It reads as zeros.
    pub unwritten: bool,
}

#[derive(Debug, Clone, Default, PartialEq)]
pub struct Entry {
    /// A number of the reader: the MFT record, the inode or the first cluster. `read_file` uses it.
    pub id: u64,
    /// NTFS: how often the record was in use. A new file in an old record has another value.
    pub seq: u16,
    /// The full path with "/" separators. The root is "/". A named stream of NTFS is "path:name".
    pub path: String,
    pub size: u64,
    /// The bytes after this offset read as zeros.
    pub valid: u64,
    pub extents: Vec<Extent>,
    /// Unix seconds. FAT has local time: it comes as if it were UTC.
    pub created: Option<i64>,
    pub modified: Option<i64>,
    pub accessed: Option<i64>,
    pub folder: bool,
    /// A deleted entry. For FAT and exFAT, the extents are a guess: clusters in one piece from the first cluster.
    pub deleted: bool,
    /// The content is inside the record of the file (NTFS resident data, ext4 inline data, short links). It has no extents.
    pub resident: bool,
    pub compressed: bool,
    pub encrypted: bool,
    /// A part of the file system itself: an NTFS metafile, a FAT, the inode tables of ext and others.
    pub system: bool,
    /// NTFS compression unit in bytes. 0: not compressed.
    pub unit: u32,
    /// The attributes of Windows, or the mode of ext.
    pub attributes: u32,
    /// A symbolic link or a junction. Its content is not the content of a file.
    pub link: bool,
    /// A device, a pipe or a socket of ext.
    pub other: bool,
    /// What finds the entry again together with `id`: the sequence number of an MFT record, the place of the folder entry of FAT and exFAT,
    /// or the place of the inode of ext when it is not in the inode table. `FileSystem::entry` uses it.
    pub mark: u64,
    /// A part of the list of extents is missing, so the content is not complete.
    pub broken: bool,
}
impl Entry {
    /// The number of pieces on the disk. 0: no space on the disk. 1: in one piece.
    pub fn pieces(&self) -> u64 {
        let mut n = 0;
        let mut next = None;
        for e in &self.extents {
            if let Some(o) = e.offset {
                if next != Some(o) {
                    n += 1;
                }
                next = o.checked_add(e.length);
            }
        }
        n
    }
}

#[derive(Debug, Clone, Copy, Default)]
pub struct Walk {
    /// Also give the deleted entries that are cheap to find.
    pub deleted: bool,
    /// Also give the parts of the file system itself.
    pub system: bool,
}

/// Progress and stop of a long read: (done, total). An error ends the read with that error.
pub type Tick<'a> = dyn FnMut(u64, u64) -> Result<(), Fail> + 'a;
pub type Visit<'a> = dyn FnMut(Entry) -> Result<(), Fail> + 'a;

pub trait FileSystem: Send + Sync {
    fn kind(&self) -> Kind;
    fn layout(&self) -> Layout;
    /// The used clusters from the bitmap or the FAT, as (first cluster, count), in rising order and without overlap.
    fn used(&self, f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail>;
    /// Gives each file and folder one time. The order is not fixed. A damaged entry is skipped.
    fn walk(&self, what: Walk, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail>;
    /// Reads the content of an entry that `walk` gave. The result is the number of bytes: 0 at the end.
    fn read_file(&self, entry: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail>;
    /// False: the file system was not closed correctly, so its list of free clusters can be old.
    fn clean(&self) -> bool {
        true
    }
    /// True: the log has changes, or it can't be read, so the list of free clusters can be old although `clean` is true. A mounted
    /// volume is so each time. A snapshot or a lock of the volume has a list that is right.
    fn log_open(&self) -> bool {
        false
    }
    /// A sentence for the user about what the list can miss. None: nothing to say.
    fn note(&self) -> Option<&'static str> {
        None
    }
    /// The name of the volume. Empty: it has none.
    fn label(&self) -> String {
        String::new()
    }
    /// Gives deleted files that `walk` cannot give, because the file system keeps them in another place (the journal of ext).
    fn lost(&self, _tick: &mut Tick, _visit: &mut Visit) -> Result<(), Fail> {
        Ok(())
    }
    /// The entry with this `id` and `mark`, without a path. None: it is not there now.
    fn entry(&self, _id: u64, _mark: u64) -> Option<Entry> {
        None
    }
    /// As `walk` without deleted and system entries, but a file with more than one name (hard links) comes with each one.
    fn walk_names(&self, tick: &mut Tick, visit: &mut Visit) -> Result<(), Fail> {
        self.walk(Walk::default(), tick, visit)
    }
}

type Opener = fn(Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail>;
/// A reader that only lists and copies files: its name for the program, its name for the user, its check and its start.
struct More {
    kind: &'static str,
    text: &'static str,
    looks_like: fn(&dyn Dev) -> bool,
    open: Opener,
}
/// In the order of the checks: the strong signatures come first.
const MORE: &[More] = &[
    More { kind: "f2fs", text: "F2FS", looks_like: f2fs::looks_like, open: f2fs::open },
    More { kind: "nilfs2", text: "NILFS2", looks_like: nilfs2::looks_like, open: nilfs2::open },
    More { kind: "hfs", text: "HFS", looks_like: hfs::looks_like, open: hfs::open },
    More { kind: "erofs", text: "EROFS", looks_like: erofs::looks_like, open: erofs::open },
    More { kind: "jfs", text: "JFS", looks_like: jfs::looks_like, open: jfs::open },
    More { kind: "reiserfs", text: "ReiserFS", looks_like: reiserfs::looks_like, open: reiserfs::open },
    More { kind: "reiser4", text: "Reiser4", looks_like: reiser4::looks_like, open: reiser4::open },
    More { kind: "ufs", text: "UFS", looks_like: ufs::looks_like, open: ufs::open },
    More { kind: "bcachefs", text: "bcachefs", looks_like: bcachefs::looks_like, open: bcachefs::open },
    More { kind: "zfs", text: "ZFS", looks_like: zfs::looks_like, open: zfs::open },
    More { kind: "squashfs", text: "SquashFS", looks_like: squashfs::looks_like, open: squashfs::open },
    More { kind: "disc", text: "Disc (ISO 9660 or UDF)", looks_like: disc::looks_like, open: disc::open },
    More { kind: "ubifs", text: "UBIFS", looks_like: ubifs::looks_like, open: ubifs::open },
    More { kind: "jffs2", text: "JFFS2", looks_like: jffs2::looks_like, open: jffs2::open },
    More { kind: "yaffs2", text: "YAFFS2", looks_like: yaffs2::looks_like, open: yaffs2::open },
    More { kind: "minix", text: "Minix", looks_like: minix::looks_like, open: minix::open },
];

/// The name of a file system that one of the newer readers knows by its signature: (for the program, for the user).
pub fn recognise(dev: &dyn Dev) -> Option<(&'static str, &'static str)> {
    if hpfs::looks_like(dev) {
        return Some(("hpfs", "HPFS"));
    }
    MORE.iter().find(|m| (m.looks_like)(dev)).map(|m| (m.kind, m.text))
}

/// Why no reader can open the device.
fn unknown(dev: &dyn Dev) -> Fail {
    let text = match crate::ident::identify(dev).map(|f| f.kind) {
        Ok("refs") => "Conqueror cannot read ReFS. Windows opens it on the editions that support it.",
        Ok("luks" | "bitlocker") => "This drive is encrypted. Unlock it first.",
        Ok("lvm") => "This partition is a part of a volume group (LVM). Conqueror cannot read its volumes here.",
        Ok("mdraid") => "This partition is a part of a Linux RAID. Conqueror cannot read it here.",
        Ok("swap") => "This is a swap area. It has no files.",
        Ok("empty") => "This partition is empty. It has no file system.",
        _ => "Conqueror cannot read this file system.",
    };
    Fail::unsupported(text)
}

/// Opens the file system of a partition.
pub fn open(dev: Arc<dyn Dev>) -> Result<Box<dyn FileSystem>, Fail> {
    let head = read_bytes(&*dev, 0, dev.size().min(2048) as usize)?;
    if head.len() >= 512 {
        if &head[3..11] == b"NTFS    " {
            return Ok(Box::new(ntfs::Ntfs::open(dev)?));
        }
        if &head[3..11] == b"EXFAT   " {
            return Ok(Box::new(exfat::Exfat::open(dev)?));
        }
    }
    // NILFS2 has a number of its checkpoint in the place of the ext signature, and its superblock has a checksum
    if head.len() >= 2048 && u16le(&head, 1024 + 56) == 0xEF53 && !nilfs2::looks_like(&*dev) {
        return Ok(Box::new(ext4::Ext::open(dev)?));
    }
    if head.starts_with(b"XFSB") {
        return Ok(Box::new(xfs::Xfs::open(dev)?));
    }
    if head.get(32..36) == Some(b"NXSB") {
        return Ok(Box::new(apfs::Apfs::open(dev)?));
    }
    // the version too: the first number of an ext superblock can look like the signature
    if matches!(head.get(1024..1028), Some(b"H+\x00\x04" | b"HX\x00\x05")) {
        return Ok(Box::new(hfsplus::HfsPlus::open(dev)?));
    }
    // the start sector of HPFS has the form of FAT, with its own name in it
    let fat = head.len() >= 512 && fat::looks_like(&head);
    if (!fat || head.get(54..62) == Some(b"HPFS    ")) && hpfs::looks_like(&*dev) {
        return hpfs::open(dev);
    }
    if fat {
        return Ok(Box::new(fat::Fat::open(dev)?));
    }
    // last: a new FAT does not remove an old btrfs superblock
    if btrfs::looks_like(&*dev)? {
        return Ok(Box::new(btrfs::Btrfs::open(dev)?));
    }
    // an encryption, a volume group or a RAID now has the bytes: the signature behind it is of an old file system
    let taken = crate::ident::identify(&*dev).is_ok_and(|f| matches!(f.kind, "luks" | "bitlocker" | "lvm" | "mdraid" | "swap"));
    match MORE.iter().find(|m| !taken && (m.looks_like)(&*dev)) {
        Some(m) => (m.open)(dev),
        None => Err(unknown(&*dev)),
    }
}

pub(crate) fn damaged(what: &str) -> Fail {
    Fail::new("damaged", format!("The file system is damaged: {what}."))
}

// Little-endian numbers. A read past the end gives 0: the checks of the values then refuse it.
pub(crate) fn u8at(b: &[u8], at: usize) -> u8 {
    b.get(at).copied().unwrap_or(0)
}
pub(crate) fn u16le(b: &[u8], at: usize) -> u16 {
    b.get(at..).and_then(|s| s.first_chunk()).map_or(0, |c| u16::from_le_bytes(*c))
}
pub(crate) fn u32le(b: &[u8], at: usize) -> u32 {
    b.get(at..).and_then(|s| s.first_chunk()).map_or(0, |c| u32::from_le_bytes(*c))
}
pub(crate) fn u64le(b: &[u8], at: usize) -> u64 {
    b.get(at..).and_then(|s| s.first_chunk()).map_or(0, |c| u64::from_le_bytes(*c))
}

// Big-endian numbers (XFS and HFS+), with the same rule.
pub(crate) fn u16be(b: &[u8], at: usize) -> u16 {
    b.get(at..).and_then(|s| s.first_chunk()).map_or(0, |c| u16::from_be_bytes(*c))
}
pub(crate) fn u32be(b: &[u8], at: usize) -> u32 {
    b.get(at..).and_then(|s| s.first_chunk()).map_or(0, |c| u32::from_be_bytes(*c))
}
pub(crate) fn u64be(b: &[u8], at: usize) -> u64 {
    b.get(at..).and_then(|s| s.first_chunk()).map_or(0, |c| u64::from_be_bytes(*c))
}

/// Blocks of metadata that were read, so a search in a tree does not read the same block again. It has a limit.
pub(crate) struct Cache {
    map: std::sync::Mutex<std::collections::HashMap<(u64, usize), Arc<Vec<u8>>>>,
}
const CACHE: usize = 24 << 20;
impl Cache {
    pub fn new() -> Cache {
        Cache { map: Default::default() }
    }
    pub fn get(&self, dev: &dyn Dev, at: u64, len: usize) -> Result<Arc<Vec<u8>>, Fail> {
        if let Some(b) = self.map.lock().unwrap_or_else(|p| p.into_inner()).get(&(at, len)) {
            return Ok(b.clone());
        }
        let b = Arc::new(read_bytes(dev, at, len)?);
        let mut map = self.map.lock().unwrap_or_else(|p| p.into_inner());
        if map.len() >= CACHE / len.max(1) {
            map.clear();
        }
        map.insert((at, len), b.clone());
        Ok(b)
    }
}

/// The most UTF-8 bytes of one path. A longer path is damage.
pub(crate) const PATH_MOST: usize = 32 * 1024;

pub(crate) fn join(folder: &str, name: &str) -> String {
    let mut p = String::with_capacity(folder.len() + name.len() + 1);
    p.push_str(folder);
    if !folder.ends_with('/') {
        p.push('/');
    }
    p.push_str(name);
    p
}

/// A name from the disk: it cannot contain a separator or a zero.
pub(crate) fn clean(name: String) -> String {
    if name.contains(['/', '\0']) { name.replace(['/', '\0'], "_") } else { name }
}

pub(crate) fn utf16(b: &[u8]) -> String {
    char::decode_utf16(b.as_chunks::<2>().0.iter().map(|c| u16::from_le_bytes([c[0], c[1]]))).map(|c| c.unwrap_or('\u{fffd}')).collect()
}

/// Adds a range to a list of extents. It joins a range that continues the last one.
pub(crate) fn push(list: &mut Vec<Extent>, file_offset: u64, offset: Option<u64>, length: u64, unwritten: bool) {
    if length == 0 {
        return;
    }
    if let Some(l) = list.last_mut() {
        let follows = match (l.offset, offset) {
            (Some(a), Some(b)) => a.checked_add(l.length) == Some(b),
            (None, None) => true,
            _ => false,
        };
        if follows && l.unwritten == unwritten && l.file_offset.checked_add(l.length) == Some(file_offset) {
            l.length = l.length.saturating_add(length);
            return;
        }
    }
    list.push(Extent { file_offset, offset, length, unwritten });
}

/// The content of an entry from its extents. Holes and bytes without an extent are zeros.
pub(crate) fn read_extents(dev: &dyn Dev, e: &Entry, offset: u64, buf: &mut [u8]) -> Result<usize, Fail> {
    if offset >= e.size || buf.is_empty() {
        return Ok(0);
    }
    let n = (e.size - offset).min(buf.len() as u64) as usize;
    buf[..n].fill(0);
    let end = (offset + n as u64).min(e.valid);
    for x in &e.extents {
        let Some(at) = x.offset else { continue };
        let from = offset.max(x.file_offset);
        let to = end.min(x.file_offset.saturating_add(x.length));
        if x.unwritten || from >= to {
            continue;
        }
        let disk = at.checked_add(from - x.file_offset).ok_or_else(|| damaged("an extent is past the end"))?;
        let part = read_bytes(dev, disk, (to - from) as usize)?;
        buf[(from - offset) as usize..(to - offset) as usize].copy_from_slice(&part);
    }
    Ok(n)
}

/// Reads a range of a stream that the extents describe (for example the MFT or a folder). The range must have no holes.
pub(crate) fn read_stream(dev: &dyn Dev, extents: &[Extent], offset: u64, len: usize) -> io::Result<Vec<u8>> {
    let bad = || io::Error::new(io::ErrorKind::UnexpectedEof, "a read past the end of a stream");
    let mut out = Vec::with_capacity(len);
    let mut at = offset;
    let end = offset.checked_add(len as u64).ok_or_else(bad)?;
    let mut i = extents.partition_point(|x| x.file_offset.saturating_add(x.length) <= offset);
    while at < end {
        let x = extents.get(i).filter(|x| x.file_offset <= at).ok_or_else(bad)?;
        let disk = x.offset.ok_or_else(bad)?.checked_add(at - x.file_offset).ok_or_else(bad)?;
        let take = (end - at).min(x.file_offset.saturating_add(x.length).saturating_sub(at));
        if take == 0 {
            return Err(bad());
        }
        out.extend_from_slice(&read_bytes(dev, disk, take as usize)?);
        at += take;
        i += 1;
    }
    Ok(out)
}

/// One bit for each number below a limit.
pub(crate) struct Bits(Vec<u64>);
impl Bits {
    pub fn new(count: u64) -> Bits {
        Bits(vec![0; (count / 64 + 1) as usize])
    }
    pub fn has(&self, n: u64) -> bool {
        self.0.get((n / 64) as usize).is_some_and(|w| w >> (n % 64) & 1 != 0)
    }
    /// Sets the bit. True when it was not set before and the number is below the limit.
    pub fn take(&mut self, n: u64) -> bool {
        let Some(w) = self.0.get_mut((n / 64) as usize) else { return false };
        let bit = 1u64 << (n % 64);
        let fresh = *w & bit == 0;
        *w |= bit;
        fresh
    }
}

/// Collects set bits into runs.
#[derive(Default)]
pub(crate) struct Runs {
    start: u64,
    len: u64,
}
impl Runs {
    /// Adds a used range. The ranges must come in rising order.
    pub fn add(&mut self, at: u64, len: u64, f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        if len == 0 {
            return Ok(());
        }
        if self.len > 0 && self.start + self.len == at {
            self.len += len;
            return Ok(());
        }
        self.end(f)?;
        (self.start, self.len) = (at, len);
        Ok(())
    }
    /// The bits of a bitmap (lowest bit first). Bit 0 of `map` is `base`. Only `count` bits count.
    pub fn bits(&mut self, map: &[u8], base: u64, count: u64, f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        let count = count.min(map.len() as u64 * 8);
        let mut i = 0u64;
        while i < count {
            let byte = map[(i / 8) as usize];
            if i.is_multiple_of(8) && count - i >= 8 && (byte == 0 || byte == 0xff) {
                if byte == 0xff {
                    self.add(base + i, 8, f)?;
                }
                i += 8;
                continue;
            }
            if byte >> (i % 8) & 1 != 0 {
                self.add(base + i, 1, f)?;
            }
            i += 1;
        }
        Ok(())
    }
    pub fn end(&mut self, f: &mut dyn FnMut(u64, u64) -> Result<(), Fail>) -> Result<(), Fail> {
        if self.len > 0 {
            f(self.start, self.len)?;
            self.len = 0;
        }
        Ok(())
    }
}

/// Days from 1970-01-01 of a date.
fn days(y: i64, m: i64, d: i64) -> i64 {
    let y = if m <= 2 { y - 1 } else { y };
    let era = y.div_euclid(400);
    let yoe = y - era * 400;
    let doy = (153 * (if m > 2 { m - 3 } else { m + 9 }) + 2) / 5 + d - 1;
    era * 146_097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719_468
}

/// The time of a DOS date and time (FAT and exFAT).
pub(crate) fn dos_time(date: u16, time: u16) -> Option<i64> {
    let (d, m, y) = (i64::from(date & 31), i64::from(date >> 5 & 15), i64::from(date >> 9) + 1980);
    if d == 0 || m == 0 || m > 12 {
        return None;
    }
    let s = i64::from(time >> 11) * 3600 + i64::from(time >> 5 & 63) * 60 + i64::from(time & 31) * 2;
    Some(days(y, m, d) * 86_400 + s)
}
